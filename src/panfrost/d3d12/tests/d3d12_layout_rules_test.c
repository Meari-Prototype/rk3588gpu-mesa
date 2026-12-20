/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 建图像参数、布局类别掩码、对齐与分配信息、子资源下标的单测（meson
 * test，套件 d3d12，名称按被测模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_layout_rules.h（header-only，不建设备）。用例与模块
 * 文档 rk3588gpu-win/docs/d3d12/textures/layouts/design.md 的规则逐条对应：
 *   1. 用途位与建立标志位：每种维度与标志组合（做法：建图像参数）；三维
 *      带 RT 或 UAV 换 2D 数组兼容位。带 UAV 标志的纹理另按格式的颜色附件
 *      特性加或不加 COLOR_ATTACHMENT（R32_UINT 与 R8G8B8A8_UNORM 加，
 *      D32_FLOAT 与 BC1_UNORM 不加），布局类别掩码不因此改变。
 *   2. 格式换算与可转换格式表：无类型取族内全部成员，其余传给定的表；
 *      MipLevels 为 0 按完整链解析。
 *   3. 立方兼容的边界：二维、层数是 6 的倍数、宽高相等、单采样。
 *   4. 布局类别掩码：提交与带 RT、DS 的放置全允许，不带 RT、DS 的放置无
 *      AFBC，CPU 可见堆与应用显式要的行主序描述（带布局表）仅线性。
 *   4b. 运行时按分配信息回答填回的 ROW_MAJOR（不带布局表）：开发板实测的
 *      单采样颜色纹理与渲染目标按普通描述选布局；带布局表的行主序描述仍仅
 *      线性；布局枚举里"未定"的取值各输入一遍。
 *   5. 分配信息的掩码组：三种放置方式的掩码去重。
 *   6. 对齐的各分支：AlignmentRestriction 0、1、4096、65536、4194304，
 *      交叉多重采样、RT 与 DS、mip 0 的两个门槛。
 *   6b. 紧密对齐的纹理：限制不大于 4096（多重采样 65536）时按小资源那一支判，
 *      回答取结果与限制的较大者；跨适配器与 64 KiB 平铺布局不收紧。
 *   7. 分配信息的合成：向上取整、布局取描述、附加数据与交错转换为 0。
 *   8. 子资源下标的互换：mip、层、平面三个方向的往返与 64 位取值。
 *   9. 行主序描述的行距与片距：最小行距、最小片距与两项对齐；只覆盖二维、
 *      1 级 mip、1 层、单采样、不带 DS 标志的描述；带 DS 标志的描述不查
 *      CPU 可见堆的掩码。
 *  10. 视频平面格式的建图像参数：掩码是视频线性，行距、两个平面的偏移与层距取
 *      公共层布局（与 VideoFormat_test 的脚本取值相同），建立标志含
 *      MUTABLE_FORMAT 与 EXTENDED_USAGE，可转换格式表与 vfmtFindView 相同。
 *  11. 只供参考资源的重建帧字节数与层大小放大：重建帧字节数（编码只供参考）
 *      按 4 KiB 取整、不小于两种编码标准各自的 RecnSize + ThumbSize、等于两者
 *      较大者的取整；建图像参数带重建帧字节数时层距取公共层层大小与它的较大者
 *      （单层为 0），重建帧字节数为 0 时层距是公共层的层大小。
 *
 * 输入说明：纹理入口的枚举按头文件的取值边界与
 * "未定/未指定"取值输入；描述字段（ResourceType、Layout、Flags、Format、
 * 维度）的逐个取值已由 d3d12_texture_rules_test 在校验入口输入并被拒绝
 * 或收下，本文件的换算以收下的描述为前提，只输入收下的取值；
 * AlignmentRestriction 没有校验入口，五个取值逐个输入；Format 的无类型
 * 与深度取值按 dxgiformat.h 逐个输入换算。
 */
// 文档：D12-TEX-LAYT

#include "d3d12_layout_rules.h"

/* 编码库的布局函数与重建帧取整常量（rkvenc 的包含目录）：本文件第 11 组按两个
 * 库函数各算一遍，核对 d3d12_video_enc_recon_slice_bytes 的回答。 */
#include "d3d12_video_enc_layout.h"

/* 视频平面格式的视图兼容表（vfmtFindView、vfmtGetInfo）：本文件的第 10 组按它
 * 核对建图像参数里的可转换格式表。 */
#include "rockchip/vcore/VideoFormat.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 本头文件的常量与头文件里枚举的取值。数值不对时先在这里失败。 */
_Static_assert(D3D12_IMAGE_USAGE_TRANSFER_SRC == 0x1,
               "transfer src usage equals VK_IMAGE_USAGE_TRANSFER_SRC_BIT");
_Static_assert(D3D12_IMAGE_USAGE_TRANSFER_DST == 0x2,
               "transfer dst usage equals VK_IMAGE_USAGE_TRANSFER_DST_BIT");
_Static_assert(D3D12_IMAGE_USAGE_SAMPLED == 0x4,
               "sampled usage equals VK_IMAGE_USAGE_SAMPLED_BIT");
_Static_assert(D3D12_IMAGE_USAGE_STORAGE == 0x8,
               "storage usage equals VK_IMAGE_USAGE_STORAGE_BIT");
_Static_assert(D3D12_IMAGE_USAGE_COLOR_ATTACHMENT == 0x10,
               "color attachment equals VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT");
_Static_assert(D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT == 0x20,
               "depth stencil attachment equals the Vulkan bit");
_Static_assert(D3D12_IMAGE_CREATE_MUTABLE_FORMAT == 0x8,
               "mutable format equals VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT");
_Static_assert(D3D12_IMAGE_CREATE_CUBE_COMPATIBLE == 0x10,
               "cube compatible equals VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT");
_Static_assert(D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE == 0x20,
               "2D array compatible equals the Vulkan bit");
_Static_assert(D3D12_IMAGE_LAYOUT_LINEAR == 0x1, "linear is bit 0");
_Static_assert(D3D12_IMAGE_LAYOUT_U_INTERLEAVED == 0x2,
               "u-interleaved is bit 1");
_Static_assert(D3D12_IMAGE_LAYOUT_AFBC == 0x4, "AFBC is bit 2");
_Static_assert(D3D12_IMAGE_LAYOUT_MASK_ALL == 0x7,
               "all layout categories are bits 0..2");
_Static_assert(D3D12_IMAGE_LAYOUT_MASK_NO_AFBC == 0x3,
               "no AFBC keeps linear and u-interleaved");
_Static_assert(D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY == 0x1,
               "linear only keeps linear");
_Static_assert(D3D12_LAYOUT_ALIGNMENT_SMALL == 4096,
               "the small resource alignment is 4096");
_Static_assert(D3D12_LAYOUT_ALIGNMENT_DEFAULT == 65536,
               "the default placement alignment is 65536");
_Static_assert(D3D12_LAYOUT_ALIGNMENT_MSAA == 4194304,
               "the MSAA placement alignment is 4194304");
_Static_assert(D3D12_LAYOUT_SMALL_MIP0_MAX == 65536ull,
               "the 4 KiB branch requires mip 0 up to 64 KiB");
_Static_assert(D3D12_LAYOUT_MSAA_SMALL_MIP0_MAX == 4194304ull,
               "the MSAA 64 KiB branch requires mip 0 up to 4 MiB");
_Static_assert(D3D12_LAYOUT_ROW_MAJOR_MAX_ELEMENT_SIZE == 16,
               "the row-major element limit is 16 bytes");
_Static_assert(D3D12_LAYOUT_ROW_MAJOR_BASE_OFFSET_ALIGNMENT == 64,
               "the row-major base offset alignment is 64");
_Static_assert(D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT == 64,
               "the row-major pitch alignment is 64");
_Static_assert(D3D12_LAYOUT_ROW_MAJOR_DEPTH_PITCH_ALIGNMENT == 64,
               "the row-major depth pitch alignment is 64");
_Static_assert((unsigned)D3D12DDI_RT_TEXTURE1D == 2,
               "the 1D texture resource type is 2");
_Static_assert((unsigned)D3D12DDI_RT_TEXTURE2D == 3,
               "the 2D texture resource type is 3");
_Static_assert((unsigned)D3D12DDI_RT_TEXTURE3D == 4,
               "the 3D texture resource type is 4");
_Static_assert((unsigned)D3D12DDI_TL_UNDEFINED == 0,
               "UNDEFINED is the first texture layout");
_Static_assert((unsigned)D3D12DDI_TL_ROW_MAJOR == 1,
               "ROW_MAJOR is the second texture layout");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET == 0x1,
               "the render target flag is 0x1");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL == 0x2,
               "the depth stencil flag is 0x2");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE == 0x10,
               "the shader resource flag is 0x10");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS == 0x80,
               "the unordered access flag is 0x80");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 构造一个全部字段都合法的二维纹理描述，再按参数替换。 */
static D3D12DDIARG_CREATERESOURCE_0109
make_texture_desc(D3D12DDI_RESOURCE_TYPE type, uint64_t width, unsigned height,
                  unsigned depth_or_layers, unsigned mips, DXGI_FORMAT format)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = type;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = (UINT16)depth_or_layers;
   desc.MipLevels = (UINT16)mips;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

#define BASE_USAGE                                                           \
   (D3D12_IMAGE_USAGE_TRANSFER_SRC | D3D12_IMAGE_USAGE_TRANSFER_DST)

/* 建立标志位里与视图格式无关的部分：R8G8B8A8_UNORM 的颜色资源按格式转换表另
 * 带 MUTABLE_FORMAT（组 2 核对），组 1 只看立方与二维数组兼容两位。 */
#define NON_LIST_FLAGS(p)                                                    \
   ((p).create_flags & ~(unsigned)(D3D12_IMAGE_CREATE_MUTABLE_FORMAT |       \
                                   D3D12_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE))

/* 组 1：用途位与建立标志位。每种维度与标志组合，用法位只随标志位变化，
 * 与维度无关；三维带 RT 或 UAV 换 2D 数组兼容位。 */
