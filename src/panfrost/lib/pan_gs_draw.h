/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D3D-GSSO-GS、VK-GTS-GEOM

/*
 * 几何着色器直接绘制的光栅化段数量与 32 位判定（纯函数），gallium 驱动与 PanVK 共用
 * 一份；缓冲尺寸与参数缓冲的填法各驱动自己算（gallium 按每批 heap 分，PanVK 按命令
 * 缓冲内存分）。
 *
 * 光栅化段（rast）按 poly 的几何着色器形状（poly/geometry.h 的 enum poly_gs_shape）
 * 画：动态索引形状是一次索引绘制，索引由主 GS 写；静态形状按实例展开。所有乘法先按
 * 64 位算，rast 的索引数、实例数与索引值都是 32 位，放不下就让调用方丢弃这次绘制。
 */

#ifndef PAN_GS_DRAW_H
#define PAN_GS_DRAW_H

#include <stdbool.h>
#include <stdint.h>

#include "poly/geometry.h"
#include "util/u_math.h"

#ifdef __cplusplus
extern "C" {
#endif

/* rast 的索引数（绘制数量）。 */
static inline uint64_t
pan_gs_rast_vertices64(enum poly_gs_shape shape, uint32_t max_indices,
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

/* rast 的实例数。 */
static inline uint64_t
pan_gs_rast_instances64(enum poly_gs_shape shape, uint32_t max_indices,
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
 * 索引数（pan_gs_rast_vertices64）放得下时这一项仍可能放不下：每实例图元数与
 * 输出顶点数两次取整到 2 的幂各可放大近一倍，流号的乘数再放大最多 4 倍。 */
static inline uint64_t
pan_gs_index_value_end64(enum poly_gs_shape shape, uint32_t index_value_stride,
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

/* pan_gs_rast_indices_fit 的结果。 */
enum pan_gs_index_fit {
   PAN_GS_INDEX_FIT_OK = 0,
   /* rast 的索引数超过 32 位 */
   PAN_GS_INDEX_FIT_RAST_VERTICES,
   /* 动态索引形状下最大索引值不小于 0xffffffff（pan_gs_index_value_end64） */
   PAN_GS_INDEX_FIT_INDEX_VALUE,
};

/* 一次绘制的光栅化段索引放不放得下 32 位：索引数（rast 的绘制数量）与动态索引
 * 形状下的索引值两项，按这个次序判。放得下返回 PAN_GS_INDEX_FIT_OK；放不下返回是
 * 哪一项，*fail_value 是那一项的 64 位取值（放得下时不写）。 */
static inline enum pan_gs_index_fit
pan_gs_rast_indices_fit(enum poly_gs_shape shape, uint32_t max_indices,
                        uint32_t index_value_stride, uint32_t prims_per_instance,
                        uint32_t instance_count, uint64_t *fail_value)
{
   const uint64_t rast_vertices = pan_gs_rast_vertices64(
      shape, max_indices, prims_per_instance, instance_count);

   if (rast_vertices > UINT32_MAX) {
      *fail_value = rast_vertices;
      return PAN_GS_INDEX_FIT_RAST_VERTICES;
   }

   const uint64_t index_end = pan_gs_index_value_end64(
      shape, index_value_stride, prims_per_instance, instance_count);

   if (index_end > UINT32_MAX) {
      *fail_value = index_end;
      return PAN_GS_INDEX_FIT_INDEX_VALUE;
   }

   return PAN_GS_INDEX_FIT_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* PAN_GS_DRAW_H */
