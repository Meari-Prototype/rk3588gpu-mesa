/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 纹理的建图像参数、布局类别掩码、对齐与分配信息、子资源下标（模块
 * 文档 rk3588gpu-win/docs/d3d12/textures/layouts/）。
 *
 * 前端与 PanVK 的分工（design.md 的"分层"）：布局、修饰符与大小由 PanVK
 * 决定，前端回答 D3D12 规则能回答的部分——把纹理描述换算成建图像参数
 * （用途位与建立标志位的取值与 Vulkan 的位相等，本头文件不引 Vulkan 头，
 * 前端适配 d3d12_texture_panvk.c 用 static_assert 逐位核对）、按放置方式
 * 与堆的 CPU 属性挑允许的布局类别、核对行主序描述的行距与片距（以及 1003
 * 回答的四项子能力取值）、按运行时的对齐限制合成对齐与分配信息、换算子
 * 资源下标。全收在本头文件（header-only，static inline），不分配内存、不
 * 写日志、不加锁。大小与修饰符最终以 PanVK 的 image_query 与 image_create
 * 交回的为准，本头文件的回答不覆盖它们。
 *
 * 描述先经 d3d12_texture_rules_desc_valid 校验（texture-resources/ 的规
 * 则）：本头文件的函数都按收下的描述回答，调用前先校验。缓冲不换算（校
 * 验已拒）。只依赖 D3D12 DDI 头（经 d3d12_adapter.h 一并引入）、
 * d3d12_format.h 的格式换算、d3d12_texture_rules.h 的完整链级数与块几何、
 * d3d12_resource_rules.h 的分配信息初值、util/format/u_format.h 的 sRGB
 * 判定，以及视频公共层的 VideoFormat.h 与 VideoFormatLayout.h（经它带进主仓库
 * driver/ 的 rk_yuv420_layout.h 与契约头）；不含 PanVK 与 kmod 的头文件，x64 档在
 * 电脑上单测。
 *
 * 文档：D12-TEX-LAYT
 */

#ifndef D3D12_LAYOUT_RULES_H
#define D3D12_LAYOUT_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_format.h"
#include "d3d12_resource_rules.h"
#include "d3d12_texture_rules.h"
#include "d3d12_video_res.h"

/* 视频平面格式的平面构成（vfmtGetInfo）与视图兼容表（vfmtFindView）在
 * VideoFormat.h；布局（vfmtComputeD3d12Layout）在 VideoFormatLayout.h。这三个
 * 表与公式是 D3D11、D3D9 与 D3D12 三个前端共用的唯一一份。 */
#include "rockchip/vcore/VideoFormat.h"
#include "rockchip/vcore/VideoFormatLayout.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* util_format_is_srgb：判断存储图像特性的一步（见
 * d3d12_layout_rules_format_usage_mask）。 */
#include "util/format/u_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 建图像参数的用途位。取值与 Vulkan 的 VkImageUsageFlags 相等
 * （VK_IMAGE_USAGE_*_BIT，include/vulkan/vulkan_core.h），d3d12_texture_
 * panvk.c 有编译期核对。 */
#define D3D12_IMAGE_USAGE_TRANSFER_SRC (1u << 0)
#define D3D12_IMAGE_USAGE_TRANSFER_DST (1u << 1)
#define D3D12_IMAGE_USAGE_SAMPLED (1u << 2)
#define D3D12_IMAGE_USAGE_STORAGE (1u << 3)
#define D3D12_IMAGE_USAGE_COLOR_ATTACHMENT (1u << 4)
#define D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT (1u << 5)

/* 建立标志位。取值与 Vulkan 的 VkImageCreateFlags 相等
 * （VK_IMAGE_CREATE_*_BIT），d3d12_texture_panvk.c 有编译期核对。 */
#define D3D12_IMAGE_CREATE_MUTABLE_FORMAT (1u << 3)
#define D3D12_IMAGE_CREATE_CUBE_COMPATIBLE (1u << 4)
#define D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE (1u << 5)
#define D3D12_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE (1u << 7)
/* 用途由视图格式满足（VK_IMAGE_CREATE_EXTENDED_USAGE_BIT）。视频平面格式的多平面
 * 资源格式（G8_B8R8、G16_B16R16 两个两平面格式）只报采样特性，D3D12 要求同一张
 * 纹理的平面视图能作渲染目标或 UAV；带这一位时 Vulkan 的可建查询不按资源格式过滤
 * 用途位（panvk_physical_device.c 的图像格式查询）。 */
#define D3D12_IMAGE_CREATE_EXTENDED_USAGE (1u << 8)

/* 布局类别：PanVK 选出的修饰符按这三类交回（线性、u-interleaved、AFBC，
 * 由修饰符判）。掩码是建图像参数的一项：全允许时 PanVK 按缺省修饰符路
 * 线选；仅线性时按线性 tiling 建；不允许 AFBC 时按修饰符列表建。 */
#define D3D12_IMAGE_LAYOUT_LINEAR (1u << 0)
#define D3D12_IMAGE_LAYOUT_U_INTERLEAVED (1u << 1)
#define D3D12_IMAGE_LAYOUT_AFBC (1u << 2)

/* 三类全允许：提交纹理与带 RT、DS 的放置纹理按 PanVK 的选择（可以是
 * AFBC）。 */
#define D3D12_IMAGE_LAYOUT_MASK_ALL                                           \
   (D3D12_IMAGE_LAYOUT_LINEAR | D3D12_IMAGE_LAYOUT_U_INTERLEAVED |            \
    D3D12_IMAGE_LAYOUT_AFBC)

/* 不带 RT、DS 的放置纹理不用 AFBC（placed-aliasing/ 的规则）。 */
#define D3D12_IMAGE_LAYOUT_MASK_NO_AFBC                                       \
   (D3D12_IMAGE_LAYOUT_LINEAR | D3D12_IMAGE_LAYOUT_U_INTERLEAVED)

/* CPU 可见堆与行主序描述只允许线性（texture-cpu-access/ 的规则）。 */
#define D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY (D3D12_IMAGE_LAYOUT_LINEAR)

/* 可显示资源的两个掩码：修饰符由前端指定，显示控制器才能扫描（D12-PRES-DISP
 * 的 PanVK 一侧，模块文档 textures/layouts/ 的"可显示路线"）。两者是整值比较
 * 的路线选择，不是类别集合，因此不落在上面三个类别位上。
 *   - DISPLAYABLE_AFBC：按修饰符列表 {AFBC 16×16、SPARSE、YTR}
 *     （0x0800000000000051）建。PanVK 只按这一种修饰符建，前端据修饰符与 AFBC
 *     头部区间填内核与 D3D 用户态驱动都认的资源级私有数据；
 *   - DISPLAYABLE_LINEAR：按显式修饰符（线性）建，行距取建图像参数的
 *     row_pitch 字段。16 位浮点等不按 AFBC 扫描的可显示格式走这一条。 */
#define D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC (1u << 3)
#define D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR (1u << 4)

/* 视频平面格式（NV12、P010）的唯一一条路线：按显式修饰符（线性）建一个
 * 两平面的图像，每个平面的偏移与两个平面共用的行距由公共层的布局给出
 * （d3d12_layout_rules_video_params）。与两个可显示掩码同属"整值比较的路线选择"，
 * 不是类别集合，因此不落在上面三个类别位上。
 * 视频单元按"每层亮度后接色度"取参考帧，PanVK 的自然布局把两个平面各自成段，
 * 因此偏移、行距与层距都由前端指定；布局的公式只有 VideoFormat.h 一处。 */
#define D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR (1u << 5)

/* 显式修饰符：按调用方给出的一个修饰符建（PanVK 一侧的
 * PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER）。跨 API 共享的纹理按描述块
 * 记下的修饰符重建：修饰符是 PanVK 在查询时交回的那一个（struct
 * d3d12_texture_info 的 modifier），前端把它与行距一起转交。线性且带行距时是
 * 显式修饰符（单 mip 单层），其余是只含这一个修饰符的列表。只收线性、AFBC 与
 * 16x16 交错三种，其余由 PanVK 写原因拒绝。与另外两条路线同属"整值比较的路线
 * 选择"，不是类别集合。 */
#define D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER (1u << 6)

/* 对齐的三个答案：小资源 4 KiB（D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT
 * [SDK: um/d3d12.h]）、缺省 64 KiB（D3D12_DEFAULT_RESOURCE_PLACEMENT_
 * ALIGNMENT [SDK: um/d3d12.h]，与 d3d12_resource_rules.h 的
 * D3D12_RESOURCE_PLACEMENT_ALIGNMENT 相同）、多重采样 4 MiB
 * （D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT
 * [SDK: um/d3d12.h]）。 */
#define D3D12_LAYOUT_ALIGNMENT_SMALL 4096u
#define D3D12_LAYOUT_ALIGNMENT_DEFAULT 65536u
#define D3D12_LAYOUT_ALIGNMENT_MSAA 4194304u

/* 两个对齐分支的 mip 0 门槛：非多重采样落到 4 KiB 时最细一级 mip 不超过
 * 64 KiB；多重采样落到 64 KiB 时不超过 4 MiB。都是 slice 口径（一个平面
 * 在一级 mip 与一层上的字节数），与 vkd3d-proton 的小资源判定相同
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:3075-3092]。 */
#define D3D12_LAYOUT_SMALL_MIP0_MAX ((uint64_t)64 * 1024)
#define D3D12_LAYOUT_MSAA_SMALL_MIP0_MAX ((uint64_t)4 * 1024 * 1024)