static void
case_usage_and_flags(void)
{
   static const struct {
      unsigned flags;
      unsigned usage;
   } flag_cases[] = {
      { D3D12DDI_RESOURCE_FLAG_0003_NONE, BASE_USAGE },
      { D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
        BASE_USAGE | D3D12_IMAGE_USAGE_COLOR_ATTACHMENT },
      { D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
        BASE_USAGE | D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT },
      { D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
        BASE_USAGE | D3D12_IMAGE_USAGE_SAMPLED },
      /* UAV 加 STORAGE；R8G8B8A8_UNORM 有颜色附件特性，UAV 纹理另加
       * COLOR_ATTACHMENT（逐格式的核对在下面的组 1b）。 */
      { D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
        BASE_USAGE | D3D12_IMAGE_USAGE_STORAGE |
           D3D12_IMAGE_USAGE_COLOR_ATTACHMENT },
      { D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS, BASE_USAGE },
      { D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
           D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
        BASE_USAGE | D3D12_IMAGE_USAGE_COLOR_ATTACHMENT |
           D3D12_IMAGE_USAGE_STORAGE },
      { D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
           D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
        BASE_USAGE | D3D12_IMAGE_USAGE_COLOR_ATTACHMENT |
           D3D12_IMAGE_USAGE_SAMPLED },
      { D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
           D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
        BASE_USAGE | D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT |
           D3D12_IMAGE_USAGE_SAMPLED },
      { D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
           D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
           D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
           D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS,
        BASE_USAGE | D3D12_IMAGE_USAGE_COLOR_ATTACHMENT |
           D3D12_IMAGE_USAGE_STORAGE | D3D12_IMAGE_USAGE_SAMPLED },
   };
   static const D3D12DDI_RESOURCE_TYPE types[] = {
      D3D12DDI_RT_TEXTURE1D, D3D12DDI_RT_TEXTURE2D, D3D12DDI_RT_TEXTURE3D,
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_image_params params;
   unsigned i, t;

   /* 已知标志位的组合逐个换算，三种维度各来一遍。三维带 RT 或 UAV 另换
    * 2D 数组兼容位（见下面的逐项核对），其余组合的建立标志位为 0。 */
   for (t = 0; t < sizeof(types) / sizeof(types[0]); t++) {
      for (i = 0; i < sizeof(flag_cases) / sizeof(flag_cases[0]); i++) {
         desc = make_texture_desc(types[t], 256, 256, 1, 1,
                                  DXGI_FORMAT_R8G8B8A8_UNORM);
         desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flag_cases[i].flags;
         d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                         &params);
         CHECK(params.usage == flag_cases[i].usage);
         if (types[t] == D3D12DDI_RT_TEXTURE3D &&
             (flag_cases[i].flags &
              (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                         D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)) != 0)
            CHECK(NON_LIST_FLAGS(params) ==
                  D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE);
         else
            CHECK(NON_LIST_FLAGS(params) == 0);
      }
   }

   /* 三维带 RT 或 UAV 换 2D 数组兼容位，其余维度与标志不换。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 64, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(NON_LIST_FLAGS(params) == D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(NON_LIST_FLAGS(params) == D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(NON_LIST_FLAGS(params) == D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(NON_LIST_FLAGS(params) == 0);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(NON_LIST_FLAGS(params) == 0);
}

/* 组 1b：带 UAV 标志的纹理的颜色附件用途（D12-DRAW-TUCLR）。
 *
 * 带 UAV 标志、格式有颜色附件特性的纹理另加 COLOR_ATTACHMENT：D3D12 的纹理
 * UAV 清除按颜色附件清（不带矩形时整张清，带矩形时临时开一个以该纹理为唯一
 * 颜色附件的小通道），用途要在建资源时定下。格式没有颜色附件特性的不加、也
 * 不报错：格式表的颜色一列为 NONE 的 DXGI_FORMAT_D32_FLOAT 与压缩的
 * DXGI_FORMAT_BC1_UNORM 两个取值各输入一遍。布局类别掩码不因用途改变：同一
 * 描述带不带 UAV 时相同（提交与放置两种放置方式各核一遍）。
 *
 * DXGI_FORMAT_D32_FLOAT 配 UAV 是纯函数的合成输入，真实链路上不会出现这样的
 * 资源：深度格式的资源要么带 ALLOW_DEPTH_STENCIL（与 UAV 同用被
 * d3d12_texture_rules.h 的校验拒绝），要么没有资源格式。 */
static void
case_uav_color_attachment(void)
{
   /* 64×64：探针 draw_uavclr 的纹理（R32_UINT）与另一个有颜色附件特性的
    * 格式，加两个没有颜色附件特性的格式（D32_FLOAT 是合成输入，见上）。 */
   static const struct {
      DXGI_FORMAT format;
      bool color_attachment;
   } cases[] = {
      { DXGI_FORMAT_R32_UINT, true },
      { DXGI_FORMAT_R8G8B8A8_UNORM, true },
      { DXGI_FORMAT_D32_FLOAT, false },
      { DXGI_FORMAT_BC1_UNORM, false },
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc, plain_desc;
   struct d3d12_image_params uav, plain;
   unsigned i, committed;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                               cases[i].format);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &uav);

      /* 传输两向与 STORAGE 恒有，颜色附件按格式的颜色附件特性。 */
      CHECK((uav.usage & (D3D12_IMAGE_USAGE_TRANSFER_SRC |
                          D3D12_IMAGE_USAGE_TRANSFER_DST |
                          D3D12_IMAGE_USAGE_STORAGE)) ==
            (D3D12_IMAGE_USAGE_TRANSFER_SRC |
             D3D12_IMAGE_USAGE_TRANSFER_DST | D3D12_IMAGE_USAGE_STORAGE));
      CHECK((uav.usage & D3D12_IMAGE_USAGE_COLOR_ATTACHMENT) ==
            (cases[i].color_attachment ? D3D12_IMAGE_USAGE_COLOR_ATTACHMENT
                                       : 0u));

      /* 不带 UAV、也不带渲染目标标志：用途就是传输两向，没有颜色附件。 */
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &plain);
      CHECK(plain.usage == BASE_USAGE);

      /* 布局类别掩码与当前实现一致：同一描述带 UAV 与不带 UAV 时回答同一个掩码
       * （提交纹理全允许；放置纹理按不带 RT、DS 的规则去 AFBC）。 */
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
      plain_desc = desc;
      plain_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
      for (committed = 0; committed < 2; committed++) {
         CHECK(d3d12_layout_rules_layout_mask(&desc, committed != 0, false) ==
               d3d12_layout_rules_layout_mask(&plain_desc, committed != 0,
                                              false));
      }
   }
}

