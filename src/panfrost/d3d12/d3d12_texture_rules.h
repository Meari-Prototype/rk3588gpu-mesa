/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 纹理描述的校验、子资源个数与最细一级 mip 的字节数（模块文档
 * rk3588gpu-win/docs/d3d12/textures/texture-resources/）。
 *
 * 纹理描述的逐项校验、子资源个数的计算、资源代表一个块的几何与最细一级
 * mip 的字节数、图像大小对 32 位大小字段的核对，以及多重采样的采样数与
 * 质量档（msaa/ 的规则），都不做系统调用、不读模块状态，只用参数计算结果，
 * 全收在本头文件（header-only，static inline）。d3d12_texture.c 是使用者，
 * 单测直接 include 本文件逐个输入边界取值。
 *
 * 采样器反馈图（格式 SAMPLER_FEEDBACK_MIN_MIP_OPAQUE、
 * SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE，或带 SAMPLER_FEEDBACK 位的普通格式）
 * 的描述整份交给 d3d12_feedback_rules.h 的纯函数判：格式、采样数、布局、资源
 * 标志与 mip 区域都在那里核对。本文件只把判定转过去并把第一个不合格项写成
 * 自己的拒绝结构。
 *
 * 块的字节与宽高按 d3d12_format.c 的回答与 DXGI 规格取值：族内成员的位布局
 * 相同，无类型格式按族内代表回答；压缩格式是整块字节、块宽高 4×4。本文件
 * 不使用 libmesa_util 的块查询（前端库不链接它，换算数据只来自
 * d3d12_format.c），与 d3d12_buffer_view.c 用元素字节数的做法一致。
 *
 * 只依赖 D3D12 DDI 头（经 d3d12_adapter.h 一并引入 windows.h、NTSTATUS 与
 * 四个 const 守卫）与 d3d12_format.h 的纯函数；不含 PanVK 与 kmod 的头文件，
 * x64 档在电脑上单测。
 *
 * 文档：D12-TEX-TRES
 */

#ifndef D3D12_TEXTURE_RULES_H
#define D3D12_TEXTURE_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_feedback_rules.h"
#include "d3d12_format.h"

/* 视频平面格式的尺寸约束（vfmtGetInfo、vfmtCheckSize）与格式元信息。这两个表是
 * D3D11、D3D9 与 D3D12 三个前端共用的唯一一份，本文件不另写一份。 */
#include "rockchip/vcore/VideoFormat.h"

#include <stdbool.h>
#include <stdint.h>

/* 一维与二维纹理的宽高上限：D3D12_REQ_TEXTURE1D_U_DIMENSION 与
 * D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION（d3d12.h）。不取 PanVK 报的
 * 16383。 */
#define D3D12_TEXTURE_MAX_DIMENSION_1D 16384u
#define D3D12_TEXTURE_MAX_DIMENSION_2D 16384u

/* 三维纹理三边的上限与数组层数的上限：D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION
 * 与 D3D12_REQ_TEXTURE1D_ARRAY_AXIS_DIMENSION、D3D12_REQ_TEXTURE2D_ARRAY_AXIS_
 * DIMENSION（d3d12.h）。 */
#define D3D12_TEXTURE_MAX_DIMENSION_3D 2048u
#define D3D12_TEXTURE_MAX_ARRAY_SIZE 2048u

/* 图像大小的上限：v10 的纹理大小字段是 32 位。PanVK 一侧
 * 计算的字节数超过它时收不下，按 E_OUTOFMEMORY 拒绝。 */
#define D3D12_TEXTURE_MAX_SIZE ((uint64_t)0xFFFFFFFFu)

/* 头文件里定义过的资源标志位：缓冲的已知位（d3d12_resource_rules.h 的
 * D3D12_RESOURCE_FLAGS_KNOWN）加上两个查找表标志与紧密对齐位。未在头文件出现的
 * 位一律拒绝，不静默丢弃运行时要求的行为。0003 之后的几位（ONLY_*_PLACEMENT、
 * 4MB_ALIGNED）在头文件里标 Unused，仍算已知位。
 *
 * 缓冲把紧密对齐位单列在 D3D12_RESOURCE_FLAGS_ACCEPTED 里：跨 API 共享的描述块
 * （pan_wddm_shared_desc.h）不含这一位，共用头又不能包含 DDI 头。纹理没有共用
 * 描述块，直接收进本集合。
 *
 * 两个查找表标志（3DLUT_ONLY、1DLUT_ONLY）对维度有要求，在描述校验里另判。
 * 这两个标志不改变布局：本驱动按普通纹理建，不按它们选布局。
 * 紧密对齐位（USE_TIGHT_ALIGNMENT，0x8000）按紧密放置对齐回答分配信息与放置
 * 偏移（rk3588gpu-win/docs/d3d12/textures/tight-alignment/design.md）；运行时只在能力 1089
 * 报告支持之后才交来这一位。 */
#define D3D12_TEXTURE_FLAGS_KNOWN                                          \
   ((unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |                 \
               D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |                 \
               D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER |                 \
               D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS |           \
               D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |               \
               D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY |   \
               D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION |            \
               D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |              \
               D3D12DDI_RESOURCE_FLAG_0041_ONLY_NON_RT_DS_TEXTURE_PLACEMENT|\
               D3D12DDI_RESOURCE_FLAG_0041_ONLY_RT_DS_TEXTURE_PLACEMENT |  \
               D3D12DDI_RESOURCE_FLAG_0041_4MB_ALIGNED |                   \
               D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK |              \
               D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY |   \
               D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE |\
               D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY |      \
               D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY |      \
               D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT))