/* 行主序布局的四个子能力（能力 1003 的回答，texture-cpu-access/ 的规则）。
 * 对齐取 64：PanVK 的线性图像把行距对齐到
 * pan_linear_or_tiled_row_align_req——v10 上只有平面 YUV 与 10 位平面格式
 * 例外（分别 16 与 1），本驱动不支持这类格式，其余格式都是 64
 * [参考: mesa 的 src/panfrost/lib/pan_layout.h 的线性行距对齐]，
 * 片距与子资源偏移按同一对齐取整
 * [参考: mesa 的 src/panfrost/lib/pan_mod.c:617-691]。
 * 元素上限 16 是资源格式的最大块字节：BC2、BC3、BC5、BC6H、BC7 的块是 16
 * 字节，R32G32B32A32 的元素也是 16 字节（texture-resources/ 的块几何）。 */
#define D3D12_LAYOUT_ROW_MAJOR_MAX_ELEMENT_SIZE 16u
#define D3D12_LAYOUT_ROW_MAJOR_BASE_OFFSET_ALIGNMENT 64u
#define D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT 64u
#define D3D12_LAYOUT_ROW_MAJOR_DEPTH_PITCH_ALIGNMENT 64u

/* 建图像参数：前端经后端表"纹理"一节交给 PanVK 的一组取值。类型、pipe
 * 格式、宽高、深或层、mip、采样数、用途位、建立标志位、允许的布局类别、线性
 * 行距（视频平面格式另有平面数、平面偏移与层距）、显式修饰符路线的那一个修饰符
 * 与可转换格式表；平面与大小不在其中，由 PanVK 决定。
 *
 * castable_formats 与 castable_format_count 是资源可用的视图格式
 * （d3d12_layout_rules_view_formats，深度模板资源是族表），只在带
 * MUTABLE_FORMAT 时给出；指针指向本头文件的常量表、族表或描述里的
 * pCastableFormats，寿命覆盖这一次调用。表里不必含资源格式本身：后端建格式
 * 列表时先放资源格式，再放表里的有类型格式。pRowMajorLayout 只在建立入口里
 * 读，调用方不得存进纹理对象；pCastableFormats 由纹理对象复制保存（视图规则按
 * 它核对视图格式）。
 */
struct d3d12_image_params {
   D3D12DDI_RESOURCE_TYPE type;
   enum pipe_format format;
   uint64_t width;
   unsigned height;
   unsigned depth_or_layers; /* 三维是深度，一维与二维是数组层数 */
   unsigned mip_levels;      /* 已把 0 解析成完整链 */
   unsigned sample_count;
   unsigned usage;         /* D3D12_IMAGE_USAGE_* */
   unsigned create_flags;  /* D3D12_IMAGE_CREATE_* */
   unsigned layout_mask;   /* D3D12_IMAGE_LAYOUT_* 的掩码或可显示路线 */
   /* 线性图像的行距，字节。可显示资源的线性路线与视频线性路线读它：显式线性
    * 修饰符要求的行距就是这一值，PanVK 按它建布局，显示控制器（或视频单元）按它
    * 取行。其余掩码的行距由 PanVK 按格式与宽度选，本字段填 0 且不被读取。视频
    * 平面格式的两个平面用同一个行距。 */
   uint64_t row_pitch;
   /* 视频线性路线的三个量，其余掩码都填 0 且不被读取：
    *   - plane_count：显式修饰符描述的平面数（视频平面格式为 2）；
    *   - plane_offset[2]：两个平面在层内的起点，字节；
    *   - array_pitch：层距，字节；层数为 1 时为 0（Vulkan 只要求多层时给层距）。
    * 三者与 row_pitch 都取自 vfmtComputeD3d12Layout，不另算。 */
   unsigned plane_count;
   uint64_t plane_offset[2];
   uint64_t array_pitch;
   /* 显式修饰符掩码（D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER）按它建：PanVK 在
    * 查询时交回的那一个修饰符（struct d3d12_texture_info 的 modifier）。64 位的
    * DRM 修饰符原值；其余掩码填 0 且不被读取。线性且 row_pitch 非 0 时前端把它装成
    * 显式修饰符，其余装成只含这一项的修饰符列表。 */
   uint64_t modifier;
   const DXGI_FORMAT *castable_formats;
   unsigned castable_format_count;
};

/* 按资源格式的格式转换表的一行：资源格式为 format 的资源可以建的其余视图格式
 * （不含资源格式本身）。uav 为真的行只用于带 ALLOW_UNORDERED_ACCESS 的资源。 */
struct d3d12_layout_rules_cast_row {
   DXGI_FORMAT format;
   bool uav;
   unsigned count;
   DXGI_FORMAT views[8];
};

#define D3D12_CAST_ROW(fmt, ...)                                              \
   {DXGI_FORMAT_##fmt, false,                                                 \
    (unsigned)(sizeof((DXGI_FORMAT[]){__VA_ARGS__}) / sizeof(DXGI_FORMAT)),   \
    {__VA_ARGS__}}
#define D3D12_CAST_ROW_UAV(fmt, ...)                                          \
   {DXGI_FORMAT_##fmt, true,                                                  \
    (unsigned)(sizeof((DXGI_FORMAT[]){__VA_ARGS__}) / sizeof(DXGI_FORMAT)),   \
    {__VA_ARGS__}}

/* 格式转换表：没有可转换格式表的颜色资源可以建的视图格式。取自 vkd3d-proton 的
 * dxgi_format_compatibility_list [参考: ext-src/vkd3d-proton/libs/vkd3d/
 * utils.c:186-575]，即 D3D12 的有类型格式转换规则：同族内无类型格式可转成族内
 * 全部有类型成员；FLOAT 不转；整数（UINT、SINT）与同族的规格化格式互转；UNORM
 * 与 _SRGB 互转；UNORM 与 SNORM 不互转。表里没有的格式（FLOAT、R11G11B10、
 * R9G9B9E5、A8 与深度格式）只能以资源格式本身建视图。
 *
 * 带 ALLOW_UNORDERED_ACCESS 的 32 位无类型资源另可建 R32_UINT、R32_SINT、
 * R32_FLOAT 的视图（D3D11 功能规范 5.3.9.5，vkd3d-proton
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:394-401]），写成 uav 行；
 * R32_TYPELESS 的普通行已含这三项。R24G8_TYPELESS 归深度模板族，不在这里。
 * 平面视频格式不受支持，不列。 */