/* 组 2：格式换算与可转换格式表；MipLevels 为 0 按完整链。 */
static void
case_format_and_castable(void)
{
   /* dxgiformat.h 里的无类型取值，按枚举顺序。 */
   static const DXGI_FORMAT typeless[] = {
      DXGI_FORMAT_R32G32B32A32_TYPELESS,
      DXGI_FORMAT_R32G32B32_TYPELESS,
      DXGI_FORMAT_R16G16B16A16_TYPELESS,
      DXGI_FORMAT_R32G32_TYPELESS,
      DXGI_FORMAT_R32G8X24_TYPELESS,
      DXGI_FORMAT_R10G10B10A2_TYPELESS,
      DXGI_FORMAT_R8G8B8A8_TYPELESS,
      DXGI_FORMAT_R16G16_TYPELESS,
      DXGI_FORMAT_R32_TYPELESS,
      DXGI_FORMAT_R24G8_TYPELESS,
      DXGI_FORMAT_R8G8_TYPELESS,
      DXGI_FORMAT_R16_TYPELESS,
      DXGI_FORMAT_R8_TYPELESS,
      DXGI_FORMAT_BC1_TYPELESS,
      DXGI_FORMAT_BC2_TYPELESS,
      DXGI_FORMAT_BC3_TYPELESS,
      DXGI_FORMAT_BC4_TYPELESS,
      DXGI_FORMAT_BC5_TYPELESS,
      DXGI_FORMAT_B8G8R8A8_TYPELESS,
      DXGI_FORMAT_B8G8R8X8_TYPELESS,
      DXGI_FORMAT_BC6H_TYPELESS,
      DXGI_FORMAT_BC7_TYPELESS,
   };
   static const DXGI_FORMAT depths[] = {
      DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
      DXGI_FORMAT_D32_FLOAT,
      DXGI_FORMAT_D24_UNORM_S8_UINT,
      DXGI_FORMAT_D16_UNORM,
   };
   /* 不属于任何族的取值与表外的数：没有可转换格式表。 */
   static const DXGI_FORMAT unlisted[] = {
      DXGI_FORMAT_UNKNOWN,
      (DXGI_FORMAT)116,
      (DXGI_FORMAT)192,
      DXGI_FORMAT_FORCE_UINT,
   };
   static const DXGI_FORMAT given_list[] = {
      DXGI_FORMAT_R32_FLOAT,
      DXGI_FORMAT_R32_UINT,
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_image_params params;
   struct d3d12_format_family_info family;
   unsigned i;

   /* 无类型格式：格式换算与 d3d12_format_resource_pipe 一致（带与不带深度模板
    * 标志各一遍）。颜色资源带 MUTABLE，视图格式取格式转换表的一行，族内的每个
    * 有类型颜色成员都在其中；两个深度模板族与带 DS 标志时取族内全部成员。 */
   for (i = 0; i < sizeof(typeless) / sizeof(typeless[0]); i++) {
      const DXGI_FORMAT *formats;
      unsigned count, m;

      CHECK(d3d12_format_typeless(typeless[i]));
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               typeless[i]);
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.format ==
            d3d12_format_resource_pipe(typeless[i], false));
      CHECK((params.create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0);
      d3d12_format_family(typeless[i], &family);
      if (family.id == D3D12_FORMAT_FAMILY_R24G8 ||
          family.id == D3D12_FORMAT_FAMILY_R32G8X24) {
         CHECK(params.castable_format_count == family.member_count);
         CHECK(params.castable_formats == family.members);
      } else {
         d3d12_layout_rules_view_formats(&desc, &formats, &count);
         CHECK(count >= 2);
         CHECK(params.castable_formats == formats);
         CHECK(params.castable_format_count == count);
         for (m = 0; m < family.member_count; m++) {
            if (family.members[m] == DXGI_FORMAT_D32_FLOAT ||
                family.members[m] == DXGI_FORMAT_D16_UNORM)
               continue;
            CHECK(d3d12_layout_rules_view_format_allowed(&desc,
                                                         family.members[m]));
         }
      }

      desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.format ==
            d3d12_format_resource_pipe(typeless[i], true));
      CHECK((params.create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0);
      CHECK(params.castable_formats == family.members);
   }

   /* 有类型格式（vkd3d-proton 的 dxgi_format_compatibility_list）：
    * R8G8B8A8_UNORM 不带表时取转换表的一行 {UINT, SINT, UNORM_SRGB}，带
    * MUTABLE；SNORM 不在行里；带表时传给定的表。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.format == PIPE_FORMAT_R8G8B8A8_UNORM);
   CHECK(params.create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);
   CHECK(params.castable_format_count == 3);
   CHECK(params.castable_formats != NULL &&
         params.castable_formats[0] == DXGI_FORMAT_R8G8B8A8_UINT &&
         params.castable_formats[1] == DXGI_FORMAT_R8G8B8A8_SINT &&
         params.castable_formats[2] == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
   CHECK(d3d12_layout_rules_view_format_allowed(&desc,
                                                DXGI_FORMAT_R8G8B8A8_UNORM));
   CHECK(!d3d12_layout_rules_view_format_allowed(&desc,
                                                 DXGI_FORMAT_R8G8B8A8_SNORM));
   desc.pCastableFormats = given_list;
   desc.NumCastableFormats = (UINT32)2;
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK((params.create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0);
   CHECK(params.castable_formats == given_list);
   CHECK(params.castable_format_count == 2);
   /* 带表时族外的表内格式可用，族内的表外格式不可用。 */
   CHECK(d3d12_layout_rules_view_format_allowed(&desc, DXGI_FORMAT_R32_UINT));
   CHECK(!d3d12_layout_rules_view_format_allowed(
      &desc, DXGI_FORMAT_R8G8B8A8_UINT));

   /* 无类型格式带给定的表：取给定的表（vkd3d-proton 有表时只按表）。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_TYPELESS);
   desc.pCastableFormats = given_list;
   desc.NumCastableFormats = (UINT32)2;
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK((params.create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0);
   CHECK(params.castable_format_count == 2);
   CHECK(params.castable_formats == given_list);

   /* 浮点格式没有转换行：不带 MUTABLE；表里只有资源格式本身时也不带。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R32G32B32A32_FLOAT);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.create_flags == 0);
   CHECK(params.castable_formats == NULL);
   {
      static const DXGI_FORMAT self_list[] = {DXGI_FORMAT_R32G32B32A32_FLOAT,
                                              DXGI_FORMAT_R32G32B32A32_TYPELESS};

      desc.pCastableFormats = self_list;
      desc.NumCastableFormats = 2;
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.create_flags == 0);
   }

   /* 32 位无类型资源带 UAV 标志：另可建 R32_UINT、R32_SINT、R32_FLOAT 的视图
    * （D3D11 功能规范 5.3.9.5）；不带标志时不可。六个格式逐一核对。 */
   {
      static const DXGI_FORMAT r32_uav[] = {
         DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R8G8B8A8_TYPELESS,
         DXGI_FORMAT_B8G8R8A8_TYPELESS,    DXGI_FORMAT_B8G8R8X8_TYPELESS,
         DXGI_FORMAT_R16G16_TYPELESS,      DXGI_FORMAT_R32_TYPELESS,
      };

      for (i = 0; i < sizeof(r32_uav) / sizeof(r32_uav[0]); i++) {
         desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                                  r32_uav[i]);
         desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
         CHECK(d3d12_layout_rules_view_format_allowed(&desc,
                                                      DXGI_FORMAT_R32_UINT));
         CHECK(d3d12_layout_rules_view_format_allowed(&desc,
                                                      DXGI_FORMAT_R32_SINT));
         CHECK(d3d12_layout_rules_view_format_allowed(&desc,
                                                      DXGI_FORMAT_R32_FLOAT));
         desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
         CHECK(d3d12_layout_rules_view_format_allowed(&desc,
                                                      DXGI_FORMAT_R32_UINT) ==
               (r32_uav[i] == DXGI_FORMAT_R32_TYPELESS));
      }
   }

   /* 压缩格式带可转换的非压缩格式：另带 BLOCK_TEXEL_VIEW_COMPATIBLE；只转成
    * 压缩格式时不带。 */
   {
      static const DXGI_FORMAT bc_to_uint[] = {DXGI_FORMAT_R32G32_UINT};
      static const DXGI_FORMAT bc_to_srgb[] = {DXGI_FORMAT_BC1_UNORM_SRGB};

      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               DXGI_FORMAT_BC1_UNORM);
      desc.pCastableFormats = bc_to_uint;
      desc.NumCastableFormats = 1;
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.create_flags ==
            (D3D12_IMAGE_CREATE_MUTABLE_FORMAT |
             D3D12_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE));
      desc.pCastableFormats = bc_to_srgb;
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);
   }

   /* 可转换格式超过后端格式列表的上限（10）：前端照给全表，不截断、不拒绝。 */
   {
      static const DXGI_FORMAT many[] = {
         DXGI_FORMAT_R8G8B8A8_UINT,  DXGI_FORMAT_R8G8B8A8_SINT,
         DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
         DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
         DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UINT,
         DXGI_FORMAT_R16G16_FLOAT,   DXGI_FORMAT_R16G16_UNORM,
         DXGI_FORMAT_R32_UINT,       DXGI_FORMAT_R32_FLOAT,
      };

      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               DXGI_FORMAT_R8G8B8A8_UNORM);
      desc.pCastableFormats = many;
      desc.NumCastableFormats = (UINT32)(sizeof(many) / sizeof(many[0]));
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);
      CHECK(params.castable_formats == many);
      CHECK(params.castable_format_count == 12);
   }

   /* 四个深度 DXGI 格式随标志切换；B8G8R8X8 按同名回答。 */
   for (i = 0; i < sizeof(depths) / sizeof(depths[0]); i++) {
      CHECK(!d3d12_format_typeless(depths[i]));
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               depths[i]);
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.format == PIPE_FORMAT_NONE);
      CHECK(params.create_flags == 0);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.format ==
            d3d12_format_resource_pipe(depths[i], true));
   }
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_B8G8R8X8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.format == PIPE_FORMAT_B8G8R8X8_UNORM);

   /* 不属于任何族的取值与表外的数：没有资源格式，也没有可转换格式表。 */
   for (i = 0; i < sizeof(unlisted) / sizeof(unlisted[0]); i++) {
      CHECK(!d3d12_format_typeless(unlisted[i]));
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               unlisted[i]);
      d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &params);
      CHECK(params.format == PIPE_FORMAT_NONE);
      CHECK(params.create_flags == 0);
      CHECK(params.castable_formats == NULL);
      CHECK(params.castable_format_count == 0);
   }

   /* A4B4G4R4_UNORM 不属于任何族，但有资源格式：按同名 pipe 格式填（vkd3d-proton
    * utils.c 的格式表映到 VK_FORMAT_R4G4B4A4_UNORM_PACK16），没有可转换格式表。 */
   CHECK(!d3d12_format_typeless(DXGI_FORMAT_A4B4G4R4_UNORM));
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_A4B4G4R4_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.format == PIPE_FORMAT_A4B4G4R4_UNORM);
   CHECK(params.create_flags == 0);
   CHECK(params.castable_formats == NULL);
   CHECK(params.castable_format_count == 0);

   /* 其余字段原样换算：宽高、深或层与采样数。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 640, 480, 7, 3,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.width == 640 && params.height == 480);
   CHECK(params.depth_or_layers == 7);
   CHECK(params.sample_count == 4);
   CHECK(params.mip_levels == 3);
   CHECK(params.type == D3D12DDI_RT_TEXTURE2D);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 64, 64, 32, 1,
                            DXGI_FORMAT_R8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.depth_or_layers == 32);

   /* MipLevels 为 0 按完整链：二维 16384 是 15 级，三维 2048 是 12 级，
    * 8×8 是 4 级，1×1 是 1 级；给出的级数原样换算。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.mip_levels == 15);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 2048, 2048, 2048, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.mip_levels == 12);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 8, 8, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.mip_levels == 4);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1, 1, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.mip_levels == 1);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 15,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(params.mip_levels == 15);
}

/* 组 2b：可转换格式表的核对与 EXTENDED_USAGE（d3d12_layout_rules_castable_valid、
 * d3d12_layout_rules_image_params）。资源都是二维 64×64、1 级 mip；除注明外不带
 * RT、UAV 标志。输入取自 VulkanOn12.md 的 "Format List Casting" 一节与探针
 * -ebar 在开发板上交来的形状（CreateCommittedResource3，NumCastableFormats 0）。 */

/* 表项的拒绝：对象是 pCastableFormats[index]，原因串与实现逐字相同。 */
static void
check_castable_item_reject(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                           unsigned index, DXGI_FORMAT format,
                           const char *reason)
{
   struct d3d12_layout_rules_castable_error err;

   CHECK(!d3d12_layout_rules_castable_valid(desc, &err));
   CHECK(err.field == NULL);
   CHECK(err.index == index);
   CHECK(err.format == format);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
}

/* 拒绝对象不是表里某一项时的核对：字段名与原因串。 */
static void
check_castable_field_reject(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                            const char *field, const char *reason)
{
   struct d3d12_layout_rules_castable_error err;

   CHECK(!d3d12_layout_rules_castable_valid(desc, &err));
   CHECK(err.field != NULL && strcmp(err.field, field) == 0);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
}

