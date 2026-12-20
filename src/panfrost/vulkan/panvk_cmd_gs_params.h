/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-GEOM、VK-GTS-TESS、VK-GTS-STATS

#ifndef PANVK_CMD_GS_PARAMS_H
#define PANVK_CMD_GS_PARAMS_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "panfrost/compiler/pan_compiler.h"
#include "poly/geometry.h"
#include "util/bitscan.h"
#include "util/u_math.h"

/* rk3588gpu-win：直接绘制的两个参数缓冲的纯计算。
 *
 * CPU 知道直接绘制的顶点数、实例数与绑定的索引缓冲，所以两个参数缓冲、
 * count 缓冲与输出索引缓冲的大小都在 CPU 上算。这里只做计算与尺寸核对，
 * 不碰命令缓冲，便于主机单测按拓扑逐个核对。地址由 cmd_gs_upload_direct_params
 * 分配后填进去。
 *
 * 所有乘法先按 64 位算，超过 32 位就让调用方丢弃这次绘制。poly 的网格、
 * input_primitives 与缓冲偏移都是 32 位，截断后会读到别的缓冲。
 */
enum panvk_gs_direct_status {
   PANVK_GS_DIRECT_OK = 0,

   /* 顶点数超过 u_decomposed_prims_for_vertices 的 int 参数范围 */
   PANVK_GS_DIRECT_VERTEX_COUNT,

   /* input_primitives = 每实例图元 × 实例数 超过 32 位 */
   PANVK_GS_DIRECT_INPUT_PRIMITIVES,

   /* count 缓冲的字节数超过 32 位 */
   PANVK_GS_DIRECT_COUNT_BUFFER,

   /* rast 的索引数超过 32 位 */
   PANVK_GS_DIRECT_RAST_VERTICES,

   /* rast 的实例数超过 32 位 */
   PANVK_GS_DIRECT_RAST_INSTANCES,

   /* 输出索引缓冲的字节数超过 32 位 */
   PANVK_GS_DIRECT_OUTPUT_INDEX_BUFFER,

   /* 静态索引缓冲的字节数超过 32 位 */
   PANVK_GS_DIRECT_STATIC_INDEX_BUFFER,

   /* 顶点输出缓冲的字节数超过 32 位 */
   PANVK_GS_DIRECT_VERTEX_OUTPUT_BUFFER,

   /* 原子返回值转交区的字节数超过 32 位 */
   PANVK_GS_DIRECT_ATOMIC_RESULTS,

   /* 动态索引形状下主 GS 写的最大索引值不小于 0xffffffff：32 位索引放不下，
    * 或与重启值相同（见 panvk_gs_index_value_end64） */
   PANVK_GS_DIRECT_INDEX_VALUE,

   /* 未细分的补丁作几何着色器的输入：绘制的补丁控制点数（动态状态
    * patch_control_points）与几何着色器编译时的输入补丁大小
    * （poly_gs_info::patch_vertices）不同。照画会按编译时的大小取控制点，读错补丁
    * 或读出顶点输出缓冲。fail_value 是绘制的控制点数。 */
   PANVK_GS_DIRECT_PATCH_VERTICES,

   PANVK_GS_DIRECT_STATUS_COUNT,
};

/* 每种原因一句英文。程序输出不用中文，避免经 ssh 传回后乱码。 */
static inline const char *
panvk_gs_direct_status_str(enum panvk_gs_direct_status status)
{
   switch (status) {
   case PANVK_GS_DIRECT_OK:
      return "ok";
   case PANVK_GS_DIRECT_VERTEX_COUNT:
      return "vertex count does not fit the 32-bit primitive formula";
   case PANVK_GS_DIRECT_INPUT_PRIMITIVES:
      return "input primitive count exceeds 32 bits";
   case PANVK_GS_DIRECT_COUNT_BUFFER:
      return "count buffer size exceeds 32 bits";
   case PANVK_GS_DIRECT_RAST_VERTICES:
      return "rasterization index count exceeds 32 bits";
   case PANVK_GS_DIRECT_RAST_INSTANCES:
      return "rasterization instance count exceeds 32 bits";
   case PANVK_GS_DIRECT_OUTPUT_INDEX_BUFFER:
      return "output index buffer size exceeds 32 bits";
   case PANVK_GS_DIRECT_STATIC_INDEX_BUFFER:
      return "static index buffer size exceeds 32 bits";
   case PANVK_GS_DIRECT_VERTEX_OUTPUT_BUFFER:
      return "vertex output buffer size exceeds 32 bits";
   case PANVK_GS_DIRECT_ATOMIC_RESULTS:
      return "atomic result buffer size exceeds 32 bits";
   case PANVK_GS_DIRECT_INDEX_VALUE:
      return "rasterization index value exceeds 32 bits";
   case PANVK_GS_DIRECT_PATCH_VERTICES:
      return "the patch control point count (value) differs from the input "
             "patch size the geometry shader was compiled for";
   default:
      return "unknown reason";
   }
}

struct panvk_gs_direct_draw {
   enum mesa_prim input_prim;
   enum poly_gs_shape shape;

   /* input_prim 是 MESA_PRIM_PATCHES（未细分的补丁作几何段或直通几何着色器的
    * 输入）时每个补丁的控制点数，其余图元不读。 */
   uint32_t patch_vertices;

   /* poly_gs_info::patch_vertices：几何着色器编译时的输入补丁大小。input_prim 是
    * MESA_PRIM_PATCHES 时必须与 patch_vertices 相同。 */
   uint32_t gs_patch_vertices;

   /* poly_gs_info 的字段。 */
   uint32_t max_indices;
   uint32_t index_value_stride;
   uint32_t count_words;
   bool prefix_sum;

   /* VkCmdDraw[Indexed] 的计数。带索引时 vertex_count 是索引数。 */
   uint32_t vertex_count;
   uint32_t instance_count;

   /* 带索引时非 0。index_range_el 是首个索引之后还能读的元素数。 */
   uint32_t index_size_B;
   uint32_t index_range_el;
   uint64_t index_buffer;

   uint64_t flat_outputs;
   uint64_t vertex_outputs;

   /* poly_gs_info::atomic_result_words：每次调用在原子返回值转交区里占的字数。 */
   uint32_t atomic_result_words;
};

struct panvk_gs_direct_params {
   struct poly_vertex_params vp;
   struct poly_geometry_params gp;

   /* 命令缓冲内存里要分的五块。0 表示不分配。原子返回值转交区的字节数不含
    * 描述它的 poly_heap 头。 */
   uint32_t count_buffer_size;
   uint32_t output_index_buffer_size;
   uint32_t static_index_buffer_size;
   uint32_t vertex_output_buffer_size;
   uint32_t atomic_results_size;

   /* 供调用方核对与填地址。 */
   uint32_t input_primitives;
   uint32_t rast_vertices;
   uint32_t rast_instances;

   enum panvk_gs_direct_status status;

   /* 出问题的那一项的 64 位取值。 */
   uint64_t fail_value;
};

/* *acc = *acc * factor；超过 32 位时返回 false，并把乘积写回。调用前 *acc 必须
 * 不超过 32 位。 */