static inline const struct d3d12_layout_rules_cast_row *
d3d12_layout_rules_cast_row(DXGI_FORMAT format, bool uav)
{
   static const struct d3d12_layout_rules_cast_row rows[] = {
      D3D12_CAST_ROW_UAV(R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM,
                         DXGI_FORMAT_R10G10B10A2_UINT, DXGI_FORMAT_R32_UINT,
                         DXGI_FORMAT_R32_SINT, DXGI_FORMAT_R32_FLOAT),
      D3D12_CAST_ROW_UAV(R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UINT,
                         DXGI_FORMAT_R8G8B8A8_SINT, DXGI_FORMAT_R8G8B8A8_UNORM,
                         DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                         DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R32_UINT,
                         DXGI_FORMAT_R32_SINT, DXGI_FORMAT_R32_FLOAT),
      D3D12_CAST_ROW_UAV(R16G16_TYPELESS, DXGI_FORMAT_R16G16_FLOAT,
                         DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R16G16_SINT,
                         DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_SNORM,
                         DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_SINT,
                         DXGI_FORMAT_R32_FLOAT),
      D3D12_CAST_ROW_UAV(B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM,
                         DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R32_UINT,
                         DXGI_FORMAT_R32_SINT, DXGI_FORMAT_R32_FLOAT),
      D3D12_CAST_ROW_UAV(B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM,
                         DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, DXGI_FORMAT_R32_UINT,
                         DXGI_FORMAT_R32_SINT, DXGI_FORMAT_R32_FLOAT),

      D3D12_CAST_ROW(R32G32B32A32_TYPELESS, DXGI_FORMAT_R32G32B32A32_FLOAT,
                     DXGI_FORMAT_R32G32B32A32_UINT,
                     DXGI_FORMAT_R32G32B32A32_SINT),
      D3D12_CAST_ROW(R32G32B32A32_UINT, DXGI_FORMAT_R32G32B32A32_SINT),
      D3D12_CAST_ROW(R32G32B32A32_SINT, DXGI_FORMAT_R32G32B32A32_UINT),
      D3D12_CAST_ROW(R32G32B32_TYPELESS, DXGI_FORMAT_R32G32B32_FLOAT,
                     DXGI_FORMAT_R32G32B32_UINT, DXGI_FORMAT_R32G32B32_SINT),
      D3D12_CAST_ROW(R32G32B32_UINT, DXGI_FORMAT_R32G32B32_SINT),
      D3D12_CAST_ROW(R32G32B32_SINT, DXGI_FORMAT_R32G32B32_UINT),
      D3D12_CAST_ROW(R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_FLOAT,
                     DXGI_FORMAT_R16G16B16A16_UNORM,
                     DXGI_FORMAT_R16G16B16A16_SNORM,
                     DXGI_FORMAT_R16G16B16A16_UINT,
                     DXGI_FORMAT_R16G16B16A16_SINT),
      D3D12_CAST_ROW(R16G16B16A16_UINT, DXGI_FORMAT_R16G16B16A16_SINT,
                     DXGI_FORMAT_R16G16B16A16_UNORM,
                     DXGI_FORMAT_R16G16B16A16_SNORM),
      D3D12_CAST_ROW(R16G16B16A16_SINT, DXGI_FORMAT_R16G16B16A16_UINT,
                     DXGI_FORMAT_R16G16B16A16_UNORM,
                     DXGI_FORMAT_R16G16B16A16_SNORM),
      D3D12_CAST_ROW(R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_UINT,
                     DXGI_FORMAT_R16G16B16A16_SINT),
      D3D12_CAST_ROW(R16G16B16A16_SNORM, DXGI_FORMAT_R16G16B16A16_UINT,
                     DXGI_FORMAT_R16G16B16A16_SINT),
      D3D12_CAST_ROW(R32G32_TYPELESS, DXGI_FORMAT_R32G32_FLOAT,
                     DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R32G32_SINT),
      D3D12_CAST_ROW(R32G32_UINT, DXGI_FORMAT_R32G32_SINT),
      D3D12_CAST_ROW(R32G32_SINT, DXGI_FORMAT_R32G32_UINT),
      D3D12_CAST_ROW(R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM,
                     DXGI_FORMAT_R10G10B10A2_UINT),
      D3D12_CAST_ROW(R10G10B10A2_UINT, DXGI_FORMAT_R10G10B10A2_UNORM),
      D3D12_CAST_ROW(R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UINT),
      D3D12_CAST_ROW(R8G8_TYPELESS, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_SINT,
                     DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_SNORM),
      D3D12_CAST_ROW(R8G8_UINT, DXGI_FORMAT_R8G8_SINT, DXGI_FORMAT_R8G8_UNORM,
                     DXGI_FORMAT_R8G8_SNORM),
      D3D12_CAST_ROW(R8G8_SINT, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_UNORM,
                     DXGI_FORMAT_R8G8_SNORM),
      D3D12_CAST_ROW(R8G8_UNORM, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_SINT),
      D3D12_CAST_ROW(R8G8_SNORM, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_SINT),
      D3D12_CAST_ROW(R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UINT,
                     DXGI_FORMAT_R8G8B8A8_SINT, DXGI_FORMAT_R8G8B8A8_UNORM,
                     DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                     DXGI_FORMAT_R8G8B8A8_SNORM),
      D3D12_CAST_ROW(R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_SINT,
                     DXGI_FORMAT_R8G8B8A8_UNORM,
                     DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                     DXGI_FORMAT_R8G8B8A8_SNORM),
      D3D12_CAST_ROW(R8G8B8A8_SINT, DXGI_FORMAT_R8G8B8A8_UINT,
                     DXGI_FORMAT_R8G8B8A8_UNORM,
                     DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                     DXGI_FORMAT_R8G8B8A8_SNORM),
      D3D12_CAST_ROW(R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UINT,
                     DXGI_FORMAT_R8G8B8A8_SINT, DXGI_FORMAT_R8G8B8A8_UNORM),
      D3D12_CAST_ROW(R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UINT,
                     DXGI_FORMAT_R8G8B8A8_SINT,
                     DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),
      D3D12_CAST_ROW(R8G8B8A8_SNORM, DXGI_FORMAT_R8G8B8A8_UINT,
                     DXGI_FORMAT_R8G8B8A8_SINT),
      D3D12_CAST_ROW(R16G16_TYPELESS, DXGI_FORMAT_R16G16_FLOAT,
                     DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R16G16_SINT,
                     DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_SNORM),
      D3D12_CAST_ROW(R16G16_UINT, DXGI_FORMAT_R16G16_SINT,
                     DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_SNORM),
      D3D12_CAST_ROW(R16G16_SINT, DXGI_FORMAT_R16G16_UINT,
                     DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_SNORM),
      D3D12_CAST_ROW(R16G16_UNORM, DXGI_FORMAT_R16G16_UINT,
                     DXGI_FORMAT_R16G16_SINT),
      D3D12_CAST_ROW(R16G16_SNORM, DXGI_FORMAT_R16G16_UINT,
                     DXGI_FORMAT_R16G16_SINT),
      D3D12_CAST_ROW(R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_UINT,
                     DXGI_FORMAT_R32_SINT),
      D3D12_CAST_ROW(R32_UINT, DXGI_FORMAT_R32_SINT),
      D3D12_CAST_ROW(R32_SINT, DXGI_FORMAT_R32_UINT),
      D3D12_CAST_ROW(R16_TYPELESS, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_UINT,
                     DXGI_FORMAT_R16_SINT, DXGI_FORMAT_R16_UNORM,
                     DXGI_FORMAT_R16_SNORM),
      D3D12_CAST_ROW(R16_UINT, DXGI_FORMAT_R16_SINT, DXGI_FORMAT_R16_UNORM,
                     DXGI_FORMAT_R16_SNORM),
      D3D12_CAST_ROW(R16_SINT, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_UNORM,
                     DXGI_FORMAT_R16_SNORM),
      D3D12_CAST_ROW(R16_UNORM, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SINT),
      D3D12_CAST_ROW(R16_SNORM, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SINT),
      D3D12_CAST_ROW(R8_TYPELESS, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT,
                     DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_SNORM),
      D3D12_CAST_ROW(R8_UINT, DXGI_FORMAT_R8_SINT, DXGI_FORMAT_R8_UNORM,
                     DXGI_FORMAT_R8_SNORM),
      D3D12_CAST_ROW(R8_SINT, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_UNORM,
                     DXGI_FORMAT_R8_SNORM),
      D3D12_CAST_ROW(R8_UNORM, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT),
      D3D12_CAST_ROW(R8_SNORM, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT),
      D3D12_CAST_ROW(B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM,
                     DXGI_FORMAT_B8G8R8A8_UNORM_SRGB),
      D3D12_CAST_ROW(B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB),
      D3D12_CAST_ROW(B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM),
      D3D12_CAST_ROW(B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM,
                     DXGI_FORMAT_B8G8R8X8_UNORM_SRGB),
      D3D12_CAST_ROW(B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB),
      D3D12_CAST_ROW(B8G8R8X8_UNORM_SRGB, DXGI_FORMAT_B8G8R8X8_UNORM),
      D3D12_CAST_ROW(BC1_TYPELESS, DXGI_FORMAT_BC1_UNORM,
                     DXGI_FORMAT_BC1_UNORM_SRGB),
      D3D12_CAST_ROW(BC1_UNORM, DXGI_FORMAT_BC1_UNORM_SRGB),
      D3D12_CAST_ROW(BC1_UNORM_SRGB, DXGI_FORMAT_BC1_UNORM),
      D3D12_CAST_ROW(BC2_TYPELESS, DXGI_FORMAT_BC2_UNORM,
                     DXGI_FORMAT_BC2_UNORM_SRGB),
      D3D12_CAST_ROW(BC2_UNORM, DXGI_FORMAT_BC2_UNORM_SRGB),
      D3D12_CAST_ROW(BC2_UNORM_SRGB, DXGI_FORMAT_BC2_UNORM),
      D3D12_CAST_ROW(BC3_TYPELESS, DXGI_FORMAT_BC3_UNORM,
                     DXGI_FORMAT_BC3_UNORM_SRGB),
      D3D12_CAST_ROW(BC3_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB),
      D3D12_CAST_ROW(BC3_UNORM_SRGB, DXGI_FORMAT_BC3_UNORM),
      D3D12_CAST_ROW(BC4_TYPELESS, DXGI_FORMAT_BC4_UNORM,
                     DXGI_FORMAT_BC4_SNORM),
      D3D12_CAST_ROW(BC5_TYPELESS, DXGI_FORMAT_BC5_UNORM,
                     DXGI_FORMAT_BC5_SNORM),
      D3D12_CAST_ROW(BC6H_TYPELESS, DXGI_FORMAT_BC6H_UF16,
                     DXGI_FORMAT_BC6H_SF16),
      D3D12_CAST_ROW(BC7_TYPELESS, DXGI_FORMAT_BC7_UNORM,
                     DXGI_FORMAT_BC7_UNORM_SRGB),
      D3D12_CAST_ROW(BC7_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB),
      D3D12_CAST_ROW(BC7_UNORM_SRGB, DXGI_FORMAT_BC7_UNORM),
   };
   unsigned i;

   /* uav 行排在前面：带 UAV 标志时先命中 uav 行，没有 uav 行的格式落到普通行。 */
   for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      if (rows[i].format == format && (uav || !rows[i].uav))
         return &rows[i];
   }
   return NULL;
}

#undef D3D12_CAST_ROW
#undef D3D12_CAST_ROW_UAV

/* 资源可用的视图格式（深度模板资源与深度模板族除外，见视图规则）：描述带可转换
 * 格式表（NumCastableFormats 非 0）时取这张表，否则取格式转换表的一行；都没有
 * 时 *count 为 0（只能以资源格式本身建视图）。两种来源都不含资源格式本身。
 *
 * 可转换格式表优先：vkd3d-proton 有表时只按表建格式列表，不再取转换表
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:831-841]。建图像的格式列表与
 * 视图规则都按这一个函数回答，二者不各写一套。 */