static void
case_castable_list(void)
{
   static const DXGI_FORMAT uint_pair[] = {DXGI_FORMAT_R32_UINT,
                                           DXGI_FORMAT_R16G16_UINT};
   static const DXGI_FORMAT r16_uint[] = {DXGI_FORMAT_R16_UINT};
   static const DXGI_FORMAT mixed_block[] = {DXGI_FORMAT_R8G8B8A8_UINT,
                                             DXGI_FORMAT_BC1_UNORM};
   static const DXGI_FORMAT nv12[] = {DXGI_FORMAT_NV12};
   static const DXGI_FORMAT typeless_only[] = {DXGI_FORMAT_R8G8B8A8_TYPELESS};
   static const DXGI_FORMAT r32_uint[] = {DXGI_FORMAT_R32_UINT};
   static const DXGI_FORMAT r32g32_uint[] = {DXGI_FORMAT_R32G32_UINT};
   static const DXGI_FORMAT r32g32b32a32_uint[] = {DXGI_FORMAT_R32G32B32A32_UINT};
   static const DXGI_FORMAT bc4[] = {DXGI_FORMAT_BC4_UNORM};
   static const DXGI_FORMAT bc2[] = {DXGI_FORMAT_BC2_UNORM};
   static const DXGI_FORMAT srgb_to_unorm[] = {DXGI_FORMAT_R8G8B8A8_UNORM};
   static const DXGI_FORMAT unknown_only[] = {DXGI_FORMAT_UNKNOWN};
   static const DXGI_FORMAT out_of_table[] = {(DXGI_FORMAT)192};
   static const char *const element_size_reason =
      "has an element size that differs from the resource format's element "
      "size";
   static const char *const block_size_reason =
      "has an element size that differs from the resource format's block "
      "size";
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_layout_rules_castable_error err;
   struct d3d12_image_params params;

   /* 表项的格式在族外也收下：R8G8B8A8_UNORM 的表里有 R32_UINT 与 R16G16_UINT
    * （单元 4 字节），资源格式算一种，MUTABLE_FORMAT 的格式列表是资源格式加这两
    * 项。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.pCastableFormats = uint_pair;
   desc.NumCastableFormats = 2;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL, &params);
   CHECK(params.create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);
   CHECK(params.castable_formats == uint_pair);
   CHECK(params.castable_format_count == 2);
   /* 后端组成的 Vulkan 格式列表先放资源格式，再放表里的两项（去重后共 3 项）。 */
   CHECK(params.castable_format_count + 1 == 3);

   /* 元素字节与资源格式不同：4 字节对 2 字节。 */
   desc.pCastableFormats = r16_uint;
   desc.NumCastableFormats = 1;
   check_castable_item_reject(&desc, 0, DXGI_FORMAT_R16_UINT,
                              element_size_reason);

   /* 非压缩资源的表里有压缩格式：报第二项。 */
   desc.pCastableFormats = mixed_block;
   desc.NumCastableFormats = 2;
   check_castable_item_reject(&desc, 1, DXGI_FORMAT_BC1_UNORM,
                              "is block-compressed while the resource format "
                              "is not");

   /* 两平面视频格式不在可转换格式表里。 */
   desc.pCastableFormats = nv12;
   desc.NumCastableFormats = 1;
   check_castable_item_reject(&desc, 0, DXGI_FORMAT_NV12,
                              "is a planar video format");

   /* 无类型格式收下，但不进 Vulkan 的格式列表：资源只有一种有类型格式，不加
    * MUTABLE_FORMAT。 */
   desc.pCastableFormats = typeless_only;
   desc.NumCastableFormats = 1;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL, &params);
   CHECK(params.create_flags == 0);

   /* FLOAT 与整数可以直接互转（格式转换表不允许 R32_FLOAT 转 UINT）。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R32_FLOAT);
   desc.pCastableFormats = r32_uint;
   desc.NumCastableFormats = 1;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL, &params);
   CHECK(params.create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);

   /* 压缩资源转非压缩格式：单元字节等于块字节（BC1 的块 8 字节对 R32G32_UINT
    * 的元素 8 字节），另带 BLOCK_TEXEL_VIEW_COMPATIBLE。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_BC1_UNORM);
   desc.pCastableFormats = r32g32_uint;
   desc.NumCastableFormats = 1;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL, &params);
   CHECK(params.create_flags ==
         (D3D12_IMAGE_CREATE_MUTABLE_FORMAT |
          D3D12_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE));

   /* 非压缩格式的元素 4 字节对 8 字节的块：拒绝。 */
   desc.pCastableFormats = r32_uint;
   desc.NumCastableFormats = 1;
   check_castable_item_reject(&desc, 0, DXGI_FORMAT_R32_UINT,
                              block_size_reason);

   /* 压缩转压缩：块字节相同（BC1 与 BC4 都是 8）收下，不同（BC2 16 字节）拒绝。 */
   desc.pCastableFormats = bc4;
   desc.NumCastableFormats = 1;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL, &params);
   CHECK(params.create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);
   desc.pCastableFormats = bc2;
   desc.NumCastableFormats = 1;
   check_castable_item_reject(&desc, 0, DXGI_FORMAT_BC2_UNORM,
                              "has a block size that differs from the resource "
                              "format's block size");

   /* BC7（16 字节块）转 4 通道的 32 位整数（16 字节元素）。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_BC7_UNORM);
   desc.pCastableFormats = r32g32b32a32_uint;
   desc.NumCastableFormats = 1;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));

   /* 资源格式缺 UAV 支持（sRGB 没有存储图像特性）而表内的 UNORM 有：收下，
    * 建图像参数另带 EXTENDED_USAGE。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   desc.pCastableFormats = srgb_to_unorm;
   desc.NumCastableFormats = 1;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL, &params);
   CHECK(params.create_flags ==
         (D3D12_IMAGE_CREATE_MUTABLE_FORMAT |
          D3D12_IMAGE_CREATE_EXTENDED_USAGE));

   /* 资源格式与表内的格式都不能作深度模板附件：拒绝。资源带 DEPTH_STENCIL 而
    * 格式是颜色格式，建图像参数与建图像都做不出这样的资源，核对在这里写原因。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   desc.pCastableFormats = srgb_to_unorm;
   desc.NumCastableFormats = 1;
   check_castable_field_reject(
      &desc, "Format",
      "does not support every usage the resource flags require, and neither "
      "does any typed format in the castable format list (ALLOW_RENDER_TARGET "
      "needs a color attachment format, ALLOW_UNORDERED_ACCESS a storage image "
      "format, ALLOW_DEPTH_STENCIL a depth-stencil format)");

   /* 不带表：转换表给的格式列表与加入可转换格式表之前相同，不加 EXTENDED_USAGE
    * （表内的 UNORM 由前端按族补出，不是描述交来的表）。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   desc.pCastableFormats = NULL;
   desc.NumCastableFormats = 0;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL, &params);
   CHECK(params.create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);

   /* 缓冲：表只收 UNKNOWN；非 UNKNOWN 拒绝。资源都是二维，这里改资源类型。 */
   desc = make_texture_desc(D3D12DDI_RT_BUFFER, 256, 1, 1, 1,
                            DXGI_FORMAT_UNKNOWN);
   desc.pCastableFormats = unknown_only;
   desc.NumCastableFormats = 1;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   desc.pCastableFormats = r32_uint;
   check_castable_item_reject(
      &desc, 0, DXGI_FORMAT_R32_UINT,
      "is not DXGI_FORMAT_UNKNOWN: a buffer's castable format list may only "
      "contain DXGI_FORMAT_UNKNOWN");

   /* 表非空而指针为空：拒绝的对象是表本身。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.NumCastableFormats = 1;
   desc.pCastableFormats = NULL;
   check_castable_field_reject(&desc, "pCastableFormats",
                               "is NULL while NumCastableFormats is not 0");

   /* 开发板实测：-ebar 的 CreateCommittedResource3 交 NumCastableFormats=0 与空
    * 指针，与不带表相同。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.NumCastableFormats = 0;
   CHECK(d3d12_layout_rules_castable_valid(&desc, &err));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL, &params);
   CHECK(params.create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);

   /* 表里没有的取值（表长之外）：拒绝。 */
   desc.pCastableFormats = out_of_table;
   desc.NumCastableFormats = 1;
   check_castable_item_reject(&desc, 0, (DXGI_FORMAT)192,
                              "is not a DXGI format in the format table");
}

/* 组 3：立方兼容的四种边界：二维、层数不少于 6、宽高相等、单采样（vkd3d-proton
 * resource.c）。R8G8B8A8_UNORM 另带 MUTABLE_FORMAT（格式转换表），这里
 * 只看立方兼容一位。 */
#define CUBE_FLAG(p) (((p).create_flags & D3D12_IMAGE_CREATE_CUBE_COMPATIBLE) != 0)