static inline bool
panvk_gs_mul32_checked(uint64_t *acc, uint64_t factor)
{
   uint64_t product = *acc * factor;

   *acc = product;
   return product <= UINT32_MAX;
}

static inline uint64_t
panvk_gs_rast_vertices64(enum poly_gs_shape shape, uint32_t max_indices,
                         uint32_t prims_per_instance, uint32_t instance_count)
{
   switch (shape) {
   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      return (uint64_t)max_indices * prims_per_instance * instance_count;
   case POLY_GS_SHAPE_STATIC_INDEXED:
   case POLY_GS_SHAPE_STATIC_PER_PRIM:
      return max_indices;
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      return (uint64_t)max_indices * prims_per_instance;
   }
   return 0;
}

static inline uint64_t
panvk_gs_rast_instances64(enum poly_gs_shape shape, uint32_t max_indices,
                          uint32_t prims_per_instance, uint32_t instance_count)
{
   switch (shape) {
   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      return 1;
   case POLY_GS_SHAPE_STATIC_INDEXED:
   case POLY_GS_SHAPE_STATIC_PER_PRIM:
      return (uint64_t)prims_per_instance * instance_count;
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      return instance_count;
   }
   return 0;
}

/* 动态索引形状下，主 GS 写进输出索引缓冲的索引值的上界（不含）：最大的索引值是
 * 返回值减 1。展开后的图元号是 (实例号 << primitives_log2) + 图元号
 * （src/poly/nir/poly_nir_lower_gs.c 的 calc_unrolled_index_id），每个图元占
 * index_value_stride 个值（poly_gs_info::index_value_stride），primitives_log2 是
 * 每实例图元数取整到 2 的幂的对数（poly_geometry_params_set_draw）。索引是 32 位，
 * 0xffffffff 是重启值，所以返回值不能超过 0xffffffff。其余形状、空绘制返回 0。
 *
 * 调用前 prims_per_instance × instance_count 不超过 32 位，乘积不会超过 64 位。
 * 索引数（panvk_gs_rast_vertices64）放得下时这一项仍可能放不下：每实例图元数与
 * 输出顶点数两次取整到 2 的幂各可放大近一倍，流号的乘数再放大最多 4 倍。 */
static inline uint64_t
panvk_gs_index_value_end64(enum poly_gs_shape shape, uint32_t index_value_stride,
                           uint32_t prims_per_instance, uint32_t instance_count)
{
   if (shape != POLY_GS_SHAPE_DYNAMIC_INDEXED || prims_per_instance == 0 ||
       instance_count == 0)
      return 0;

   const uint64_t prims_pot =
      (uint64_t)1 << util_logbase2_ceil(prims_per_instance);

   return ((uint64_t)(instance_count - 1) * prims_pot + prims_per_instance) *
          index_value_stride;
}

/* 一次绘制的光栅化段索引放不放得下 32 位：索引数（rast 的绘制数量）与动态索引
 * 形状下的索引值两项。放得下返回 PANVK_GS_DIRECT_OK；放不下返回是哪一项，
 * *fail_value 是那一项的 64 位取值。panvk_gs_fill_direct_params 与多边形模式选路
 * （csf/panvk_vX_cmd_gs.c 的 cmd_gs_bind_polygon_mode，判换法之后的几何着色器还
 * 放不放得下）共用这一个判断。 */
static inline enum panvk_gs_direct_status
panvk_gs_rast_indices_fit(enum poly_gs_shape shape, uint32_t max_indices,
                          uint32_t index_value_stride,
                          uint32_t prims_per_instance, uint32_t instance_count,
                          uint64_t *fail_value)
{
   const uint64_t rast_vertices = panvk_gs_rast_vertices64(
      shape, max_indices, prims_per_instance, instance_count);

   if (rast_vertices > UINT32_MAX) {
      *fail_value = rast_vertices;
      return PANVK_GS_DIRECT_RAST_VERTICES;
   }

   const uint64_t index_end = panvk_gs_index_value_end64(
      shape, index_value_stride, prims_per_instance, instance_count);

   if (index_end > UINT32_MAX) {
      *fail_value = index_end;
      return PANVK_GS_DIRECT_INDEX_VALUE;
   }

   return PANVK_GS_DIRECT_OK;
}

/* 一次直接绘制（数量在 CPU 上）交给形状为 shape 的几何着色器时，光栅化段的索引放
 * 不放得下 32 位（panvk_gs_rast_indices_fit）。topology 是应用的输入拓扑，图元数
 * 按没有图元重启算：重启只会让展开后的图元变少，按它判是上界。顶点数或输入图元数
 * 本身超限时返回 PANVK_GS_DIRECT_OK：那种绘制不论绑哪个几何着色器都由
 * panvk_gs_fill_direct_params 丢弃并写原因，这里只判"换了几何着色器才放不下"的两项。 */
static inline enum panvk_gs_direct_status
panvk_gs_direct_draw_rast_fits(enum poly_gs_shape shape, uint32_t max_indices,
                               uint32_t index_value_stride,
                               enum mesa_prim topology, uint32_t vertex_count,
                               uint32_t patch_vertices, uint32_t instance_count,
                               uint64_t *fail_value)
{
   *fail_value = 0;

   if (vertex_count > INT32_MAX)
      return PANVK_GS_DIRECT_OK;

   /* 补丁的图元数与 panvk_gs_fill_direct_params、GPU 上的 setup 内核同一算法 */
   const uint64_t prims = poly_decomposed_prims_for_vertices_with_tess(
      topology, (int)vertex_count, patch_vertices);

   if (prims * instance_count > UINT32_MAX)
      return PANVK_GS_DIRECT_OK;

   return panvk_gs_rast_indices_fit(shape, max_indices, index_value_stride,
                                    (uint32_t)prims, instance_count,
                                    fail_value);
}