static inline void
d3d12_layout_rules_view_formats(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                const DXGI_FORMAT **formats, unsigned *count)
{
   const struct d3d12_layout_rules_cast_row *row;

   *formats = NULL;
   *count = 0;
   if (desc->NumCastableFormats != 0 && desc->pCastableFormats != NULL) {
      *formats = desc->pCastableFormats;
      *count = desc->NumCastableFormats;
      return;
   }
   row = d3d12_layout_rules_cast_row(
      desc->Format, ((unsigned)desc->Flags &
                     (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) != 0);
   if (row != NULL) {
      *formats = row->views;
      *count = row->count;
   }
}

/* 视图格式是否在资源可用的视图格式里：资源格式本身，或
 * d3d12_layout_rules_view_formats 回答的表内格式。 */
static inline bool
d3d12_layout_rules_view_format_allowed(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc, DXGI_FORMAT format)
{
   const DXGI_FORMAT *formats;
   unsigned count, i;

   if (format == desc->Format)
      return true;
   d3d12_layout_rules_view_formats(desc, &formats, &count);
   for (i = 0; i < count; i++) {
      if (formats[i] == format)
         return true;
   }
   return false;
}

/* 压缩格式（块宽大于 1）。用于判断压缩资源是否要建非压缩视图。 */
static inline bool
d3d12_layout_rules_format_is_compressed(DXGI_FORMAT format)
{
   struct d3d12_texture_rules_block block;

   d3d12_texture_rules_block_geometry(format, false, &block);
   return block.bytes != 0 && block.width > 1;
}

/* 格式能作的用途（只用格式表的回答）：颜色附件、存储图像、深度模板附件。传输与
 * 采样对所有可建资源的格式成立，不在掩码里。 */
#define D3D12_LAYOUT_USAGE_COLOR (1u << 0)
#define D3D12_LAYOUT_USAGE_STORAGE (1u << 1)
#define D3D12_LAYOUT_USAGE_DEPTH_STENCIL (1u << 2)

/* 一个格式能作哪些用途的视图。只用格式表与 pipe 格式的描述回答，不查后端：
 *   - 颜色附件：d3d12_format_rtv_pipe 有颜色格式（建图像参数加 COLOR_ATTACHMENT
 *     的同一判据）；
 *   - 深度模板附件：d3d12_format_dsv 有深度模板格式；
 *   - 存储图像：有视图格式、不是无类型格式、不是压缩格式、不是 R24G8 与 R32G8X24
 *     两个深度模板族、不是两平面视频格式，且 pipe 格式不是 sRGB。前五条与
 *     d3d12_format_support.c 的 Mali 图像格式规则同口径；sRGB 一条来自 Vulkan 的
 *     格式支持表：sRGB 格式只有采样、颜色附件与传输特性，没有存储图像特性，用到
 *     UAV 时要由格式列表里的另一格式满足用途（EXTENDED_USAGE）。
 * 资源格式与可转换格式表的用途并集按这个函数求（可转换格式表的核对与建图像
 * 参数两处）。 */
static inline unsigned
d3d12_layout_rules_format_usage_mask(DXGI_FORMAT format)
{
   struct d3d12_format_family_info family;
   struct d3d12_format_dsv_info dsv;
   unsigned mask = 0;

   if (d3d12_format_rtv_pipe(format, NULL) != PIPE_FORMAT_NONE)
      mask |= D3D12_LAYOUT_USAGE_COLOR;
   if (d3d12_format_dsv(format, &dsv) && dsv.pipe != PIPE_FORMAT_NONE)
      mask |= D3D12_LAYOUT_USAGE_DEPTH_STENCIL;
   d3d12_format_family(format, &family);
   if (d3d12_format_to_pipe(format) != PIPE_FORMAT_NONE &&
       !d3d12_format_typeless(format) &&
       !d3d12_layout_rules_format_is_compressed(format) &&
       family.id != D3D12_FORMAT_FAMILY_R24G8 &&
       family.id != D3D12_FORMAT_FAMILY_R32G8X24 &&
       !d3d12_format_is_video_planar(format) &&
       !util_format_is_srgb(d3d12_format_to_pipe(format)))
      mask |= D3D12_LAYOUT_USAGE_STORAGE;
   return mask;
}

/* 深度模板资源：带 ALLOW_DEPTH_STENCIL 标志，或资源格式属于 R24G8、R32G8X24
 * 两个深度模板族。后两族在格式表里只有深度代表（d3d12_format_resource_pipe 不论
 * 带不带标志都答 Z24S8 一类），不带标志时同样建成深度模板图像，其上的视图按视图
 * 格式取深度或模板平面（vkd3d-proton 按视图格式取 aspect [参考: ext-src/
 * vkd3d-proton/libs/vkd3d/resource.c:5721、ext-src/vkd3d-proton/libs/vkd3d/
 * utils.c:158-171]）。建图像参数的建立标志位、视图规则与建视图参数都按这一判定
 * 区分深度模板与颜色。 */
static inline bool
d3d12_layout_rules_depth_stencil_resource(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   struct d3d12_format_family_info family;

   if (((unsigned)desc->Flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0)
      return true;
   d3d12_format_family(desc->Format, &family);
   return family.id == D3D12_FORMAT_FAMILY_R24G8 ||
          family.id == D3D12_FORMAT_FAMILY_R32G8X24;
}

/* 可转换格式表核对的一个拒绝。field 非空时拒绝的对象不是表里的某一项（表指针为空，
 * 或用途的并集不足），此时 index 无意义、pipe 是被指对象的格式；field 为空时对象是
 * pCastableFormats[index]。 */
struct d3d12_layout_rules_castable_error {
   const char *field;
   unsigned index;
   DXGI_FORMAT format;
   enum pipe_format pipe;
   const char *reason;
};

/* 可转换格式表（NumCastableFormats、pCastableFormats）的核对。收下返回 true；拒绝回
 * false，并（err 非空时）填写拒绝的对象、取值与原因。次序固定：
 *   1. NumCastableFormats 为 0：不核对，与不带表的资源相同；
 *   2. 表非空而 pCastableFormats 为空：拒绝；
 *   3. 缓冲：表的每一项都必须是 DXGI_FORMAT_UNKNOWN，否则拒绝（运行时允许这种没有
 *      意义的表，vkd3d-proton 同样收下并只接受 UNKNOWN）；
 *   4. 纹理逐项：格式表里没有的取值拒绝；两平面视频格式拒绝；无类型格式收下但不进
 *      Vulkan 的格式列表（建图像参数与后端都跳过无类型格式）；
 *   5. 单元大小：资源格式压缩时，表内的压缩格式块字节须相同、非压缩格式的元素字节
 *      须等于资源格式的块字节；资源格式非压缩时，表内不得有压缩格式，元素字节须
 *      相同；
 *   6. 用途：资源带 RENDER_TARGET、UNORDERED_ACCESS 或 DEPTH_STENCIL 时，资源格式
 *      与表内有类型格式的用途并集须含对应用途，否则拒绝。资源格式本身缺而表内有
 *      时，d3d12_layout_rules_image_params 另有 EXTENDED_USAGE。
 * 依据：VulkanOn12.md 的 "Format List Casting" 一节（表的合法范围）[参考:
 * ext-src/DirectX-Specs/d3d/VulkanOn12.md:132-153]；用途的并集与单元大小的核对照
 * vkd3d-proton 的 d3d12_resource_validate_usage [参考: ext-src/vkd3d-proton/libs/
 * vkd3d/resource.c:3179-3278]。 */
static inline bool
d3d12_layout_rules_castable_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   struct d3d12_layout_rules_castable_error *err)
{
   struct d3d12_texture_rules_block resource_block, item_block;
   const DXGI_FORMAT *list;
   unsigned flags, count, needed, union_mask, i;
   bool depth_stencil;

   if (err != NULL) {
      err->field = NULL;
      err->index = 0;
      err->format = DXGI_FORMAT_UNKNOWN;
      err->pipe = PIPE_FORMAT_NONE;
      err->reason = NULL;
   }
   if (desc == NULL || desc->NumCastableFormats == 0)
      return true;

   list = desc->pCastableFormats;
   count = desc->NumCastableFormats;
   if (list == NULL) {
      if (err != NULL) {
         err->field = "pCastableFormats";
         err->reason = "is NULL while NumCastableFormats is not 0";
      }
      return false;
   }

   if (desc->ResourceType == D3D12DDI_RT_BUFFER) {
      for (i = 0; i < count; i++) {
         if (list[i] != DXGI_FORMAT_UNKNOWN) {
            if (err != NULL) {
               err->index = i;
               err->format = list[i];
               err->pipe = d3d12_format_to_pipe(list[i]);
               err->reason = "is not DXGI_FORMAT_UNKNOWN: a buffer's castable "
                             "format list may only contain "
                             "DXGI_FORMAT_UNKNOWN";
            }
            return false;
         }
      }
      return true;
   }

   flags = (unsigned)desc->Flags;
   depth_stencil = d3d12_layout_rules_depth_stencil_resource(desc);
   needed = 0;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) != 0)
      needed |= D3D12_LAYOUT_USAGE_COLOR;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) != 0)
      needed |= D3D12_LAYOUT_USAGE_STORAGE;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0)
      needed |= D3D12_LAYOUT_USAGE_DEPTH_STENCIL;
   union_mask = d3d12_layout_rules_format_usage_mask(desc->Format);
   d3d12_texture_rules_block_geometry(desc->Format, depth_stencil,
                                      &resource_block);

   for (i = 0; i < count; i++) {
      bool listed;

      d3d12_format_rtv_pipe(list[i], &listed);
      if (!listed) {
         if (err != NULL) {
            err->index = i;
            err->format = list[i];
            err->pipe = d3d12_format_to_pipe(list[i]);
            err->reason = "is not a DXGI format in the format table";
         }
         return false;
      }
      if (d3d12_format_is_video_planar(list[i])) {
         if (err != NULL) {
            err->index = i;
            err->format = list[i];
            err->pipe = d3d12_format_to_pipe(list[i]);
            err->reason = "is a planar video format";
         }
         return false;
      }
      if (d3d12_format_typeless(list[i]))
         continue;

      d3d12_texture_rules_block_geometry(list[i], depth_stencil, &item_block);
      if (item_block.bytes == 0) {
         if (err != NULL) {
            err->index = i;
            err->format = list[i];
            err->pipe = d3d12_format_to_pipe(list[i]);
            err->reason = "has no element or block size";
         }
         return false;
      }
      if (resource_block.width > 1) {
         if (item_block.width > 1) {
            if (item_block.bytes != resource_block.bytes) {
               if (err != NULL) {
                  err->index = i;
                  err->format = list[i];
                  err->pipe = d3d12_format_to_pipe(list[i]);
                  err->reason = "has a block size that differs from the "
                                "resource format's block size";
               }
               return false;
            }
         } else if (item_block.bytes != resource_block.bytes) {
            if (err != NULL) {
               err->index = i;
               err->format = list[i];
               err->pipe = d3d12_format_to_pipe(list[i]);
               err->reason = "has an element size that differs from the "
                             "resource format's block size";
            }
            return false;
         }
      } else if (item_block.width > 1) {
         if (err != NULL) {
            err->index = i;
            err->format = list[i];
            err->pipe = d3d12_format_to_pipe(list[i]);
            err->reason = "is block-compressed while the resource format is "
                          "not";
         }
         return false;
      } else if (item_block.bytes != resource_block.bytes) {
         if (err != NULL) {
            err->index = i;
            err->format = list[i];
            err->pipe = d3d12_format_to_pipe(list[i]);
            err->reason = "has an element size that differs from the resource "
                          "format's element size";
         }
         return false;
      }

      union_mask |= d3d12_layout_rules_format_usage_mask(list[i]);
   }

   if ((union_mask & needed) != needed) {
      if (err != NULL) {
         err->field = "Format";
         err->format = desc->Format;
         err->pipe = d3d12_format_resource_pipe(desc->Format, depth_stencil);
         err->reason = "does not support every usage the resource flags "
                       "require, and neither does any typed format in the "
                       "castable format list (ALLOW_RENDER_TARGET needs a "
                       "color attachment format, ALLOW_UNORDERED_ACCESS a "
                       "storage image format, ALLOW_DEPTH_STENCIL a "
                       "depth-stencil format)";
      }
      return false;
   }
   return true;
}

