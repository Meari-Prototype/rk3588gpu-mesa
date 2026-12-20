/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D11-TESS-TESS、D11-TESS-CHAIN、VK-GTS-TESS

/*
 * 一笔补丁绘制的计划与细分器参数换算（纯函数，gallium 驱动与 PanVK 共用一份）。
 *
 * 两个驱动都照 hk 的 hk_upload_tess_params（src/asahi/vulkan/hk_cmd_draw.c）排细分链的
 * 四块参数缓冲并填 poly_tess_params（src/poly/tessellator.h）每实例补丁数 = 顶点数 ÷
 * 每补丁控制点数（余数丢弃），补丁数 = 每实例补丁数 × 实例数；外壳输出缓冲每补丁一段
 * （步长按 4 字节字），坐标分配表与计数每补丁一个 u32，输出绘制参数一份五个字。这里
 * 只做计算与尺寸核对，不碰命令缓冲与批次，地址由调用方在分配之后填。
 *
 * 由 API 决定、两个驱动取值不同的只有两项，作为参数传进来：
 *  - 划分未指定时的缺省：Vulkan 照 hk 取偶分数；gallium 取整数，与 GLSL 的缺省
 *    equal_spacing 相同（D3D 的外壳必须声明划分，d3d10umd 来的着色器总有声明）
 *  - 域原点：Vulkan 的 VkPipelineTessellationDomainOriginStateCreateInfo 可以取
 *    LOWER_LEFT，D3D 与 GL 的 gallium 一侧恒为 UPPER_LEFT（传假）。
 *
 * 输出控制点数可以为 0：D3D11 允许外壳不输出控制点（功能规范
 * dcl_output_control_point_count {0..32}，"the Hull Shader can output 0 control points if
 * they are not needed"），此时外壳输出缓冲每补丁只有细分因子与补丁常量，poly 按
 * output_patch_size 为 0 算步长（poly/geometry.h 的 poly_tcs_out_stride）。拒不拒绝 0
 * 由调用方按自己的 API 定（Vulkan 一侧 0 表示管线里没有外壳着色器）。
 *
 * 所有乘法先按 64 位算，任何一块超过 32 位就让调用方丢弃这次绘制：poly_tess_params
 * 与命令里的字段都是 32 位，截断后各段会读到别的缓冲。核对次序固定：补丁数、坐标分配表
 * 与计数、外壳输出缓冲、四块总和；补丁数很大时坐标分配表先超，先报先分配的那一块。
 */

#ifndef PAN_TESS_DRAW_H
#define PAN_TESS_DRAW_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "compiler/shader_enums.h"
#include "poly/tessellator.h"

/* 尺寸核对的结论 */
enum pan_tess_size_status {
   PAN_TESS_SIZE_OK = 0,

   /* 补丁数 = 每实例补丁数 × 实例数超过 32 位 */
   PAN_TESS_SIZE_PATCHES,

   /* 坐标分配表或计数缓冲（每补丁一个 u32）的字节数超过 32 位 */
   PAN_TESS_SIZE_BUFFERS,

   /* 外壳输出缓冲的字节数超过 32 位 */
   PAN_TESS_SIZE_TCS_BUFFER,

   /* 四块的总字节数超过 32 位 */
   PAN_TESS_SIZE_TOTAL,
};

/* 一笔补丁绘制的补丁数与四块参数缓冲的字节数。status 不是 OK 时 fail_value 是出问题
 * 那一项的 64 位取值，其余字段为 0。补丁数为 0（顶点数不足一个补丁或实例数为 0）不是
 * 失败：各块按 0 个补丁算，由调用方判成合法的空绘制。 */
struct pan_tess_sizes {
   enum pan_tess_size_status status;
   uint64_t fail_value;

   uint32_t patches_per_instance;
   uint32_t nr_patches;

   /* 次序即在一段内存里排的次序：外壳输出、坐标分配表、计数、输出绘制参数 */
   uint32_t tcs_buffer_size;
   uint32_t coord_allocs_size;
   uint32_t counts_size;
   uint32_t out_draws_size;
   uint32_t total_size;
};

/* *acc = *acc * factor，超过 32 位时返回假（乘积仍写回，供调用方作失败取值）。调用前
 * *acc 必须不超过 32 位，两个 32 位因子的乘积放得进 64 位。 */
static inline bool
pan_tess_mul32(uint64_t *acc, uint64_t factor)
{
   *acc *= factor;
   return *acc <= UINT32_MAX;
}

/* 算 *out。input_patch_size 是每补丁控制点数，调用方先核它不为 0；tcs_stride_el 是
 * 每补丁在外壳输出缓冲里的步长（4 字节字，poly_tess_params::tcs_stride_el 的单位）。
 * 返回 out->status。 */