/* 填 *out 的 status 与 fail_value。返回 status == OK。 */
static inline bool
panvk_gs_fill_direct_params(struct panvk_gs_direct_params *out,
                            const struct panvk_gs_direct_draw *in)
{
   memset(out, 0, sizeof(*out));
   out->status = PANVK_GS_DIRECT_OK;

   /* u_decomposed_prims_for_vertices 的顶点参数是 int。 */
   if (in->vertex_count > INT32_MAX) {
      out->status = PANVK_GS_DIRECT_VERTEX_COUNT;
      out->fail_value = in->vertex_count;
      return false;
   }

   /* 补丁：几何着色器按编译时的输入补丁大小取控制点，绘制的控制点数必须相同 */
   const bool patches = in->input_prim == MESA_PRIM_PATCHES;

   if (patches && in->patch_vertices != in->gs_patch_vertices) {
      out->status = PANVK_GS_DIRECT_PATCH_VERTICES;
      out->fail_value = in->patch_vertices;
      return false;
   }

   /* 每个实例的输入图元数，与 GPU 上的 setup 内核（panlib_gs_setup_indirect）
    * 同一个函数：补丁每 patch_vertices 个顶点一个图元，余下的顶点不画。 */
   const uint64_t prims_per_instance =
      poly_decomposed_prims_for_vertices_with_tess(
         in->input_prim, (int)in->vertex_count, in->patch_vertices);
   uint64_t input_primitives =
      prims_per_instance * (uint64_t)in->instance_count;

   if (input_primitives > UINT32_MAX) {
      out->status = PANVK_GS_DIRECT_INPUT_PRIMITIVES;
      out->fail_value = input_primitives;
      return false;
   }

   const uint64_t count_buffer_stride64 = (uint64_t)in->count_words * 4;
   if (count_buffer_stride64 > UINT32_MAX) {
      out->status = PANVK_GS_DIRECT_COUNT_BUFFER;
      out->fail_value = count_buffer_stride64;
      return false;
   }
   const uint32_t count_buffer_stride = count_buffer_stride64;
   uint64_t count_buffer_size = 0;

   if (in->count_words) {
      if (in->prefix_sum) {
         count_buffer_size = input_primitives;
         if (!panvk_gs_mul32_checked(&count_buffer_size, count_buffer_stride)) {
            out->status = PANVK_GS_DIRECT_COUNT_BUFFER;
            out->fail_value = count_buffer_size;
            return false;
         }
      } else {
         /* poly 的 count 段没有前缀和时用原子加，全部写同一个计数。hk 分 16
          * 字节并在 CPU 清零，这里照做。 */
         count_buffer_size = 16;
      }
   }

   out->status = panvk_gs_rast_indices_fit(
      in->shape, in->max_indices, in->index_value_stride, prims_per_instance,
      in->instance_count, &out->fail_value);

   if (out->status != PANVK_GS_DIRECT_OK)
      return false;

   uint64_t rast_vertices = panvk_gs_rast_vertices64(
      in->shape, in->max_indices, prims_per_instance, in->instance_count);

   uint64_t rast_instances = panvk_gs_rast_instances64(
      in->shape, in->max_indices, prims_per_instance, in->instance_count);

   if (rast_instances > UINT32_MAX) {
      out->status = PANVK_GS_DIRECT_RAST_INSTANCES;
      out->fail_value = rast_instances;
      return false;
   }

   uint64_t output_index_buffer_size = 0;

   if (in->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) {
      output_index_buffer_size = rast_vertices;

      if (!panvk_gs_mul32_checked(&output_index_buffer_size, 4)) {
         out->status = PANVK_GS_DIRECT_OUTPUT_INDEX_BUFFER;
         out->fail_value = output_index_buffer_size;
         return false;
      }
   }

   uint64_t static_index_buffer_size = 0;

   if (in->shape == POLY_GS_SHAPE_STATIC_INDEXED) {
      static_index_buffer_size = in->max_indices;

      if (!panvk_gs_mul32_checked(&static_index_buffer_size, 4)) {
         out->status = PANVK_GS_DIRECT_STATIC_INDEX_BUFFER;
         out->fail_value = static_index_buffer_size;
         return false;
      }
   }

   uint64_t vertex_output_buffer_size =
      (uint64_t)in->vertex_count * in->instance_count;

   if (!panvk_gs_mul32_checked(&vertex_output_buffer_size,
                               util_bitcount64(in->vertex_outputs)) ||
       !panvk_gs_mul32_checked(&vertex_output_buffer_size, 16)) {
      out->status = PANVK_GS_DIRECT_VERTEX_OUTPUT_BUFFER;
      out->fail_value = vertex_output_buffer_size;
      return false;
   }

   /* 原子返回值转交区：每次调用 atomic_result_words 个字，共 input_primitives 次
    * 调用，与 poly 的 atomic_result_slot 判"放得下"用的是同一个乘积。 */
   uint64_t atomic_results_size = input_primitives;

   if (!panvk_gs_mul32_checked(&atomic_results_size, in->atomic_result_words) ||
       !panvk_gs_mul32_checked(&atomic_results_size, 4)) {
      out->status = PANVK_GS_DIRECT_ATOMIC_RESULTS;
      out->fail_value = atomic_results_size;
      return false;
   }

   /* 参数缓冲里的工作组大小要与实际的派发一致：间接绘制的 setup 内核按 grid[3..5]
    * 把线程数换算成工作组数。软件顶点着色器按 1×1×1 派发（gallium 的 XFB 程序在
    * 开发板验过这个形态），几何各段按 64×1×1。
    */
   const uint32_t vs_wg_size[3] = {1, 1, 1};
   const uint32_t gs_wg_size[3] = {64, 1, 1};

   poly_vertex_params_init(&out->vp, in->vertex_outputs, vs_wg_size);
   out->vp.index_size_B = in->index_size_B;
   out->vp.index_buffer_range_el = in->index_range_el;
   out->vp.index_buffer =
      in->index_size_B && in->index_range_el ? in->index_buffer
                                             : PAN_SHADER_OOB_ADDRESS;
   poly_vertex_params_set_draw(&out->vp, in->vertex_count, in->instance_count);

   poly_geometry_params_init(&out->gp, in->input_prim, gs_wg_size);
   out->gp.flat_outputs = in->flat_outputs;
   out->gp.count_buffer_stride = count_buffer_stride;
   /* 按上面算的每实例图元数设网格、输入图元数与 rast 的数量，setup 内核同样
    * 调用 poly_geometry_params_set_grid。 */
   poly_geometry_params_set_grid(&out->gp, in->shape, in->max_indices,
                                 (uint32_t)prims_per_instance,
                                 in->instance_count);

   out->count_buffer_size = count_buffer_size;
   out->output_index_buffer_size = output_index_buffer_size;
   out->static_index_buffer_size = static_index_buffer_size;
   out->vertex_output_buffer_size = vertex_output_buffer_size;
   out->atomic_results_size = atomic_results_size;
   out->input_primitives = out->gp.input_primitives;
   out->rast_vertices = rast_vertices;
   out->rast_instances = rast_instances;

   return true;
}

/* rk3588gpu-win：这次绘制要不要往 IDVS 的图元大小寄存器写线宽。
 *
 * v10 的 PRIMITIVE_SIZE（60 号 IDVS 寄存器）低 32 位是图元大小：硬件画线时把它
 * 当线宽读，点与三角形不读它。gallium 每次绘制都写这个寄存器，非点图元写线宽
 *
 * 有几何着色器时画的是
 * rast 段的输出，所以按 GS 的输出拓扑判线；没有时按应用的输入拓扑判，与点图元
 * 的判定（is_points_primitive）同一写法。GS 的输出图元只有点、线带、三角带三种，
 * 线带拆开也是线，两种都要线宽。
 *
 * 此前只按应用的输入拓扑判：输入三角形、输出线带的绘制
 * （vkgeom gs-static 的 P_LINE）落到"都不是"分支，寄存器保持 0，线宽 0 整条线
 * 画不出来（开发板实测）。
 */
static inline bool
panvk_idvs_needs_line_width(bool has_gs, enum mesa_prim gs_mode,
                            VkPrimitiveTopology app_topology)
{
   if (has_gs)
      return gs_mode == MESA_PRIM_LINES || gs_mode == MESA_PRIM_LINE_STRIP;

   return app_topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
          app_topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
}