/* 描述到建图像参数的换算。layout_mask 由
 * d3d12_layout_rules_layout_mask 回答，调用方传入；out 不能为空。
 *
 * 用途位：TRANSFER_SRC 与 TRANSFER_DST 恒有（建资源与回收都要拷贝路
 * 线）；DDI 的 SHADER_RESOURCE 位（0x10，"允许着色器读"）加 SAMPLED；
 * RT 加 COLOR_ATTACHMENT；DS 加 DEPTH_STENCIL_ATTACHMENT；UAV（0x80）加
 * STORAGE，格式有颜色附件特性且不是深度模板资源、不是压缩格式时另加
 * COLOR_ATTACHMENT（纹理 UAV 清除按颜色附件清，模块文档
 * rk3588gpu-win/docs/d3d12/draw/texture-uav-clear/）。布局类别掩码不因 UAV 改变。
 * 建立标志位与视图格式（参考 vkd3d-proton 的
 * vkd3d_get_castable_format_compatibility_list 与
 * vkd3d_get_format_compatibility_list [参考: ext-src/vkd3d-proton/libs/vkd3d/
 * resource.c:311-427]）：
 *   - 颜色资源：视图格式取 d3d12_layout_rules_view_formats（可转换格式表，或
 *     格式转换表的一行）。资源格式加上表内的有类型格式不止一种时加
 *     MUTABLE_FORMAT 并传这张表；压缩的资源格式带可转换的非压缩格式时另加
 *     BLOCK_TEXEL_VIEW_COMPATIBLE。表的条数不设上限，不拒绝：后端的格式列表装
 *     不下时退回不带列表的 MUTABLE_FORMAT（d3d12_texture_panvk.c）；
 *   - 深度模板资源（带 ALLOW_DEPTH_STENCIL）与 R24G8、R32G8X24 两个深度模板族
 *     的资源：无类型格式加 MUTABLE_FORMAT 并传族内全部成员，有类型格式不加
 *     （深度模板图像的格式列表不交给 Vulkan，视图规则按格式族核对）；
 *   - 描述自带可转换格式表而资源格式本身缺用途所需特性时另加 EXTENDED_USAGE
 *     （资源格式与表内格式的用途并集已由 d3d12_layout_rules_castable_valid 核对）。
 *     用途由视图格式满足：Vulkan 的建图像查询对带这一位的图像不按资源格式过滤
 *     用途。不带表时不加，建图像参数与加入可转换格式表之前相同。
 * 二维、层数不少于 6、宽高相等且单采样时加 CUBE_COMPATIBLE（与 vkd3d-proton
 * 相同 [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:866-869]；立方视图的
 * 面范围由视图规则核对）；三维带 RT 或 UAV 时加 2D_ARRAY_COMPATIBLE
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:988-1002]。
 * MipLevels 经 d3d12_texture_rules_mip_levels 解析；其余字段原样换算。
 */
static inline void
d3d12_layout_rules_image_params(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                unsigned layout_mask,
                                struct d3d12_image_params *out)
{
   unsigned flags = (unsigned)desc->Flags;
   bool depth_stencil =
      (flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
   struct d3d12_format_family_info family;
   const DXGI_FORMAT *formats;
   unsigned count, distinct, i, j;
   bool block_texel = false;

   out->type = desc->ResourceType;
   out->format = d3d12_format_resource_pipe(desc->Format, depth_stencil);
   out->width = desc->Width;
   out->height = desc->Height;
   out->depth_or_layers = desc->DepthOrArraySize;
   out->mip_levels = d3d12_texture_rules_mip_levels(desc);
   out->sample_count = desc->SampleDesc.Count;
   out->layout_mask = layout_mask;
   /* 行距是可显示资源线性路线的一项，由可显示计划填（d3d12_displayable.c）；
    * 这里的换算不填它，其余掩码也不读它。平面数、平面偏移与层距只给视频线性
    * 路线（d3d12_layout_rules_video_params），这里同样填 0。 */
   out->row_pitch = 0;
   out->plane_count = 0;
   out->plane_offset[0] = 0;
   out->plane_offset[1] = 0;
   out->array_pitch = 0;

   out->usage = D3D12_IMAGE_USAGE_TRANSFER_SRC | D3D12_IMAGE_USAGE_TRANSFER_DST;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE) != 0)
      out->usage |= D3D12_IMAGE_USAGE_SAMPLED;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) != 0)
      out->usage |= D3D12_IMAGE_USAGE_COLOR_ATTACHMENT;
   if (depth_stencil)
      out->usage |= D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) != 0) {
      out->usage |= D3D12_IMAGE_USAGE_STORAGE;
      /* 带 UAV 标志的纹理另加颜色附件用途：D3D12 的纹理 UAV 清除按颜色附件
       * 清（不带矩形时整张清，带矩形时临时开一个以该纹理为唯一颜色附件的小
       * 通道），而用途在建资源时就定下。加不加看格式有没有颜色附件特性：格式
       * 表的颜色一列为 NONE 的格式（四个深度格式、无法创建资源的取值）没有。
       * 没有时不加、不报错，带矩形的清除由前端写原因跳过，整张清除走传输方向
       * 不受影响。布局类别掩码不因此改变。
       *
       * 两条另判的原因：深度模板资源（含 R24G8、R32G8X24 两族）的颜色一列是
       * Z24、Z32 一类的深度代表，建出的图像是深度模板图像，Vulkan 没有这样的
       * 颜色附件用途；压缩格式（BC 各格式）的颜色一列是 DXT 一类的采样格式，
       * PanVK 的格式表（src/panfrost/lib/pan_format.c）只给它们采样位、没有
       * 渲染目标位。两者加了都只会让建图像失败，因此各自排除。 */
      if (!d3d12_layout_rules_depth_stencil_resource(desc) &&
          !d3d12_layout_rules_format_is_compressed(desc->Format) &&
          d3d12_format_rtv_pipe(desc->Format, NULL) != PIPE_FORMAT_NONE)
         out->usage |= D3D12_IMAGE_USAGE_COLOR_ATTACHMENT;
   }

   out->create_flags = 0;
   out->castable_formats = NULL;
   out->castable_format_count = 0;
   if (d3d12_layout_rules_depth_stencil_resource(desc)) {
      if (d3d12_format_typeless(desc->Format)) {
         d3d12_format_family(desc->Format, &family);
         out->create_flags |= D3D12_IMAGE_CREATE_MUTABLE_FORMAT;
         out->castable_formats = family.members;
         out->castable_format_count = family.member_count;
      }
   } else {
      /* 资源格式算一种，表内的有类型格式去重后各算一种；无类型格式不能建
       * 视图，不算（vkd3d-proton 跳过可转换表里的无类型格式）。 */
      d3d12_layout_rules_view_formats(desc, &formats, &count);
      distinct = 1;
      for (i = 0; i < count; i++) {
         if (formats[i] == desc->Format ||
             d3d12_format_typeless(formats[i]))
            continue;
         for (j = 0; j < i && formats[j] != formats[i]; j++)
            ;
         if (j < i)
            continue;
         distinct++;
         if (d3d12_layout_rules_format_is_compressed(desc->Format) &&
             !d3d12_layout_rules_format_is_compressed(formats[i]))
            block_texel = true;
      }
      if (distinct >= 2) {
         unsigned needed = 0, union_mask;

         out->create_flags |= D3D12_IMAGE_CREATE_MUTABLE_FORMAT;
         if (block_texel)
            out->create_flags |= D3D12_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE;
         out->castable_formats = formats;
         out->castable_format_count = count;
         /* 只对描述自带的可转换格式表加 EXTENDED_USAGE：资源格式本身缺少用途
          * 所需的格式特性、而表内有格式满足时，Vulkan 才在建图像时按视图格式核对
          * 用途（D3D12_IMAGE_CREATE_EXTENDED_USAGE 与
          * VK_IMAGE_CREATE_EXTENDED_USAGE_BIT 相等）。不带表时表来自格式转换表，
          * 那是由前端按族补出的视图，不改变建图像参数（与加入可转换格式表之前
          * 相同）。用途的并集已由 d3d12_layout_rules_castable_valid 核对；这里再
          * 核一次，供不经校验的调用方（可显示资源与共享计划）使用。 */
         if ((out->usage & D3D12_IMAGE_USAGE_COLOR_ATTACHMENT) != 0)
            needed |= D3D12_LAYOUT_USAGE_COLOR;
         if ((out->usage & D3D12_IMAGE_USAGE_STORAGE) != 0)
            needed |= D3D12_LAYOUT_USAGE_STORAGE;
         if (desc->NumCastableFormats != 0 && desc->pCastableFormats != NULL &&
             needed != 0) {
            union_mask = d3d12_layout_rules_format_usage_mask(desc->Format);
            for (i = 0; i < count; i++) {
               if (!d3d12_format_typeless(formats[i]))
                  union_mask |= d3d12_layout_rules_format_usage_mask(formats[i]);
            }
            if ((d3d12_layout_rules_format_usage_mask(desc->Format) & needed) !=
                   needed &&
                (union_mask & needed) == needed)
               out->create_flags |= D3D12_IMAGE_CREATE_EXTENDED_USAGE;
         }
      }
   }

   if (desc->ResourceType == D3D12DDI_RT_TEXTURE2D &&
       desc->DepthOrArraySize >= 6 &&
       desc->Width == (uint64_t)desc->Height &&
       desc->SampleDesc.Count == 1)
      out->create_flags |= D3D12_IMAGE_CREATE_CUBE_COMPATIBLE;

   if (desc->ResourceType == D3D12DDI_RT_TEXTURE3D &&
       (flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                           D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)) != 0)
      out->create_flags |= D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE;
}

