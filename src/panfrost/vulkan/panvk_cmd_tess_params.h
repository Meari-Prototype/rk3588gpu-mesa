/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-TESS

#ifndef PANVK_CMD_TESS_PARAMS_H
#define PANVK_CMD_TESS_PARAMS_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/shader_enums.h"
#include "panfrost/lib/pan_tess_draw.h"
#include "panfrost/vulkan/panvk_tess.h"
#include "poly/tessellator.h"

/* 外壳与域着色器的数组 I/O 下降：变量外层数组是每顶点维度（调用号、输入顶点号），
 * 不能先用 nir_lower_indirect_derefs_to_if_else_trees 把动态下标展开成每个常量下标
 * 一支的 if-else 树。nir_lower_io 本来就会把外层下标变成 load_per_vertex_input /
 * store_per_vertex_output 的顶点源，poly 的 lowering 直接按变量顶点号算地址；
 * 展开成树只会让 32 顶点的补丁（Zink 无外壳着色器时生成的直通 TCS 每个输入数组
 * 写 32 支）指令数翻十几倍，编译耗时暴涨。
 *
 * 传 0 而不是 in | out：非 compact 变量全部留在 nir_lower_io 里按变量顶点号下降；
 * compact 数组（gl_TessLevel* 的动态下标）仍由 nir_lower_indirect_derefs 按
 * options 的 support_indirect_outputs（后端未开 TCS/TES 间接输出）展开成常量下标，
 * 由 poly 落在参数缓冲的固定槽里。 */
static inline void
panvk_tess_lower_nir_io(nir_shader *nir,
                        int (*type_size)(const struct glsl_type *, bool))
{
   bool progress = false;

   NIR_PASS(progress, nir, nir_lower_var_copies);
   NIR_PASS(progress, nir, nir_lower_indirect_derefs_to_if_else_trees,
            (nir_variable_mode)0, UINT32_MAX);
   NIR_PASS(progress, nir, nir_lower_io,
            nir_var_shader_in | nir_var_shader_out, type_size,
            nir_lower_io_use_interpolated_input_intrinsics);
   (void)progress;
}

/* 直接绘制的 poly_tess_params 的纯计算。
 *
 * 外壳输出缓冲、补丁坐标分配表、计数与输出绘制参数都由 CPU 按顶点数与实例数
 * 算好尺寸，再在命令缓冲内存里分块；每个补丁的域点坐标仍由细分器在绘制时从
 * poly heap 分（poly_heap_alloc_points）。尺寸、间隔方式、绕向与静态字段的算法
 * 与 gallium 驱动共用 src/panfrost/lib/pan_tess_draw.h 的一份纯函数，这里只加 Vulkan
 * 自己的三条：补丁控制点数为 0、输出补丁顶点数为 0（管线里没有外壳着色器）都丢弃，
 * 划分未指定时照 hk 取偶分数。不碰命令缓冲，便于主机单测按域、间隔、点模式与实例
 * 数逐个核对。地址由调用方在分配后填进结构体。
 *
 * 所有乘法先按 64 位算，超过 32 位就让调用方丢弃这次绘制：结构体里这些字段
 * 都是 32 位，截断后各段会读到别的缓冲。
 */
enum panvk_tess_direct_status {
   PANVK_TESS_DIRECT_OK = 0,

   /* 动态状态里的补丁控制点数为 0 */
   PANVK_TESS_DIRECT_INPUT_PATCH_SIZE,

   /* 外壳着色器的输出补丁顶点数为 0（没有外壳着色器的布局） */
   PANVK_TESS_DIRECT_OUTPUT_PATCH_SIZE,

   /* 补丁数 = 每实例补丁数 × 实例数超过 32 位 */
   PANVK_TESS_DIRECT_PATCHES,

   /* 外壳输出缓冲的字节数超过 32 位 */
   PANVK_TESS_DIRECT_TCS_BUFFER,

   /* 坐标分配表或计数缓冲的字节数超过 32 位 */
   PANVK_TESS_DIRECT_BUFFERS,