/* rk3588gpu-win：这次绘制能不能按"没有顶点着色器"整个跳过。
 *
 * 顶点着色器什么也不写（连位置都不写）时，硬件顶点变体编出空二进制，SPD 不分配。
 * 没有几何着色器的绘制这时没有图元可画，跳过是对的。绑了应用的几何着色器时，
 * 图元由几何着色器自己生成，与顶点段写了什么无关：CTS dEQP-VK.geometry.layered
 * 全组与 geometry.varying.vertex_no_op_geometry_out_1 的顶点着色器就是空的 main，
 * 几何着色器按常数位置发三角形带。这条路的派发链用的是软件顶点变体与几何着色器
 * 的 rast 段，不读硬件顶点变体的 SPD，绘制仍然发。
 *
 * 驱动内部的直通与多边形模式几何着色器只搬运顶点段的输出，顶点段什么都没写时
 * 同样没有可画的，一般不算。app_gs_bound 由调用方在绑这两种内部几何着色器之前取。
 *
 * 流输出是例外。只写带 xfb_offset 的输出、不写 gl_Position 的顶点着色器是合法的
 * （CTS dEQP-VK.transform_feedback.fuzz.*.vertex 与 random_vertex.* 全组）。后端在
 * IDVS 的位置段为空时连 varying 段也不编（bifrost_compile.c 的 bi_compile_variant），
 * 硬件变体因此是空二进制；但这种绘制不用硬件变体：软件变体把输出写进顶点输出
 * 缓冲，直通几何着色器的 rast 段把它们写进应用的流输出缓冲。按空二进制跳过时，
 * 缓冲里一个字节都不写。
 *
 * sw_xfb_capture：最后一个光栅化前阶段（顶点着色器，有细分时是域着色器）带流输出
 * 信息，并且它的软件变体有二进制。
 *
 * 细分是另一个例外。有细分时顶点着色器的软件变体与外壳着色器在细分派发链里按
 * 计算作业执行，硬件变体（IDVS 的顶点阶段）只是域着色器。域着色器什么都不写、
 * 硬件变体是空二进制时，这次绘制没有图元可画，但前面两段仍要执行：它们写的存储
 * 缓冲、原子与图像是应用可见的结果。Vulkan 规范 "Tessellation Control Shader
 * Execution" 一节写明 "A tessellation control shader is invoked at least once for
 * each output vertex in a patch"，不以后面的阶段有没有输出为条件。CTS
 * dEQP-VK.pipeline.no_queues.pipeline_cache.tessctrl 就是这种形状：外壳着色器向存储缓冲写 1.0，域着色器是空的 main，回读每个调用的位置都要是 1.0。
 * 外壳着色器写不写内存不随着色器序列化，所以有细分时一律不跳过；不写位置的部分
 * 由绘制路径处理：派发链照发，rast 改为一次全屏屏障绘制。
 *
 * tess_bound：这次绘制绑了域着色器（不算元操作的绘制）。
 */
static inline bool
panvk_draw_skip_without_vs(bool vs_hw_has_binary, bool app_gs_bound,
                           bool sw_xfb_capture, bool tess_bound)
{
   return !vs_hw_has_binary && !app_gs_bound && !sw_xfb_capture &&
          !tess_bound;
}

/* 走几何链的绘制，rast 段发不发。
 *
 * 最后一个光栅化前阶段不写位置时没有图元可画，一般不发 rast 段，只补一次全屏屏障
 * 绘制让帧缓冲保持清屏色。流输出是例外：捕获是 rast 段逐个输出顶点写进应用缓冲的
 * （src/poly/nir/poly_nir_lower_gs.c 的 rast 程序），不发 rast 段，缓冲里一个字节都
 * 不写、读回是应用清的 0。流输出不要求写位置：CTS
 * dEQP-VK.transform_feedback.fuzz.* 的着色器只写带 xfb_offset 的输出块、不写
 * gl_Position。所以几何着色器（应用的，或驱动内部的直通几何着色器）带流输出时，
 * 不写位置也要发 rast 段；位置是 NaN 或未写，光栅化器不产生图元，全屏屏障绘制照补。
 *
 * gs_captures_xfb 取 poly_gs_info::xfb（编译期：几何着色器带流输出信息）。 */
static inline bool
panvk_gs_rast_needed(bool writes_position, bool gs_captures_xfb)
{
   return writes_position || gs_captures_xfb;
}

/* 图元生成查询（VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT）这次绘制的计数从哪里来。
 *
 * 规范要数的是最后一个光栅化前阶段产生的图元，按顶点流分开，与光栅化丢弃无关。
 * 三种来源都在光栅化之前取数，所以丢弃与"不写位置"都不影响计数：
 *
 *  - GS_COUNTER：应用绑了几何着色器。数的是几何着色器在各个流上输出的图元，由
 *    poly 的 pre-GS 加到 poly_geometry_params::prims_generated_counter[流号]。
 *  - TESS_OUT_DRAWS：有细分、没有应用的几何着色器。数的是细分器生成的图元：细分
 *    前缀和写的输出绘制参数头两个字是索引数与实例数，按细分器的输出图元换算。
 *  - INPUT_TOPOLOGY：没有细分、没有应用的几何着色器。最后一个阶段是顶点着色器，
 *    数的是输入装配的图元，按应用的输入拓扑与顶点数换算。
 *
 * 驱动内部的两种几何着色器（直通、多边形模式）不是应用的阶段，按没有几何着色器
 * 算：直通几何着色器一进一出，多边形模式属于光栅化，把三角形换成线或点不改变
 * 生成的图元数。这两种情形下 poly 的计数器数的是内部几何着色器的输出（多边形
 * 模式下是线或点的个数），不能用。
 *
 * 后两种来源只产生 0 号流的图元：查询开在别的流上时这次绘制不计数。
 *
 * active_streams 的第 n 位表示 n 号流上开着图元生成查询。 */
enum panvk_prims_generated_source {
   PANVK_PRIMS_GENERATED_NONE,
   PANVK_PRIMS_GENERATED_INPUT_TOPOLOGY,
   PANVK_PRIMS_GENERATED_TESS_OUT_DRAWS,
   PANVK_PRIMS_GENERATED_GS_COUNTER,
};

static inline enum panvk_prims_generated_source
panvk_prims_generated_source(uint32_t active_streams, bool has_tess,
                             bool app_gs_bound)
{
   if (!active_streams)
      return PANVK_PRIMS_GENERATED_NONE;

   if (app_gs_bound)
      return PANVK_PRIMS_GENERATED_GS_COUNTER;

   if (!(active_streams & 1))
      return PANVK_PRIMS_GENERATED_NONE;

   return has_tess ? PANVK_PRIMS_GENERATED_TESS_OUT_DRAWS
                   : PANVK_PRIMS_GENERATED_INPUT_TOPOLOGY;
}