static inline enum pan_tess_size_status
pan_tess_draw_sizes(struct pan_tess_sizes *out, uint32_t vertex_count,
                    uint32_t instance_count, uint32_t input_patch_size,
                    uint32_t tcs_stride_el)
{
   memset(out, 0, sizeof(*out));

   const uint32_t per_instance =
      input_patch_size ? vertex_count / input_patch_size : 0;
   uint64_t nr_patches = per_instance;

   if (!pan_tess_mul32(&nr_patches, instance_count)) {
      out->status = PAN_TESS_SIZE_PATCHES;
      out->fail_value = nr_patches;
      return out->status;
   }

   uint64_t per_patch = nr_patches;

   if (!pan_tess_mul32(&per_patch, sizeof(uint32_t))) {
      out->status = PAN_TESS_SIZE_BUFFERS;
      out->fail_value = per_patch;
      return out->status;
   }

   uint64_t tcs = nr_patches;

   if (!pan_tess_mul32(&tcs, tcs_stride_el) ||
       !pan_tess_mul32(&tcs, sizeof(uint32_t))) {
      out->status = PAN_TESS_SIZE_TCS_BUFFER;
      out->fail_value = tcs;
      return out->status;
   }

   /* 一份 VkDrawIndexedIndirectCommand：索引数、实例数、首个索引、顶点偏移、首个
    * 实例。细分前缀和写前三个，后两个写 0。 */
   const uint32_t out_draws = 5 * sizeof(uint32_t);
   const uint64_t total = tcs + 2 * per_patch + out_draws;

   if (total > UINT32_MAX) {
      out->status = PAN_TESS_SIZE_TOTAL;
      out->fail_value = total;
      return out->status;
   }

   out->status = PAN_TESS_SIZE_OK;
   out->patches_per_instance = per_instance;
   out->nr_patches = (uint32_t)nr_patches;
   out->tcs_buffer_size = (uint32_t)tcs;
   out->coord_allocs_size = (uint32_t)per_patch;
   out->counts_size = (uint32_t)per_patch;
   out->out_draws_size = out_draws;
   out->total_size = (uint32_t)total;
   return out->status;
}

/* 声明的划分到 poly 的间隔方式。unspecified 是划分未指定（TESS_SPACING_UNSPECIFIED）与
 * 枚举之外的取值落到的那一种，由调用方按 API 给（见文件头）。 */
static inline enum poly_tess_partitioning
pan_tess_partitioning(enum gl_tess_spacing spacing,
                      enum poly_tess_partitioning unspecified)
{
   switch (spacing) {
   case TESS_SPACING_EQUAL:
      /* 整数划分与 2 的幂划分都落在这里：2 的幂由外壳把细分因子取到 2 的幂，等值间隔
       * 细分的结果与它相同（poly 没有 2 的幂这一档） */
      return POLY_TESS_PARTITIONING_INTEGER;
   case TESS_SPACING_FRACTIONAL_ODD:
      return POLY_TESS_PARTITIONING_FRACTIONAL_ODD;
   case TESS_SPACING_FRACTIONAL_EVEN:
      return POLY_TESS_PARTITIONING_FRACTIONAL_EVEN;
   default:
      return unspecified;
   }
}

/* 细分输出的三角形要不要把后两个顶点换过来（poly_tess_params::ccw）。细分器固定按
 * 顺时针写索引；需要的次序是声明的绕向与域原点异或：两者相同时用细分器的原次序，
 * 不同时换。点模式与等值线域没有三角形，不换。细分接几何链时 poly_load_tes_index 按
 * 这一位换索引，光栅路径按它翻一次正面判法，两条路用同一个值，只翻一次。 */
static inline bool
pan_tess_winding_swap(enum tess_primitive_mode mode, bool points, bool ccw,
                      bool domain_origin_lower_left)
{
   if (points || mode == TESS_PRIMITIVE_ISOLINES)
      return false;

   return ccw != domain_origin_lower_left;
}

/* 由外壳与域两个阶段的声明定死的字段 */
struct pan_tess_decl {
   enum tess_primitive_mode mode;
   enum gl_tess_spacing spacing;
   bool points;
   bool ccw;

   /* 见文件头：由 API 给的两项 */
   bool domain_origin_lower_left;
   enum poly_tess_partitioning unspecified_partitioning;

   /* 外壳声明的输出控制点数（0～32）与补丁常量槽数（编译外壳时从 NIR 的
    * patch_outputs_written 取 util_last_bit，两个驱动同一取法） */
   uint32_t output_patch_size;
   uint32_t tcs_patch_constants;
};

/* 填 *tp 里由声明定死的字段：partitioning、points_mode、isolines、ccw、
 * output_patch_size、tcs_patch_constants。不碰其它字段。 */
static inline void
pan_tess_fill_static_fields(struct poly_tess_params *tp,
                            const struct pan_tess_decl *decl)
{
   tp->partitioning =
      pan_tess_partitioning(decl->spacing, decl->unspecified_partitioning);
   tp->points_mode = decl->points ? 1 : 0;
   tp->isolines = decl->mode == TESS_PRIMITIVE_ISOLINES ? 1 : 0;
   tp->ccw = pan_tess_winding_swap(decl->mode, decl->points, decl->ccw,
                                   decl->domain_origin_lower_left)
                ? 1
                : 0;
   tp->output_patch_size = decl->output_patch_size;
   tp->tcs_patch_constants = decl->tcs_patch_constants;
}

/* 填 *tp 里每笔绘制才定、又不是地址的字段：input_patch_size、patches_per_instance、
 * nr_patches、tcs_stride_el 与外壳的逐顶点输出位图。sizes 必须是 OK 的结论。 */
static inline void
pan_tess_fill_draw_fields(struct poly_tess_params *tp,
                          const struct pan_tess_sizes *sizes,
                          uint32_t input_patch_size, uint32_t tcs_stride_el,
                          uint64_t tcs_per_vertex_outputs)
{
   tp->input_patch_size = input_patch_size;
   tp->patches_per_instance = sizes->patches_per_instance;
   tp->nr_patches = sizes->nr_patches;
   tp->tcs_stride_el = tcs_stride_el;
   tp->tcs_per_vertex_outputs = tcs_per_vertex_outputs;
}

#endif /* PAN_TESS_DRAW_H */