/* 校验失败时的对象：字段名、该字段的原值、原因短语与返回的 HRESULT。原因
 * 短语是英文，调用方直接写进日志行；同一原因只写第一次，此后按进程第 4 节
 * 计数。 */
struct d3d12_texture_rules_error {
   const char *field;
   unsigned long long value;
   const char *reason;
   HRESULT hr;
};

/* 记一次拒绝。err 可以为空：只需要判定、不写日志的调用方传空。 */
static inline void
d3d12_texture_rules_reject(struct d3d12_texture_rules_error *err,
                           const char *field, unsigned long long value,
                           const char *reason, HRESULT hr)
{
   if (err != NULL) {
      err->field = field;
      err->value = value;
      err->reason = reason;
      err->hr = hr;
   }
}

/* 完整 mip 链的级数：floor(log2(最宽一边)) + 1，各边都取 1 时是 1。调用前
 * 先经校验（各边至少 1）；有参数为 0 时也按 1 级回答，不算失败。 */
static inline unsigned
d3d12_texture_rules_full_mip_count(uint64_t width, unsigned height,
                                   unsigned depth)
{
   uint64_t largest = width;
   unsigned bits = 0;

   if ((uint64_t)height > largest)
      largest = height;
   if ((uint64_t)depth > largest)
      largest = depth;
   while ((largest >> bits) > 1)
      bits++;
   return bits + 1;
}

/* 纹理描述解析后的 mip 级数：MipLevels 为 0 按完整链解析，三维的深度参与完整
 * 链的最宽一边；其余回答 MipLevels 原值。纹理的各个规则头与纹理对象都经这一个
 * 函数解析，不各写一份。 */
static inline unsigned
d3d12_texture_rules_mip_levels(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   unsigned depth = desc->ResourceType == D3D12DDI_RT_TEXTURE3D
                       ? desc->DepthOrArraySize
                       : 1;

   if (desc->MipLevels != 0)
      return desc->MipLevels;
   return d3d12_texture_rules_full_mip_count(desc->Width, desc->Height, depth);
}

/* 纹理的数组层数：三维纹理没有数组层，按 1 回答；其余回答 DepthOrArraySize
 * （模块文档 texture-resources/design.md 的"子资源个数"）。 */
static inline unsigned
d3d12_texture_rules_layer_count(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   if (desc->ResourceType == D3D12DDI_RT_TEXTURE3D)
      return 1;
   return desc->DepthOrArraySize;
}

/* 视频格式（NV12、P010、YUY2、AYUV）的描述限制。四种格式按视频线性路线建
 * （d3d12_layout_rules_video_params）：两平面的 NV12 与 P010 建成两平面图像
 * （PanVK 的多平面格式只收一种形状，D3D12 一侧也只用到这一种），单平面打包的
 * YUY2 与 AYUV 建成单平面图像——图像取平面 0 的取样别名，pipe 格式与宽取公共层
 * 平面 0 的 view_format 与宽除数（两种都是 R8G8B8A8_UNORM，YUY2 的宽是像素宽的
 * 一半，AYUV 不变）。共同的形状限制：二维、1 级 mip、单采样、宽高按子采样核
 * 偶数、Layout 为 UNDEFINED 或 ROW_MAJOR、不带深度模板位。收下返回 1；拒绝返回 0，
 * 并（err 非空时）写出字段、原值、原因与 HRESULT。某项不成立时写第一次即返回，
 * 次序固定：
 *   ResourceType、MipLevels、SampleDesc.Count、Width、Height、Layout、Flags。
 * MipLevels 为 0 按完整链解析后再判（1920×1080 的完整链是 11 级）。
 * ALLOW_RENDER_TARGET 与 ALLOW_UNORDERED_ACCESS 收下：视图能不能当渲染目标或
 * UAV 按 vfmtFindView 的 rtv、uav 两列回答，建图像时带 MUTABLE_FORMAT 与
 * EXTENDED_USAGE，用途由视图格式满足。
 * 宽高的偶数约束取 vfmtCheckSize，按子采样分三档：4:2:0（NV12、P010）宽与高都
 * 核（色度平面半宽半高），4:2:2（YUY2）只核宽（打包平面一个纹素是一对像素），
 * 4:4:4（AYUV）不核；与拷贝框拆分、建资源尺寸约束同一口径。
 *
 * Layout 收"未指定"与行主序两种。运行时给视频纹理交行主序：NV12 开发板实测
 * 收到 Layout=1（即 D3D12DDI_TL_ROW_MAJOR），P010 按同一路径推断，开发板上未观测
 * 到（第一张纹理被拒后设备已移除）。视频格式的每个平面是一个子资源、按行排列，
 * 运行时按平面逐行给出拷贝足迹，行主序与这份布局一致。两种 64 KiB 平铺与设备自选
 * 布局不收：平面内的排法不按行排列，与视频单元按行读写的布局不符。
 * 行主序布局指针（pRowMajorLayout）只有一个平面的行距与片距，表达不了两个平面，
 * 本驱动不按它建；描述带指针时由 d3d12_layout_rules_row_major_valid 按行主序规则
 * 拒绝。 */