/* 几何链的 count、前缀和与 pre-GS 三段发不发。
 *
 * 这三段只做记账：截断并推进流输出偏移，累加几何与裁剪统计，累加各个流生成的
 * 图元数（流输出查询的"需要的图元数"与图元生成查询读的都是这个数）。四项都用
 * 不到时不发，主段直接运行。图元生成查询只在计数取自 poly 的计数器时
 * （PANVK_PRIMS_GENERATED_GS_COUNTER）才要这三段；这与 rast 段发不发
 * （panvk_gs_rast_needed）无关：计数在 pre-GS 里，不在 rast 段里。 */
static inline bool
panvk_gs_count_needed(bool gs_captures_xfb, bool gs_stats, bool clip_stats,
                      enum panvk_prims_generated_source prims_generated)
{
   return gs_captures_xfb || gs_stats || clip_stats ||
          prims_generated == PANVK_PRIMS_GENERATED_GS_COUNTER;
}

/* 一个流的 poly_geometry_params::prims_generated_counter 指向哪里。
 *
 * pre-GS 只往一个地址上加。流输出查询的"需要的图元数"报告与图元生成查询的报告是
 * 两个地址：
 *  - 都没开：指向汇点；
 *  - 只开一种：直接指向那份报告；
 *  - 同一个流上两种都开：指向命令缓冲里的一个计数槽。派发链之后把槽里的值加到
 *    fanout 列出的两份报告上，再把槽清零（带计数的间接绘制把同一段命令流执行
 *    多次，槽要回到 0）。
 *
 * 计数槽是两个 32 位字：pre-GS 累加的图元数，与常数 1。这个形状与绘制命令的头两
 * 个字（数量、实例数）相同：v10 的命令流只有立即数加法，把槽加到报告上用的是按
 * 绘制命令换算图元数的计数内核（libpan 的
 * panlib_update_prims_generated_query_indirect），它按点图元读这两个字，得到的
 * 就是槽里的图元数。
 *
 * xfb_needed_report 与 prims_generated_report 为 0 表示这个流上没开对应的查询
 * （或者图元生成查询这次不从 poly 的计数器取数）。slot 只在两种都开时使用。 */
#define PANVK_GS_PRIMS_SLOT_SIZE (2 * sizeof(uint32_t))

struct panvk_gs_prims_counter_plan {
   uint64_t counter;
   uint64_t fanout[2];
   uint32_t fanout_count;
};

static inline struct panvk_gs_prims_counter_plan
panvk_gs_prims_counter_plan(uint64_t sink, uint64_t xfb_needed_report,
                            uint64_t prims_generated_report, uint64_t slot)
{
   if (xfb_needed_report && prims_generated_report) {
      return (struct panvk_gs_prims_counter_plan){
         .counter = slot,
         .fanout = {xfb_needed_report, prims_generated_report},
         .fanout_count = 2,
      };
   }

   if (xfb_needed_report)
      return (struct panvk_gs_prims_counter_plan){.counter = xfb_needed_report};

   if (prims_generated_report) {
      return (struct panvk_gs_prims_counter_plan){
         .counter = prims_generated_report,
      };
   }

   return (struct panvk_gs_prims_counter_plan){.counter = sink};
}

/* rk3588gpu-win：间接绘制要补进软件顶点着色器推常量的起始顶点，是绘制
 * 命令里的第几个字（从 0 起），不补时返回 -1。
 *
 * 软件顶点着色器的顶点号 = 索引缓冲第 x 项 + 起始顶点（poly 的软件输入装配
 * 从索引缓冲第 x 项取，起始顶点读推常量 vs.first_vertex）。
 * 间接绘制时数量在 GPU 上，CPU 把推常量按 0 打包；setup 内核只读命令的头三个字，
 * 起始顶点那个字不读（poly 的约定是"间接命令的第 4、5 字按 0"，直接绘制也确实
 * 按 0 写）。带索引的间接绘制因此丢掉 vertexOffset：vkgeom gs-indirect 的第二笔
 *
 *
 * 间接绘制因此丢掉 vertexOffset：vkgeom gs-indirect 的第二笔
 * VkDrawIndexedIndirectCommand {3,1,0,3,0} 输入装配取到索引值本身的顶点 0,1,2
 * （红三角），该取索引 + 3 的 3,4,5（绿三角），绿块 64 个判定像素读回全是清屏色
 * （开发板实测）。
 *
 * 带索引的命令第 4 个字是 vertexOffset，要补。不带索引的命令第 3 个字是
 * firstVertex，同样要补：软件顶点着色器不带索引时的顶点号是 x + 起始顶点，
 * setup 内核对不带索引的绘制不读这个字（src/panfrost/libpan/geometry.cl 的
 * panlib_gs_setup_indirect 只在 index_size_B 非 0 时读 draw[2]）。不补时，同一次
 * 间接绘制里 firstVertex 不为 0 的命令也从 0 号顶点取：CTS
 * dEQP-VK.draw.*.basic_draw.draw_indirect 带邻接图元的 _multi_command 与
 * _multi_command_multi_draw（第二条命令的 firstVertex 是随机值）画错，只有一条
 * firstVertex 为 0 的命令的 _single_command 通过（开发板实测）。直接绘制的推常量
 * 由 CPU 按 draw->vertex.base 打包，不用补。
 *
 * 命令读命令缓冲内存里的那份副本（unroll_in_draw）。图元重启时展开内核把
 * in_draw[3] 原样带进 out_draw[3]（pan_gs_unroll_restart），读副本与读展开
 * 结果等价，还不用等展开内核写完。
 *
 */
static inline int
panvk_gs_sw_vs_vertex_base_word(bool indirect, uint32_t index_size_B)
{
   if (!indirect)
      return -1;

   /* VkDrawIndexedIndirectCommand::vertexOffset 与 VkDrawIndirectCommand::firstVertex
    * 的字序号。 */
   return index_size_B ? 3 : 2;
}

/* rk3588gpu-win：间接绘制要补进各段推常量里 vs.base_instance 的起始实例，是
 * 绘制命令里的第几个字（从 0 起），不补（直接绘制）时返回 -1。
 *
 * 实例号（gl_InstanceIndex）在 nir_lower_system_values 里降成「从 0 数的实例号 +
 * load_base_instance」（panvk_vX_shader.c 的 sysval 表把后者接到图形的
 * vs.base_instance）。软件顶点着色器从 0 数的实例号是派发网格的 y 加
 * vs_sw.instance_base；应用几何着色器的 count、pre-GS、主 GS 三段从 poly 的全局
 * 调用号 y 取，rast 段取硬件 IDVS 的实例号。各段的基实例都读 vs.base_instance，
 * 直接绘制由 CPU 按 draw->instance.base 打包；间接绘制的数量与起始实例都在命令
 * 里、CPU 不知道，按 0 打包，不加这一字时同一次间接绘制里 firstInstance 不为 0
 * 的命令全按 0 取（与起始顶点同一个缺陷，见
 * panvk_gs_sw_vs_vertex_base_word）。
 *
 * 带索引的命令第 5 个字是 firstInstance，不带索引的命令第 4 个字是，都从命令缓冲
 * 内存里的命令副本装；图元重启的展开内核把这一字原样带进展开结果
 * （pan_gs_unroll_restart），读副本与读展开结果等价。细分接几何着色器时的输入
 * 绘制命令是细分前缀和写的输出绘制参数，后两个字固定写 0，这条路径仍按 0 取
 * （见 design.md 的限制一节）。 */
