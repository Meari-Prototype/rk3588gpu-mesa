/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 光栅化描述翻成 Vulkan 光栅化状态的实现（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/rasterizer/）。
 *
 * 输入与输出的口径见 d3d12_rasterizer_vk.h。本文件只做校验与逐项映射：不写
 * 日志、不分配内存、不依赖设备。
 *
 * 映射规则来自 D3D12 的公开规范与 Vulkan 的同名字段，参照 vkd3d-proton 的同类
 * 翻译（只读规则，不照抄代码）。拒绝分两类：字段取值不在枚举的合法范围，以及
 * 本驱动缺少对应的能力。后者置 unsupported 为真，图形管线状态转成 E_NOTIMPL。
 *
 * 能力取自调用方给的 caps（内部逻辑设备启用的特性，d3d12_gfx_caps.h），不在这里
 * 写死。PanVK 的物理设备报告的一组（panvk_vX_physical_device.c）：
 *   - VK_KHR_line_rasterization，rectangularLines 与 bresenhamLines 为真，
 *     smoothLines 为假，stippled 三种全为假；
 *   - wideLines 为真，lineWidth 的上限是 7.9921875；
 *   - depthClamp 与 VK_EXT_depth_clip_enable：深度总是钳制到视口的深度范围
 *     （D3D11 功能规范：进入输出合并的深度 always clamped），裁剪由
 *     depthClipEnable 单独表达，与 vkd3d-proton 的 rs_depth_clip_info_from_d3d12
 *     相同；
 *   - fillModeNonSolid 只在 v10 且几何着色器开关打开时报告；
 *   - 不报 VK_EXT_conservative_rasterization。
 *
 * 文档：D12-PSO-RAST
 */

#include "d3d12_rasterizer_vk.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* D3D12 的四边形宽线是 1.4 像素宽，映射到 Vulkan 的矩形线并用 lineWidth 表达；
 * vkd3d-proton 同样取 1.4。其余线光栅化方式用 1 像素。 */
#define RASTER_WIDE_LINE_WIDTH 1.4f

/* 把原因写进 out->reason 并返回它的指针。unsupported 置假：组合不合法。 */
static const char *
raster_vk_fail(struct d3d12_vk_raster_state *out, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason, sizeof(out->reason), fmt, ap);
   va_end(ap);
   out->reason[sizeof(out->reason) - 1] = '\0';
   out->unsupported = false;
   return out->reason;
}

/* 把原因写进 out->reason 并返回它的指针。unsupported 置真：本驱动缺少能力，
 * 图形管线状态据此返回 E_NOTIMPL。 */
static const char *
raster_vk_reject_unsupported(struct d3d12_vk_raster_state *out,
                             const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason, sizeof(out->reason), fmt, ap);
   va_end(ap);
   out->reason[sizeof(out->reason) - 1] = '\0';
   out->unsupported = true;
   return out->reason;
}

/* D3D12_FILL_MODE 到 VkPolygonMode 的映射。表外取值返回假，由调用方写原因。 */
static bool
polygon_mode_from_d3d12(unsigned value, enum d3d12_vk_polygon_mode *out)
{
   switch (value) {
   case D3D12DDI_FILL_MODE_WIREFRAME:
      *out = D3D12_VK_POLYGON_MODE_LINE;
      return true;
   case D3D12DDI_FILL_MODE_SOLID:
      *out = D3D12_VK_POLYGON_MODE_FILL;
      return true;
   default:
      return false;
   }
}

/* D3D12_CULL_MODE 到 VkCullModeFlagBits 的映射。 */
static bool
cull_mode_from_d3d12(unsigned value, uint32_t *out)
{
   switch (value) {
   case D3D12DDI_CULL_MODE_NONE:
      *out = D3D12_VK_CULL_MODE_NONE;
      return true;
   case D3D12DDI_CULL_MODE_FRONT:
      *out = D3D12_VK_CULL_MODE_FRONT_BIT;
      return true;
   case D3D12DDI_CULL_MODE_BACK:
      *out = D3D12_VK_CULL_MODE_BACK_BIT;
      return true;
   default:
      return false;
   }
}