   /* 四块的总字节数超过 32 位 */
   PANVK_TESS_DIRECT_TOTAL,

   PANVK_TESS_DIRECT_STATUS_COUNT,
};

/* 每种原因一句英文。程序输出不用中文，避免经 ssh 传回后乱码。 */
static inline const char *
panvk_tess_direct_status_str(enum panvk_tess_direct_status status)
{
   switch (status) {
   case PANVK_TESS_DIRECT_OK:
      return "ok";
   case PANVK_TESS_DIRECT_INPUT_PATCH_SIZE:
      return "patch control points is zero";
   case PANVK_TESS_DIRECT_OUTPUT_PATCH_SIZE:
      return "output patch size is zero";
   case PANVK_TESS_DIRECT_PATCHES:
      return "patch count exceeds 32 bits";
   case PANVK_TESS_DIRECT_TCS_BUFFER:
      return "TCS output buffer size exceeds 32 bits";
   case PANVK_TESS_DIRECT_BUFFERS:
      return "coordinate allocation or count buffer size exceeds 32 bits";
   case PANVK_TESS_DIRECT_TOTAL:
      return "total tessellation parameter block size exceeds 32 bits";
   default:
      return "unknown reason";
   }
}

struct panvk_tess_direct_draw {
   /* VkCmdDraw 的计数。细分绘制的顶点数是每实例补丁数乘补丁控制点数。 */
   uint32_t vertex_count;
   uint32_t instance_count;

   /* 补丁控制点数：动态状态 VkDynamicState 的 patchControlPoints。 */
   uint32_t input_patch_size;

   /* 外壳着色器的输出布局（panvk_tess_layout）。tcs_stride_el 按 4 字节字算，
    * 与 poly_tess_params::tcs_stride_el 的单位一致。
    */
   uint32_t output_patch_size;
   uint32_t tcs_stride_el;
   uint32_t tcs_patch_constants;
   uint64_t tcs_per_vertex_outputs;

   /* 外壳与域着色器合并后的细分信息（panvk_tess_info_merge）。 */
   enum tess_primitive_mode mode;
   enum gl_tess_spacing spacing;
   bool points;
   bool ccw;

   /* VkPipelineTessellationDomainOriginStateCreateInfo::domainOrigin 取
    * VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT 时为真。 */
   bool domain_origin_lower_left;

   /* 设备地址，由调用方给：poly heap 的描述符、堆的起点（补丁坐标按这个基址
    * 加偏移读），以及细分输出统计的地址（0 表示不统计）。 */
   uint64_t heap;
   uint64_t patch_coord_buffer;
   uint64_t statistic;
};

struct panvk_tess_direct_params {
   struct poly_tess_params tp;

   /* 命令缓冲内存里要分的四块，次序与地址布局照 hk 的 hk_upload_tess_params：
    * 外壳输出缓冲、坐标分配表、计数、输出绘制参数。0 表示不分配。 */
   uint32_t tcs_buffer_size;
   uint32_t coord_allocs_size;
   uint32_t counts_size;
   uint32_t out_draws_size;

   /* 供调用方核对与填地址。 */
   uint32_t in_patches;
   uint32_t nr_patches;

   enum panvk_tess_direct_status status;

   /* 出问题的那一项的 64 位取值。 */
   uint64_t fail_value;
};

/* 直接绘制没有补丁可画：顶点数不足一个补丁（每实例补丁数为 0），或实例数为 0。
 * 这是合法的空绘制，不是失败：派发链与 rast 都不发，也不按"丢弃"写日志。一致性
 * 测试 tessellation.misc_draw.*_no_patches 就是 2 个顶点、1 个实例的细分绘制。 */
static inline bool
panvk_tess_direct_draw_is_empty(uint32_t in_patches, uint32_t instance_count)
{
   return in_patches == 0 || instance_count == 0;
}