static inline int
panvk_gs_indirect_first_instance_word(bool indirect, uint32_t index_size_B)
{
   if (!indirect)
      return -1;

   /* VkDrawIndexedIndirectCommand::firstInstance 与
    * VkDrawIndirectCommand::firstInstance 的字序号。 */
   return index_size_B ? 4 : 3;
}

/* 顶点着色器软件变体的直接绘制按实例分成几次派发。
 *
 * 软件变体的派发网格是（每实例顶点数，实例数，1），每维最多 POLY_WG_COUNT_MAX 个
 * 工作组。实例数超过上限时分成几次 RUN_COMPUTE：第 i 次派发从实例 base 起的
 * count 个实例，网格是（每实例顶点数，count，1），程序里实例号 = 线程 y + base
 * （base 是图形 sysval 的 vs_sw.instance_base，每次派发各打包一份推常量）。各次
 * 派发写顶点输出缓冲里各自的行（行号 = 实例号 × 每实例顶点数 + 顶点号），互不
 * 重叠。
 *
 * 不把实例数折进网格的 z 维（外壳着色器与几何链的计数段、主段是那样做的，见
 * poly_wg_fold_y）：软件变体按 VERTEX 阶段编，由 RUN_COMPUTE 执行，工作组号的
 * 寄存器在这个阶段的程序里不是工作组号。开发板实测两处：把"线程 y + 工作组号的
 * z × 65535"无条件编进三段程序时，实例数为 1 的细分绘制里外壳着色器仍然写出
 * 细分级别（只判计数的探针通过），软件变体写的顶点输出缓冲是空的（判像素的探针
 * 整片清屏）；只在实例数超过 65535 时采用那一式时，524288 个实例的绘制同样一个
 * 图元都没有。两处都是软件变体按那一式得到的实例号不小于实例数、整段被挡掉。
 *
 * 实例数不超过上限的绘制只有一次派发、base 为 0。间接绘制的实例数在 GPU 上，
 * 只派发一次：实例数超过上限时 y 维越界，多出来的实例不运行。
 */
struct panvk_sw_vs_chunk {
   uint32_t base;
   uint32_t count;
};

/* 派发次数。实例数为 0 时是 0（调用方不派发）。 */
static inline uint32_t
panvk_sw_vs_chunk_count(uint32_t instances)
{
   return instances / POLY_WG_COUNT_MAX +
          (instances % POLY_WG_COUNT_MAX != 0);
}

/* 第 index 次派发的实例范围，index 小于 panvk_sw_vs_chunk_count(instances)。 */
static inline struct panvk_sw_vs_chunk
panvk_sw_vs_chunk(uint32_t instances, uint32_t index)
{
   const uint32_t base = index * POLY_WG_COUNT_MAX;

   return (struct panvk_sw_vs_chunk){
      .base = base,
      .count = MIN2(instances - base, POLY_WG_COUNT_MAX),
   };
}

/* 逐实例顶点属性在 Valhall 属性描述符里的写法：按哪个号取（Frequency 字段，硬件
 * 内部叫 ID select），号怎样换算成元素（Attribute type 字段）。LD_ATTR 带顶点号与
 * 实例号两个操作数，Frequency 选其中一个（genxml/v10.xml 的 Attribute）。
 *
 * 硬件顶点阶段（IDVS）按实例号取。除数 1 写"2 的幂除数、移位 0"，与 gallium 的
 * panfrost_pack_attribute 相同，在这条路上与"不除（1D）"结果相同。
 *
 * 软件顶点着色器（几何着色器路径，RUN_COMPUTE 派发）另用一份描述符，按顶点号取，
 * 着色器把这类属性的顶点号操作数换成实例号（panvk_sw_vs_attrib_vertex_operand）。
 * 原因：按实例号取的描述符在这条路上，第 2 个实例起取不到自己那一项，除数 1 写
 * 1D 或 2 的幂除数结果相同（开发板实测：CTS dEQP-VK.geometry.instanced 实例数
 * 2、4、8 的 12 条与 vkgeom gs-inst-attr 失败）。只把属性改成按顶点取、用
 * gl_InstanceIndex 错开位置的 gs-inst-points 通过；驱动对这两项的处理只在属性描述
 * 符上不同，按顶点号取的属性在 RUN_COMPUTE 下逐线程取对（带索引的几何用例也过）。
 * 硬件按实例号取错的机理没有查清：gallium 的 D3D10 几何路径用同样的编码，开发板上
 * 取对了 [推断]。
 *
 * 换成按顶点号取后，除数 0 与 1 只用已证过的组合（1D）。除数大于 1 仍按 2 的幂与
 * 非 2 的幂换算，按顶点号取时硬件是否同样换算，还没有开发板用例 [推断]。 */
enum panvk_instance_attrib_kind {
   /* 除数 0：所有实例取第一个实例那一项。硬件不支持除数 0，描述符按"不除、步长 0"
    * 写，取到的元素号与号无关。 */
   PANVK_INSTANCE_ATTRIB_SHARED,

   /* 不除（1D）：元素号就是取到的号。只用于软件顶点着色器的除数 1。 */
   PANVK_INSTANCE_ATTRIB_EACH,

   /* 除数是 2 的幂：元素号 = 号 >> divisor_r（1D POT Divisor）。硬件顶点阶段的
    * 除数 1 也在这里（移位 0）。 */
   PANVK_INSTANCE_ATTRIB_POT,

   /* 其余除数：倒数乘法（1D NPOT Divisor），参数由 pan_compute_npot_divisor 算。 */
   PANVK_INSTANCE_ATTRIB_NPOT,
};

struct panvk_instance_attrib {
   enum panvk_instance_attrib_kind kind;

   /* 只对 PANVK_INSTANCE_ATTRIB_POT 有意义：除数的以 2 为底的对数。 */
   uint32_t divisor_r;

   /* 为真时 Frequency 写 Vertex：按 LD_ATTR 的顶点号操作数取（软件顶点着色器）；
    * 为假时写 Instance：按实例号操作数取（硬件顶点阶段）。 */
   bool by_vertex_id;
};

static inline struct panvk_instance_attrib
panvk_instance_attrib_get(uint32_t divisor, bool sw_vs)
{
   if (divisor == 0)
      return (struct panvk_instance_attrib){PANVK_INSTANCE_ATTRIB_SHARED, 0,
                                            sw_vs};

   if (divisor == 1 && sw_vs)
      return (struct panvk_instance_attrib){PANVK_INSTANCE_ATTRIB_EACH, 0,
                                            true};

   if (util_is_power_of_two_nonzero(divisor)) {
      return (struct panvk_instance_attrib){PANVK_INSTANCE_ATTRIB_POT,
                                            util_logbase2(divisor), sw_vs};
   }

   return (struct panvk_instance_attrib){PANVK_INSTANCE_ATTRIB_NPOT, 0, sw_vs};
}