/* 视频格式的视图格式表：资源上能建的其余视图格式（两平面格式不含资源格式本身；
 * 单平面打包格式的资源格式没有 pipe 格式，同样只列视图格式）。条目取自公共层的
 * 视图兼容表 vfmtFindView，本头不另写一份；d3d12_layout_rules_test 逐项与
 * vfmtFindView 核对。NV12 的两个平面各两种（R8 与 R8G8 的 UNORM、UINT），P010
 * 的两个平面各两种、色度另可 R32_UINT（色度平面的 UAV）；YUY2 与 AYUV 是单平面
 * 打包格式，整面一个视图（D3D11.3 功能规范 §5.3.11 的视频视图表）：R8G8B8A8 的
 * UNORM 与 UINT、UAV 另可 R32_UINT，YUY2 另可 R8G8_B8G8_UNORM（SRV；格式表没有
 * 这个 DXGI 取值的行，建图像的格式列表换不成 VkFormat 时跳过）。建图像时作为
 * MUTABLE_FORMAT 的格式列表交给 PanVK，视图规则也按它核对视图格式。 */
static const DXGI_FORMAT d3d12_layout_rules_video_views_nv12[] = {
   DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UINT,
   DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_UINT,
};
static const DXGI_FORMAT d3d12_layout_rules_video_views_p010[] = {
   DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UINT,
   DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_UINT,
   DXGI_FORMAT_R32_UINT,
};
static const DXGI_FORMAT d3d12_layout_rules_video_views_yuy2[] = {
   DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UINT,
   DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R8G8_B8G8_UNORM,
};
static const DXGI_FORMAT d3d12_layout_rules_video_views_ayuv[] = {
   DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UINT,
   DXGI_FORMAT_R32_UINT,
};

static inline void
d3d12_layout_rules_video_view_formats(DXGI_FORMAT format,
                                      const DXGI_FORMAT **formats,
                                      unsigned *count)
{
   switch (format) {
   case DXGI_FORMAT_NV12:
      *formats = d3d12_layout_rules_video_views_nv12;
      *count = (unsigned)(sizeof(d3d12_layout_rules_video_views_nv12) /
                          sizeof(d3d12_layout_rules_video_views_nv12[0]));
      return;
   case DXGI_FORMAT_P010:
      *formats = d3d12_layout_rules_video_views_p010;
      *count = (unsigned)(sizeof(d3d12_layout_rules_video_views_p010) /
                          sizeof(d3d12_layout_rules_video_views_p010[0]));
      return;
   case DXGI_FORMAT_YUY2:
      *formats = d3d12_layout_rules_video_views_yuy2;
      *count = (unsigned)(sizeof(d3d12_layout_rules_video_views_yuy2) /
                          sizeof(d3d12_layout_rules_video_views_yuy2[0]));
      return;
   case DXGI_FORMAT_AYUV:
      *formats = d3d12_layout_rules_video_views_ayuv;
      *count = (unsigned)(sizeof(d3d12_layout_rules_video_views_ayuv) /
                          sizeof(d3d12_layout_rules_video_views_ayuv[0]));
      return;
   default:
      *formats = NULL;
      *count = 0;
      return;
   }
}

/* 视频格式（NV12、P010、YUY2、AYUV）的建图像参数。先按
 * d3d12_layout_rules_image_params 换算用途位与建立标志位（用途位按描述里的四个
 * 标志位回答），再换成视频线性路线的一项：
 *   - layout_mask 写 D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR；
 *   - 建立标志位加 MUTABLE_FORMAT 与 EXTENDED_USAGE：同一张纹理的平面视图是
 *     R8、R8G8（或 R16、R16G16、R8G8B8A8）这几个格式，资源格式本身只报采样
 *     特性，用途由视图格式满足；可转换格式表取
 *     d3d12_layout_rules_video_view_formats；
 *   - row_pitch、plane_offset[2]、array_pitch 与 plane_count 取
 *     vfmtComputeD3d12Layout：各平面同一行距，层数为 1 时层距为 0（布局里
 *     array_stride 就是 0）。
 *   - 单平面打包格式（YUY2、AYUV）建成的图像是平面 0 的取样别名（与 D3D11 侧的
 *     平面别名同一条做法）：pipe 格式与宽取公共层平面 0 的 view_format 与宽除数
 *     （两种都是 R8G8B8A8_UNORM，YUY2 的宽是像素宽的一半，一行 4 字节 × 半宽 =
 *     2 字节 × 像素宽，与布局的行距一致；AYUV 的宽不变）。资源格式本身的 pipe
 *     格式（YUYV、AYUV）没有 Vulkan 对应项，无法创建图像。
 *   - 编码只供参考资源（D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY）
 *     的每层另留重建帧区：层大小取公共层的层大小与重建帧字节数的较大者
 *     （d3d12_video_res_layer_bytes），层距就是放大后的层大小（单层仍为 0），分配
 *     大小随之放大。重建帧字节数由调用方按编码库的布局函数算好传入
 *     （recon_slice_bytes，非编码只供参考传 0；本头不引编码库：后端侧的文件也
 *     包含本头，而编码库的包含目录只在 D3D12 前端的依赖里）。库拒绝这个宽高时
 *     （尺寸界）由调用方写原因行并拒绝。
 * 调用前描述已过 d3d12_texture_rules_desc_valid（视频格式收下的是二维、1 级
 * mip、单采样、按子采样的偶宽高、布局为未指定或行主序、不带深度模板位），格式
 * 是视频格式（d3d12_format_is_video），因此 vfmtGetInfo 非空。 */
static inline void
d3d12_layout_rules_video_params(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                uint64_t recon_slice_bytes,
                                struct d3d12_image_params *out)
{
   const struct VfmtInfo *info = vfmtGetInfo((uint32_t)desc->Format);
   const DXGI_FORMAT *formats;
   unsigned layers = d3d12_texture_rules_layer_count(desc);
   unsigned count;
   struct VfmtLayout layout;
   uint64_t layer_bytes;

   d3d12_layout_rules_image_params(desc, D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR,
                                   out);

   /* 单平面打包格式：图像是平面 0 的取样别名，格式与宽按公共层的平面 0 换算。 */
   if (info->num_planes == 1u) {
      out->format = d3d12_format_resource_pipe(
         (DXGI_FORMAT)info->planes[0].view_format, false);
      out->width = desc->Width / info->planes[0].width_div;
   }

   out->create_flags |= D3D12_IMAGE_CREATE_MUTABLE_FORMAT |
                        D3D12_IMAGE_CREATE_EXTENDED_USAGE;
   d3d12_layout_rules_video_view_formats(desc->Format, &formats, &count);
   out->castable_formats = formats;
   out->castable_format_count = count;

   vfmtComputeD3d12Layout(info, (uint32_t)desc->Width, desc->Height, layers,
                          &layout);
   layer_bytes = d3d12_video_res_layer_bytes(layout.slice_size,
                                             recon_slice_bytes);
   out->row_pitch = layout.row_pitch;
   out->plane_count = info->num_planes;
   out->plane_offset[0] = layout.plane_offset[0];
   out->plane_offset[1] = layout.plane_offset[1];
   out->array_pitch = layers > 1 ? layer_bytes : 0;
}

/* 应用显式要的行主序描述：`Layout` 是 `ROW_MAJOR` 且带 `pRowMajorLayout`。
 * 运行时把分配信息回答的 `ROW_MAJOR` 填进建立入口的描述时不填这个指针（分配
 * 信息结构没有布局表字段），所以不带表的同一 `Layout` 值是运行时填回的，不是
 * 应用显式要的。建立入口、共享计划与已建资源的核对都用这一条判定，只在这里写
 * 一次。 */
static inline bool
d3d12_layout_rules_explicit_row_major(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   return desc != NULL && desc->Layout == D3D12DDI_TL_ROW_MAJOR &&
          desc->pRowMajorLayout != NULL;
}

/* 允许的布局类别掩码：按放置方式与堆的 CPU 属性回答（_afbc 与别名、
 * CPU 可见堆的规则）。
 *   - 堆的 CPUPageProperty 不是 NOT_AVAILABLE 时仅允许线性：线性布局的
 *     子资源信息就是 CPU 读写要的全部参数；
 *   - 应用显式要的行主序描述按线性建（d3d12_layout_rules_explicit_row_major）；
 *     运行时按分配信息的回答填回的 `ROW_MAJOR` 不带这个指针（见下面
 *     `d3d12_layout_rules_alloc_layout` 的说明），不按这一条走；
 *   - 不带 RT、DS 的放置纹理不用 AFBC：放置资源的内存可能是别名留下的
 *     旧数据，旧 AFBC 头部里的载荷偏移会使 GPU 读到资源以外的地址；提交
 *     纹理与带 RT、DS 的放置纹理按 PanVK 的选择（可以是 AFBC），内存是
 *     新分配或由应用先清除再用。
 * committed 是提交（隐含堆）；heap_cpu_visible 是所在堆能被 CPU 映射
 * （d3d12_heap_rules.h 的"堆能不能被 CPU 映射"）。 */
static inline unsigned
d3d12_layout_rules_layout_mask(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                               bool committed, bool heap_cpu_visible)
{
   unsigned flags;

   if (heap_cpu_visible)
      return D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY;

   /* 开发板实测：默认堆上的单采样颜色纹理带着 `Layout=1`、不带布局表到达；见
    * rk3588gpu-win/docs/d3d12/textures/texture-cpu-access/design.md 的"分配信息的布局"。 */
   if (d3d12_layout_rules_explicit_row_major(desc))
      return D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY;

   flags = (unsigned)desc->Flags;
   if (!committed &&
       (flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                           D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) == 0)
      return D3D12_IMAGE_LAYOUT_MASK_NO_AFBC;

   return D3D12_IMAGE_LAYOUT_MASK_ALL;
}

