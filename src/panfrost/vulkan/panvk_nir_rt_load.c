/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

/* 光追 NIR 的取数 helper：命令结构字段、着色器表项、实例结点矩阵与向量相乘。光追
 * 管线（panvk_nir_rt_pipeline.c）、循环调度（panvk_nir_rt_calls.c）与命中对象降低
 * （panvk_nir_lower_hit_objects.c）共用。本文件不调这三个文件里的任何函数，RT NIR
 * 的调用图因此无环。
 *
 * panvk_nir_rt.c 里同名的 static panvk_nir_rt_vec3_mat_mult 是那个文件的私有副本，
 * 那个文件只许调用不改。
 *
 * 参考与"与参考不同处"（派发表与表项照 lavapipe、表地址经推常量区的
 * rt_table_addr、矩阵与 panvk_nir_rt.c 同偏移同写法）见 panvk_nir_rt_pipeline.c
 * 的文件头。
 */

#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "util/hash_table.h"
#include "util/u_math.h"

#include "compiler/spirv/spirv.h"

#include "panvk_nir_rt.h"
#include "panvk_nir_rt_calls.h"
#include "panvk_nir_rt_pipeline.h"
#include "panvk_rt_launch.h"
#include "panvk_rt_sbt.h"
#include "panvk_rt_tuning.h"

#include "bvh/pan_bvh.h"

nir_def *
panvk_nir_rt_load_table(nir_builder *b,
                        const struct panvk_rt_compile_options *opts,
                        uint32_t field_offset, unsigned num_components,
                        unsigned bit_size)
{
   nir_def *table = nir_load_push_constant(
      b, 1, 64, nir_imm_int(b, (int32_t)opts->table_addr_offset),
      .base = opts->sysval_base);

   return nir_load_global(b, num_components, bit_size,
                          nir_iadd_imm(b, table, field_offset));
}

/* 四份表的地址在命令结构里的偏移。地址之后隔一个 VkDeviceSize 是大小，再隔一个
 * 是步长，因此步长的偏移是地址的偏移加 2 × sizeof(VkDeviceSize)（lavapipe 第
 * 230～232 行用同一算式）。 */
static const uint32_t
   panvk_rt_sbt_table_offsets[PANVK_RT_SBT_CALLABLE + 1] = {
      [PANVK_RT_SBT_RAYGEN] =
         offsetof(VkTraceRaysIndirectCommand2KHR, raygenShaderRecordAddress),
      [PANVK_RT_SBT_MISS] =
         offsetof(VkTraceRaysIndirectCommand2KHR, missShaderBindingTableAddress),
      [PANVK_RT_SBT_HIT] =
         offsetof(VkTraceRaysIndirectCommand2KHR, hitShaderBindingTableAddress),
      [PANVK_RT_SBT_CALLABLE] = offsetof(VkTraceRaysIndirectCommand2KHR,
                                         callableShaderBindingTableAddress),
};

struct panvk_rt_sbt_entry
panvk_nir_rt_load_sbt_entry(nir_builder *b,
                            const struct panvk_rt_compile_options *opts,
                            enum panvk_rt_sbt_table table, nir_def *index)
{
   assert(table <= PANVK_RT_SBT_CALLABLE);

   const uint32_t addr_offset = panvk_rt_sbt_table_offsets[table];

   nir_def *addr = panvk_nir_rt_load_table(b, opts, addr_offset, 1, 64);

   if (index != NULL) {
      /* 步长只取低 32 位：一条记录的地址由 32 位的下标乘步长再加基址算出，高
       * 32 位不起作用（lavapipe 第 230～233 行的同一做法）。 */
      nir_def *stride = panvk_nir_rt_load_table(
         b, opts, addr_offset + 2 * (uint32_t)sizeof(VkDeviceSize), 1, 32);

      addr = panvk_nir_rt_record_addr(b, addr, stride, index);
   }

   return (struct panvk_rt_sbt_entry){
      .handle = nir_load_global(b, 1, 32, addr),
      .record_ptr = nir_iadd_imm(b, addr, PANVK_RT_GROUP_HANDLE_SIZE),
   };
}

/* 读实例结点里的一个 3x4 矩阵：三行行主序，每行一个 vec4。偏移与写法同
 * panvk_nir_rt.c 的 panvk_nir_rt_enter_instance（第 485～492 行）；结点按 128
 * 字节对齐，行起点因此按 16 字节对齐。 */
void
panvk_nir_rt_load_matrix(nir_builder *b, nir_def *instance_addr, uint32_t offset,
                         nir_def *rows[3])
{
   for (unsigned i = 0; i < 3; i++)
      rows[i] = nir_load_global(
         b, 4, 32, nir_iadd_imm(b, instance_addr, offset + i * 16),
         .align_mul = 16, .align_offset = 0);
}

/* 三维向量与三行行主序 3x4 矩阵相乘，与 panvk_nir_rt.c 的
 * panvk_nir_rt_vec3_mat_mult（第 430～450 行）相同：起点带平移，方向不带。 */
nir_def *
panvk_nir_rt_vec3_mat_mult(nir_builder *b, nir_def *vec, nir_def *matrix[3],
                           bool translation)
{
   nir_def *result_components[3] = {
      nir_channel(b, matrix[0], 3),
      nir_channel(b, matrix[1], 3),
      nir_channel(b, matrix[2], 3),
   };

   for (unsigned i = 0; i < 3; ++i) {
      for (unsigned j = 0; j < 3; ++j) {
         nir_def *v = nir_fmul(b, nir_channels(b, vec, 1 << j),
                               nir_channels(b, matrix[i], 1 << j));
         result_components[i] =
            (translation || j) ? nir_fadd(b, result_components[i], v) : v;
      }
   }

   return nir_vec(b, result_components, 3);
}

/* 读实例结点里的一个 3x4 矩阵并取第 column 列。世界到物体与物体到世界两个系统值
 * 带 column 下标（nir_intrinsics.py 的两条 ray_*_to_* 声明带 COLUMN），返回矩阵的
 * 一列；lavapipe 第 960～984 行是同一做法。 */
nir_def *
panvk_nir_rt_load_matrix_column(nir_builder *b, nir_def *instance_addr,
                                uint32_t matrix_offset, unsigned column)
{
   nir_def *rows[3];
   panvk_nir_rt_load_matrix(b, instance_addr, matrix_offset, rows);

   nir_def *vals[3];
   for (unsigned i = 0; i < 3; i++)
      vals[i] = nir_channel(b, rows[i], column);

   return nir_vec(b, vals, 3);
}