static void
case_cube_compatible(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_image_params params;

   /* 恰好一层一面（6 层）与两层一面（12 层）。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 6, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(CUBE_FLAG(params));
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 12, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(CUBE_FLAG(params));

   /* 层数不足一面（5）不加；不是 6 的倍数（7）照加：立方视图可以从任一面起
    * （First2DArrayFace），面范围由视图规则核对。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 5, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(!CUBE_FLAG(params));
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 7, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(CUBE_FLAG(params));

   /* 宽高不等。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 128, 6, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(!CUBE_FLAG(params));

   /* 多重采样不加（立方可兼容图像单采样）。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 6, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(!CUBE_FLAG(params));

   /* 一维与三维不加；mip 链的级数不影响；标志不影响。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 256, 1, 6, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(!CUBE_FLAG(params));
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 6, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(!CUBE_FLAG(params));
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 6, 9,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(CUBE_FLAG(params));
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
      D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(CUBE_FLAG(params));

   /* 层数上限的边界：2046 与 2048 都不少于 6，都加。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 2046, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(CUBE_FLAG(params));
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 2048, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                   &params);
   CHECK(CUBE_FLAG(params));
}

/* 组 4：允许的布局类别掩码：提交与带 RT、DS 的放置全允许，不带 RT、DS 的
 * 放置无 AFBC，CPU 可见堆与行主序仅线性。 */
static void
case_layout_mask(void)
{
   static const struct {
      unsigned flags;
      unsigned placed_mask;
   } placed_cases[] = {
      { D3D12DDI_RESOURCE_FLAG_0003_NONE, D3D12_IMAGE_LAYOUT_MASK_NO_AFBC },
      { D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
        D3D12_IMAGE_LAYOUT_MASK_NO_AFBC },
      { D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
        D3D12_IMAGE_LAYOUT_MASK_NO_AFBC },
      { D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS,
        D3D12_IMAGE_LAYOUT_MASK_NO_AFBC },
      { D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
           D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
        D3D12_IMAGE_LAYOUT_MASK_NO_AFBC },
      { D3D12DDI_RESOURCE_FLAG_0041_ONLY_NON_RT_DS_TEXTURE_PLACEMENT,
        D3D12_IMAGE_LAYOUT_MASK_NO_AFBC },
      { D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
        D3D12_IMAGE_LAYOUT_MASK_ALL },
      { D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
        D3D12_IMAGE_LAYOUT_MASK_ALL },
      { D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
           D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
           D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
        D3D12_IMAGE_LAYOUT_MASK_ALL },
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT layout;
   unsigned i;

   memset(&layout, 0, sizeof(layout));
   layout.RowPitch = 1024;
   layout.SlicePitch = 256 * 1024;

   /* 提交纹理全允许，标志不影响。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
         D3D12_IMAGE_LAYOUT_MASK_ALL);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
         D3D12_IMAGE_LAYOUT_MASK_ALL);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, true) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

   /* 放置纹理按 RT、DS 标志区分。 */
   for (i = 0; i < sizeof(placed_cases) / sizeof(placed_cases[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               DXGI_FORMAT_R8G8B8A8_UNORM);
      desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)placed_cases[i].flags;
      CHECK(d3d12_layout_rules_layout_mask(&desc, false, false) ==
            placed_cases[i].placed_mask);
   }
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 64, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, false) ==
         D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);

   /* 应用显式要的行主序描述（带布局表）仅线性，提交与放置一样。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.pRowMajorLayout = &layout;
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, false) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

   /* CPU 可见堆仅线性，行主序、RT 与提交都不变。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, true) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, true) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, true) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, true) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
}

/* 组 9：行主序描述的行距与片距：没有布局指针时不加约束；给了布局时按格式算
 * 最小行距与最小片距，两者各按 64 字节对齐。另核带 DS 标志的描述不查 CPU
 * 可见堆的掩码（那一类纹理在 CPU 可见堆上无法创建）。 */
static void
check_row_major_reject(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                       const char *field, unsigned long long value,
                       const char *reason)
{
   struct d3d12_texture_rules_error err = {NULL, 0, NULL, S_OK};

   CHECK(!d3d12_layout_rules_row_major_valid(desc, &err));
   CHECK(err.field != NULL && strcmp(err.field, field) == 0);
   CHECK(err.value == value);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
   CHECK(err.hr == E_INVALIDARG);
}

static void
case_row_major_layout(void)
{
   D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT layout;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned masks[3];
   unsigned count;

   /* 没有行主序布局指针：不加约束，Layout 与维度都不核。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 64, 4,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_layout_rules_row_major_valid(&desc, NULL));

   /* 64×32 的 R8G8B8A8：一个元素 4 字节，最宽一行 256 字节，32 行共 8192。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 32, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   layout = (D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT){
      .RowPitch = 256,
      .SlicePitch = 8192,
   };
   desc.pRowMajorLayout = &layout;
   CHECK(d3d12_layout_rules_row_major_valid(&desc, NULL));

   /* 行距为 0、小于最小值、不是 64 的倍数各拒绝一次；大于最小值且对齐的收下，
    * 片距大于「行距乘块行数」也对齐时收下（与图像的实际片距是否相同由建立
    * 入口另核）。 */
   layout.RowPitch = 0;
   layout.SlicePitch = 8192;
   check_row_major_reject(&desc, "pRowMajorLayout->RowPitch", 0,
                          "is smaller than the format's minimum row pitch");
   layout.RowPitch = 252;
   check_row_major_reject(&desc, "pRowMajorLayout->RowPitch", 252,
                          "is smaller than the format's minimum row pitch");
   layout.RowPitch = 288;
   check_row_major_reject(&desc, "pRowMajorLayout->RowPitch", 288,
                          "is not a multiple of the row pitch alignment");
   layout.RowPitch = 320;
   layout.SlicePitch = 10240;
   CHECK(d3d12_layout_rules_row_major_valid(&desc, NULL));
   layout.RowPitch = 256;
   layout.SlicePitch = 8000;
   check_row_major_reject(&desc, "pRowMajorLayout->SlicePitch", 8000,
                          "is smaller than the row pitch times the block rows");
   layout.SlicePitch = 4096;
   check_row_major_reject(&desc, "pRowMajorLayout->SlicePitch", 4096,
                          "is smaller than the row pitch times the block rows");
   layout.SlicePitch = 8193;
   check_row_major_reject(
      &desc, "pRowMajorLayout->SlicePitch", 8193,
      "is not a multiple of the depth pitch alignment");
   layout.SlicePitch = 8256;
   CHECK(d3d12_layout_rules_row_major_valid(&desc, NULL));

   /* 布局指针与 Layout 不一致。 */
   layout.RowPitch = 256;
   layout.SlicePitch = 8192;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   check_row_major_reject(&desc, "Layout", D3D12DDI_TL_UNDEFINED,
                          "has a row-major layout pointer but is not "
                          "D3D12DDI_TL_ROW_MAJOR");
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;

   /* 行主序布局只覆盖二维、1 级 mip、1 层、单采样、不带 DS 标志的描述。 */
   desc.ResourceType = D3D12DDI_RT_TEXTURE1D;
   desc.Height = 1;
   check_row_major_reject(&desc, "ResourceType", D3D12DDI_RT_TEXTURE1D,
                          "with a row-major layout is 2D");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 64, 32, 4, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.pRowMajorLayout = &layout;
   check_row_major_reject(&desc, "ResourceType", D3D12DDI_RT_TEXTURE3D,
                          "with a row-major layout is 2D");

   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 32, 1, 2,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.pRowMajorLayout = &layout;
   check_row_major_reject(&desc, "MipLevels", 2,
                          "a texture with a row-major layout has 1 mip level "
                          "(0 means the full chain)");
   desc.MipLevels = 0;
   check_row_major_reject(&desc, "MipLevels", 0,
                          "a texture with a row-major layout has 1 mip level "
                          "(0 means the full chain)");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 32, 6, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.pRowMajorLayout = &layout;
   check_row_major_reject(&desc, "DepthOrArraySize", 6,
                          "a texture with a row-major layout has 1 array slice");
   desc.DepthOrArraySize = 1;
   desc.SampleDesc.Count = 4;
   check_row_major_reject(&desc, "SampleDesc.Count", 4,
                          "a texture with a row-major layout is single-sampled");
   desc.SampleDesc.Count = 1;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   check_row_major_reject(&desc, "Flags", D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
                          "a depth-stencil texture has no row-major layout");
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   check_row_major_reject(&desc, "Format", DXGI_FORMAT_UNKNOWN,
                          "has no resource format for a row-major layout");

   /* BC1：一个块 8 字节、4×4；64×32 是 16 列块、8 行块，最小行距 128、最小
    * 片距 1024。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 32, 1, 1,
                            DXGI_FORMAT_BC1_UNORM);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   layout.RowPitch = 128;
   layout.SlicePitch = 1024;
   desc.pRowMajorLayout = &layout;
   CHECK(d3d12_layout_rules_row_major_valid(&desc, NULL));
   layout.RowPitch = 64;
   check_row_major_reject(&desc, "pRowMajorLayout->RowPitch", 64,
                          "is smaller than the format's minimum row pitch");

   /* 掩码组不先验地排除 DS 描述：提交与放置都是三类全允许，去重后与仅线性
    * 共两个；仅线性的查询在后端失败时由调用方跳过。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_D24_UNORM_S8_UINT);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   count = d3d12_layout_rules_alloc_masks(&desc, masks);
   CHECK(count == 2);
   CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(masks[1] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   CHECK(d3d12_layout_rules_alloc_masks(&desc, masks) == 3);
}

/* 组 5：分配信息要核对的掩码组：三种放置方式的掩码去重。 */
/* 组 4b：运行时把分配信息回答的 ROW_MAJOR 填回建立入口的描述（开发板实测：
 * 默认堆上的单采样颜色纹理到达时 Layout=1，pRowMajorLayout 为空）。这类描述
 * 不是应用显式要的行主序，掩码按普通描述选；带布局表的行主序描述仍只允许线性。
 * 布局枚举里"未定"的取值逐个输入：不按行主序处理。 */
static void
case_runtime_filled_row_major(void)
{
   /* SDK 头里"未定/未指定"与设备相关的取值，按枚举顺序。 */
   static const D3D12DDI_TEXTURE_LAYOUT uncertain[] = {
      D3D12DDI_TL_UNDEFINED,
      D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE,
      D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT layout;
   unsigned masks[3];
   unsigned i;

   memset(&layout, 0, sizeof(layout));
   layout.RowPitch = 256;
   layout.SlicePitch = 16384;

   /* 开发板实测：64×64 的 R8G8B8A8_UNORM、Flags=0x10（SHADER_RESOURCE），
    * 到达建立入口时 Layout=1、不带布局表。默认堆（提交）按普通描述允许三类
    * 布局；放置且不带 RT、DS 的纹理不用 AFBC。这里回答仅线性。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
         D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, false) ==
         D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, true) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   /* 分配信息查询不带这个描述（它在建资源之前拿到应用的描述，`UNDEFINED`）；描述
    * 自身声明 ROW_MAJOR 时仍只查仅线性一个掩码。 */
   CHECK(d3d12_layout_rules_alloc_masks(&desc, masks) == 1);
   CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

   /* 开发板实测：256×256 的单采样渲染目标（Flags=0x11）同样 Layout=1；
    * 4 采样（Flags=0x11）与深度模板（Flags=0x12）到达时 Layout=0。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x11;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
         D3D12_IMAGE_LAYOUT_MASK_ALL);
   desc.SampleDesc.Count = 4;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
         D3D12_IMAGE_LAYOUT_MASK_ALL);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_D24_UNORM_S8_UINT);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
         D3D12_IMAGE_LAYOUT_MASK_ALL);

   /* 应用显式要的行主序描述带布局表：提交、放置与 CPU 可见堆都只允许线性，
    * 分配信息只查一个掩码。这是与上面同一条描述的唯一区别。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.pRowMajorLayout = &layout;
   CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, false) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   CHECK(d3d12_layout_rules_layout_mask(&desc, false, true) ==
         D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   CHECK(d3d12_layout_rules_alloc_masks(&desc, masks) == 1);
   CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

   /* "未定"的布局取值各输入一遍（不带布局表）：都按普通描述回答。 */
   for (i = 0; i < sizeof(uncertain) / sizeof(uncertain[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                               DXGI_FORMAT_R8G8B8A8_UNORM);
      desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10;
      desc.Layout = uncertain[i];
      CHECK(d3d12_layout_rules_layout_mask(&desc, true, false) ==
            D3D12_IMAGE_LAYOUT_MASK_ALL);
      CHECK(d3d12_layout_rules_layout_mask(&desc, false, false) ==
            D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);
   }
}

static void
case_alloc_masks(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned masks[3];
   unsigned count;

   /* 放置的无 RT、DS 纹理三种掩码互不相同。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   count = d3d12_layout_rules_alloc_masks(&desc, masks);
   CHECK(count == 3);
   CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(masks[1] == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);
   CHECK(masks[2] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

   /* 带标志的放置纹理提交与放置相同。 */
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   count = d3d12_layout_rules_alloc_masks(&desc, masks);
   CHECK(count == 2);
   CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(masks[1] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

   /* 提交与放置、带与不带 RT、DS 的四种组合：提交纹理三类全允许，放置的不带
    * RT、DS 的纹理去掉 AFBC，带 RT 的纹理三类全允许；要查询的掩码组按标志是
    * 2 或 3 个（CPU 可见堆的仅线性与提交、放置的掩码不同）。 */
   {
      static const struct {
         bool committed;
         unsigned flags;
         unsigned layout_mask;
         unsigned alloc_count;
      } combos[] = {
         { true, 0, D3D12_IMAGE_LAYOUT_MASK_ALL, 3 },
         { true, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
           D3D12_IMAGE_LAYOUT_MASK_ALL, 2 },
         { false, 0, D3D12_IMAGE_LAYOUT_MASK_NO_AFBC, 3 },
         { false, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
           D3D12_IMAGE_LAYOUT_MASK_ALL, 2 },
      };
      unsigned i;

      for (i = 0; i < sizeof(combos) / sizeof(combos[0]); i++) {
         desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                                  DXGI_FORMAT_R8G8B8A8_UNORM);
         desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)combos[i].flags;
         CHECK(d3d12_layout_rules_layout_mask(&desc, combos[i].committed,
                                              false) ==
               combos[i].layout_mask);
         count = d3d12_layout_rules_alloc_masks(&desc, masks);
         CHECK(count == combos[i].alloc_count);
         CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_ALL);
         if (combos[i].alloc_count == 3) {
            CHECK(masks[1] == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);
            CHECK(masks[2] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
         } else {
            CHECK(masks[1] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
         }
      }
   }

   /* 描述自身声明了 ROW_MAJOR（应用显式要的）：三种方式都只允许线性。分配
    * 信息查询不带布局表也算这一条，运行时填回的值不经过这一入口。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   count = d3d12_layout_rules_alloc_masks(&desc, masks);
   CHECK(count == 1);
   CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

   /* 一维与三维同口径。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 64, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   count = d3d12_layout_rules_alloc_masks(&desc, masks);
   CHECK(count == 3);
   CHECK(masks[1] == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);

   /* 多重采样（开发板 tex_msaa 的描述：256×256 R8G8B8A8_UNORM、Flags=0x11，
    * 4、8、16 采样）同样不先验排除：仅线性掩码排在最后，不是第一个掩码，它的
    * 查询失败（线性图像只有 1 采样）由调用方跳过。建立入口的拒绝判定仍认它
    * 不能放进 CPU 可见堆。 */
   {
      static const unsigned counts[] = { 2, 4, 8, 16 };
      unsigned i;

      for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
         desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                                  DXGI_FORMAT_R8G8B8A8_UNORM);
         desc.SampleDesc.Count = counts[i];
         desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x11;
         CHECK(d3d12_layout_rules_cpu_visible_unsupported(&desc) != NULL);
         count = d3d12_layout_rules_alloc_masks(&desc, masks);
         CHECK(count == 2);
         CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_ALL);
         CHECK(masks[1] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

         desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
         count = d3d12_layout_rules_alloc_masks(&desc, masks);
         CHECK(count == 3);
         CHECK(masks[0] == D3D12_IMAGE_LAYOUT_MASK_ALL);
         CHECK(masks[1] == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);
         CHECK(masks[2] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
      }
   }

   /* 能否放在 CPU 可见堆上：单采样的颜色纹理能放；深度模板与多重采样各回一句
    * 原因。采样数 0 与 1 按单采样。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_layout_rules_cpu_visible_unsupported(&desc) == NULL);
   desc.SampleDesc.Count = 0;
   CHECK(d3d12_layout_rules_cpu_visible_unsupported(&desc) == NULL);
   desc.SampleDesc.Count = 4;
   CHECK(strstr(d3d12_layout_rules_cpu_visible_unsupported(&desc),
                "is multisampled") != NULL);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_D24_UNORM_S8_UINT);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   CHECK(strstr(d3d12_layout_rules_cpu_visible_unsupported(&desc),
                "is a depth-stencil texture") != NULL);
}

/* 组 6：对齐的各分支：AlignmentRestriction 0、1、4096、65536、4194304，
 * 交叉多重采样、RT 与 DS、mip 0 的两个门槛。 */
static void
case_alignment(void)
{
   static const unsigned restrictions[] = {0, 1, 4096, 65536, 4194304};
   static const unsigned msaa_counts[] = {2, 3, 4, 8, 16, 32, 33};
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned i;
   uint64_t mip0;

   /* 非多重采样：限制 4096、不带 RT 与 DS、mip 0 不超过 64 KiB 时 4 KiB，
    * 恰好 64 KiB 收下，多一个字节就到 64 KiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_layout_rules_alignment(&desc, 65536, 4096) == 4096);
   CHECK(d3d12_layout_rules_alignment(&desc, 65535, 4096) == 4096);
   CHECK(d3d12_layout_rules_alignment(&desc, 65537, 4096) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, 1, 4096) == 4096);
   CHECK(d3d12_layout_rules_alignment(&desc, 0, 4096) == 4096);

   /* 其余限制取值都落到 64 KiB，mip 0 小也一样。 */
   for (i = 0; i < sizeof(restrictions) / sizeof(restrictions[0]); i++) {
      if (restrictions[i] == 4096)
         continue;
      CHECK(d3d12_layout_rules_alignment(&desc, 1024, restrictions[i]) ==
            65536);
   }

   /* RT 与 DS 不做 4 KiB 对齐。 */
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   CHECK(d3d12_layout_rules_alignment(&desc, 1024, 4096) == 65536);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   CHECK(d3d12_layout_rules_alignment(&desc, 1024, 4096) == 65536);

   /* 多重采样：限制 65536 且 mip 0 不超过 4 MiB 时 64 KiB，恰好 4 MiB 收
    * 下，多一个字节就到 4 MiB；其余限制与超门槛都落 4 MiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   CHECK(d3d12_layout_rules_alignment(&desc, 4194304, 65536) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, 4194303, 65536) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, 4194305, 65536) == 4194304);
   for (i = 0; i < sizeof(restrictions) / sizeof(restrictions[0]); i++) {
      if (restrictions[i] == 65536)
         continue;
      CHECK(d3d12_layout_rules_alignment(&desc, 1024, restrictions[i]) ==
            4194304);
   }

   /* 采样数：0 与 1 按非多重采样，2 以上的取值按多重采样。 */
   desc.SampleDesc.Count = 0;
   CHECK(d3d12_layout_rules_alignment(&desc, 65536, 4096) == 4096);
   desc.SampleDesc.Count = 1;
   CHECK(d3d12_layout_rules_alignment(&desc, 65536, 4096) == 4096);
   for (i = 0; i < sizeof(msaa_counts) / sizeof(msaa_counts[0]); i++) {
      desc.SampleDesc.Count = msaa_counts[i];
      CHECK(d3d12_layout_rules_alignment(&desc, 65536, 65536) == 65536);
   }

   /* 4 与 8 采样同口径：64 KiB 与 4 MiB 两个门槛按 slice 大小判。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 512, 512, 1, 1,
                            DXGI_FORMAT_R32G32B32A32_FLOAT);
   desc.SampleDesc.Count = 8;
   CHECK(d3d12_layout_rules_alignment(&desc, 4194304, 65536) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, 4194305, 65536) == 4194304);
   CHECK(d3d12_layout_rules_alignment(&desc, 1024, 4096) == 4194304);

   /* 深度格式 4 采样：D24_UNORM_S8_UINT 的 64×64 slice 是 16 KiB，限制
    * 65536 时 64 KiB，其余限制 4 MiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_D24_UNORM_S8_UINT);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   desc.SampleDesc.Count = 4;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, true, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 16384);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 65536) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 4096) == 4194304);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 4194304) == 4194304);

   /* 按真实格式算 mip 0：128×128 的 R8G8B8A8 恰好 64 KiB，多一行就超；
    * 512×512 的 R32G32B32A32 恰好 4 MiB，多一行就超；BC1 256×256 是
    * 64×64 个块共 32 KiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 128, 128, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 4096) == 4096);
   desc.Height = 129;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 66048);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 4096) == 65536);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 512, 512, 1, 1,
                            DXGI_FORMAT_R32G32B32A32_FLOAT);
   desc.SampleDesc.Count = 4;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 4194304);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 65536) == 65536);
   desc.Height = 513;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 4202496);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 65536) == 4194304);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_BC1_UNORM);
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 32768);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 4096) == 4096);

   /* 视频格式一律 64 KiB：布局按 64 行取齐排，限制取值不影响回答。四种格式
    * （两平面的与单平面打包的）同口径。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_NV12);
   CHECK(d3d12_layout_rules_alignment(&desc, 0, 4096) == 65536);
   desc.Format = DXGI_FORMAT_P010;
   CHECK(d3d12_layout_rules_alignment(&desc, 0, 4096) == 65536);
   desc.Format = DXGI_FORMAT_YUY2;
   CHECK(d3d12_layout_rules_alignment(&desc, 0, 4096) == 65536);
   desc.Format = DXGI_FORMAT_AYUV;
   CHECK(d3d12_layout_rules_alignment(&desc, 0, 4096) == 65536);
   for (i = 0; i < sizeof(restrictions) / sizeof(restrictions[0]); i++) {
      CHECK(d3d12_layout_rules_alignment(&desc, 0, restrictions[i]) == 65536);
   }
}

/* 组 6b：带紧密对齐标志的纹理。非多重采样在限制不大于 4096 时按 4096 那一支
 * 判，多重采样在限制不大于 65536 时按 65536 那一支判，回答取结果与限制的较大
 * 者；跨适配器与 64 KiB 平铺布局不收紧，回答与不带标志时相同。 */
static void
case_alignment_tight(void)
{
   static const unsigned ns_restrictions[] = { 0, 1, 2, 8, 4096 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned i;
   uint64_t mip0;

   /* 64×64 的 R8G8B8A8 是 16 KiB：限制不大于 4096 时回答 4 KiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 16384);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   for (i = 0; i < sizeof(ns_restrictions) / sizeof(ns_restrictions[0]); i++)
      CHECK(d3d12_layout_rules_alignment(&desc, mip0, ns_restrictions[i]) ==
            4096);

   /* 128×128 恰好 64 KiB，仍落 4 KiB；129×128 超出门槛，落 64 KiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 128, 128, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 8) == 4096);
   desc.Height = 129;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 8) == 65536);

   /* 256×256 是 256 KiB，落 64 KiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 8) == 65536);

   /* 带 RT 或 DS 的纹理不做 4 KiB 对齐。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 8) == 65536);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 8) == 65536);

   /* 跨适配器：不收紧，限制 8 不等于 4096，落 64 KiB。 */
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
      D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 8) == 65536);

   /* 64 KiB 平铺布局：不收紧，同样落 64 KiB。 */
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   desc.Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 8) == 65536);
   desc.Layout = D3D12DDI_TL_UNDEFINED;

   /* 限制大于 4 KiB 时取限制：非多重采样按 4096 那一支落到 64 KiB，取较大者；
    * 限制为 4 MiB 时回答 4 MiB。 */
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 8192) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 4194304) == 4194304);

   /* 不带紧密标志：与起点相同，限制 4096 回答 4 KiB，限制 65536 回答 64 KiB。 */
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 4096) == 4096);
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 65536) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 8) == 65536);

   /* BC1：256×256 是 32 KiB，落 4 KiB；512×512 是 128 KiB，落 64 KiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_BC1_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 32768);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 8) == 4096);
   desc.Width = 512;
   desc.Height = 512;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 131072);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 8) == 65536);

   /* 4 倍采样的 64×64 R8G8B8A8 带 RT：限制不大于 65536 时落 64 KiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 16384);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 1) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 8) == 65536);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 65536) == 65536);

   /* 4 倍采样的 R32G32B32A32 512×512：最细一级 4 MiB，落 64 KiB；513×512 超过
    * 4 MiB，落 4 MiB。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 512, 512, 1, 1,
                            DXGI_FORMAT_R32G32B32A32_FLOAT);
   desc.SampleDesc.Count = 4;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 4194304);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 8) == 65536);
   desc.Height = 513;
   mip0 = d3d12_texture_rules_mip0_bytes(desc.Format, false, desc.Width,
                                         desc.Height);
   CHECK(mip0 == 4202496);
   CHECK(d3d12_layout_rules_alignment(&desc, mip0, 8) == 4194304);

   /* 4 倍采样带跨适配器：不收紧，限制 8 不等于 65536，落 4 MiB。 */
   desc.Height = 64;
   desc.Width = 64;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
      D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
   CHECK(d3d12_layout_rules_alignment(&desc, 16384, 8) == 4194304);
}