/* 带行主序布局表的描述的行距与片距约束（texture-cpu-access/ 的规则）。收下
 * 返回 1；拒绝返回 0，并把字段、原值、原因与 HRESULT 写进 err（err 可以为空）。
 *
 * 描述没有给行主序布局（pRowMajorLayout 为空）时不加约束：`Layout` 为
 * `ROW_MAJOR` 而没有布局表的描述是运行时按分配信息回答填回的（应用没有显式
 * 要行主序），布局由 d3d12_layout_rules_layout_mask 按放置方式选；CPU 可见堆
 * 上按线性建，行距由 PanVK 的线性布局选。
 * 给了布局时，运行时的行距与片距就是这一描述要求的布局，本驱动按同一组
 * 取值建图像；对不上时不能建出应用要求的布局，拒绝：
 *   - 布局字段与指针不一致：pRowMajorLayout 非空而 Layout 不是 ROW_MAJOR；
 *   - 行主序布局只覆盖二维、1 级 mip、1 层、单采样、不带 DS 标志的描述：这些
 *     描述的行距与片距是运行时就一个子资源算出的（PanVK 的显式线性布局也
 *     只建这种图像 [参考: mesa 的 src/panfrost/lib/
 *     pan_layout.c:78-95]）；
 *   - 行距与片距要装得下这个格式：行距不小于最宽一行的字节数，片距不小于
 *     行距乘以块行数；
 *   - 两者都按 64 字节对齐（D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT 与
 *     _DEPTH_PITCH_ALIGNMENT）。
 *
 * blocks_x 与 blocks_y 由 d3d12_texture_rules_block_geometry 回答；没有资源
 * 格式的取值（平面视频格式）拒绝，与建立入口的判定同一口径。 */
static inline int
d3d12_layout_rules_row_major_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   struct d3d12_texture_rules_error *err)
{
   struct d3d12_texture_rules_block block;
   const D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT *layout;
   unsigned flags, mips;
   uint64_t blocks_x, blocks_y, min_row_pitch, min_slice_pitch;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (desc->pRowMajorLayout == NULL)
      return 1;

   if (desc->Layout != D3D12DDI_TL_ROW_MAJOR) {
      d3d12_texture_rules_reject(err, "Layout", desc->Layout,
                                 "has a row-major layout pointer but is not "
                                 "D3D12DDI_TL_ROW_MAJOR",
                                 E_INVALIDARG);
      return 0;
   }
   layout = desc->pRowMajorLayout;
   flags = (unsigned)desc->Flags;

   if (desc->ResourceType != D3D12DDI_RT_TEXTURE2D) {
      d3d12_texture_rules_reject(err, "ResourceType", desc->ResourceType,
                                 "with a row-major layout is 2D", E_INVALIDARG);
      return 0;
   }
   mips = d3d12_texture_rules_mip_levels(desc);
   if (mips != 1) {
      d3d12_texture_rules_reject(err, "MipLevels", desc->MipLevels,
                                 "a texture with a row-major layout has 1 mip "
                                 "level (0 means the full chain)",
                                 E_INVALIDARG);
      return 0;
   }
   if (desc->DepthOrArraySize != 1) {
      d3d12_texture_rules_reject(err, "DepthOrArraySize",
                                 desc->DepthOrArraySize,
                                 "a texture with a row-major layout has 1 "
                                 "array slice",
                                 E_INVALIDARG);
      return 0;
   }
   if (desc->SampleDesc.Count != 1) {
      d3d12_texture_rules_reject(err, "SampleDesc.Count",
                                 desc->SampleDesc.Count,
                                 "a texture with a row-major layout is "
                                 "single-sampled",
                                 E_INVALIDARG);
      return 0;
   }
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "a depth-stencil texture has no row-major "
                                 "layout",
                                 E_INVALIDARG);
      return 0;
   }

   d3d12_texture_rules_block_geometry(
      desc->Format,
      (flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0,
      &block);
   if (block.bytes == 0) {
      d3d12_texture_rules_reject(err, "Format", desc->Format,
                                 "has no resource format for a row-major "
                                 "layout",
                                 E_INVALIDARG);
      return 0;
   }
   blocks_x = (desc->Width + block.width - 1) / block.width;
   blocks_y = ((uint64_t)desc->Height + block.height - 1) / block.height;
   min_row_pitch = blocks_x * block.bytes;
   min_slice_pitch = (uint64_t)layout->RowPitch * blocks_y;

   if (layout->RowPitch == 0 || (uint64_t)layout->RowPitch < min_row_pitch) {
      d3d12_texture_rules_reject(err, "pRowMajorLayout->RowPitch",
                                 layout->RowPitch,
                                 "is smaller than the format's minimum row "
                                 "pitch",
                                 E_INVALIDARG);
      return 0;
   }
   if ((layout->RowPitch & (D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT - 1)) !=
       0) {
      d3d12_texture_rules_reject(err, "pRowMajorLayout->RowPitch",
                                 layout->RowPitch,
                                 "is not a multiple of the row pitch "
                                 "alignment",
                                 E_INVALIDARG);
      return 0;
   }
   if (layout->SlicePitch == 0 ||
       (uint64_t)layout->SlicePitch < min_slice_pitch) {
      d3d12_texture_rules_reject(err, "pRowMajorLayout->SlicePitch",
                                 layout->SlicePitch,
                                 "is smaller than the row pitch times the "
                                 "block rows",
                                 E_INVALIDARG);
      return 0;
   }
   if ((layout->SlicePitch &
        (D3D12_LAYOUT_ROW_MAJOR_DEPTH_PITCH_ALIGNMENT - 1)) != 0) {
      d3d12_texture_rules_reject(err, "pRowMajorLayout->SlicePitch",
                                 layout->SlicePitch,
                                 "is not a multiple of the depth pitch "
                                 "alignment",
                                 E_INVALIDARG);
      return 0;
   }

   return 1;
}

/* 建立入口在 CPU 可见堆上拒绝的描述：能放返回 NULL；不能放时回一句原因（英文，
 * 供拒绝行引用）。CPU 可见堆只建线性布局（d3d12_layout_rules_layout_mask），
 * 线性图像无法创建的两类描述按 E_NOTIMPL 拒绝，不调后端：
 *   - 带 DS 标志：PanVK 的线性图像没有深度模板格式，D3D12 的可映射堆上也不
 *     建深度模板纹理；
 *   - 采样数大于 1：PanVK 对线性 tiling 只回答 1 采样
 *     （panvk_physical_device.c 的图像格式能力），多重采样图像只能按最优
 *     tiling 建。
 * 分配信息的掩码组不用这一判定（仅线性掩码照查，查询失败就按"不能放进 CPU
 * 可见堆"处理，见 d3d12_texture.c 的分配信息查询）；分配信息的 Layout 用它
 * 与建立入口保持同一结论。 */