static inline int
d3d12_texture_rules_video_planar_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   struct d3d12_texture_rules_error *err)
{
   const struct VfmtInfo *info = vfmtGetInfo((uint32_t)desc->Format);
   unsigned mips, flags;

   if (info == NULL)
      return 1;

   if (desc->ResourceType != D3D12DDI_RT_TEXTURE2D) {
      d3d12_texture_rules_reject(err, "ResourceType", desc->ResourceType,
                                 "a video texture is 2D",
                                 E_INVALIDARG);
      return 0;
   }

   mips = d3d12_texture_rules_mip_levels(desc);
   if (mips != 1) {
      d3d12_texture_rules_reject(err, "MipLevels", desc->MipLevels,
                                 "a video texture has 1 mip level "
                                 "(0 means the full chain)",
                                 E_INVALIDARG);
      return 0;
   }

   if (desc->SampleDesc.Count != 1) {
      d3d12_texture_rules_reject(err, "SampleDesc.Count",
                                 desc->SampleDesc.Count,
                                 "a video texture is single-sampled",
                                 E_INVALIDARG);
      return 0;
   }

   switch (vfmtCheckSize(info, (uint32_t)desc->Width, desc->Height)) {
   case VFMT_SIZE_ODD_WIDTH:
      d3d12_texture_rules_reject(err, "Width", desc->Width,
                                 "is odd: a video format has an even "
                                 "width",
                                 E_INVALIDARG);
      return 0;
   case VFMT_SIZE_ODD_HEIGHT:
      d3d12_texture_rules_reject(err, "Height", desc->Height,
                                 "is odd: a video format has an even "
                                 "height",
                                 E_INVALIDARG);
      return 0;
   default:
      break;
   }

   /* Layout：未指定与行主序收下，其余（两种 64 KiB 平铺、设备自选布局与未知取值）
    * 写原值拒绝。判别依据见上文（运行时给行主序，平面按行排列）。建立入口的通用
    * Layout 一段先于本函数执行，平铺与设备自选两种取值在那里已按原值拒绝；本支对
    * 直接调用本函数的调用方仍是同一条规则。 */
   switch ((unsigned)desc->Layout) {
   case D3D12DDI_TL_UNDEFINED:
   case D3D12DDI_TL_ROW_MAJOR:
      break;
   default:
      d3d12_texture_rules_reject(
         err, "Layout", desc->Layout,
         "is not UNDEFINED or ROW_MAJOR: a video texture is row-major "
         "(its layout is fixed by the driver)",
         E_INVALIDARG);
      return 0;
   }

   flags = (unsigned)desc->Flags;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "a video texture has no depth-stencil "
                                 "flag",
                                 E_INVALIDARG);
      return 0;
   }

   return 1;
}

/* 三维查找表的边长：D3D12_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION 的四个取值各对应
 * 一条边的项数 17、33、45、65（d3d12video.h 的查找表）。带 VIDEO_PROCESS_3DLUT_ONLY 的资源取其中之一，
 * 其余取值拒绝。 */
static inline bool
d3d12_texture_rules_lut3d_side_valid(uint64_t side)
{
   switch (side) {
   case 17:
   case 33:
   case 45:
   case 65:
      return true;
   default:
      return false;
   }
}

/* 纹理描述的校验。收下返回 1；拒绝返回 0，并（err 非空时）写出第一个不合格的
 * 字段、它的原值、原因与返回的 HRESULT。校验次序固定：ResourceType、Width、
 * Height、DepthOrArraySize、MipLevels、Layout、Flags（已知位）、采样器反馈图
 * （见下）、各标志的用途与组合、CreateAtVirtualAddress（design.md"校验"）。
 * 采样器反馈图在已知位之后、其余标志之前整份交给
 * d3d12_feedback_desc_valid，收下后仍按其余标志的组合核对（跨适配器等归属
 * 别的模块的位照旧拒绝）。剩下的标志段内逐项判各标志的用途与组合；两个
 * 查找表标志的维度（1DLUT_ONLY 要 TEXTURE1D，3DLUT_ONLY 要三边相等的
 * TEXTURE3D）也在这一段核对。视频平面格式另在格式与标志的校验之后、深度模板
 * 标志的组合之前按 d3d12_texture_rules_video_planar_valid 核对形状与两个标志位。
 *
 * 校验不核的字段：Format 与格式能力在建资源入口按 formats/ 的能力查询核对
 * （两种采样器反馈格式不走普通格式核对，它们的图像按 R32G32_UINT 建）；SampleDesc
 * 的采样数与质量按 msaa/ 的多重采样规则核对（采样器反馈图在 feedback 规则里已核
 * 单采样）；NumCastableFormats 与 pCastableFormats 换成建图像参数（layouts/ 的
 * 规则）；pRowMajorLayout 按行主序规则约束行距与片距（texture-cpu-access/ 的
 * 规则）；SamplerFeedbackMipRegion 只在采样器反馈图一支核对；InitialBarrierLayout
 * 不参与校验，取值由调用方记一行（与缓冲同一口径）。
 */