/* 组 7：分配信息的合成：向上取整、布局取描述、附加数据的大小与交错转换为
 * 0、附加数据的两个对齐为 1；运行时照回答合成出的大小等于数据大小。 */
static void
case_alloc_info(void)
{
   /* 纹理的三档对齐：4 KiB、64 KiB、4 MiB。 */
   static const unsigned alignments[] = { 4096, 65536, 4194304 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   uint64_t api_alignment;
   unsigned i;

   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);

   memset(&info, 0xA5, sizeof(info));
   d3d12_layout_rules_alloc_info(&desc, 100000, 4096, true, &info);
   CHECK(info.ResourceDataSize == 102400);
   CHECK(info.ResourceDataAlignment == 4096);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(info.AdditionalDataHeaderSize == 0);
   CHECK(info.AdditionalDataSize == 0);
   CHECK(info.AdditionalDataHeaderAlignment == 1);
   CHECK(info.AdditionalDataAlignment == 1);
   CHECK(info.MipLevelSwizzleTransition[0] == 0 &&
         info.MipLevelSwizzleTransition[4] == 0);
   CHECK(info.PlaneSliceSwizzleTransition[0] == 0 &&
         info.PlaneSliceSwizzleTransition[1] == 0);

   /* 三档对齐各合成一次：运行时得到的大小等于 ResourceDataSize，对齐等于
    * ResourceDataAlignment。两个附加数据对齐为 0 时（改之前的回答）运行时
    * 合成出 UINT64_MAX。 */
   for (i = 0; i < sizeof(alignments) / sizeof(alignments[0]); i++) {
      memset(&info, 0xA5, sizeof(info));
      d3d12_layout_rules_alloc_info(&desc, 100000, alignments[i], true, &info);
      CHECK(info.ResourceDataSize % alignments[i] == 0);
      CHECK(info.ResourceDataSize >= 100000);
      CHECK(info.ResourceDataSize < 100000 + (uint64_t)alignments[i]);
      api_alignment = 0;
      CHECK(d3d12_resource_allocation_info_api_size(&info, 0,
                                                    &api_alignment) ==
            info.ResourceDataSize);
      CHECK(api_alignment == alignments[i]);

      info.AdditionalDataHeaderAlignment = 0;
      info.AdditionalDataAlignment = 0;
      CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) ==
            ~(uint64_t)0);
   }

   /* 已按对齐取整的大小不再加。 */
   d3d12_layout_rules_alloc_info(&desc, 65536, 65536, true, &info);
   CHECK(info.ResourceDataSize == 65536);
   d3d12_layout_rules_alloc_info(&desc, 0, 4096, true, &info);
   CHECK(info.ResourceDataSize == 0);
   d3d12_layout_rules_alloc_info(&desc, 65535, 65536, true, &info);
   CHECK(info.ResourceDataSize == 65536);

   /* 行主序描述写 ROW_MAJOR；行主序描述只允许线性，对齐仍按分支回答。 */
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   d3d12_layout_rules_alloc_info(&desc, 4097, 4096, false, &info);
   CHECK(info.ResourceDataSize == 8192);
   CHECK(info.ResourceDataAlignment == 4096);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);

   /* 取整后的大小可能超过 32 位大小字段：核对交给
    * d3d12_texture_rules_size_in_bounds。 */
   d3d12_layout_rules_alloc_info(&desc, 0xFFFFFFF0ull, 65536, true, &info);
   CHECK(info.ResourceDataSize == 0x100000000ull);
   CHECK(d3d12_texture_rules_size_in_bounds(info.ResourceDataSize, NULL) ==
         0);
   d3d12_layout_rules_alloc_info(&desc, 0xFFFF0000ull, 65536, true, &info);
   CHECK(info.ResourceDataSize == 0xFFFF0000ull);
   CHECK(d3d12_texture_rules_size_in_bounds(info.ResourceDataSize, NULL) ==
         1);

   /* Layout：仅线性掩码的查询成功（cpu_linear_ok）且建立入口在 CPU 可见堆上
    * 收它时写 ROW_MAJOR，不论形状；仅线性查询失败时写描述的 UNDEFINED。开发
    * 板 tex_cpu 的描述：256×256 R8G8B8A8_UNORM、Flags=0x10
    * （SHADER_RESOURCE）、UNDEFINED，回答与开发板上已通过的相同。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
   CHECK(d3d12_layout_rules_alloc_layout(&desc, true) == D3D12DDI_TL_ROW_MAJOR);
   CHECK(d3d12_layout_rules_alloc_layout(&desc, false) ==
         D3D12DDI_TL_UNDEFINED);
   d3d12_layout_rules_alloc_info(&desc, 327680, 65536, true, &info);
   CHECK(info.ResourceDataSize == 327680);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(info.MipLevelSwizzleTransition[0] == 0);
   d3d12_layout_rules_alloc_info(&desc, 327680, 65536, false, &info);
   CHECK(info.Layout == D3D12DDI_TL_UNDEFINED);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   CHECK(d3d12_layout_rules_alloc_layout(&desc, true) == D3D12DDI_TL_ROW_MAJOR);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1, 1, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_layout_rules_alloc_layout(&desc, true) == D3D12DDI_TL_ROW_MAJOR);

   /* 多级 mip、数组、三维与一维：CPU 可见堆上按线性建，每个子资源都是行主序，
    * 同样写 ROW_MAJOR；仅线性查询失败时写 UNDEFINED。描述取开发板 tex_alloc
    * 与 tex_create 的实收值（format 28、Flags=0x10：256×256 9 级 mip、
    * 256×256×4 数组、32×32×32 三维、256×1 一维）与探针 tex_cpu_shapes 的
    * 四种形状（64×64 3 级 mip、64×64 2 层、32×32×8 三维、一维 256）。 */
   {
      static const struct {
         D3D12DDI_RESOURCE_TYPE type;
         unsigned width, height, depth, mips;
      } shapes[] = {
         { D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 9 },
         { D3D12DDI_RT_TEXTURE2D, 256, 256, 4, 1 },
         { D3D12DDI_RT_TEXTURE3D, 32, 32, 32, 1 },
         { D3D12DDI_RT_TEXTURE1D, 256, 1, 1, 1 },
         { D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 3 },
         { D3D12DDI_RT_TEXTURE2D, 64, 64, 2, 1 },
         { D3D12DDI_RT_TEXTURE3D, 32, 32, 8, 1 },
         { D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 0 },
      };
      unsigned k;

      for (k = 0; k < sizeof(shapes) / sizeof(shapes[0]); k++) {
         desc = make_texture_desc(shapes[k].type, shapes[k].width,
                                  shapes[k].height, shapes[k].depth,
                                  shapes[k].mips, DXGI_FORMAT_R8G8B8A8_UNORM);
         desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
         CHECK(d3d12_layout_rules_alloc_layout(&desc, true) ==
               D3D12DDI_TL_ROW_MAJOR);
         CHECK(d3d12_layout_rules_alloc_layout(&desc, false) ==
               D3D12DDI_TL_UNDEFINED);
         d3d12_layout_rules_alloc_info(&desc, 65536, 65536, true, &info);
         CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
         CHECK(info.MipLevelSwizzleTransition[0] == 0 &&
               info.PlaneSliceSwizzleTransition[0] == 0);
      }
   }
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 6, 0,
                            DXGI_FORMAT_BC1_UNORM);
   CHECK(d3d12_layout_rules_alloc_layout(&desc, false) ==
         D3D12DDI_TL_UNDEFINED);
   /* 多重采样与深度模板：即使后端回答建得出线性图像，建立入口也在 CPU 可见
    * 堆上拒绝它们，Layout 写 UNDEFINED。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x11;
   CHECK(d3d12_layout_rules_alloc_layout(&desc, true) == D3D12DDI_TL_UNDEFINED);
   d3d12_layout_rules_alloc_info(&desc, 65536, 65536, false, &info);
   CHECK(info.Layout == D3D12DDI_TL_UNDEFINED);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_D24_UNORM_S8_UINT);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   CHECK(d3d12_layout_rules_alloc_layout(&desc, true) == D3D12DDI_TL_UNDEFINED);
}

/* 视频格式的可转换格式表与 vfmtFindView 是同一份：表里的每一项 vfmtFindView
 * 都认得，vfmtFindView 认得的候选格式都在表里。候选取两个平面与单平面打包可能
 * 用到的视图格式（R8、R8G8、R16、R16G16、R32 各变体，另加 R8G8B8A8 的 UNORM 与
 * UINT 和 R8G8_B8G8_UNORM）。 */