/* 软件顶点着色器给 LD_ATTR 的顶点号操作数：instance_attribs 里置位的属性（取自按
 * 实例前进的绑定）换成实例号，其余属性保持顶点号。实例号操作数不变。与
 * panvk_nir_lower_vs_sw_instance_attribs 在着色器里生成的选择相同。 */
static inline uint32_t
panvk_sw_vs_attrib_vertex_operand(uint32_t instance_attribs, unsigned attrib,
                                  uint32_t vertex, uint32_t instance)
{
   return (instance_attribs >> attrib) & 1 ? instance : vertex;
}

/* 硬件按编码从两个操作数取到的元素号，不含驱动加进描述符偏移的"第一个实例号"。
 * 非 2 的幂除数的倒数乘法不在这里建模，调用方不要传 PANVK_INSTANCE_ATTRIB_NPOT。 */
static inline uint64_t
panvk_instance_attrib_fetch(const struct panvk_instance_attrib *a,
                            uint32_t vertex_operand, uint32_t instance_operand)
{
   const uint32_t id = a->by_vertex_id ? vertex_operand : instance_operand;

   switch (a->kind) {
   case PANVK_INSTANCE_ATTRIB_SHARED:
      return 0;
   case PANVK_INSTANCE_ATTRIB_EACH:
      return id;
   case PANVK_INSTANCE_ATTRIB_POT:
      return id >> a->divisor_r;
   default:
      return UINT64_MAX;
   }
}

/* 规范要的元素号：第一个实例号 + 本次绘制里从 0 数的实例号 ÷ 除数；除数为 0 时
 * 只取第一个实例号那一项
 * [网页: https://registry.khronos.org/vulkan/specs/latest/html/vkspec.html#fxvertex-input-address-calculation]。
 * 驱动把"第一个实例号 × 步长"加进描述符的偏移（csf/panvk_vX_cmd_draw.c 的
 * emit_vs_attrib），硬件只管后一半，实例号操作数从 0 数。 */
static inline uint64_t
panvk_instance_attrib_element(uint32_t divisor, uint32_t first_instance,
                              uint32_t instance)
{
   if (divisor == 0)
      return first_instance;

   return (uint64_t)first_instance + instance / divisor;
}

/* rk3588gpu-win：IDVS 的图元重启位（PRIMITIVE_FLAGS.primitive_restart，
 * 开了就把索引类型的全 1 当重启）。
 *
 * 没有几何着色器时照应用的动态状态。有几何着色器时画的是 rast 段，索引由 poly
 * 生成：两种带索引的形状用全 1 分隔条带（动态形状由主 GS 的 poly_pad_index_gs 填
 * -1，静态索引形状的拓扑里是 0xFF），必须开；两种不带索引的形状不取索引，关。
 * 应用自己的重启设置只管它的输入索引，已由展开内核处理。写法照 gallium 的
 * pan_gs.c（primitive_restart = poly_gs_indexed）与 hk 的 hk_flush_index。
 *
 * 有几何着色器时一律关：动态形状的 -1 被当成顶点号 0xFFFFFFFF，
 * rast 按它解出的实例号读顶点输出缓冲，地址多出约 32 GiB，开发板页错误。
 */
static inline bool
panvk_idvs_primitive_restart(bool has_gs, enum poly_gs_shape shape,
                             bool app_restart)
{
   return has_gs ? poly_gs_indexed(shape) : app_restart;
}

/* rk3588gpu-win：管线统计一条结果里计数器的槽号。结果缓冲按启用的
 * 位压缩排列：比这一位低的启用位数就是槽号；没启用的位返回 -1，调用方当
 * "不写"处理。算式与着色器里的 panvk_nir_stat_query_address 一致。
 * 放在这里是为了让主机单测在不起设备的情况下核对，panvk_query_pool.h 的
 * panvk_pipeline_stat_addr 用它算地址。
 *
 * 开发板取值：只有计算调用位的池子（stats-cs）槽 0；九位全开（stats-bits）计算
 * 调用位槽 8，地址是基址 + 8 × 8 （开发板实测）。
 */
static inline int
panvk_pipeline_stat_slot(VkQueryPipelineStatisticFlags flags,
                         VkQueryPipelineStatisticFlagBits bit)
{
   if (!(flags & bit))
      return -1;

   return util_bitcount(flags & (bit - 1));
}

/* rk3588gpu-win：管线统计里一个计数器在一条结果里的地址。基址加
 * 槽号乘报告大小（每个报告 8 字节，与 struct panvk_query_report 一致）；没启用
 * 的位返回 0，调用方与计数内核都把 0 当"不写"。定义此前在 panvk_query_pool.h，
 * 整体搬到本头文件，只拆出 panvk_pipeline_stat_slot，算式不变。
 */
static inline uint64_t
panvk_pipeline_stat_addr(uint64_t base, VkQueryPipelineStatisticFlags flags,
                         VkQueryPipelineStatisticFlagBits bit)
{
   const int slot = panvk_pipeline_stat_slot(flags, bit);

   if (slot < 0)
      return 0;

   return base + (uint64_t)slot * sizeof(uint64_t);
}

/* rk3588gpu-win：一次派发的每组线程数，是计算调用计数的乘数之一。
 * 完整算式"工作组数三轴的积 × 每组线程数"在 libpan 的计数内核里做
 * （panlib_increment_cs_invocations，statistics.cl），驱动只在推参数时算这一步。
 * 按 32 位算、超出 32 位按位回绕，与内核的 32 位乘法一致。
 *
 * 开发板取值：stats_cs.comp 每组 64 线程，stats-cs 派发 1×1×1 个工作组，计数 64
 * （开发板实测）。
 */
static inline uint32_t
panvk_pipeline_stat_cs_local_threads(uint32_t local_size_x, uint32_t local_size_y,
                                     uint32_t local_size_z)
{
   return local_size_x * local_size_y * local_size_z;
}

/* rk3588gpu-win：一次派发要发的两样命令，彼此独立判定。
 *
 * 计算调用计数只看活动统计查询的基址与启用位，不看着色器有没有代码。空主体的
 * 计算着色器编出 0 字节，panvk_shader_upload 不建 SPD，派发本身跳过；但规范按
 * 应用请求的调用数计这一项，跳过派发不能连计数一起跳过。
 *
 * 开发板取值：vkgeom 的 stats_cs.comp 主体为空、每组 64 线程，stats-cs 与 stats-bits
 * 两种池子的计算调用都读到 0，原因是计数此前写在跳过派发的早退之后
 * （开发板实测）。
 */
struct panvk_dispatch_plan {
   /* 计算调用计数器的地址；0 表示这次派发不计数。 */
   uint64_t cs_invocations_addr;

   /* 着色器有代码时才发计算作业。 */
   bool run_job;
};