static inline int
d3d12_texture_rules_desc_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   struct d3d12_texture_rules_error *err)
{
   unsigned flags, type, limit;
   unsigned depth, mips_full;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }

   type = (unsigned)desc->ResourceType;
   if (type != D3D12DDI_RT_TEXTURE1D && type != D3D12DDI_RT_TEXTURE2D &&
       type != D3D12DDI_RT_TEXTURE3D) {
      d3d12_texture_rules_reject(err, "ResourceType", type,
                                 "is not a texture type", E_INVALIDARG);
      return 0;
   }

   /* 维度上限按 D3D12 的常量，不取 PanVK 报的 16383 与 512；一维与二维的
    * 上限相同。运行时应先拒绝超限描述 [推断]，驱动仍按原样核对。 */
   limit = type == D3D12DDI_RT_TEXTURE3D ? D3D12_TEXTURE_MAX_DIMENSION_3D
                                         : D3D12_TEXTURE_MAX_DIMENSION_2D;
   if (desc->Width < 1 || desc->Width > limit) {
      d3d12_texture_rules_reject(err, "Width", desc->Width,
                                 type == D3D12DDI_RT_TEXTURE3D
                                    ? "is not in 1..2048"
                                    : "is not in 1..16384",
                                 E_INVALIDARG);
      return 0;
   }

   if (type == D3D12DDI_RT_TEXTURE1D) {
      if (desc->Height != 1) {
         d3d12_texture_rules_reject(err, "Height", desc->Height, "is not 1",
                                    E_INVALIDARG);
         return 0;
      }
   } else if (desc->Height < 1 || desc->Height > limit) {
      d3d12_texture_rules_reject(err, "Height", desc->Height,
                                 type == D3D12DDI_RT_TEXTURE3D
                                    ? "is not in 1..2048"
                                    : "is not in 1..16384",
                                 E_INVALIDARG);
      return 0;
   }

   /* DepthOrArraySize 对三维是深度，对一维与二维是数组层数，上限相同。 */
   if (desc->DepthOrArraySize < 1 ||
       desc->DepthOrArraySize > D3D12_TEXTURE_MAX_ARRAY_SIZE) {
      d3d12_texture_rules_reject(err, "DepthOrArraySize",
                                 desc->DepthOrArraySize,
                                 type == D3D12DDI_RT_TEXTURE3D
                                    ? "depth is not in 1..2048"
                                    : "array size is not in 1..2048",
                                 E_INVALIDARG);
      return 0;
   }

   /* MipLevels 为 0 按完整链收下；给出的级数超过完整链时拒绝。完整链对
    * 16384 的二维是 15 级，对 2048 的三维是 12 级，不超头文件的
    * D3D12_REQ_MIP_LEVELS。 */
   depth = type == D3D12DDI_RT_TEXTURE3D ? desc->DepthOrArraySize : 1;
   mips_full = d3d12_texture_rules_full_mip_count(desc->Width, desc->Height,
                                                  depth);
   if (desc->MipLevels > mips_full) {
      d3d12_texture_rules_reject(err, "MipLevels", desc->MipLevels,
                                 "exceeds the full mip chain", E_INVALIDARG);
      return 0;
   }

   /* 布局收 UNDEFINED 与 ROW_MAJOR。两种 64 KiB 标准交错与设备相关交错
    * 都不支持（Supports64KStandardSwizzle 回假）。 */
   switch ((unsigned)desc->Layout) {
   case D3D12DDI_TL_UNDEFINED:
   case D3D12DDI_TL_ROW_MAJOR:
      break;
   case D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE:
   case D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE:
      d3d12_texture_rules_reject(err, "Layout", desc->Layout,
                                 "is a 64 KiB tile swizzle layout",
                                 E_INVALIDARG);
      return 0;
   case D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0:
      d3d12_texture_rules_reject(err, "Layout", desc->Layout,
                                 "is a device-dependent swizzle layout",
                                 E_INVALIDARG);
      return 0;
   default:
      d3d12_texture_rules_reject(err, "Layout", desc->Layout,
                                 "is not UNDEFINED or ROW_MAJOR",
                                 E_INVALIDARG);
      return 0;
   }

   flags = (unsigned)desc->Flags;
   if ((flags & ~D3D12_TEXTURE_FLAGS_KNOWN) != 0) {
      d3d12_texture_rules_reject(err, "Flags", flags, "has unknown bits",
                                 E_INVALIDARG);
      return 0;
   }

   /* 采样器反馈图：格式是两种不透明格式之一，或普通格式误带了
    * SAMPLER_FEEDBACK 位。反馈图按格式识别，SAMPLER_FEEDBACK 位带不带都收
    * （运行时可以不给，见 d3d12_feedback_desc_valid）。整份描述交给纯规则头
    * 核对格式、采样数、布局、资源标志与 mip 区域；普通格式带这一位在它那里按
    * Format 拒绝，不落入下面的普通纹理路径。收下之后仍走其余标志的组合核对
    * （跨适配器等别的模块的位照旧拒绝）；运行时给反馈图交下的
    * SIMULTANEOUS_ACCESS 与 SHADER_RESOURCE 在下面的组合里只与深度模板、两个
    * 视频只供参考位相斥；不带这三位的反馈图因此收下这两位。两种不透明格式只
    * 在这一支核对，建资源入口按反馈图的用途建 R32G32_UINT 图像，不按普通纹理
    * 的格式能力核对。 */
   if (d3d12_feedback_is_format(desc->Format) ||
       (flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK) != 0) {
      struct d3d12_feedback_rules_error feedback_err;

      if (!d3d12_feedback_desc_valid(desc, &feedback_err)) {
         d3d12_texture_rules_reject(err, feedback_err.field, feedback_err.value,
                                    feedback_err.reason, feedback_err.hr);
         return 0;
      }
   }

   /* 跨适配器、视频、受保护内容与加速结构位写原因拒绝，原因串写出归属；这些
    * 资源的路径属于别的模块，本驱动不收。跨适配器纹理单独写原因：跨适配器共享
    * 只收行主序二维纹理
    * [参考: ext-src/ms-win32-direct3d12/desktop-src/direct3d12/shared-heaps.md:44-46]，
    * 而本驱动的 1000 回答把 SupportsRowMajorTexture 报假（内核驱动不报
    * CrossAdapterResourceTexture，理由见 d3d12_caps.c 的 caps_texture_layout），
    * 运行时只把这类纹理交给报告了这一位的驱动。带 CROSS_ADAPTER 的缓冲由
    * d3d12_resource_rules.h 收下，按共享堆上的普通缓冲处理。 */
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER) != 0) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "needs SupportsRowMajorTexture, which this "
                                 "driver does not report: the runtime only hands "
                                 "cross-adapter textures to a driver that reports "
                                 "it",
                                 E_INVALIDARG);
      return 0;
   }
   /* 两个只供参考标志：解码只供参考收 NV12 与 P010（布局与普通视频纹理相同），
    * 编码只供参考只收 NV12（编码只收 NV12 输入）。两者都不收渲染目标、UAV 与
    * SIMULTANEOUS_ACCESS：这类资源只用于视频命令，建视图与渲染用途由运行时拦下。
    * 一张纹理不能同时是解码参考帧与编码重建帧。 */
   if ((flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY) !=
       0) {
      if ((flags &
           (unsigned)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) !=
          0) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "combines the video decode and the video encode reference-only "
            "flags",
            E_INVALIDARG);
         return 0;
      }
      if (desc->Format != DXGI_FORMAT_NV12 && desc->Format != DXGI_FORMAT_P010) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "the video decode reference-only flag is only supported on NV12 "
            "and P010",
            E_INVALIDARG);
         return 0;
      }
      if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) != 0) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "a video decode reference-only texture has no ALLOW_RENDER_TARGET "
            "flag",
            E_INVALIDARG);
         return 0;
      }
      if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) !=
          0) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "a video decode reference-only texture has no "
            "ALLOW_UNORDERED_ACCESS flag",
            E_INVALIDARG);
         return 0;
      }
      if ((flags &
           (unsigned)D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS) != 0) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "a video decode reference-only texture has no "
            "SIMULTANEOUS_ACCESS flag",
            E_INVALIDARG);
         return 0;
      }
   }
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION) !=
       0) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "content-protected resources are not supported",
                                 E_INVALIDARG);
      return 0;
   }
   if (flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) {
      /* 编码只供参考（重建帧）只收 NV12：编码只收 NV12 输入，重建帧与输入帧同一
       * 格式。三个附加标志与解码只供参考同样不收；解码与编码两个标志的组合在
       * 上面解码一段已经拒绝。 */
      if (desc->Format != DXGI_FORMAT_NV12) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "the video encode reference-only flag is only supported on NV12",
            E_INVALIDARG);
         return 0;
      }
      if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) != 0) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "a video encode reference-only texture has no ALLOW_RENDER_TARGET "
            "flag",
            E_INVALIDARG);
         return 0;
      }
      if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) !=
          0) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "a video encode reference-only texture has no "
            "ALLOW_UNORDERED_ACCESS flag",
            E_INVALIDARG);
         return 0;
      }
      if ((flags &
           (unsigned)D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS) != 0) {
         d3d12_texture_rules_reject(
            err, "Flags", flags,
            "a video encode reference-only texture has no "
            "SIMULTANEOUS_ACCESS flag",
            E_INVALIDARG);
         return 0;
      }
   }
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE) !=
       0) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "raytracing acceleration structures are not supported",
                                 E_INVALIDARG);
      return 0;
   }

   /* 两个查找表资源标志（d3d12video.h 的查找表）：一维表是 TEXTURE1D，
    * 三维表是 TEXTURE3D 且三边相等、边长取 17、33、45、65 之一。本驱动不为这两个
    * 标志选特别的布局，按普通纹理建，大小与子资源个数照普通纹理算。一维表的宽度
    * （Native1DLUTSize）与两张表的格式由每帧的查找表参数核对，不在这里判。
    * 维度不成立时字段写 Dimension，它是运行时的描述字段名；DDI 结构里这一项叫
    * ResourceType，取值随字段写出。两个标志同时给时没有一种维度同时满足：一维表
    * 一支先判，三维表一支后判。 */
   if ((flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY) != 0 &&
       type != D3D12DDI_RT_TEXTURE1D) {
      d3d12_texture_rules_reject(err, "Dimension", type,
                                 "is not a 1D texture: the "
                                 "VIDEO_PROCESS_1DLUT_ONLY flag needs a 1D "
                                 "texture",
                                 E_INVALIDARG);
      return 0;
   }
   if ((flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY) != 0) {
      if (type != D3D12DDI_RT_TEXTURE3D) {
         d3d12_texture_rules_reject(err, "Dimension", type,
                                    "is not a 3D texture: the "
                                    "VIDEO_PROCESS_3DLUT_ONLY flag needs a 3D "
                                    "texture",
                                    E_INVALIDARG);
         return 0;
      }
      if (desc->Width != desc->Height ||
          desc->Width != desc->DepthOrArraySize) {
         d3d12_texture_rules_reject(err, "Width", desc->Width,
                                    "is not the cube side: the "
                                    "VIDEO_PROCESS_3DLUT_ONLY flag needs equal "
                                    "width, height and depth",
                                    E_INVALIDARG);
         return 0;
      }
      if (!d3d12_texture_rules_lut3d_side_valid(desc->Width)) {
         d3d12_texture_rules_reject(err, "Width", desc->Width,
                                    "is not 17, 33, 45 or 65: the "
                                    "VIDEO_PROCESS_3DLUT_ONLY flag needs one "
                                    "of the 3DLUT cube sizes",
                                    E_INVALIDARG);
         return 0;
      }
   }

   /* 视频格式（NV12、P010、YUY2、AYUV）的形状限制：放在格式与标志的校验之后、
    * 深度模板标志的组合之前。带深度模板位的视频纹理在这一步就按"没有深度模板位"
    * 拒绝，不必等下面的组合判定。 */
   if (!d3d12_texture_rules_video_planar_valid(desc, err))
      return 0;

   /* 深度模板不与渲染目标、UAV、SIMULTANEOUS_ACCESS 同用；带深度模板位
    * 的资源也不许是三维。 */
   if ((flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                           D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) ==
       (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                  D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "combines ALLOW_RENDER_TARGET and "
                                 "ALLOW_DEPTH_STENCIL",
                                 E_INVALIDARG);
      return 0;
   }
   if ((flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
                           D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)) ==
       (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
                  D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)) {
      /* 规范原文：Resources that enable unordered access cannot also allow
       * creation of depth stencil views（HLSL_SM_6_7_Advanced_Texture_Ops.md
       * 的"Writable MSAA Textures"）。 */
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "combines ALLOW_DEPTH_STENCIL and "
                                 "ALLOW_UNORDERED_ACCESS: resources that enable "
                                 "unordered access cannot also allow creation of "
                                 "depth stencil views",
                                 E_INVALIDARG);
      return 0;
   }
   if ((flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
                           D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS)) ==
       (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
                  D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS)) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "combines ALLOW_DEPTH_STENCIL and "
                                 "SIMULTANEOUS_ACCESS",
                                 E_INVALIDARG);
      return 0;
   }
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0 &&
       type == D3D12DDI_RT_TEXTURE3D) {
      d3d12_texture_rules_reject(err, "ResourceType", type,
                                 "with ALLOW_DEPTH_STENCIL is not supported",
                                 E_INVALIDARG);
      return 0;
   }

   /* 纹理不能按给定地址建：只有堆与缓冲可以在给定的 GPU 虚拟地址上建
    * [SDK: um/d3d12umddi.h]（资源描述的 CreateAtVirtualAddress）、
    * [参考: ext-src/DirectX-Specs/d3d/RecreateAtGpuva-public.md:44]。缓冲一支的
    * 判定在 d3d12_resource_rules.h。 */
   if (desc->CreateAtVirtualAddress != 0) {
      d3d12_texture_rules_reject(
         err, "CreateAtVirtualAddress", desc->CreateAtVirtualAddress,
         "is not 0 (only heaps and buffers can be created at a given GPU "
         "virtual address)",
         E_INVALIDARG);
      return 0;
   }

   return 1;
}