static void
check_video_view_formats(DXGI_FORMAT resource,
                         const struct d3d12_image_params *params)
{
   static const DXGI_FORMAT candidates[] = {
      DXGI_FORMAT_R8_UNORM,      DXGI_FORMAT_R8_UINT,
      DXGI_FORMAT_R8_SINT,       DXGI_FORMAT_R8G8_UNORM,
      DXGI_FORMAT_R8G8_UINT,     DXGI_FORMAT_R8G8_SINT,
      DXGI_FORMAT_R16_UNORM,     DXGI_FORMAT_R16_UINT,
      DXGI_FORMAT_R16_SINT,      DXGI_FORMAT_R16G16_UNORM,
      DXGI_FORMAT_R16G16_UINT,   DXGI_FORMAT_R16G16_SINT,
      DXGI_FORMAT_R32_UINT,      DXGI_FORMAT_R32_SINT,
      DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UINT,
      DXGI_FORMAT_R8G8_B8G8_UNORM,
   };
   unsigned accepted = 0;
   unsigned i, j;

   for (i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
      if (vfmtFindView((uint32_t)resource, (uint32_t)candidates[i]) != NULL)
         accepted++;
   }
   CHECK(params->castable_format_count == accepted);

   for (i = 0; i < params->castable_format_count; i++) {
      CHECK(vfmtFindView((uint32_t)resource,
                         (uint32_t)params->castable_formats[i]) != NULL);
   }
   for (i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
      bool in_table = false;

      for (j = 0; j < params->castable_format_count; j++) {
         if (params->castable_formats[j] == candidates[i])
            in_table = true;
      }
      CHECK(in_table ==
            (vfmtFindView((uint32_t)resource, (uint32_t)candidates[i]) !=
             NULL));
   }
}

/* 组 10：视频格式（NV12、P010、YUY2、AYUV）的建图像参数（模块文档
 * video/d3d12-video/resources/）。掩码是唯一的一条视频线性路线；行距、各平面的
 * 偏移与层距取公共层的 vfmtComputeD3d12Layout（与 VideoFormat_test 的脚本取值
 * 相同）；建立标志含 MUTABLE_FORMAT 与 EXTENDED_USAGE；可转换格式表与
 * vfmtFindView 相同。单平面打包格式的图像是平面 0 的取样别名：格式与宽取平面 0
 * 的 view_format 与宽除数（YUY2 的宽是像素宽的一半）。 */