static inline struct panvk_dispatch_plan
panvk_dispatch_plan_get(uint64_t stats_base,
                        VkQueryPipelineStatisticFlags stats_flags,
                        bool shader_has_code)
{
   const uint64_t addr =
      stats_base
         ? panvk_pipeline_stat_addr(
              stats_base, stats_flags,
              VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT)
         : 0;

   return (struct panvk_dispatch_plan){
      .cs_invocations_addr = addr,
      .run_job = shader_has_code,
   };
}

/* rk3588gpu-win：一段暂存寄存器，号是 cs_scratch_reg* 的相对号
 * （0 起，加 PANVK_CS_REG_SCRATCH_START 才是硬件号）。 */
struct panvk_scratch_range {
   const char *name;
   unsigned start;
   unsigned count;
};

/* 同一段命令流里同时在用的暂存寄存器：每段都落在 [0, scratch_count) 里、两两不
 * 重叠时返回 true；否则 *bad 是第一段出错的下标。scratch_count 是
 * CS_REG_SCRATCH_COUNT：v10、v11 是 18，v12 起是 50。 */
static inline bool
panvk_scratch_ranges_ok(const struct panvk_scratch_range *ranges, unsigned n,
                        unsigned scratch_count, unsigned *bad)
{
   for (unsigned i = 0; i < n; i++) {
      const unsigned end = ranges[i].start + ranges[i].count;

      if (ranges[i].count == 0 || end > scratch_count) {
         *bad = i;
         return false;
      }

      for (unsigned j = 0; j < i; j++) {
         const unsigned other_end = ranges[j].start + ranges[j].count;

         if (ranges[i].start < other_end && ranges[j].start < end) {
            *bad = i;
            return false;
         }
      }
   }

   return true;
}

/* rk3588gpu-win：EndRendering 收尾（csf/panvk_vX_cmd_draw.c 的
 * issue_fragment_jobs）给含片元调用位的统计查询置可用位时用的三个暂存寄存器。
 * 同一段里还在用 0～8 号（同步地址、iter 槽更新、加数、环形缓冲同步地址与释放
 * 字节数）与 10 号（刷缓存号），所以"已挂链"标志取空着的 9 号。取 18 号会超出
 * v10 的 0～17，录制时触发 cs_scratch_reg_tuple 的断言。 */
#define PANVK_FRAG_END_STATS_CHAIN_REG   14 /* 64 位：链上的当前节点 */
#define PANVK_FRAG_END_STATS_SYNCOBJ_REG 16 /* 64 位：节点的可用位地址 */
#define PANVK_FRAG_END_STATS_LINKED_REG  9  /* 32 位：写回"已挂链"标志的 0 */

/* rk3588gpu-win：一条子队列提交前要申请的资源。
 *
 * REQ_RESOURCE 按整个掩码申请，没置的位就是不申请。PanVK 每条子队列申请一次、
 * 之后一直持有；命令流用到还没申请的资源时，提交前再运行一条 REQ_RESOURCE 流，把
 * 要持有的资源整组重新申请一遍。没申请计算资源的命令流执行 RUN_COMPUTE 会一直
 * 等资源，GPU 不报错。
 *
 * used 是这条命令流用到的资源（cs_builder 的 req_resource_mask），held 是这条
 * 子队列已经申请的，base 是它总要申请的，optional 是它按需追加的（顶点/分块
 * 子队列在能发计算的设备上是计算资源，其余为 0）。返回要申请的掩码，0 表示这次
 * 不用申请。结果含 held：这次没用到的资源也不释放。
 */
static inline uint32_t
panvk_req_resource_mask(uint32_t used, uint32_t held, uint32_t base,
                        uint32_t optional)
{
   if (!(used & ~held))
      return 0;

   return base | held | (used & optional);
}

/* 预先录好的 REQ_RESOURCE 流按掩码选：0 号只申请 base，1 号再加 optional。 */
static inline unsigned
panvk_req_resource_stream_index(uint32_t mask, uint32_t optional)
{
   return (mask & optional) ? 1 : 0;
}

/* rk3588gpu-win：函数表里第 idx 个命令流函数的 GPU 地址。
 *
 * 函数表是建设备时生成的一块显存，里面按相同长度排着若干命令流函数，命令流用
 * CALL 跳进去（例如片元子队列翻转 FBD 里 provoking vertex 位的那组函数）。
 * 结果按 64 位算、按 64 位返回：Windows 上每个设备的 GPU 地址堆在 4 GiB 以上的
 * 整窗里，存成 32 位会丢掉高 32 位，CALL 落到低 4 GiB 的未映射地址，命令流取指
 * 出错。上游的堆在 4 GiB 以下，高 32 位恒为 0，同样的截断在 Linux 上不出错。
 */
static inline uint64_t
panvk_cs_fn_addr(uint64_t table_addr, uint32_t idx, uint32_t stride)
{
   return table_addr + (uint64_t)idx * stride;
}

/* rk3588gpu-win：顶点/分块子队列执行的管线阶段。
 *
 * 屏障、事件、时间戳与提交都按各子队列的阶段掩码把 Vulkan 的阶段换算成子队列。
 * 一个阶段位不在任何子队列的掩码里时，以它为源阶段的屏障换算出 0 条子队列，
 * 什么都不等；以它为目的阶段的屏障同样不等。
 *
 * 几何着色器与细分着色器都在这条子队列上模拟：软件顶点着色器、几何与细分的
 * 计算段由 RUN_COMPUTE 派发，rast 段由 IDVS 执行，着色器里的图像写与存储缓冲写
 * 都在这条子队列上完成。所以这两类阶段与顶点着色器一样算这条子队列：源阶段是
 * 几何着色器、目的阶段是传输的屏障，要让计算子队列上的拷贝等这条子队列执行完。
 * 变换反馈的流输出写与计数缓冲读写也在这条子队列上。
 *
 * 网格着色器同样在这条子队列上模拟：主段是 RUN_COMPUTE 派发的计算作业，光栅段是
 * IDVS 执行的硬件顶点着色器，两段的写都在这条子队列上完成。任务段也在这条子队列
 * 上模拟，它的写同样由这条子队列完成，所以一并算进来：打开 taskShader 的应用可以
 * 在网格绘制里绑任务段。
 */
static inline VkPipelineStageFlags2
panvk_vertex_tiler_stages(void)
{
   return VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT |
          VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT |
          VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT |
          VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
          VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT |
          VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT |
          VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT |
          VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
          VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT |
          VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT |
          VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
}

/* 几何路径的直接绘制没有输入图元可画：输入图元数为 0（例如三角形的顶点数不足
 * 3），或实例数为 0。这是合法的空绘制，不是失败：派发链与 rast 都不发，也不按
 * "丢弃"写日志。dynamic 为真时数量在 GPU 上（间接绘制、图元重启、细分接几何
 * 着色器），CPU 判不出，一律按有图元处理；细分接几何着色器的直接绘制按
 * panvk_tess_direct_draw_is_empty 判补丁数。 */
static inline bool
panvk_gs_direct_draw_is_empty(bool dynamic, uint32_t input_primitives,
                              uint32_t instance_count)
{
   return !dynamic && (input_primitives == 0 || instance_count == 0);
}

#endif /* PANVK_CMD_GS_PARAMS_H */