/* 多重采样的采样数掩码位：取值与 VkSampleCountFlags 相等，位值就是采样数本身
 * （formats/design.md 的"能力来源"）。掩码是资源格式的格式能力回答，只对
 * 渲染目标与深度模板格式含 4 以上的位。 */
#define D3D12_TEXTURE_SAMPLE_COUNT_1 0x1u
#define D3D12_TEXTURE_SAMPLE_COUNT_2 0x2u
#define D3D12_TEXTURE_SAMPLE_COUNT_4 0x4u
#define D3D12_TEXTURE_SAMPLE_COUNT_8 0x8u
#define D3D12_TEXTURE_SAMPLE_COUNT_16 0x10u

/* 采样数的上限：D3D12 只定义 1、2、4、8、16 五个采样档，大于 16 的取值
 * （32、33 一类）一律拒绝。 */
#define D3D12_TEXTURE_SAMPLE_COUNT_MAX 16u

/* 质量档的三个取值：0 是缺省档，0xFFFFFFFF 是标准样式，0xFFFFFFFE 是中心
 * 样式。后两个取值与 `D3D11_STANDARD_MULTISAMPLE_PATTERN` 和
 * `D3D11_CENTER_MULTISAMPLE_PATTERN` 相同（d3d12.h 不另给名字）
 * [SDK: um/d3d11.h]。0 表示由驱动选样式，本驱动按标准样式。 */