static inline const char *
d3d12_layout_rules_cpu_visible_unsupported(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   if (((unsigned)desc->Flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0)
      return "is a depth-stencil texture: the D3D12 runtime does not create "
             "depth-stencil textures in a CPU-mappable heap";
   if (desc->SampleDesc.Count > 1)
      return "is multisampled: a CPU-mappable heap holds linear textures "
             "only and a linear image has 1 sample";
   return NULL;
}

/* 描述版分配信息的 Layout：运行时做 CPU 读写（WriteToSubresource 与
 * ReadFromSubresource）时按这一布局的交错图案换算纹理里的地址：对每个子资源
 * 先查子资源信息（pfnCheckSubresourceInfo），行主序图案下一个元素的地址是
 * 子资源偏移 + 片 × 片距 + 行 × 行距 + 列 × 元素字节 [推断]。
 *   - 行主序描述写 ROW_MAJOR；
 *   - 仅线性掩码的查询成功（cpu_linear_ok，即 PanVK 建得出这一描述的线性
 *     图像）、且建立入口在 CPU 可见堆上收它（不是深度模板、多重采样）时写
 *     ROW_MAJOR，二维、一维、三维、多级 mip 与数组都一样：这类描述在 CPU 可见
 *     堆上按线性建，PanVK 线性图像的每个子资源（一级 mip 的一层）都是逐行
 *     排列、每片之间相隔片距，子资源之间只差偏移，子资源信息交出的偏移、行距
 *     与片距正是这一布局。"ROW_MAJOR 只用于二维单子资源"是应用描述里
 *     Layout 字段的规则；这里是分配信息的 Layout，即驱动告诉运行时每个子资源
 *     按哪种交错图案排列 [推断]。交错转换（MipLevelSwizzleTransition）填 0：
 *     每一级 mip 都是行主序；
 *   - 其余写描述的布局（UNDEFINED）。
 * 分配信息查询的入参里没有堆的属性，回答只能按描述给出。运行时把回答的
 * `ROW_MAJOR` 填进建立入口的描述（开发板实测：默认堆上的单采样颜色纹理到达
 * 建立入口时 `Layout=1`，深度模板与多重采样是 `0`）——它只填 `Layout`，不填
 * `pRowMajorLayout`（`D3D12DDI_RESOURCE_ALLOCATION_INFO_0022` 没有这个字段）。
 * 建立入口因此按"`Layout` 为 `ROW_MAJOR` 且 `pRowMajorLayout` 非空"认应用显式
 * 要的行主序描述，默认堆上的纹理仍然按 u-interleaved 或 AFBC 建
 * （d3d12_layout_rules_layout_mask）。回答 UNDEFINED 时 CPU 读写返回 S_OK，
 * 却读写不到纹理的内容（开发板实测：读回的每个字节都相同）。 */
static inline D3D12DDI_TEXTURE_LAYOUT
d3d12_layout_rules_alloc_layout(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                bool cpu_linear_ok)
{
   if (desc->Layout == D3D12DDI_TL_ROW_MAJOR)
      return D3D12DDI_TL_ROW_MAJOR;
   if (cpu_linear_ok &&
       d3d12_layout_rules_cpu_visible_unsupported(desc) == NULL)
      return D3D12DDI_TL_ROW_MAJOR;
   return desc->Layout;
}

/* 分配信息要核对的布局类别掩码：这一描述可能落到的三种放置方式（提交、
 * 放置、CPU 可见堆）各一个掩码，掩码相同的只回一次，返回个数（1～3）。
 * 调用方对每个掩码各 image_query 一次，取最大者按对齐向上取整
 * （d3d12_layout_rules_alloc_info）。
 *
 * 不先验地判定描述能否放进 CPU 可见堆：仅线性掩码只要与另两个不同就列出，
 * 由后端回答建不建得出。仅线性掩码排在最后；它不是第一个掩码时，查询失败
 * 只说明这一描述不能放进 CPU 可见堆，调用方跳过它（深度模板、多重采样在
 * PanVK 上都是这样）。描述自身声明了 `ROW_MAJOR` 时三种方式都只允许线性：
 * 分配信息查询的入参是应用的描述（运行时填回的 `ROW_MAJOR` 出现在建立入口
 * 的入参里，不在这里），它要求行主序时整条描述只按线性分配，只有这一个
 * 掩码，它的失败使整条描述失败。 */
static inline unsigned
d3d12_layout_rules_alloc_masks(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                               unsigned masks[3])
{
   unsigned committed_mask, placed_mask, cpu_visible_mask;
   unsigned count = 1;

   if (desc->Layout == D3D12DDI_TL_ROW_MAJOR) {
      masks[0] = D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY;
      return 1;
   }
   committed_mask = d3d12_layout_rules_layout_mask(desc, true, false);
   placed_mask = d3d12_layout_rules_layout_mask(desc, false, false);
   cpu_visible_mask =
      d3d12_layout_rules_layout_mask(desc, false, true);

   masks[0] = committed_mask;
   if (placed_mask != committed_mask)
      masks[count++] = placed_mask;
   if (cpu_visible_mask != committed_mask && cpu_visible_mask != placed_mask)
      masks[count++] = cpu_visible_mask;
   return count;
}

/* 对齐（做法：分配信息与对齐）。mip0_bytes 是最细一级 mip 一个 slice 的
 * 字节数（d3d12_texture_rules_mip0_bytes 的回答），alignment_restriction
 * 是运行时经分配信息入口给的值。
 *   - 不收紧：非多重采样在 AlignmentRestriction 为 4096、不带 RT 与 DS、
 *     mip 0 不超过 64 KiB 时回答 4 KiB，否则 64 KiB；多重采样在
 *     AlignmentRestriction 为 65536 且 mip 0 不超过 4 MiB 时回答 64 KiB，
 *     否则 4 MiB。
 *   - 收紧（d3d12_resource_rules_tight 为真，即带紧密对齐标志、不带跨适配器
 *     标志、不是 64 KiB 平铺布局）：非多重采样在 AlignmentRestriction 不大于
 *     4096 时按 4096 那一支判，多重采样在限制不大于 65536 时按 65536 那一支
 *     判；回答取结果与 AlignmentRestriction 的较大者。
 * 收紧扣按"不大于"而不是"等于"：运行时对带紧密标志的放置纹理交来的限制是 8，
 * 按"等于"会落到 64 KiB，比不带标志时更差；规范只要求不比不带标志时差
 * [参考: ext-src/DirectX-Specs/d3d/D3D12TightPlacedResourceAlignment.md:216-223]。
 * 采样数大于 1 的描述都按多重采样分支回答，4 与 8 采样同口径。采样数是否
 * 受资源格式支持不在本函数核对：建资源与分配信息查询先经
 * d3d12_texture_rules_sample_desc_valid 核对采样数与质量档（msaa/ 的规则）。
 * 门槛的取法与 vkd3d-proton 的小资源判定一致：RT、DS 与多重采样不做
 * 4 KiB 对齐，slice 大小按 Width × Height × 块字节 ÷ 块面积估计
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:3075-3092]。 */
static inline unsigned
d3d12_layout_rules_alignment(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                             uint64_t mip0_bytes,
                             unsigned alignment_restriction)
{
   unsigned alignment;
   bool tight;

   /* 视频格式只按 64 KiB 对齐：布局按 64 行取齐排，层大小随对齐高度走，4 KiB
    * 的小资源对齐下三种放置方式会排出不同的布局；而且两平面格式的元素字节数
    * 是 0、打包格式的字节数与布局的每像素字节数不一致（YUY2 的表值是 4、每
    * 像素 2 字节；AYUV 相反），mip 0 的字节数按下面的门槛会落错分支。 */
   if (d3d12_format_is_video(desc->Format))
      return D3D12_LAYOUT_ALIGNMENT_DEFAULT;

   tight = d3d12_resource_rules_tight(desc) != 0;

   bool msaa = desc->SampleDesc.Count > 1;
   bool rt_ds =
      ((unsigned)desc->Flags &
       (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                  D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) != 0;

   if (!msaa) {
      if ((tight ? alignment_restriction <= D3D12_LAYOUT_ALIGNMENT_SMALL
                 : alignment_restriction == D3D12_LAYOUT_ALIGNMENT_SMALL) &&
          !rt_ds && mip0_bytes <= D3D12_LAYOUT_SMALL_MIP0_MAX)
         alignment = D3D12_LAYOUT_ALIGNMENT_SMALL;
      else
         alignment = D3D12_LAYOUT_ALIGNMENT_DEFAULT;
   } else if ((tight ? alignment_restriction <= D3D12_LAYOUT_ALIGNMENT_DEFAULT
                     : alignment_restriction == D3D12_LAYOUT_ALIGNMENT_DEFAULT) &&
              mip0_bytes <= D3D12_LAYOUT_MSAA_SMALL_MIP0_MAX) {
      alignment = D3D12_LAYOUT_ALIGNMENT_DEFAULT;
   } else {
      alignment = D3D12_LAYOUT_ALIGNMENT_MSAA;
   }

   if (tight && alignment_restriction > alignment)
      alignment = alignment_restriction;
   return alignment;
}

/* 分配信息的合成：max_size 是各布局类别查询出的最大图像字节数，按
 * alignment 向上取整；对齐写进 ResourceDataAlignment；布局按
 * d3d12_layout_rules_alloc_layout 回答（cpu_linear_ok 是仅线性掩码的查询是否
 * 成功）；附加数据的两个大小与两组交错转换填 0，两个附加数据对齐填 1（与缓冲同一
 * 口径，由 d3d12_resource_allocation_info_init 填：纹理没有附加数据，而对齐
 * 填 0 时运行时合成不出大小）。max_size 与对齐都是 uint64 能装下的取值
 * （PanVK 交回的大小在几何上限内）；取整后的大小由调用方经
 * d3d12_texture_rules_size_in_bounds 核对 32 位大小字段。
 * 视频格式的大小与布局不按上面两项回答：大小取 vfmtComputeD3d12Layout 的
 * 总大小（后端交回的更大时取后者）按对齐向上取整，Layout 写 ROW_MAJOR。 */
static inline void
d3d12_layout_rules_alloc_info(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                              uint64_t max_size, unsigned alignment,
                              bool cpu_linear_ok,
                              D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   /* 视频格式的大小由公共层的布局定（vfmtComputeD3d12Layout 的总大小，按
    * 对齐向上取整），与建立入口按同一份布局算出的分配大小相同；后端交回的大小
    * 更大时取后者，使分配一定装得下图像。布局是行主序，Layout 写 ROW_MAJOR。 */
   if (d3d12_format_is_video(desc->Format)) {
      const struct VfmtInfo *vfmt = vfmtGetInfo((uint32_t)desc->Format);
      struct VfmtLayout layout;

      vfmtComputeD3d12Layout(vfmt, (uint32_t)desc->Width, desc->Height,
                             d3d12_texture_rules_layer_count(desc), &layout);
      if (layout.total_size > max_size)
         max_size = layout.total_size;

      d3d12_resource_allocation_info_init(info);
      info->ResourceDataSize =
         (max_size + alignment - 1) / alignment * alignment;
      info->ResourceDataAlignment = alignment;
      info->Layout = D3D12DDI_TL_ROW_MAJOR;
      return;
   }

   d3d12_resource_allocation_info_init(info);
   info->ResourceDataSize =
      (max_size + alignment - 1) / alignment * alignment;
   info->ResourceDataAlignment = alignment;
   info->Layout = d3d12_layout_rules_alloc_layout(desc, cpu_linear_ok);
}

/* 子资源下标：Subresource = mip + 层 × MipLevels + 平面 × MipLevels ×
 * 层数。层数对三维传 1（d3d12_texture_rules_layer_count）；平面 1 是带
 * 模板深度格式的模板平面。mip_levels 与 layer_count 都不为 0；下标在
 * d3d12_texture_rules_subresource_count 的个数之内时分解与合成互逆。 */
static inline uint64_t
d3d12_layout_rules_subresource_index(unsigned mip_levels, unsigned layer_count,
                                     unsigned mip, unsigned layer,
                                     unsigned plane)
{
   return (uint64_t)mip + (uint64_t)layer * mip_levels +
          (uint64_t)plane * mip_levels * layer_count;
}

/* 子资源下标的分解。下标在个数之内时三个输出都在各自的范围里。 */
static inline void
d3d12_layout_rules_subresource_split(uint64_t index, unsigned mip_levels,
                                     unsigned layer_count, unsigned *mip,
                                     unsigned *layer, unsigned *plane)
{
   uint64_t per_plane = (uint64_t)mip_levels * layer_count;

   *plane = (unsigned)(index / per_plane);
   *layer = (unsigned)((index % per_plane) / mip_levels);
   *mip = (unsigned)(index % mip_levels);
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_LAYOUT_RULES_H */