/* 线光栅化方式的映射。ALIASED 用驱动缺省的线光栅化，四边形窄线与宽线都用矩形
 * 线，宽线靠 lineWidth 表达。ALPHA_ANTIALIASED 要矩形平滑线，本驱动报
 * smoothLines=false，由调用方退回缺省线。 */
static bool
line_rasterization_from_d3d12(unsigned value,
                              enum d3d12_vk_line_rasterization_mode *mode,
                              float *width)
{
   switch (value) {
   case D3D12DDI_LINE_RASTERIZATION_MODE_ALIASED:
      *mode = D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT;
      *width = 1.0f;
      return true;
   case D3D12DDI_LINE_RASTERIZATION_MODE_QUADRILATERAL_NARROW:
      *mode = D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR;
      *width = 1.0f;
      return true;
   case D3D12DDI_LINE_RASTERIZATION_MODE_QUADRILATERAL_WIDE:
      *mode = D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR;
      *width = RASTER_WIDE_LINE_WIDTH;
      return true;
   case D3D12DDI_LINE_RASTERIZATION_MODE_ALPHA_ANTIALIASED:
      /* 见调用方：本驱动没有平滑线。 */
      return false;
   default:
      return false;
   }
}

const char *
d3d12_rasterizer_vk_translate(const D3D12DDI_RASTERIZER_DESC_0102 *desc,
                              float depth_bias_unit,
                              const struct d3d12_gfx_caps *caps,
                              struct d3d12_vk_raster_state *out)
{
   unsigned line_mode;

   if (out == NULL)
      return "rasterizer: the output structure is NULL";
   memset(out, 0, sizeof(*out));
   /* 丢弃光栅化与送光栅化的流号由图形管线状态按流输出的 RasterizedStream 填，
    * 本函数写完两个缺省值之后不再动它们。 */
   out->rasterizer_discard_enable = false;
   out->rasterization_stream = 0;
   out->conservative_rasterization_mode =
      D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_NONE;
   out->unsupported = false;
   if (desc == NULL)
      return raster_vk_fail(out, "rasterizer: the description is NULL");
   if (caps == NULL)
      return raster_vk_fail(out, "rasterizer: the graphics capabilities are NULL");