#define D3D12_TEXTURE_SAMPLE_QUALITY_DEFAULT 0u
#define D3D12_TEXTURE_SAMPLE_QUALITY_STANDARD 0xFFFFFFFFu
#define D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED 0xFFFFFFFEu

/* 采样样式的两类：标准样式与中心样式。纹理对象记下质量档，后续模块
 * （渲染通道的采样位置）按这个归类取值。 */
#define D3D12_TEXTURE_SAMPLE_STYLE_STANDARD 0u
#define D3D12_TEXTURE_SAMPLE_STYLE_CENTERED 1u

/* 质量档归到采样样式：0xFFFFFFFE 是中心样式，0 与 0xFFFFFFFF 是标准样式。
 * 其余取值由 sample_desc_valid 拒绝，本函数对它们也按标准样式回答。 */
static inline unsigned
d3d12_texture_rules_sample_style(unsigned quality)
{
   return quality == D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED
             ? D3D12_TEXTURE_SAMPLE_STYLE_CENTERED
             : D3D12_TEXTURE_SAMPLE_STYLE_STANDARD;
}

/* SampleDesc 的校验（msaa/ 的规则）。与 d3d12_texture_rules_desc_valid 分开：
 * 多重采样要看资源格式的采样数掩码，掩码由调用方经格式能力查询取得
 * （`format_features` 的回答，sample_counts）。收下返回 1；拒绝返回 0，并
 * （err 非空时）写出第一个不合格的字段、它的原值、原因与 HRESULT。
 *
 * 规则：
 *   - 采样数为 1 时与格式无关，只核质量档；
 *   - 采样数大于 1 时只允许二维（可带数组层），MipLevels 解析成级数后必须
 *     为 1（为 0 按完整链），采样数在给入的掩码里；
 *   - 质量档收 0、0xFFFFFFFF 与 0xFFFFFFFE，其余拒绝。
 *
 * 掩码不含 2 采样时按拒绝写原因：PanVK 从 v12 起才回答 2 采样，v10 的掩码
 * 只有 1、4、8、16（formats/design.md 的"能力来源"）。采样数 0、不是 2 的
 * 幂、大于 16 与掩码里没有的取值同样拒绝，原因串写出掩码的回答不足以建图
 * 像，运行时应先按质量查询拒绝这类描述 [推断]。
 */