static void
case_video_params(void)
{
   struct d3d12_image_params params;
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   /* NV12 320×240 单层：行距 512，平面 1 在 131072，层距为 0。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1,
                            DXGI_FORMAT_NV12);
   d3d12_layout_rules_video_params(&desc, 0, &params);
   CHECK(params.type == D3D12DDI_RT_TEXTURE2D);
   CHECK(params.format == PIPE_FORMAT_G8_B8R8_420_UNORM);
   CHECK(params.width == 320 && params.height == 240);
   CHECK(params.depth_or_layers == 1);
   CHECK(params.mip_levels == 1);
   CHECK(params.sample_count == 1);
   CHECK(params.usage ==
         (D3D12_IMAGE_USAGE_TRANSFER_SRC | D3D12_IMAGE_USAGE_TRANSFER_DST));
   CHECK(params.layout_mask == D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR);
   CHECK((params.create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0);
   CHECK((params.create_flags & D3D12_IMAGE_CREATE_EXTENDED_USAGE) != 0);
   CHECK(params.row_pitch == 512);
   CHECK(params.plane_count == 2);
   CHECK(params.plane_offset[0] == 0);
   CHECK(params.plane_offset[1] == 131072);
   CHECK(params.array_pitch == 0);
   check_video_view_formats(DXGI_FORMAT_NV12, &params);

   /* P010 1920×1080 三层：行距 3840，平面 1 在 4177920，层距 6266880。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 3, 1,
                            DXGI_FORMAT_P010);
   d3d12_layout_rules_video_params(&desc, 0, &params);
   CHECK(params.format == PIPE_FORMAT_P016);
   CHECK(params.depth_or_layers == 3);
   CHECK(params.row_pitch == 3840);
   CHECK(params.plane_count == 2);
   CHECK(params.plane_offset[0] == 0);
   CHECK(params.plane_offset[1] == 4177920);
   CHECK(params.array_pitch == 6266880);
   CHECK(params.layout_mask == D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR);
   check_video_view_formats(DXGI_FORMAT_P010, &params);

   /* NV12 1920×1080 三层：层距等于层大小 3342336。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 3, 1,
                            DXGI_FORMAT_NV12);
   d3d12_layout_rules_video_params(&desc, 0, &params);
   CHECK(params.row_pitch == 2048);
   CHECK(params.plane_offset[1] == 2228224);
   CHECK(params.array_pitch == 3342336);

   /* YUY2 64×64 单层：图像是半宽的 R8G8B8A8 取样别名（32×64），行距 256 与布局
    * 相同（32 × 4 字节 = 64 × 2 字节 = 128，取齐 256），单平面，层距为 0。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_YUY2);
   d3d12_layout_rules_video_params(&desc, 0, &params);
   CHECK(params.format == PIPE_FORMAT_R8G8B8A8_UNORM);
   CHECK(params.width == 32 && params.height == 64);
   CHECK(params.usage ==
         (D3D12_IMAGE_USAGE_TRANSFER_SRC | D3D12_IMAGE_USAGE_TRANSFER_DST));
   CHECK(params.layout_mask == D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR);
   CHECK((params.create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0);
   CHECK((params.create_flags & D3D12_IMAGE_CREATE_EXTENDED_USAGE) != 0);
   CHECK(params.row_pitch == 256);
   CHECK(params.plane_count == 1);
   CHECK(params.plane_offset[0] == 0);
   CHECK(params.plane_offset[1] == 0);
   CHECK(params.array_pitch == 0);
   check_video_view_formats(DXGI_FORMAT_YUY2, &params);

   /* AYUV 64×64 单层：图像是同宽的 R8G8B8A8 取样别名（64×64），行距 256。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_AYUV);
   d3d12_layout_rules_video_params(&desc, 0, &params);
   CHECK(params.format == PIPE_FORMAT_R8G8B8A8_UNORM);
   CHECK(params.width == 64 && params.height == 64);
   CHECK(params.row_pitch == 256);
   CHECK(params.plane_count == 1);
   CHECK(params.plane_offset[0] == 0);
   CHECK(params.plane_offset[1] == 0);
   CHECK(params.array_pitch == 0);
   check_video_view_formats(DXGI_FORMAT_AYUV, &params);

   /* YUY2 1920×1080 三层：行距 3840，层距等于层大小 4177920。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 3, 1,
                            DXGI_FORMAT_YUY2);
   d3d12_layout_rules_video_params(&desc, 0, &params);
   CHECK(params.format == PIPE_FORMAT_R8G8B8A8_UNORM);
   CHECK(params.width == 960 && params.height == 1080);
   CHECK(params.row_pitch == 3840);
   CHECK(params.plane_count == 1);
   CHECK(params.plane_offset[1] == 0);
   CHECK(params.array_pitch == 4177920);
}

/* 组 11：只供参考资源的重建帧字节数与建图像参数的层大小放大（模块文档
 * video/d3d12-video/resources/）。重建帧字节数的期望按两个库函数各算一遍：行距
 * 取不小于宽、按 16 字节对齐的最小值（与被测函数同一取法）；一片里 FBC 体紧跟
 * 头，缩略帧与同位运动矢量的起点按 4 KiB 取整，末尾按同一对齐补齐。 */
static uint64_t
recon_align(uint64_t value)
{
   return (value + D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
          D3D12_VIDEO_ENC_RECON_ALIGN * D3D12_VIDEO_ENC_RECON_ALIGN;
}

static void
case_video_reference_only(void)
{
   static const unsigned sizes[][2] = {{64, 64}, {1920, 1080}, {4096, 2304}};
   struct d3d12_image_params params;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   uint64_t bytes;
   unsigned i;

   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
      struct VENC_H264_LAYOUT h264;
      struct VENC_H265_LAYOUT h265;
      uint64_t h264_bytes, h265_bytes, larger;
      uint32_t stride;

      stride = (sizes[i][0] + VENC_H264_STRIDE_ALIGN - 1u) /
               VENC_H264_STRIDE_ALIGN * VENC_H264_STRIDE_ALIGN;
      CHECK(venc_h264_layout(sizes[i][0], sizes[i][1], VENC_H264_PROFILE_HIGH,
                             stride, &h264, NULL) == VENC_H264_LAYOUT_OK);
      h264_bytes = recon_align(recon_align(recon_align(
                       h264.FbcHdrSize + h264.FbcBdySize) + h264.ThumbSize));

      CHECK(venc_h265_layout(sizes[i][0], sizes[i][1], VENC_H265_PROFILE_MAIN,
                             stride, &h265, NULL) == VENC_H265_LAYOUT_OK);
      h265_bytes = recon_align(recon_align(recon_align(
                       h265.FbcHdrSize + h265.FbcBdySize) + h265.ThumbSize) +
                               h265.CmvSize);

      larger = h264_bytes > h265_bytes ? h264_bytes : h265_bytes;
      larger = (larger + D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
               D3D12_VIDEO_ENC_RECON_ALIGN * D3D12_VIDEO_ENC_RECON_ALIGN;

      CHECK(d3d12_video_enc_recon_slice_bytes(sizes[i][0], sizes[i][1],
                                               &bytes) == 0);
      CHECK(bytes >= h264_bytes);
      CHECK(bytes >= h265_bytes);
      CHECK(bytes % D3D12_VIDEO_ENC_RECON_ALIGN == 0);
      CHECK(bytes == larger);
   }

   /* 编码只供参考 NV12 1920×1080 两层：层距取公共层的层大小（3342336）与重建
    * 帧字节数的较大者；单层仍为 0。 */
   CHECK(d3d12_video_enc_recon_slice_bytes(1920, 1080, &bytes) == 0);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 2, 1,
                            DXGI_FORMAT_NV12);
   d3d12_layout_rules_video_params(&desc, bytes, &params);
   CHECK(params.array_pitch == d3d12_video_res_layer_bytes(3342336, bytes));

   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 1, 1,
                            DXGI_FORMAT_NV12);
   d3d12_layout_rules_video_params(&desc, bytes, &params);
   CHECK(params.array_pitch == 0);

   /* 重建帧字节数为 0（普通纹理与解码只供参考）：层距是公共层的层大小。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 3, 1,
                            DXGI_FORMAT_NV12);
   d3d12_layout_rules_video_params(&desc, 0, &params);
   CHECK(params.array_pitch == 3342336);
}

/* 组 8：子资源下标的互换：三个方向的往返与 64 位取值；平面 1 是模板。 */
static void
case_subresource_index(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned mip, layer, plane;
   uint64_t index;
   unsigned m, l, p;

   /* 单 mip、单层、单平面：下标只有 0。 */
   CHECK(d3d12_layout_rules_subresource_index(1, 1, 0, 0, 0) == 0);

   /* 已知取值：mip 变化最快，层乘 MipLevels，平面乘 MipLevels × 层数。 */
   CHECK(d3d12_layout_rules_subresource_index(4, 6, 0, 0, 0) == 0);
   CHECK(d3d12_layout_rules_subresource_index(4, 6, 1, 0, 0) == 1);
   CHECK(d3d12_layout_rules_subresource_index(4, 6, 0, 1, 0) == 4);
   CHECK(d3d12_layout_rules_subresource_index(4, 6, 0, 0, 1) == 24);
   CHECK(d3d12_layout_rules_subresource_index(4, 6, 3, 5, 0) == 23);

   /* 三维的层数为 1：平面 1 紧跟全部 mip。 */
   CHECK(d3d12_layout_rules_subresource_index(10, 1, 0, 0, 1) == 10);
   CHECK(d3d12_layout_rules_subresource_index(10, 1, 9, 0, 0) == 9);

   /* 往返：4 mip × 6 层 × 1 平面、3 × 2 × 2 与 15 × 1 × 2 全范围。 */
   for (m = 0; m < 4; m++) {
      for (l = 0; l < 6; l++) {
         index = d3d12_layout_rules_subresource_index(4, 6, m, l, 0);
         d3d12_layout_rules_subresource_split(index, 4, 6, &mip, &layer,
                                              &plane);
         CHECK(mip == m && layer == l && plane == 0);
      }
   }
   for (m = 0; m < 3; m++) {
      for (l = 0; l < 2; l++) {
         for (p = 0; p < 2; p++) {
            index = d3d12_layout_rules_subresource_index(3, 2, m, l, p);
            d3d12_layout_rules_subresource_split(index, 3, 2, &mip, &layer,
                                                 &plane);
            CHECK(mip == m && layer == l && plane == p);
         }
      }
   }
   for (m = 0; m < 15; m++) {
      index = d3d12_layout_rules_subresource_index(15, 1, m, 0, 1);
      d3d12_layout_rules_subresource_split(index, 15, 1, &mip, &layer,
                                           &plane);
      CHECK(mip == m && layer == 0 && plane == 1);
   }

   /* 上限取值：二维 16384 的完整链 15 级乘 2048 层再乘两个平面，末个下
    * 标是 61439；64 位相乘不截断。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 2048, 15,
                            DXGI_FORMAT_R32G8X24_TYPELESS);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 61440);
   index = d3d12_layout_rules_subresource_index(15, 2048, 14, 2047, 1);
   CHECK(index == 61439);
   d3d12_layout_rules_subresource_split(index, 15, 2048, &mip, &layer,
                                        &plane);
   CHECK(mip == 14 && layer == 2047 && plane == 1);
   CHECK(d3d12_layout_rules_subresource_index(65535, 65535, 0, 0, 2) ==
         8589672450ull);
   d3d12_layout_rules_subresource_split(8589672450ull, 65535, 65535, &mip,
                                        &layer, &plane);
   CHECK(mip == 0 && layer == 0 && plane == 2);
   CHECK(d3d12_layout_rules_subresource_index(65535, 65535, 65534, 65534,
                                              1) ==
         65534 + 65534ull * 65535 + 65535ull * 65535);
}

int
main(void)
{
   case_usage_and_flags();
   case_uav_color_attachment();
   case_format_and_castable();
   case_castable_list();
   case_cube_compatible();
   case_layout_mask();
   case_runtime_filled_row_major();
   case_alloc_masks();
   case_row_major_layout();
   case_alignment();
   case_alignment_tight();
   case_alloc_info();
   case_subresource_index();
   case_video_params();
   case_video_reference_only();

   printf("d3d12_layout_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