/* 填 *out 的 status 与 fail_value。返回 status == OK。
 *
 * 字段的填法照 hk 的 hk_upload_tess_params（src/asahi/vulkan/hk_cmd_draw.c）：
 * 每实例补丁数 = 顶点数 ÷ 补丁控制点数，补丁数 = 每实例补丁数 × 实例数；外壳
 * 输出缓冲每补丁一段，坐标分配表与计数每补丁一个 u32，输出绘制参数一份五个字。
 * 绕向只在不是点、也不是等值线时才有意义：声明的绕向与域原点异或，见
 * pan_tess_draw.h 的 pan_tess_winding_swap。
 */
static inline bool
panvk_tess_fill_direct_params(struct panvk_tess_direct_params *out,
                              const struct panvk_tess_direct_draw *in)
{
   memset(out, 0, sizeof(*out));
   out->status = PANVK_TESS_DIRECT_OK;

   if (in->input_patch_size == 0) {
      out->status = PANVK_TESS_DIRECT_INPUT_PATCH_SIZE;
      return false;
   }

   /* Vulkan 的输出补丁顶点数至少为 1（OutputVertices 的取值范围）；0 只出现在管线里
    * 没有外壳着色器、布局取零值的时候，没有外壳就没有细分因子，丢弃。共用的纯函数
    * 本身放行 0（D3D11 允许外壳输出 0 个控制点）。 */
   if (in->output_patch_size == 0) {
      out->status = PANVK_TESS_DIRECT_OUTPUT_PATCH_SIZE;
      return false;
   }

   struct pan_tess_sizes sizes;

   switch (pan_tess_draw_sizes(&sizes, in->vertex_count, in->instance_count,
                               in->input_patch_size, in->tcs_stride_el)) {
   case PAN_TESS_SIZE_OK:
      break;
   case PAN_TESS_SIZE_PATCHES:
      out->status = PANVK_TESS_DIRECT_PATCHES;
      out->fail_value = sizes.fail_value;
      return false;
   case PAN_TESS_SIZE_BUFFERS:
      out->status = PANVK_TESS_DIRECT_BUFFERS;
      out->fail_value = sizes.fail_value;
      return false;
   case PAN_TESS_SIZE_TCS_BUFFER:
      out->status = PANVK_TESS_DIRECT_TCS_BUFFER;
      out->fail_value = sizes.fail_value;
      return false;
   case PAN_TESS_SIZE_TOTAL:
   default:
      out->status = PANVK_TESS_DIRECT_TOTAL;
      out->fail_value = sizes.fail_value;
      return false;
   }

   out->tcs_buffer_size = sizes.tcs_buffer_size;
   out->coord_allocs_size = sizes.coord_allocs_size;
   out->counts_size = sizes.counts_size;
   out->out_draws_size = sizes.out_draws_size;
   out->in_patches = sizes.patches_per_instance;
   out->nr_patches = sizes.nr_patches;

   out->tp.heap = in->heap;
   out->tp.patch_coord_buffer = in->patch_coord_buffer;
   out->tp.statistic = in->statistic;

   /* 绕向：声明的绕向与域原点异或，点与等值线不翻（pan_tess_draw.h 的
    * pan_tess_winding_swap，光栅路径用同一个函数）。细分接几何链按它换索引，
    * 光栅路径按它翻正面判法，两条路用同一个值。域原点不改域坐标，所以这里不再另填
    * flip_v。 */
   const struct pan_tess_decl decl = {
      .mode = in->mode,
      .spacing = in->spacing,
      .points = in->points,
      .ccw = in->ccw,
      .domain_origin_lower_left = in->domain_origin_lower_left,
      .unspecified_partitioning = POLY_TESS_PARTITIONING_FRACTIONAL_EVEN,
      .output_patch_size = in->output_patch_size,
      .tcs_patch_constants = in->tcs_patch_constants,
   };

   pan_tess_fill_static_fields(&out->tp, &decl);
   pan_tess_fill_draw_fields(&out->tp, &sizes, in->input_patch_size,
                             in->tcs_stride_el, in->tcs_per_vertex_outputs);
   return true;
}

#endif