static inline int
d3d12_texture_rules_sample_desc_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc, unsigned sample_counts,
   struct d3d12_texture_rules_error *err)
{
   unsigned count, quality, mips;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   count = desc->SampleDesc.Count;
   quality = desc->SampleDesc.Quality;

   if (count != 1) {
      if (desc->ResourceType != D3D12DDI_RT_TEXTURE2D) {
         d3d12_texture_rules_reject(err, "SampleDesc.Count", count,
                                    "a multisampled texture is 2D",
                                    E_INVALIDARG);
         return 0;
      }
      mips = d3d12_texture_rules_mip_levels(desc);
      if (mips != 1) {
         d3d12_texture_rules_reject(err, "MipLevels", desc->MipLevels,
                                    "a multisampled texture has 1 mip level "
                                    "(0 means the full chain)",
                                    E_INVALIDARG);
         return 0;
      }
      if (count == 0 || (count & (count - 1)) != 0 ||
          count > D3D12_TEXTURE_SAMPLE_COUNT_MAX ||
          (sample_counts & count) == 0) {
         d3d12_texture_rules_reject(err, "SampleDesc.Count", count,
                                    "is not in the format's sample-count mask",
                                    E_INVALIDARG);
         return 0;
      }
   }

   if (quality != D3D12_TEXTURE_SAMPLE_QUALITY_DEFAULT &&
       quality != D3D12_TEXTURE_SAMPLE_QUALITY_STANDARD &&
       quality != D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED) {
      d3d12_texture_rules_reject(err, "SampleDesc.Quality", quality,
                                 "is not 0, 0xffffffff (standard) or "
                                 "0xfffffffe (centered)",
                                 E_INVALIDARG);
      return 0;
   }

   return 1;
}

/* 子资源个数：mip 级数 × 数组层 × 平面，按 64 位算，不截断。MipLevels 为 0
 * 按完整链；三维的层数为 1；平面数按 d3d12_format_plane_count 回答（两个带
 * 模板的深度族为 2，平面视频格式为 0）。调用前先经校验；未校验的取值也按
 * 64 位计算，供单测核对溢出。 */
static inline uint64_t
d3d12_texture_rules_subresource_count(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   unsigned mips, layers;

   layers = d3d12_texture_rules_layer_count(desc);
   mips = d3d12_texture_rules_mip_levels(desc);
   return (uint64_t)mips * layers * d3d12_format_plane_count(desc->Format);
}

/* 资源代表的块：一个块的字节数与块的像素宽高。字节数取 0 表示没有资源
 * 格式（或平面视频格式），mip0 字节数按 0 回答。
 *
 * 取法与 d3d12_format.c 的资源代表一致：
 *   - 四个深度 DXGI 格式仅当带深度模板标志时回答深度代表的字节数，不带
 *     标志没有资源格式；
 *   - 压缩族（BC1～BC7，含 TYPELESS 变体）块宽高 4×4；BC1 与 BC4 一个块
 *     8 字节，BC2、BC3、BC5、BC6H 与 BC7 一个块 16 字节（即元素字节数表中
 *     各 BC 取值的字节数）；
 *   - 两个带模板的深度族的其余取值按代表回答：R24G8 族 4 字节、R32G8X24
 *     族 8 字节，与标志无关（两族只有深度代表）；
 *   - B8G8R8X8 三个取值按同名代表的 4 字节回答（元素字节数表没有它们）；
 *   - 视频格式按公共层 VideoFormat.h 的平面描述回答：单平面打包格式（YUY2、
 *     AYUV）建成的图像是平面 0 的 R8G8B8A8_UNORM 取样别名，一个纹素占平面 0
 *     的 bytes_per_pixel（4 字节）。当按元素字节数表回答 AYUV 时，PIPE_FORMAT_AYUV
 *     的占位描述块位数为 8，会返回 1 字节，使纹理拷贝把 256 字节行距换算成
 *     256 个 4 字节纹素（每行跨 4 行）。因此，视频格式统一从公共层取平面 0 的
 *     纹素字节数，两平面格式（NV12、P010）返回 0；
 *   - 其余取值按族内最大的元素字节数（族内位布局相同，覆盖 TYPELESS 取 0
 *     的项）；不在任何族里时按取值本身的元素字节数。
 */