   /* 填充模式：D3D12 只有实心与线框两种。Vulkan 的线框模式要 fillModeNonSolid
    * 特性，本驱动只在 v10 且几何着色器开关打开时报，见模块文档。表外的取值按
    * vkd3d-proton 的 vk_polygon_mode_from_d3d12 取实心并记 note，不拒绝（拒绝会
    * 使运行时移除设备）[参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:3729-3741]。 */
   if (!polygon_mode_from_d3d12((unsigned)desc->FillMode,
                                &out->polygon_mode)) {
      out->polygon_mode = D3D12_VK_POLYGON_MODE_FILL;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: FillMode=%u is not WIREFRAME (2) or SOLID (3), "
               "SOLID is used",
               (unsigned)desc->FillMode);
   }
   /* 线框要 fillModeNonSolid：PanVK 用多边形模式的几何着色器画线框，只在 v10 且
    * 几何着色器开关打开时报告。没有启用时写原因拒绝，不画成实心。 */
   if (out->polygon_mode == D3D12_VK_POLYGON_MODE_LINE &&
       !caps->fill_mode_non_solid)
      return raster_vk_reject_unsupported(
         out,
         "rasterizer: FillMode=2 (WIREFRAME) needs the fillModeNonSolid "
         "feature; the internal device does not enable it (PanVK reports it "
         "only on v10 with the geometry shader switch RK_VK_GS on)");

   /* 剔除模式：三个单选值映射到零个或一个 Vulkan 位。表外的取值按 vkd3d-proton
    * 的 vk_cull_mode_from_d3d12 不剔除并记 note，不拒绝
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:3743-3757]。 */
   if (!cull_mode_from_d3d12((unsigned)desc->CullMode, &out->cull_mode)) {
      out->cull_mode = D3D12_VK_CULL_MODE_NONE;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: CullMode=%u is not NONE (1), FRONT (2) or BACK (3), "
               "NONE is used",
               (unsigned)desc->CullMode);
   }

   /* 正面朝向：D3D12 的 FrontCounterClockwise 为真表示逆时针为正面，与 Vulkan
    * 的 counterClockwise 同名。BOOL 按非 0 即真处理。 */
   out->front_face = desc->FrontCounterClockwise
      ? D3D12_VK_FRONT_FACE_COUNTER_CLOCKWISE
      : D3D12_VK_FRONT_FACE_CLOCKWISE;

   /* 深度：钳制恒开，裁剪取 DepthClipEnable（vkd3d-proton 的
    * rs_depth_clip_info_from_d3d12）。D3D 的深度在进入输出合并之前总是钳制到
    * 视口的 [MinDepth, MaxDepth]，包括像素着色器写出的深度；只开钳制而不挂深度
    * 裁剪结构时 Vulkan 把裁剪关掉，因此绘制一侧总是挂那个结构。 */
   out->depth_clip_enable = desc->DepthClipEnable != 0;
   out->depth_clamp_enable = true;
   out->depth_clip_state = true;
   /* 内部设备没有启用其中一项时退回能表达的写法并记一条：没有 depthClamp 时不钳制；
    * 没有 VK_EXT_depth_clip_enable 时不挂裁剪结构，用钳制的开关表达裁剪（钳制
    * 打开即不裁剪）。 */
   if (!caps->depth_clamp) {
      out->depth_clamp_enable = false;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: the internal device does not enable depthClamp, "
               "depth is not clamped");
   }
   if (!caps->depth_clip_enable) {
      out->depth_clip_state = false;
      out->depth_clamp_enable = caps->depth_clamp && !out->depth_clip_enable;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: the internal device does not enable depthClipEnable, "
               "DepthClipEnable=%u is expressed with depthClampEnable=%u",
               (unsigned)desc->DepthClipEnable,
               (unsigned)out->depth_clamp_enable);
   }

   /* 深度偏移三项原样交出，单位由深度偏移的表示与 DSV 格式决定（调用方经
    * d3d12_format_dsv 换算后传入）。D3D12 在 DepthBias 与 SlopeScaledDepthBias
    * 都为零时不做偏移，DepthBiasClamp 单独非零不开启偏移。 */
   out->depth_bias_constant_factor = desc->DepthBias;
   out->depth_bias_clamp = desc->DepthBiasClamp;
   out->depth_bias_slope_factor = desc->SlopeScaledDepthBias;
   out->depth_bias_enable =
      desc->DepthBias != 0.0f || desc->SlopeScaledDepthBias != 0.0f;

   out->depth_bias_unit = depth_bias_unit;

   /* 线光栅化方式：先查枚举范围，再按 vkd3d-proton 的 rs_line_info_from_d3d12
    * 映射。ALPHA_ANTIALIASED 要矩形平滑线，本驱动报 smoothLines=false：与
    * vkd3d-proton 一样退回缺省线并在 note 记一条，不拒绝（开发板实测建管线状态
    * 被拒时设备被移除）。挂不挂线光栅化结构取决于拓扑与填充模式，由图形管线
    * 状态填 line_rasterization_state。表外的取值与 vkd3d-proton 相同：switch 不
    * 命中，留在缺省线与 1 像素，记 note，不拒绝
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:3836-3866]。 */
   line_mode = (unsigned)desc->LineRasterizationMode;
   if (line_mode >
       (unsigned)D3D12DDI_LINE_RASTERIZATION_MODE_QUADRILATERAL_NARROW) {
      out->line_rasterization_mode = D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT;
      out->line_width = 1.0f;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: LineRasterizationMode=%u is not ALIASED (0), "
               "ALPHA_ANTIALIASED (1), QUADRILATERAL_WIDE (2) or "
               "QUADRILATERAL_NARROW (3), the default line rasterization is "
               "used",
               line_mode);
   } else if (line_mode ==
       (unsigned)D3D12DDI_LINE_RASTERIZATION_MODE_ALPHA_ANTIALIASED) {
      out->line_rasterization_mode = D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT;
      out->line_width = 1.0f;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: LineRasterizationMode=1 (ALPHA_ANTIALIASED) needs "
               "Vulkan smooth lines; this driver reports smoothLines=false, the "
               "default line rasterization is used");
   } else if (!line_rasterization_from_d3d12(line_mode,
                                             &out->line_rasterization_mode,
                                             &out->line_width)) {
      /* 范围已在上面查过，走不到这里；保留返回假的分支作防御。 */
      return raster_vk_fail(
         out, "rasterizer: LineRasterizationMode=%u cannot be translated",
         line_mode);
   }
   /* 矩形线要 rectangularLines，宽线要 wideLines；没有启用时按 vkd3d-proton 退回
    * 缺省线与 1 像素，记一条。 */
   if (out->line_rasterization_mode ==
          D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR &&
       !caps->rectangular_lines) {
      out->line_rasterization_mode = D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: LineRasterizationMode=%u needs rectangularLines; the "
               "internal device does not enable it, the default line "
               "rasterization is used",
               line_mode);
   }
   if (out->line_width != 1.0f && !caps->wide_lines) {
      out->line_width = 1.0f;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: LineRasterizationMode=%u needs wideLines; the "
               "internal device does not enable it, the line width is 1.0",
               line_mode);
   }
   out->line_rasterization_state = false;

   /* 强制采样数：D3D12 公开规范的五个取值原样交出。与采样描述、深度模板写入
    * 的组合规则由图形管线状态判定（d3d12_fsc_rules.h 的 d3d12_fsc_decide），
    * 有附件的管线绘制前把计划里的取值经后端表交进 PanVK 的命令缓冲，写进帧缓冲
    * 描述符的 force_samples、采样位置表与绘制描述符；没有附件时按无附件渲染的
    * 采样数走，不用这一项。其余取值按 vkd3d-proton 忽略
    * （它对任何非 0 的取值都只写一行忽略 [参考: ext-src/vkd3d-proton/libs/vkd3d/
    * state.c:3776-3777]）：按 0 交出并记 note，不拒绝。 */
   switch (desc->ForcedSampleCount) {
   case 0:
   case 1:
   case 4:
   case 8:
   case 16:
      out->forced_sample_count = desc->ForcedSampleCount;
      break;
   default:
      out->forced_sample_count = 0;
      snprintf(out->note, sizeof(out->note),
               "rasterizer: ForcedSampleCount=%u is not 0, 1, 4, 8 or 16, it "
               "is ignored",
               (unsigned)desc->ForcedSampleCount);
      break;
   }

   /* 保守光栅化：本驱动不报 VK_EXT_conservative_rasterization。取 ON 时拒绝，
    * 取 OFF 时不挂 Vulkan 的保守光栅化结构。 */
   if ((unsigned)desc->ConservativeRasterizationMode >
       (unsigned)D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE_ON)
      return raster_vk_fail(
         out,
         "rasterizer: ConservativeRasterizationMode=%u is not OFF (0) or "
         "ON (1)",
         (unsigned)desc->ConservativeRasterizationMode);
   if (desc->ConservativeRasterizationMode ==
       D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE_ON)
      return raster_vk_reject_unsupported(
         out,
         "rasterizer: ConservativeRasterizationMode=1 (ON) needs conservative "
         "rasterization; this driver does not report "
         "VK_EXT_conservative_rasterization");

   /* 剪刀：Vulkan 的剪刀测试总是开着，D3D12 的开关留给绘制段。 */
   out->scissor_enable = desc->ScissorEnable != 0;

   out->summary.fill_mode = (uint32_t)desc->FillMode;
   out->summary.cull_mode = (uint32_t)desc->CullMode;
   out->summary.front_counter_clockwise = desc->FrontCounterClockwise != 0;
   out->summary.depth_bias = desc->DepthBias;
   out->summary.depth_bias_clamp = desc->DepthBiasClamp;
   out->summary.slope_scaled_depth_bias = desc->SlopeScaledDepthBias;
   out->summary.line_rasterization_mode = line_mode;
   out->summary.forced_sample_count = desc->ForcedSampleCount;
   return NULL;
}