struct d3d12_texture_rules_block {
   unsigned bytes;
   unsigned width;
   unsigned height;
};

static inline void
d3d12_texture_rules_block_geometry(DXGI_FORMAT format, bool depth_stencil,
                                   struct d3d12_texture_rules_block *out)
{
   const struct VfmtInfo *vinfo;
   struct d3d12_format_family_info family;
   unsigned i, bytes;

   out->width = 1;
   out->height = 1;
   out->bytes = 0;

   if (d3d12_format_plane_count(format) == 0)
      return;

   vinfo = vfmtGetInfo((uint32_t)format);
   if (vinfo != NULL) {
      if (vinfo->num_planes == 1u)
         out->bytes = vinfo->planes[0].bytes_per_pixel;
      return;
   }

   /* 深度 DXGI 格式先于族回答：四个取值在两个带模板的族里，不带标志时
    * 没有资源格式，不能按族回答。 */
   switch (format) {
   case DXGI_FORMAT_D16_UNORM:
      out->bytes = depth_stencil ? 2 : 0;
      return;
   case DXGI_FORMAT_D32_FLOAT:
      out->bytes = depth_stencil ? 4 : 0;
      return;
   case DXGI_FORMAT_D24_UNORM_S8_UINT:
      out->bytes = depth_stencil ? 4 : 0;
      return;
   case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      out->bytes = depth_stencil ? 8 : 0;
      return;
   default:
      break;
   }

   d3d12_format_family(format, &family);
   switch (family.id) {
   case D3D12_FORMAT_FAMILY_BC1:
   case D3D12_FORMAT_FAMILY_BC4:
      out->width = 4;
      out->height = 4;
      out->bytes = 8;
      return;
   case D3D12_FORMAT_FAMILY_BC2:
   case D3D12_FORMAT_FAMILY_BC3:
   case D3D12_FORMAT_FAMILY_BC5:
   case D3D12_FORMAT_FAMILY_BC6H:
   case D3D12_FORMAT_FAMILY_BC7:
      out->width = 4;
      out->height = 4;
      out->bytes = 16;
      return;
   case D3D12_FORMAT_FAMILY_R24G8:
      out->bytes = 4;
      return;
   case D3D12_FORMAT_FAMILY_R32G8X24:
      out->bytes = 8;
      return;
   default:
      break;
   }

   switch (format) {
   case DXGI_FORMAT_B8G8R8X8_TYPELESS:
   case DXGI_FORMAT_B8G8R8X8_UNORM:
   case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
      out->bytes = 4;
      return;
   default:
      break;
   }

   /* 族内成员的位布局相同：取族内最大的元素字节数（TYPELESS 成员的表项是
    * 0）。不在任何族里时按取值本身回答。 */
   bytes = 0;
   if (family.id != D3D12_FORMAT_FAMILY_NONE) {
      for (i = 0; i < family.member_count; i++) {
         unsigned member_bytes = d3d12_format_element_bytes(family.members[i]);

         if (member_bytes > bytes)
            bytes = member_bytes;
      }
   } else {
      bytes = d3d12_format_element_bytes(format);
   }
   out->bytes = bytes;
}

/* 最细一级 mip 的字节数：按资源代表把宽高整块向上取整后乘块字节。三维与
 * 数组不计入（slice 口径，与 vkd3d-proton 的估计相同）；平面视频格式与
 * 没有资源格式的取值回答 0。调用前先经校验（宽高在上限内）；带 RT 或 DS
 * 的纹理不做 4 KiB 小资源对齐，本函数的值对它们只作参考。 */
static inline uint64_t
d3d12_texture_rules_mip0_bytes(DXGI_FORMAT format, bool depth_stencil,
                               uint64_t width, unsigned height)
{
   struct d3d12_texture_rules_block block;
   uint64_t blocks_x, blocks_y;

   d3d12_texture_rules_block_geometry(format, depth_stencil, &block);
   if (block.bytes == 0)
      return 0;
   blocks_x = (width + block.width - 1) / block.width;
   blocks_y = ((uint64_t)height + block.height - 1) / block.height;
   return blocks_x * blocks_y * block.bytes;
}

/* 图像大小的核对：PanVK 一侧计算的字节数超过 32 位大小字段时收不下，返回 0
 * 并（err 非空时）写出字节数与 E_OUTOFMEMORY；收下返回 1。 */
static inline int
d3d12_texture_rules_size_in_bounds(uint64_t size,
                                   struct d3d12_texture_rules_error *err)
{
   if (size > D3D12_TEXTURE_MAX_SIZE) {
      d3d12_texture_rules_reject(err, "size", size,
                                 "exceeds the 32-bit texture size field",
                                 E_OUTOFMEMORY);
      return 0;
   }
   return 1;
}

#endif /* D3D12_TEXTURE_RULES_H */
