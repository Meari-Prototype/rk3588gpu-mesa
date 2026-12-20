/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

/* 光追管线的 NIR：第一段读派发表、按下标取着色器表项、按组句柄分派、光追系统值
 * 的降低与启动下标的计算；第二段是 trace_ray 的内联（单体路径），其中的遍历本体
 * 也供循环调度路径的遍历段使用（panvk_nir_rt_trace_ray_traverse）；第三段是整条
 * 管线单体路径的编译与两条路径的判定。循环调度路径的切分与调度循环在
 * panvk_nir_rt_calls.c。
 *
 * 参考：
 *   - 派发表的字段读取与表项：lavapipe 的 lvp_load_trace_ray_command_field 与
 *     lvp_load_sbt_entry（mesa:src/gallium/frontends/lavapipe
 *     /lvp_ray_tracing_pipeline.c 第 210～240 行）；命令结构是
 *     VkTraceRaysIndirectCommand2KHR（VK_KHR_ray_tracing_maintenance1）；
 *   - RADV 的表项与按句柄分派：mesa:src/amd/vulkan/nir/radv_nir_rt_stage_common.c
 *     第 14～35 行（radv_nir_load_sbt_entry）与第 103～157 行（二分与
 *     radv_visit_inlined_shaders）；
 *   - 系统值的逐项降低：lavapipe 第 862～1028 行（lvp_lower_ray_tracing_instr 的
 *     系统值一支）；越界返回与光线生成表项：第 1049～1067 行；
 *   - 启动下标：设计第 4 条（工作组大小 16×1×1、线性下标与三个维度的换算）；
 *   - 实例结点的字段偏移：bvh/pan_bvh.h 的 pan_bvh_instance_node；
 *   - trace_ray 的内联：lavapipe 第 725～860 行（lvp_trace_ray），两个回调第
 *     553～636 行（lvp_handle_aabb_intersection）与第 638～723 行
 *     （lvp_handle_triangle_intersection），报告点的降低第 480～551 行
 *     （lvp_lower_isec_intrinsic），忽略与终止第 893～909 行；状态变量第 257～
 *     285 行（lvp_ray_tracing_state）与第 352～366 行（lvp_ray_traversal_state）；
 *   - 阶段内联：RADV 把阶段克隆成临时着色器、在克隆上做降低再整份内联
 *     （radv_nir_rt_traversal_shader.c 第 361～404 行的 insert_inlined_shader 与
 *     第 406～536 行的 lower_any_hit_for_intersection、第 541～631 行的
 *     radv_nir_lower_intersection_shader）；trace_ray 的载荷操作数原样当作被调
 *     阶段的载荷基址：lavapipe 的 lvp_trace_ray（第 741 行）；
 *   - 整条管线的编译（单体路径）：lavapipe 的 lvp_compile_ray_tracing_pipeline 建
 *     计算着色器、越界返回、光线生成按句柄分派、收尾的几遍与暂存区大小（第 1030～
 *     1120 行），单体收尾的几遍另照 RADV 的 radv_nir_lower_rt_abi_monolithic
 *     （radv_nir_rt_stage_monolithic.c 第 457～516 行）；两条路径的判定照 RADV 的
 *     can_inline 与 can_use_monolithic（radv_pipeline_rt.c 第 587～634 行与第
 *     671～738 行）；
 *
 * 与参考不同处：
 *   - 派发表经推常量区里的 sysval rt_table_addr 取地址，不走 lavapipe 的 SSBO：
 *     设计第 5 条把命令结构的 64 位地址放进 struct panvk_compute_sysvals 的新一项，
 *     着色器读推常量，写法同 panvk_nir_lower_unaligned_dispatch.c；
 *   - load_ray_launch_id 由线性下标算出，lavapipe 直接用 gl_GlobalInvocationID：
 *     Mali 的派发是二维工作组网格（设计第 6 条），启动下标要按线性下标折算；
 *   - 越界判定按线性下标与三个维度的乘积比较，lavapipe 按三个维度逐个比较（第
 *     1050～1058 行）。光线号折成一维之后，逐维比较会漏掉"每一维都不超、下标
 *     落在网格外"的情形；
 *   - 按句柄分派逐组一个 if，与 lavapipe 第 843～851、1071～1082 行相同。RADV 在
 *     组数达到阈值时改成二分（第 103～157 行）；本驱动的单体路径限于阶段数少于
 *     50 的管线（设计第 3 条），组数不大，不另写二分；
 *   - 世界到物体、物体到世界两个矩阵的读取与相乘和 panvk_nir_rt.c 的
 *     panvk_nir_rt_enter_instance、panvk_nir_rt_vec3_mat_mult 相同，但那两个函数
 *     是文件内私有（不导出，本段只许调用不改），这里按同样的偏移与写法再写一份，
 *     两边必须一致；panvk_nir_lower_ray_queries.c 里另有一份同样的副本
 *     （panvk_rq_load_matrix、panvk_rq_vec3_mat_mult）；
 *   - 不用 nir_ubfe、nir_ibfe 与任何 *_amd 指令（bifrost 不设 has_bfe，背景知识
 *     第 4 条）：取低 24、16、4、8 位一律写 nir_iand_imm；
 *   - 两个回调里结束遍历用 nir_jump(nir_jump_break)（panvk_nir_rt.h 的回调约定），
 *     lavapipe 用 nir_break_if，跳出的是同一个循环；
 *   - 载荷与命中属性用固定的两个基址变量加偏移，不用 lavapipe 的
 *     load_shader_call_data_offset_lvp 指令与固定偏移 0（设计第 2 条、T24 的降法）；
 *   - 遍历的栈按 RK_VK_RT_STACK 的前一项放：缺省 private 照
 *     起点放私有内存（lavapipe 第 361 行的 local 数组，RADV 的
 *     MAX_SCRATCH_STACK_ENTRY_COUNT，76 项）；为 4～64 的项数 N 时放共享内存：
 *     本调用者的栈基址是调用者号 × 4，步长是工作组大小 × 4（16 调用者时为 64
 *     字节），每个工作组占 16 × N × 4 字节，加到着色器的 shared_size 上。单体
 *     路径与循环调度路径的遍历都在 panvk_rt_build_traversal 里建同一份栈描述；
 *   - 加速结构地址非 0 时才读头部的 bvh_offset（lavapipe 直接用操作数当基址，第
 *     802～804 行只判空不遍历）。数据布局见 bvh/pan_bvh.h 的
 *     pan_accel_struct_header，与 panvk_nir_lower_ray_queries.c 第 375～396 行同。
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

void
panvk_nir_rt_state_init(nir_shader *shader, struct panvk_nir_rt_state *state)
{
   *state = (struct panvk_nir_rt_state){
      .shader_record_ptr = nir_variable_create(shader, nir_var_shader_temp,
                                               glsl_uint64_t_type(),
                                               "rt.shader_record_ptr"),
      .tmin = nir_variable_create(shader, nir_var_shader_temp,
                                  glsl_float_type(), "rt.tmin"),
      .tmax = nir_variable_create(shader, nir_var_shader_temp,
                                  glsl_float_type(), "rt.tmax"),
      .origin = nir_variable_create(shader, nir_var_shader_temp,
                                    glsl_vec_type(3), "rt.origin"),
      .dir = nir_variable_create(shader, nir_var_shader_temp, glsl_vec_type(3),
                                 "rt.dir"),
      .instance_addr = nir_variable_create(shader, nir_var_shader_temp,
                                           glsl_uint64_t_type(),
                                           "rt.instance_addr"),
      .instance_id = nir_variable_create(shader, nir_var_shader_temp,
                                         glsl_int_type(), "rt.instance_id"),
      .instance_custom_index = nir_variable_create(
         shader, nir_var_shader_temp, glsl_int_type(),
         "rt.instance_custom_index"),
      .primitive_id = nir_variable_create(shader, nir_var_shader_temp,
                                          glsl_uint_type(), "rt.primitive_id"),
      .geometry_id_and_flags = nir_variable_create(
         shader, nir_var_shader_temp, glsl_uint_type(),
         "rt.geometry_id_and_flags"),
      .flags = nir_variable_create(shader, nir_var_shader_temp,
                                   glsl_uint_type(), "rt.flags"),
      .hit_kind = nir_variable_create(shader, nir_var_shader_temp,
                                      glsl_uint_type(), "rt.hit_kind"),
      .cull_mask = nir_variable_create(shader, nir_var_shader_temp,
                                       glsl_uint_type(), "rt.cull_mask"),
      .sbt_offset = nir_variable_create(shader, nir_var_shader_temp,
                                        glsl_uint_type(), "rt.sbt_offset"),
      .sbt_stride = nir_variable_create(shader, nir_var_shader_temp,
                                        glsl_uint_type(), "rt.sbt_stride"),
      .miss_index = nir_variable_create(shader, nir_var_shader_temp,
                                        glsl_uint_type(), "rt.miss_index"),
      .sbt_index = nir_variable_create(shader, nir_var_shader_temp,
                                       glsl_uint_type(), "rt.sbt_index"),
      .accept = nir_variable_create(shader, nir_var_shader_temp,
                                    glsl_bool_type(), "rt.accept"),
      .terminate = nir_variable_create(shader, nir_var_shader_temp,
                                       glsl_bool_type(), "rt.terminate"),
      .opaque = nir_variable_create(shader, nir_var_shader_temp,
                                    glsl_bool_type(), "rt.opaque"),
      .hit = nir_variable_create(shader, nir_var_shader_temp, glsl_bool_type(),
                                 "rt.hit"),
      .payload_base = nir_variable_create(shader, nir_var_shader_temp,
                                          glsl_int_type(),
                                          PANVK_RT_PAYLOAD_BASE_VAR),
      .hit_attrib_base = nir_variable_create(shader, nir_var_shader_temp,
                                             glsl_int_type(),
                                             PANVK_RT_HIT_ATTRIB_BASE_VAR),
   };
}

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

/* 阶段 NIR 是否为空壳（无任何非跳转指令，如 recursiveTraces 里的空 any-hit）。
 * 空任意命中对候选状态无副作用，跳过其分派与 SBT 读取等价于执行它。 */
static bool
panvk_rt_stage_is_empty(const nir_shader *nir)
{
   if (nir == NULL)
      return true;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_jump) {
            nir_jump_type jt = nir_instr_as_jump(instr)->type;
            if (jt == nir_jump_return || jt == nir_jump_halt)
               continue;
         }
         return false;
      }
   }

   return true;
}

static int
panvk_rt_cmp_u32(const void *a, const void *b)
{
   const uint32_t va = *(const uint32_t *)a;
   const uint32_t vb = *(const uint32_t *)b;

   return va < vb ? -1 : (va > vb ? 1 : 0);
}

/* 生成 handle 属于 handles[0..count-1] 的布尔条件：排序去重后合并连续区间
 * [lo, hi]，单值用 handle == lo，区间用无符号差 (handle - lo) <= (hi - lo)。 */
static nir_def *
panvk_rt_match_handles(nir_builder *b, nir_def *handle, uint32_t *handles,
                       uint32_t count)
{
   assert(count > 0);
   if (count > 1)
      qsort(handles, count, sizeof(*handles), panvk_rt_cmp_u32);

   nir_def *cond = NULL;
   uint32_t i = 0;

   while (i < count) {
      const uint32_t lo = handles[i];
      uint32_t hi = lo;

      while (i + 1 < count &&
             (handles[i + 1] == hi || handles[i + 1] == hi + 1)) {
         hi = handles[i + 1];
         i++;
      }

      nir_def *run;
      if (lo == hi) {
         run = nir_ieq_imm(b, handle, (int)lo);
      } else {
         nir_def *diff = nir_iadd_imm(b, handle, -(int32_t)lo);
         run = nir_uge(b, nir_imm_int(b, (int)(hi - lo)), diff);
      }

      cond = cond == NULL ? run : nir_ior(b, cond, run);
      i++;
   }

   return cond;
}

typedef void (*panvk_rt_group_key_fn)(const struct panvk_rt_pipeline *pipeline,
                                      const struct panvk_rt_group *group,
                                      const void **k0, const void **k1);

/* 按组句柄分派并对相同阶段主体去重：把指向同一份 NIR（相交组另比对非空任意命中
 * NIR）的多个组归为同类、合并连续句柄区间，每类只生成一次 if 并内联一份主体。
 * k0 为 NULL（单测构造的空 NIR）时不做合并，沿用逐组展开。 */
static void
panvk_rt_dispatch_by_stage(nir_builder *b,
                           const struct panvk_rt_pipeline *pipeline,
                           nir_def *handle, panvk_rt_group_select_fn select,
                           panvk_rt_group_key_fn key_fn,
                           panvk_rt_group_emit_fn emit, void *data)
{
   if (pipeline->group_count == 0)
      return;

   bool *done = calloc(pipeline->group_count, sizeof(*done));
   uint32_t *handles = malloc(pipeline->group_count * sizeof(*handles));

   assert(done != NULL && handles != NULL);

   for (uint32_t i = 0; i < pipeline->group_count; i++) {
      if (done[i])
         continue;

      const struct panvk_rt_group *group = &pipeline->groups[i];

      if (group->handle == 0)
         continue;

      if (select != NULL && !select(i, group, data))
         continue;

      const void *k0 = NULL;
      const void *k1 = NULL;
      key_fn(pipeline, group, &k0, &k1);

      uint32_t hcount = 0;
      handles[hcount++] = group->handle;
      done[i] = true;

      if (k0 != NULL) {
         for (uint32_t j = i + 1; j < pipeline->group_count; j++) {
            if (done[j])
               continue;

            const struct panvk_rt_group *other = &pipeline->groups[j];

            if (other->handle == 0)
               continue;

            if (select != NULL && !select(j, other, data))
               continue;

            const void *ok0 = NULL;
            const void *ok1 = NULL;
            key_fn(pipeline, other, &ok0, &ok1);

            if (ok0 == k0 && ok1 == k1) {
               handles[hcount++] = other->handle;
               done[j] = true;
            }
         }
      }

      nir_def *cond = panvk_rt_match_handles(b, handle, handles, hcount);

      nir_push_if(b, cond);
      {
         emit(b, i, group, data);
      }
      nir_pop_if(b, NULL);
   }

   free(handles);
   free(done);
}

nir_def *
panvk_nir_rt_linear_index(nir_builder *b)
{
   /* Mali 上 JOB_OFFSET 不作用于硬件 wg_id（csf/panvk_vX_cmd_dispatch.c），
    * 拆片派发的长方体起点经 sysval base（load_base_workgroup_id）传入。直接调
    * nir_load_workgroup_id 不会由 nir_lower_system_values 或
    * nir_lower_compute_system_values 自动加基号，必须在此显式加上。 */
   nir_def *workgroup_id =
      nir_iadd(b, nir_load_workgroup_id(b), nir_load_base_workgroup_id(b, 32));
   nir_def *num_workgroups = nir_load_num_workgroups(b);
   nir_def *local_id = nir_load_local_invocation_id(b);
   nir_def *local_size = nir_load_workgroup_size(b);

   nir_def *cell = nir_iadd(
      b, nir_imul(b, nir_channel(b, workgroup_id, 1),
                  nir_channel(b, num_workgroups, 0)),
      nir_channel(b, workgroup_id, 0));

   return nir_iadd(b, nir_imul(b, cell, nir_channel(b, local_size, 0)),
                   nir_channel(b, local_id, 0));
}

/* 启动下标的 4×4 小块排布（panvk_rt_launch.h 文件头）。旋钮 RK_VK_RT_SWIZZLE 在编译
 * 时定（进编译环境与着色器缓存键），w 与 h 在派发时才知道，因此旋钮打开时两种排布
 * 都编出来，按"w 与 h 都不小于 4"用 bcsel 选：这几个函数在系统值降低遍
 * （nir_shader_intrinsics_pass）里调用，不在那里插控制流；条件对整次派发相同。
 * 旋钮关闭时只编按行排布的一份，与起点逐句相同。
 *
 * 组内号取线性下标的低 4 位：线性下标 = 组的线性号 × 工作组大小 + 组内号，工作组
 * 大小是 16（panvk_nir_rt_linear_index 读 workgroup_size，编出的 local size 是
 * PANVK_RT_LAUNCH_WORKGROUP_SIZE）。 */
static_assert(PANVK_RT_LAUNCH_WORKGROUP_SIZE == 16,
              "the 4x4 tile layout takes the lane from the low 4 index bits");

static bool
panvk_nir_rt_swizzle(void)
{
   return panvk_rt_tuning_get()->swizzle != 0;
}

/* 与 panvk_rt_launch.h 的 panvk_rt_launch_tiled 同义（旋钮另判） */
static nir_def *
panvk_nir_rt_launch_tiled(nir_builder *b, nir_def *launch_size)
{
   return nir_iand(
      b, nir_uge_imm(b, nir_channel(b, launch_size, 0), PANVK_RT_LAUNCH_TILE),
      nir_uge_imm(b, nir_channel(b, launch_size, 1), PANVK_RT_LAUNCH_TILE));
}

static nir_def *
panvk_nir_rt_launch_id_rows(nir_builder *b, nir_def *linear_index,
                            nir_def *launch_size)
{
   nir_def *width = nir_channel(b, launch_size, 0);
   nir_def *height = nir_channel(b, launch_size, 1);

   nir_def *x = nir_umod(b, linear_index, width);
   nir_def *y_and_z = nir_udiv(b, linear_index, width);
   nir_def *y = nir_umod(b, y_and_z, height);
   nir_def *z = nir_udiv(b, y_and_z, height);

   return nir_vec3(b, x, y, z);
}

/* 与 panvk_rt_launch.h 的 panvk_rt_launch_id 按小块排布的一支逐句对应。w 或 h 小于 4
 * 时算出的值被 bcsel 丢弃；w、h 不为 0 时 tiles_x 与 tiles_y 至少为 1，除数不为 0，
 * w 或 h 为 0 时三维之积为 0，这次派发没有调用者（直接派发不派，换算着色器写 0 组）。 */
static nir_def *
panvk_nir_rt_launch_id_tiles(nir_builder *b, nir_def *linear_index,
                             nir_def *launch_size)
{
   nir_def *width = nir_channel(b, launch_size, 0);
   nir_def *height = nir_channel(b, launch_size, 1);

   nir_def *tile = nir_ushr_imm(b, linear_index, 4);
   nir_def *lane = nir_iand_imm(b, linear_index, 15);
   nir_def *u = nir_ior(b, nir_iand_imm(b, lane, 1),
                        nir_iand_imm(b, nir_ushr_imm(b, lane, 1), 2));
   nir_def *v = nir_ior(b, nir_iand_imm(b, nir_ushr_imm(b, lane, 1), 1),
                        nir_iand_imm(b, nir_ushr_imm(b, lane, 2), 2));

   nir_def *tiles_x = nir_ushr_imm(b, nir_iadd_imm(b, width, 3), 2);
   nir_def *tiles_y = nir_ushr_imm(b, nir_iadd_imm(b, height, 3), 2);
   nir_def *plane = nir_imul(b, tiles_x, tiles_y);
   nir_def *r = nir_umod(b, tile, plane);

   nir_def *x = nir_iadd(b, nir_ishl_imm(b, nir_umod(b, r, tiles_x), 2), u);
   nir_def *y = nir_iadd(b, nir_ishl_imm(b, nir_udiv(b, r, tiles_x), 2), v);
   nir_def *z = nir_udiv(b, tile, plane);

   return nir_vec3(b, x, y, z);
}

nir_def *
panvk_nir_rt_launch_id(nir_builder *b, nir_def *linear_index,
                       nir_def *launch_size)
{
   nir_def *rows = panvk_nir_rt_launch_id_rows(b, linear_index, launch_size);

   if (!panvk_nir_rt_swizzle())
      return rows;

   return nir_bcsel(b, panvk_nir_rt_launch_tiled(b, launch_size),
                    panvk_nir_rt_launch_id_tiles(b, linear_index, launch_size),
                    rows);
}

nir_def *
panvk_nir_rt_launch_out_of_bounds(nir_builder *b, nir_def *linear_index,
                                  nir_def *launch_size)
{
   nir_def *total = nir_imul(b, nir_channel(b, launch_size, 0),
                             nir_channel(b, launch_size, 1));
   total = nir_imul(b, total, nir_channel(b, launch_size, 2));

   nir_def *rows = nir_uge(b, linear_index, total);

   if (!panvk_nir_rt_swizzle())
      return rows;

   /* 小块排布：启动下标的任一维不小于对应维度即越界。小块边上多出来的格子与网格
    * 折成二维时多出来的组（z ≥ d）都在这里挡掉（与 panvk_rt_launch_out_of_bounds
    * 同义）。 */
   nir_def *id = panvk_nir_rt_launch_id_tiles(b, linear_index, launch_size);
   nir_def *tiles = nir_ior(
      b,
      nir_ior(b, nir_uge(b, nir_channel(b, id, 0), nir_channel(b, launch_size, 0)),
              nir_uge(b, nir_channel(b, id, 1), nir_channel(b, launch_size, 1))),
      nir_uge(b, nir_channel(b, id, 2), nir_channel(b, launch_size, 2)));

   return nir_bcsel(b, panvk_nir_rt_launch_tiled(b, launch_size), tiles, rows);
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

struct panvk_nir_rt_lower_ctx {
   const struct panvk_nir_rt_state *state;
   const struct panvk_rt_compile_options *opts;
};

/* 光追系统值逐项的替换，照 lavapipe 第 894～1012 行。返回真表示这一条被替换。 */
static bool
panvk_nir_rt_lower_sysval_instr(nir_builder *b, nir_intrinsic_instr *intr,
                                void *data)
{
   const struct panvk_nir_rt_lower_ctx *ctx = data;
   const struct panvk_nir_rt_state *state = ctx->state;
   nir_def *def = NULL;

   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_ray_launch_id: {
      nir_def *launch_size = panvk_nir_rt_load_table(
         b, ctx->opts, offsetof(VkTraceRaysIndirectCommand2KHR, width), 3, 32);

      def = panvk_nir_rt_launch_id(b, panvk_nir_rt_linear_index(b),
                                   launch_size);
      break;
   }
   case nir_intrinsic_load_ray_launch_size:
      def = panvk_nir_rt_load_table(
         b, ctx->opts, offsetof(VkTraceRaysIndirectCommand2KHR, width), 3, 32);
      break;
   case nir_intrinsic_load_shader_record_ptr:
      def = nir_load_var(b, state->shader_record_ptr);
      break;
   case nir_intrinsic_load_ray_t_min:
      def = nir_load_var(b, state->tmin);
      break;
   case nir_intrinsic_load_ray_t_max:
      def = nir_load_var(b, state->tmax);
      break;
   case nir_intrinsic_load_ray_world_origin:
      def = nir_load_var(b, state->origin);
      break;
   case nir_intrinsic_load_ray_world_direction:
      def = nir_load_var(b, state->dir);
      break;
   case nir_intrinsic_load_ray_instance_custom_index:
      /* 遍历回调在接受命中时从实例结点读出，记在状态变量里；从光线查询记出的
       * 命中对象执行着色时按命中对象里的值写回。 */
      def = nir_load_var(b, state->instance_custom_index);
      break;
   case nir_intrinsic_load_primitive_id:
      def = nir_load_var(b, state->primitive_id);
      break;
   case nir_intrinsic_load_ray_geometry_index:
      /* 低 28 位是几何号，最高位是不透明标志 */
      def = nir_iand_imm(b, nir_load_var(b, state->geometry_id_and_flags),
                         0xfffffffu);
      break;
   case nir_intrinsic_load_instance_id:
      def = nir_load_var(b, state->instance_id);
      break;
   case nir_intrinsic_load_ray_flags:
      def = nir_load_var(b, state->flags);
      break;
   case nir_intrinsic_load_ray_hit_kind:
      def = nir_load_var(b, state->hit_kind);
      break;
   case nir_intrinsic_load_ray_world_to_object: {
      nir_def *instance_addr = nir_load_var(b, state->instance_addr);

      def = panvk_nir_rt_load_matrix_column(
         b, instance_addr, offsetof(struct pan_bvh_instance_node, wto_matrix),
         nir_intrinsic_column(intr));
      break;
   }
   case nir_intrinsic_load_ray_object_to_world: {
      nir_def *instance_addr = nir_load_var(b, state->instance_addr);

      def = panvk_nir_rt_load_matrix_column(
         b, instance_addr, offsetof(struct pan_bvh_instance_node, otw_matrix),
         nir_intrinsic_column(intr));
      break;
   }
   case nir_intrinsic_load_ray_object_origin: {
      nir_def *rows[3];

      panvk_nir_rt_load_matrix(
         b, nir_load_var(b, state->instance_addr),
         offsetof(struct pan_bvh_instance_node, wto_matrix), rows);

      def = panvk_nir_rt_vec3_mat_mult(b, nir_load_var(b, state->origin), rows,
                                       true);
      break;
   }
   case nir_intrinsic_load_ray_object_direction: {
      nir_def *rows[3];

      panvk_nir_rt_load_matrix(
         b, nir_load_var(b, state->instance_addr),
         offsetof(struct pan_bvh_instance_node, wto_matrix), rows);

      def = panvk_nir_rt_vec3_mat_mult(b, nir_load_var(b, state->dir), rows,
                                       false);
      break;
   }
   case nir_intrinsic_load_cull_mask:
      /* 可见性掩码只取低 8 位 */
      def = nir_iand_imm(b, nir_load_var(b, state->cull_mask), 0xffu);
      break;
   default:
      return false;
   }

   nir_def_rewrite_uses(&intr->def, def);
   nir_instr_remove(&intr->instr);

   return true;
}

bool
panvk_nir_rt_lower_sysvals(nir_shader *shader,
                           const struct panvk_nir_rt_state *state,
                           const struct panvk_rt_compile_options *opts)
{
   /* 回调的 data 是 void *（nir_shader_intrinsics_pass 的约定），变量本身不改成
    * const，里面的两个指针仍是 const。 */
   struct panvk_nir_rt_lower_ctx ctx = {
      .state = state,
      .opts = opts,
   };

   return nir_shader_intrinsics_pass(shader, panvk_nir_rt_lower_sysval_instr,
                                     nir_metadata_none, &ctx);
}

/* ===== 第二段：trace_ray 的内联 ===== */

/* 私有遍历栈的项数，与 panvk_nir_lower_ray_queries.c 的
 * PANVK_RT_MAX_SCRATCH_STACK_ENTRIES 相同，照 RADV 的
 * MAX_SCRATCH_STACK_ENTRY_COUNT：遍历支持按父链接回溯，栈里丢掉一些待访问结点
 * 只是变慢。两处必须一致。 */
#define PANVK_RT_TRACE_STACK_ENTRIES 76

/* 三角形命中的命中种类，即 SpvHitKindFrontFacingTriangleKHR 与
 * SpvHitKindBackFacingTriangleKHR 的值（lavapipe 第 664 行用同样两个立即数）。 */
#define PANVK_RT_HIT_KIND_FRONT_FACING 0xfeu
#define PANVK_RT_HIT_KIND_BACK_FACING 0xffu

/* 内联阶段着色器时两侧的八个状态变量。目标侧是外层着色器里的那一套：顶层是管线
 * 着色器自己的 panvk_nir_rt_state；相交着色器在报告点内联本组的任意命中时，目标侧
 * 是相交阶段那份临时着色器里的同名变量，整份临时着色器再内联进管线时映射一次。 */
struct panvk_rt_inline_vars {
   nir_variable *payload_base;
   nir_variable *hit_attrib_base;
   nir_variable *tmin;
   nir_variable *tmax;
   nir_variable *hit_kind;
   nir_variable *accept;
   nir_variable *terminate;
   nir_variable *opaque;
};

/* 内联一个阶段时的接线：管线、编译选项与目标侧的变量。 */
struct panvk_rt_inline_env {
   const struct panvk_rt_pipeline *pipeline;
   const struct panvk_rt_compile_options *compile;
   struct panvk_rt_inline_vars *vars;
};

/* 遍历回调与按句柄分派透传的数据：本次 trace_ray 的接线。 */
struct panvk_rt_trace_ctx {
   const struct panvk_nir_rt_trace_opts *opts;
};

static nir_variable *
panvk_rt_find_shader_var(nir_shader *shader, const char *name)
{
   nir_foreach_variable_with_modes(var, shader, nir_var_shader_temp) {
      if (var->name != NULL && strcmp(var->name, name) == 0)
         return var;
   }

   return NULL;
}

/* 两个基址变量：已有的用它，没有的补建一个（阶段没有这类访问时，取值不起作用）。 */
static nir_variable *
panvk_rt_base_var(nir_shader *shader, nir_variable *var, const char *name)
{
   if (var != NULL)
      return var;

   return nir_variable_create(shader, nir_var_shader_temp, glsl_int_type(),
                              name);
}

/* 临时着色器里的一套变量。两个基址取阶段自己的（T24 建的固定名变量），没有就
 * 补建；其余六项新造，内联时按指针映射到外层。 */
static void
panvk_rt_inline_vars_init(nir_shader *shader, struct panvk_rt_inline_vars *vars)
{
   *vars = (struct panvk_rt_inline_vars){
      .payload_base = panvk_rt_base_var(
         shader, panvk_rt_find_shader_var(shader, PANVK_RT_PAYLOAD_BASE_VAR),
         PANVK_RT_PAYLOAD_BASE_VAR),
      .hit_attrib_base = panvk_rt_base_var(
         shader, panvk_rt_find_shader_var(shader, PANVK_RT_HIT_ATTRIB_BASE_VAR),
         PANVK_RT_HIT_ATTRIB_BASE_VAR),
      .tmin = nir_variable_create(shader, nir_var_shader_temp,
                                  glsl_float_type(), "rt.tmin"),
      .tmax = nir_variable_create(shader, nir_var_shader_temp,
                                  glsl_float_type(), "rt.tmax"),
      .hit_kind = nir_variable_create(shader, nir_var_shader_temp,
                                      glsl_uint_type(), "rt.hit_kind"),
      .accept = nir_variable_create(shader, nir_var_shader_temp,
                                    glsl_bool_type(), "rt.accept"),
      .terminate = nir_variable_create(shader, nir_var_shader_temp,
                                       glsl_bool_type(), "rt.terminate"),
      .opaque = nir_variable_create(shader, nir_var_shader_temp,
                                    glsl_bool_type(), "rt.opaque"),
   };
}

static void
panvk_rt_inline_vars_from_state(struct panvk_nir_rt_state *state,
                                struct panvk_rt_inline_vars *vars)
{
   *vars = (struct panvk_rt_inline_vars){
      .payload_base = state->payload_base,
      .hit_attrib_base = state->hit_attrib_base,
      .tmin = state->tmin,
      .tmax = state->tmax,
      .hit_kind = state->hit_kind,
      .accept = state->accept,
      .terminate = state->terminate,
      .opaque = state->opaque,
   };
}

static void
panvk_rt_inline_stage_with_vars(nir_builder *b,
                                const struct panvk_rt_inline_env *env,
                                struct panvk_rt_inline_vars *dst,
                                uint32_t stage_index,
                                const struct panvk_rt_group *group);

/* 报告点的降低，照 lavapipe 的 lvp_lower_isec_intrinsic（第 480～551 行）：
 *   - 先取接受、tmax、命中种类的旧值，把提交标记置假；
 *   - 命中在 [tmin, tmax] 内、且不是"已终止且已接受"时接受它：置 accept、更新
 *     tmax 与命中种类，候选不透明时内联本组的任意命中；
 *   - 任意命中要求结束时从相交着色器返回；
 *   - 接受则置提交标记，不接受则三项全部回滚；
 *   - 这条指令的结果换成提交标记的值，即报告是否被接受。
 * 与 lavapipe 的不同：任意命中是整份内联的（本驱动的阶段不是 nir_function），它
 * 的 ignore 与 terminate 已在自己的内联里降成写状态变量加返回，因此这里读
 * state->terminate 判断它是否要求结束，与第 526～531 行一致。 */
static void
panvk_rt_lower_report_intersection(nir_builder *b, nir_intrinsic_instr *intr,
                                   const struct panvk_rt_inline_env *env,
                                   const struct panvk_rt_group *group)
{
   b->cursor = nir_after_instr(&intr->instr);

   nir_def *t = intr->src[0].ssa;
   nir_def *hit_kind = intr->src[1].ssa;

   nir_def *prev_accept = nir_load_var(b, env->vars->accept);
   nir_def *prev_tmax = nir_load_var(b, env->vars->tmax);
   nir_def *prev_hit_kind = nir_load_var(b, env->vars->hit_kind);

   nir_variable *commit =
      nir_local_variable_create(b->impl, glsl_bool_type(), "commit");
   nir_store_var(b, commit, nir_imm_false(b), 0x1);

   nir_def *in_range =
      nir_iand(b, nir_fge(b, t, nir_load_var(b, env->vars->tmin)),
               nir_fge(b, nir_load_var(b, env->vars->tmax), t));
   nir_def *terminated = nir_iand(b, nir_load_var(b, env->vars->terminate),
                                  nir_load_var(b, env->vars->accept));

   nir_push_if(b, nir_iand(b, in_range, nir_inot(b, terminated)));
   {
      nir_store_var(b, env->vars->accept, nir_imm_true(b), 0x1);
      nir_store_var(b, env->vars->tmax, t, 0x1);
      nir_store_var(b, env->vars->hit_kind, hit_kind, 0x1);

      if (group != NULL && group->any_hit != VK_SHADER_UNUSED_KHR &&
          !panvk_rt_stage_is_empty(env->pipeline->stages[group->any_hit].nir)) {
         nir_def *prev_terminate = nir_load_var(b, env->vars->terminate);
         nir_store_var(b, env->vars->terminate, nir_imm_false(b), 0x1);

         nir_push_if(b, nir_inot(b, nir_load_var(b, env->vars->opaque)));
         {
            panvk_rt_inline_stage_with_vars(b, env, env->vars, group->any_hit,
                                            NULL);
         }
         nir_pop_if(b, NULL);

         nir_def *terminate = nir_load_var(b, env->vars->terminate);
         nir_store_var(b, env->vars->terminate,
                       nir_ior(b, terminate, prev_terminate), 0x1);

         nir_push_if(b, terminate);
         {
            nir_jump(b, nir_jump_return);
         }
         nir_pop_if(b, NULL);
      }

      nir_push_if(b, nir_load_var(b, env->vars->accept));
      {
         nir_store_var(b, commit, nir_imm_true(b), 0x1);
      }
      nir_push_else(b, NULL);
      {
         nir_store_var(b, env->vars->accept, prev_accept, 0x1);
         nir_store_var(b, env->vars->tmax, prev_tmax, 0x1);
         nir_store_var(b, env->vars->hit_kind, prev_hit_kind, 0x1);
      }
      nir_pop_if(b, NULL);
   }
   nir_pop_if(b, NULL);

   nir_def_replace(&intr->def, nir_load_var(b, commit));
}

struct panvk_rt_stage_lower_data {
   const struct panvk_rt_inline_env *env;
   const struct panvk_rt_group *group;
};

/* 阶段内联前逐条降低：三条光追指令（任意命中的忽略与终止、相交着色器的报告点）
 * 与 nir_jump_halt。照 lavapipe 第 868～909 行；halt 换成返回是为了让随后的
 * nir_lower_returns 能处理（lavapipe 第 870～873 行同）。返回一律先降成控制流
 * 再内联：内联之后它落在调用方的那段代码里，只结束本阶段的区域。 */
static bool
panvk_rt_lower_stage_instr(nir_builder *b, nir_instr *instr, void *data)
{
   struct panvk_rt_stage_lower_data *lower = data;

   if (instr->type == nir_instr_type_jump) {
      nir_jump_instr *jump = nir_instr_as_jump(instr);

      if (jump->type != nir_jump_halt)
         return false;

      jump->type = nir_jump_return;

      return true;
   }

   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_ignore_ray_intersection:
      b->cursor = nir_after_instr(instr);
      nir_store_var(b, lower->env->vars->accept, nir_imm_false(b), 0x1);

      /* 外面套一个 if 是 lavapipe 的写法（第 896～898 行）：生成的返回不必手工
       * 修补控制流，由随后的 nir_lower_returns 一并处理。 */
      nir_push_if(b, nir_imm_true(b));
      nir_jump(b, nir_jump_return);
      nir_pop_if(b, NULL);
      nir_instr_remove(instr);

      return true;
   case nir_intrinsic_terminate_ray:
      b->cursor = nir_after_instr(instr);
      nir_store_var(b, lower->env->vars->accept, nir_imm_true(b), 0x1);
      nir_store_var(b, lower->env->vars->terminate, nir_imm_true(b), 0x1);

      nir_push_if(b, nir_imm_true(b));
      nir_jump(b, nir_jump_return);
      nir_pop_if(b, NULL);
      nir_instr_remove(instr);

      return true;
   case nir_intrinsic_report_ray_intersection:
      panvk_rt_lower_report_intersection(b, intr, lower->env, lower->group);

      return true;
   default:
      return false;
   }
}

static void
panvk_rt_inline_stage_with_vars(nir_builder *b,
                                const struct panvk_rt_inline_env *env,
                                struct panvk_rt_inline_vars *dst,
                                uint32_t stage_index,
                                const struct panvk_rt_group *group)
{
   const struct panvk_rt_stage *stage = &env->pipeline->stages[stage_index];
   void *mem_ctx = ralloc_context(NULL);
   nir_shader *tmp = nir_shader_clone(mem_ctx, stage->nir);
   nir_function_impl *impl = nir_shader_get_entrypoint(tmp);

   struct panvk_rt_inline_vars src;
   panvk_rt_inline_vars_init(tmp, &src);

   struct panvk_rt_inline_env tmp_env = {
      .pipeline = env->pipeline,
      .compile = env->compile,
      .vars = &src,
   };

   struct panvk_rt_stage_lower_data lower = {
      .env = &tmp_env,
      .group = group,
   };
   nir_function_instructions_pass(impl, panvk_rt_lower_stage_instr,
                                  nir_metadata_control_flow, &lower);

   /* 降返回用整份着色器的 nir_lower_returns：它先跑 nir_opt_remove_phis 去掉只剩一个
    * 来源的 phi，再降返回。直接调 nir_lower_returns_impl 时，if 的一支返回、另一支
    * 落到后面而 if 之后的块以 phi 开头，会撞上 mesa:src/compiler/nir/
    * nir_lower_returns.c 的 lower_returns_in_if 里的断言（断言的注释写明这类 phi 应先
    * 由 opt_remove_phis 去掉）。阶段 NIR 是预处理过的 SSA，halt 换成的返回落在某一支
    * 的末尾时，合并块只剩另一支一个前驱，其中的 phi 就只有一个来源。RADV 内联阶段
    * 之前同样调整份着色器的这一遍（radv_nir_rt_stage_monolithic.c 内联最近命中与
    * 未命中、radv_nir_rt_traversal_shader.c 内联任意命中与相交）。临时着色器只有入口
    * 一个函数，两者降的范围相同。 */
   nir_lower_returns(tmp);

   dst->payload_base =
      panvk_rt_base_var(b->shader, dst->payload_base, PANVK_RT_PAYLOAD_BASE_VAR);
   dst->hit_attrib_base = panvk_rt_base_var(
      b->shader, dst->hit_attrib_base, PANVK_RT_HIT_ATTRIB_BASE_VAR);

   /* 八个变量按指针映射到目标侧；阶段自己的其余变量由 nir_inline_function_impl
    * 克隆进目标着色器（nir_functions.c 第 148～156 行）。 */
   struct hash_table *remap = _mesa_pointer_hash_table_create(mem_ctx);

#define MAP_VAR(field) _mesa_hash_table_insert(remap, src.field, dst->field)

   MAP_VAR(payload_base);
   MAP_VAR(hit_attrib_base);
   MAP_VAR(tmin);
   MAP_VAR(tmax);
   MAP_VAR(hit_kind);
   MAP_VAR(accept);
   MAP_VAR(terminate);
   MAP_VAR(opaque);

#undef MAP_VAR

   nir_inline_function_impl(b, impl, NULL, remap);

   ralloc_free(mem_ctx);
}

void
panvk_nir_rt_inline_stage(nir_builder *b,
                          const struct panvk_nir_rt_trace_opts *opts,
                          uint32_t stage_index,
                          const struct panvk_rt_group *group)
{
   assert(stage_index < opts->pipeline->stage_count);

   struct panvk_rt_inline_vars dst;

   panvk_rt_inline_vars_from_state(opts->state, &dst);

   const struct panvk_rt_inline_env env = {
      .pipeline = opts->pipeline,
      .compile = opts->compile,
      .vars = &dst,
   };

   panvk_rt_inline_stage_with_vars(b, &env, &dst, stage_index, group);
}

/* 组的挑选：按组里有没有对应的阶段。未命中、光线生成与可调用三种阶段都在一般组
 * 里（T23 的组表），未命中再按阶段种类挑一次。 */
static bool
panvk_rt_select_any_hit(uint32_t group_index, const struct panvk_rt_group *group,
                        void *data)
{
   const struct panvk_rt_trace_ctx *ctx = data;

   (void)group_index;

   return group->any_hit != VK_SHADER_UNUSED_KHR &&
          !panvk_rt_stage_is_empty(
             ctx->opts->pipeline->stages[group->any_hit].nir);
}

static void
panvk_rt_key_any_hit(const struct panvk_rt_pipeline *pipeline,
                     const struct panvk_rt_group *group, const void **k0,
                     const void **k1)
{
   *k0 = pipeline->stages[group->any_hit].nir;
   *k1 = NULL;
}

static void
panvk_rt_key_intersection(const struct panvk_rt_pipeline *pipeline,
                          const struct panvk_rt_group *group, const void **k0,
                          const void **k1)
{
   *k0 = pipeline->stages[group->intersection].nir;
   if (group->any_hit != VK_SHADER_UNUSED_KHR &&
       !panvk_rt_stage_is_empty(pipeline->stages[group->any_hit].nir))
      *k1 = pipeline->stages[group->any_hit].nir;
   else
      *k1 = NULL;
}

static void
panvk_rt_key_closest_hit(const struct panvk_rt_pipeline *pipeline,
                         const struct panvk_rt_group *group, const void **k0,
                         const void **k1)
{
   *k0 = pipeline->stages[group->closest_hit].nir;
   *k1 = NULL;
}

static void
panvk_rt_key_general(const struct panvk_rt_pipeline *pipeline,
                     const struct panvk_rt_group *group, const void **k0,
                     const void **k1)
{
   *k0 = pipeline->stages[group->general].nir;
   *k1 = NULL;
}

static bool
panvk_rt_select_intersection(uint32_t group_index,
                             const struct panvk_rt_group *group, void *data)
{
   (void)group_index;
   (void)data;

   return group->intersection != VK_SHADER_UNUSED_KHR;
}

static bool
panvk_rt_select_closest_hit(uint32_t group_index,
                            const struct panvk_rt_group *group, void *data)
{
   (void)group_index;
   (void)data;

   return group->closest_hit != VK_SHADER_UNUSED_KHR;
}

static bool
panvk_rt_select_miss(uint32_t group_index, const struct panvk_rt_group *group,
                     void *data)
{
   const struct panvk_rt_trace_ctx *ctx = data;

   (void)group_index;

   return group->general != VK_SHADER_UNUSED_KHR &&
          ctx->opts->pipeline->stages[group->general].stage == MESA_SHADER_MISS;
}

/* 组的动作：内联组里的那个阶段。相交着色器带上本组，报告点内联本组的任意命中。 */
static void
panvk_rt_emit_any_hit(nir_builder *b, uint32_t group_index,
                      const struct panvk_rt_group *group, void *data)
{
   const struct panvk_rt_trace_ctx *ctx = data;

   (void)group_index;

   panvk_nir_rt_inline_stage(b, ctx->opts, group->any_hit, NULL);
}

static void
panvk_rt_emit_intersection(nir_builder *b, uint32_t group_index,
                           const struct panvk_rt_group *group, void *data)
{
   const struct panvk_rt_trace_ctx *ctx = data;

   (void)group_index;

   panvk_nir_rt_inline_stage(b, ctx->opts, group->intersection, group);
}

static void
panvk_rt_emit_closest_hit(nir_builder *b, uint32_t group_index,
                          const struct panvk_rt_group *group, void *data)
{
   const struct panvk_rt_trace_ctx *ctx = data;

   (void)group_index;

   panvk_nir_rt_inline_stage(b, ctx->opts, group->closest_hit, NULL);
}

static void
panvk_rt_emit_miss(nir_builder *b, uint32_t group_index,
                   const struct panvk_rt_group *group, void *data)
{
   const struct panvk_rt_trace_ctx *ctx = data;

   (void)group_index;

   panvk_nir_rt_inline_stage(b, ctx->opts, group->general, NULL);
}

/* 一条光线标志位，照 RADV 的 radv_test_flag（radv_nir_rt_common.c 第 769～780
 * 行）：set_flags 与 unset_flags 是编译期已知的位，其余现场测试。panvk_nir_rt.h 的
 * AABB 回调不带 ray_flags 参数，terminate_on_first_hit 从这里取。 */
static nir_def *
panvk_rt_test_ray_flag(nir_builder *b,
                       const struct panvk_ray_traversal_args *args,
                       uint32_t bit)
{
   if (args->set_flags & bit)
      return nir_imm_true(b);

   if (args->unset_flags & bit)
      return nir_imm_false(b);

   return nir_test_mask(b, args->flags, bit);
}

/* 命中属性区的前 8 字节是三角形命中的两个重心坐标。命中属性的变量在内联的阶段
 * 着色器里是"基址 + driver_location"，单个变量的 driver_location 为 0（建管线时的
 * 显式布局从 0 起算），因此写在基址上。阶段没有这一项时基址变量仍由调用方建好（见
 * panvk_nir_rt_inline_stage），写进去的值不会有读者。
 *
 * 基址的取值：单体路径是暂存区开头的 0；循环调度路径是本次 trace_ray 被调一层的
 * 帧底的绝对偏移，由遍历段在遍历之前写入，最近命中段在自己帧的偏移 0 处读到同一
 * 块（panvk_nir_rt_calls.c 的遍历段）。 */
static nir_deref_instr *
panvk_rt_hit_attrib_deref(nir_builder *b, struct panvk_nir_rt_state *state)
{
   return nir_build_deref_cast(b, nir_load_var(b, state->hit_attrib_base),
                               nir_var_function_temp, glsl_vec2_type(), 0);
}

/* 命中时记下实例号与实例自定义号：最近命中与任意命中里的两个系统值、命中对象的
 * 读取方法与执行着色都读这两项。遍历状态里的实例结点地址在进入实例时写入。 */
static void
panvk_rt_store_instance_ids(nir_builder *b, struct panvk_nir_rt_state *state,
                            nir_def *instance_addr)
{
   nir_def *word = nir_load_global(
      b, 1, 32,
      nir_iadd_imm(b, instance_addr,
                   offsetof(struct pan_bvh_instance_node,
                            custom_instance_and_mask)),
      .align_mul = 4, .align_offset = 0, .access = ACCESS_NON_WRITEABLE);

   nir_store_var(b, state->instance_custom_index,
                 nir_iand_imm(b, word, 0xffffffu), 0x1);
   nir_store_var(b, state->instance_id,
                 nir_load_global(
                    b, 1, 32,
                    nir_iadd_imm(b, instance_addr,
                                 offsetof(struct pan_bvh_instance_node,
                                          instance_id)),
                    .align_mul = 4, .align_offset = 0,
                    .access = ACCESS_NON_WRITEABLE),
                 0x1);
}

/* 三角形命中的回调，照 lavapipe 的 lvp_handle_triangle_intersection（第 638～723
 * 行）。与参考相同：先写新命中（命中种类按正反面取 0xfe 或 0xff）、把两个重心
 * 坐标写进命中属性区，非不透明时按命中组句柄分派任意命中，接受时记下命中组下标并
 * 按 terminate 结束遍历，不接受时把旧值全部写回。 */
static void
panvk_rt_trace_triangle_cb(nir_builder *b,
                           struct panvk_rt_triangle_intersection *intersection,
                           const struct panvk_ray_traversal_args *args,
                           const struct panvk_rt_ray_flags *ray_flags)
{
   const struct panvk_rt_trace_ctx *ctx = args->data;
   struct panvk_nir_rt_state *state = ctx->opts->state;

   nir_store_var(b, state->accept, nir_imm_true(b), 0x1);
   nir_store_var(b, state->terminate, ray_flags->terminate_on_first_hit, 0x1);

   nir_deref_instr *attrib = panvk_rt_hit_attrib_deref(b, state);
   nir_def *prev_barycentrics = nir_load_deref(b, attrib);

   nir_def *prev_tmax = nir_load_var(b, state->tmax);
   nir_def *prev_instance_addr = nir_load_var(b, state->instance_addr);
   nir_def *prev_primitive_id = nir_load_var(b, state->primitive_id);
   nir_def *prev_geometry_id_and_flags =
      nir_load_var(b, state->geometry_id_and_flags);
   nir_def *prev_hit_kind = nir_load_var(b, state->hit_kind);

   nir_store_var(b, state->tmax, intersection->t, 0x1);
   nir_store_var(b, state->instance_addr,
                 nir_load_deref(b, args->vars.instance_addr), 0x1);
   panvk_rt_store_instance_ids(b, state,
                               nir_load_deref(b, args->vars.instance_addr));
   nir_store_var(b, state->primitive_id, intersection->base.primitive_id, 0x1);
   nir_store_var(b, state->geometry_id_and_flags,
                 intersection->base.geometry_id_and_flags, 0x1);
   nir_store_var(b, state->hit_kind,
                 nir_bcsel(b, intersection->frontface,
                           nir_imm_int(b, PANVK_RT_HIT_KIND_FRONT_FACING),
                           nir_imm_int(b, PANVK_RT_HIT_KIND_BACK_FACING)),
                 0x1);
   nir_store_deref(b, attrib, intersection->barycentrics, 0x3);

   /* 命中记录的下标：实例结点的 24 位偏移、trace_ray 的两个 4 位操作数与几何号
    * （panvk_rt_sbt.h 的算式，与单测核对的 C 版本逐项对应）。 */
   nir_def *sbt_index = panvk_nir_rt_hit_index(
      b, nir_load_deref(b, args->vars.sbt_offset_and_flags),
      nir_load_var(b, state->sbt_offset), nir_load_var(b, state->sbt_stride),
      nir_iand_imm(b, intersection->base.geometry_id_and_flags, 0xfffffffu));

   bool has_any_hit = false;
   struct panvk_rt_trace_ctx ahit_ctx = { .opts = ctx->opts };

   for (uint32_t i = 0; i < ctx->opts->pipeline->group_count; i++) {
      const struct panvk_rt_group *g = &ctx->opts->pipeline->groups[i];

      if (g->handle != 0 && panvk_rt_select_any_hit(i, g, &ahit_ctx)) {
         has_any_hit = true;
         break;
      }
   }

   if (has_any_hit) {
      nir_push_if(b, nir_inot(b, intersection->base.opaque));
      {
         struct panvk_rt_sbt_entry ahit_entry = panvk_nir_rt_load_sbt_entry(
            b, ctx->opts->compile, PANVK_RT_SBT_HIT, sbt_index);

         nir_store_var(b, state->shader_record_ptr, ahit_entry.record_ptr, 0x1);

         panvk_rt_dispatch_by_stage(b, ctx->opts->pipeline, ahit_entry.handle,
                                    panvk_rt_select_any_hit,
                                    panvk_rt_key_any_hit,
                                    panvk_rt_emit_any_hit, &ahit_ctx);
      }
      nir_pop_if(b, NULL);
   }

   nir_push_if(b, nir_load_var(b, state->accept));
   {
      nir_store_var(b, state->sbt_index, sbt_index, 0x1);
      nir_store_var(b, state->hit, nir_imm_true(b), 0x1);

      nir_break_if(b, nir_load_var(b, state->terminate));
   }
   nir_push_else(b, NULL);
   {
      nir_store_var(b, state->tmax, prev_tmax, 0x1);
      nir_store_var(b, state->instance_addr, prev_instance_addr, 0x1);
      nir_store_var(b, state->primitive_id, prev_primitive_id, 0x1);
      nir_store_var(b, state->geometry_id_and_flags,
                    prev_geometry_id_and_flags, 0x1);
      nir_store_var(b, state->hit_kind, prev_hit_kind, 0x1);
      nir_store_deref(b, attrib, prev_barycentrics, 0x3);
   }
   nir_pop_if(b, NULL);
}

/* AABB 命中的回调，照 lavapipe 的 lvp_handle_aabb_intersection（第 553～636 行）。
 * 管线里没有相交着色器时直接返回（第 561～571 行）：程序化图元的候选被忽略，
 * 遍历继续。否则置候选状态、按命中记录分派相交着色器（报告点在它内联时降低），
 * 接受时记下命中组下标并按 terminate 结束遍历，不接受时回滚三项。 */
static void
panvk_rt_trace_aabb_cb(nir_builder *b,
                       struct panvk_rt_leaf_intersection *intersection,
                       const struct panvk_ray_traversal_args *args)
{
   const struct panvk_rt_trace_ctx *ctx = args->data;
   struct panvk_nir_rt_state *state = ctx->opts->state;
   bool has_isec = false;

   for (uint32_t i = 0; i < ctx->opts->pipeline->group_count; i++) {
      if (ctx->opts->pipeline->groups[i].intersection != VK_SHADER_UNUSED_KHR) {
         has_isec = true;
         break;
      }
   }

   if (!has_isec)
      return;

   nir_store_var(b, state->accept, nir_imm_false(b), 0x1);
   nir_store_var(b, state->terminate,
                 panvk_rt_test_ray_flag(b, args,
                                        SpvRayFlagsTerminateOnFirstHitKHRMask),
                 0x1);
   nir_store_var(b, state->opaque, intersection->opaque, 0x1);

   nir_def *prev_instance_addr = nir_load_var(b, state->instance_addr);
   nir_def *prev_primitive_id = nir_load_var(b, state->primitive_id);
   nir_def *prev_geometry_id_and_flags =
      nir_load_var(b, state->geometry_id_and_flags);

   nir_store_var(b, state->instance_addr,
                 nir_load_deref(b, args->vars.instance_addr), 0x1);
   panvk_rt_store_instance_ids(b, state,
                               nir_load_deref(b, args->vars.instance_addr));
   nir_store_var(b, state->primitive_id, intersection->primitive_id, 0x1);
   nir_store_var(b, state->geometry_id_and_flags,
                 intersection->geometry_id_and_flags, 0x1);

   nir_def *sbt_index = panvk_nir_rt_hit_index(
      b, nir_load_deref(b, args->vars.sbt_offset_and_flags),
      nir_load_var(b, state->sbt_offset), nir_load_var(b, state->sbt_stride),
      nir_iand_imm(b, intersection->geometry_id_and_flags, 0xfffffffu));

   struct panvk_rt_sbt_entry isec_entry = panvk_nir_rt_load_sbt_entry(
      b, ctx->opts->compile, PANVK_RT_SBT_HIT, sbt_index);

   nir_store_var(b, state->shader_record_ptr, isec_entry.record_ptr, 0x1);

   struct panvk_rt_trace_ctx emit = { .opts = ctx->opts };
   panvk_rt_dispatch_by_stage(b, ctx->opts->pipeline, isec_entry.handle,
                              panvk_rt_select_intersection,
                              panvk_rt_key_intersection,
                              panvk_rt_emit_intersection, &emit);

   nir_push_if(b, nir_load_var(b, state->accept));
   {
      nir_store_var(b, state->sbt_index, sbt_index, 0x1);
      nir_store_var(b, state->hit, nir_imm_true(b), 0x1);

      nir_break_if(b, nir_load_var(b, state->terminate));
   }
   nir_push_else(b, NULL);
   {
      nir_store_var(b, state->instance_addr, prev_instance_addr, 0x1);
      nir_store_var(b, state->primitive_id, prev_primitive_id, 0x1);
      nir_store_var(b, state->geometry_id_and_flags,
                    prev_geometry_id_and_flags, 0x1);
   }
   nir_pop_if(b, NULL);
}

/* 遍历本体：按给定的光线参数跑一遍遍历，两个回调里内联任意命中与相交阶段。回调
 * 读写状态变量里的接受标记、命中、命中记录下标等，遍历结束后由调用方处理。
 *
 * 六项参数单独传入：单体路径来自 trace_ray 的操作数，循环调度路径来自 trace_ray
 * 降低时存下的状态变量（panvk_nir_rt_trace_ray_traverse）。 */
static void
panvk_rt_build_traversal(nir_builder *b,
                         const struct panvk_nir_rt_trace_opts *opts,
                         nir_def *accel_struct, nir_def *flags,
                         nir_def *cull_mask, nir_def *origin, nir_def *tmin,
                         nir_def *dir)
{
   struct panvk_nir_rt_state *state = opts->state;

   /* 栈的放法：缺省 private 照起点用私有栈；旋钮前一项给项数 N
    * 时用共享栈，基址是本调用者号 × 4，步长是工作组大小 × 4，每个工作组占
    * 16 × N × 4 字节，加进着色器的 shared_size（写法照
    * panvk_nir_lower_ray_queries.c 的 init_ray_query_vars）。单体路径与循环调度
    * 路径都经本函数，栈描述只有这一份。这段只算取值，不生成指令。 */
   const struct panvk_rt_tuning *tuning = panvk_rt_tuning_get();
   const uint32_t shared_stack_entries = tuning->stack_pipeline;
   const bool shared_stack = shared_stack_entries != 0;
   uint32_t shared_base = 0;
   uint32_t stack_stride = 1;

   if (shared_stack) {
      const uint32_t workgroup_size =
         (uint32_t)b->shader->info.workgroup_size[0] *
         (uint32_t)b->shader->info.workgroup_size[1] *
         (uint32_t)b->shader->info.workgroup_size[2];

      shared_base = align(b->shader->info.shared_size, 4);
      stack_stride = workgroup_size * 4;
      b->shader->info.shared_size =
         shared_base + workgroup_size * shared_stack_entries * 4;
   }

   /* 遍历的变量，照 lavapipe 的 lvp_ray_traversal_state（第 352～366 行）与
    * proceed 的初值（第 763～771 行）。私有栈的数组只在私有栈下建：共享栈不用它，
    * 建了也会被显式布局算进暂存区。 */
   nir_variable *trav_origin =
      nir_local_variable_create(b->impl, glsl_vec_type(3), "rt.traversal.origin");
   nir_variable *trav_dir =
      nir_local_variable_create(b->impl, glsl_vec_type(3), "rt.traversal.dir");
   nir_variable *trav_inv_dir = nir_local_variable_create(
      b->impl, glsl_vec_type(3), "rt.traversal.inv_dir");
   nir_variable *trav_bvh_base = nir_local_variable_create(
      b->impl, glsl_uint64_t_type(), "rt.traversal.bvh_base");
   nir_variable *trav_stack =
      nir_local_variable_create(b->impl, glsl_uint_type(),
                                "rt.traversal.stack_ptr");
   nir_variable *trav_top_stack = nir_local_variable_create(
      b->impl, glsl_uint_type(), "rt.traversal.top_stack");
   nir_variable *trav_low_watermark = nir_local_variable_create(
      b->impl, glsl_uint_type(), "rt.traversal.stack_low_watermark");
   nir_variable *trav_current_node = nir_local_variable_create(
      b->impl, glsl_uint_type(), "rt.traversal.current_node");
   nir_variable *trav_previous_node = nir_local_variable_create(
      b->impl, glsl_uint_type(), "rt.traversal.previous_node");
   nir_variable *trav_instance_top = nir_local_variable_create(
      b->impl, glsl_uint_type(), "rt.traversal.instance_top_node");
   nir_variable *trav_instance_bottom = nir_local_variable_create(
      b->impl, glsl_uint_type(), "rt.traversal.instance_bottom_node");
   nir_variable *trav_instance_addr = nir_local_variable_create(
      b->impl, glsl_uint64_t_type(), "rt.traversal.instance_addr");
   nir_variable *trav_sbt = nir_local_variable_create(
      b->impl, glsl_uint_type(), "rt.traversal.sbt_offset_and_flags");
   nir_variable *trav_stack_storage = NULL;

   if (!shared_stack) {
      trav_stack_storage = nir_local_variable_create(
         b->impl,
         glsl_array_type(glsl_uint_type(), PANVK_RT_TRACE_STACK_ENTRIES, 0),
         "rt.traversal.stack");
   }

   /* 共享栈的栈指针与低水位的初值都是本调用者号 × 4 字节；私有栈从 0 起。 */
   nir_def *stack_base_offset = NULL;
   if (shared_stack) {
      nir_def *stack_idx = nir_load_local_invocation_index(b);
      stack_base_offset = nir_imul_imm(b, stack_idx, sizeof(uint32_t));
   }

   nir_store_var(b, trav_origin, origin, 0x7);
   nir_store_var(b, trav_dir, dir, 0x7);
   nir_store_var(b, trav_inv_dir, panvk_nir_rt_inv_dir(b, dir), 0x7);
   nir_store_var(b, trav_stack,
                 shared_stack ? stack_base_offset : nir_imm_int(b, 0), 0x1);
   nir_store_var(b, trav_top_stack, nir_imm_int(b, -1), 0x1);
   nir_store_var(b, trav_low_watermark,
                 shared_stack ? stack_base_offset : nir_imm_int(b, 0), 0x1);
   nir_store_var(b, trav_current_node, nir_imm_int(b, PAN_BVH_ROOT_NODE), 0x1);
   nir_store_var(b, trav_previous_node, nir_imm_int(b, PAN_BVH_INVALID_NODE),
                 0x1);
   nir_store_var(b, trav_instance_top, nir_imm_int(b, PAN_BVH_INVALID_NODE),
                 0x1);
   nir_store_var(b, trav_instance_bottom,
                 nir_imm_int(b, PANVK_RT_NO_INSTANCE_ROOT), 0x1);
   nir_store_var(b, trav_instance_addr, accel_struct, 0x1);
   nir_store_var(b, trav_sbt, nir_imm_int(b, 0), 0x1);

   struct panvk_rt_trace_ctx ctx = { .opts = opts };

   struct panvk_ray_traversal_args args = {
      .root_bvh_base = NULL,
      .flags = flags,
      .cull_mask = cull_mask,
      .origin = origin,
      .tmin = tmin,
      .dir = dir,
      .vars = {
         /* tmax 就是状态里的那一项：接受命中时回调把它更新成命中的 t，后续求交
          * 按它剔除（panvk_nir_rt.h 对 tmax 的说明）。 */
         .tmax = nir_build_deref_var(b, state->tmax),
         .origin = nir_build_deref_var(b, trav_origin),
         .dir = nir_build_deref_var(b, trav_dir),
         .inv_dir = nir_build_deref_var(b, trav_inv_dir),
         .bvh_base = nir_build_deref_var(b, trav_bvh_base),
         .stack = nir_build_deref_var(b, trav_stack),
         .top_stack = nir_build_deref_var(b, trav_top_stack),
         .stack_low_watermark = nir_build_deref_var(b, trav_low_watermark),
         .current_node = nir_build_deref_var(b, trav_current_node),
         .previous_node = nir_build_deref_var(b, trav_previous_node),
         .instance_top_node = nir_build_deref_var(b, trav_instance_top),
         .instance_bottom_node = nir_build_deref_var(b, trav_instance_bottom),
         .instance_addr = nir_build_deref_var(b, trav_instance_addr),
         .sbt_offset_and_flags = nir_build_deref_var(b, trav_sbt),
      },
      .stack = {
         .kind = shared_stack ? PANVK_RT_STACK_SHARED
                              : PANVK_RT_STACK_PRIVATE,
         .storage = shared_stack
                        ? NULL
                        : nir_build_deref_var(b, trav_stack_storage),
         .base = shared_base,
         .stride = shared_stack ? stack_stride : 1,
         .entries = shared_stack ? shared_stack_entries
                                 : PANVK_RT_TRACE_STACK_ENTRIES,
      },
      .set_flags = 0,
      .unset_flags = 0,
      /* 掩码恒为 0xff 时不给遍历生成实例掩码的比较，照 RADV 第 314 行。循环调度
       * 路径的掩码从状态变量读，编译期看不出取值，那里总生成比较。 */
      .ignore_cull_mask = nir_src_is_const(nir_src_for_ssa(cull_mask)) &&
                          (nir_src_as_uint(nir_src_for_ssa(cull_mask)) &
                           0xffu) == 0xffu,
      /* 只有创建时带 OMM 位的管线才生成不透明度微图分类；非 OMM 管线省掉每次三角形
       * 命中的 8 B reserved 全局读与整段 panvk_rt_omm_state IR（D3D12 前端把
       * ALLOW_OPACITY_MICROMAPS 映射到同一个 Vulkan 位）。 */
      .allow_omm = (opts->flags &
                    VK_PIPELINE_CREATE_2_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT) != 0,
      .allow_omm_known = true,
      /* 管线标志只影响这两项：跳过三角形或程序化图元时不给对应的回调，叶结点
       * 因此被忽略（lavapipe 第 795～798 行）。 */
      .aabb_cb = (opts->flags & VK_PIPELINE_CREATE_2_RAY_TRACING_SKIP_AABBS_BIT_KHR) ?
                    NULL :
                    panvk_rt_trace_aabb_cb,
      .triangle_cb =
         (opts->flags & VK_PIPELINE_CREATE_2_RAY_TRACING_SKIP_TRIANGLES_BIT_KHR) ?
            NULL :
            panvk_rt_trace_triangle_cb,
      .data = &ctx,
   };

   /* 加速结构地址为 0 时不进遍历，直接按未命中走（lavapipe 第 802～804 行）。
    * BVH 根 = (地址 + 头部的 bvh_offset) >> 3，与 panvk_nir_lower_ray_queries.c 第
    * 375～396 行同一个算式；头部只在非 0 时读。 */
   nir_push_if(b, nir_ine_imm(b, accel_struct, 0));
   {
      nir_def *bvh_offset = nir_load_global(
         b, 1, 32,
         nir_iadd_imm(b, accel_struct,
                      offsetof(struct pan_accel_struct_header, bvh_offset)),
         .align_mul = 4, .align_offset = 0, .access = ACCESS_NON_WRITEABLE);
      nir_def *root_bvh_base = nir_ushr_imm(
         b, nir_iadd(b, accel_struct, nir_u2u64(b, bvh_offset)), 3);

      nir_store_var(b, trav_bvh_base, root_bvh_base, 0x1);

      args.root_bvh_base = root_bvh_base;

      panvk_build_ray_traversal(b, &args);
   }
   nir_pop_if(b, NULL);
}

void
panvk_nir_rt_trace_ray_traverse(nir_builder *b,
                                const struct panvk_nir_rt_trace_opts *opts)
{
   struct panvk_nir_rt_state *state = opts->state;

   panvk_rt_build_traversal(b, opts, nir_load_var(b, state->instance_addr),
                            nir_load_var(b, state->flags),
                            nir_load_var(b, state->cull_mask),
                            nir_load_var(b, state->origin),
                            nir_load_var(b, state->tmin),
                            nir_load_var(b, state->dir));
}

void
panvk_nir_rt_trace_ray_set_args(nir_builder *b, struct panvk_nir_rt_state *state,
                                const struct panvk_rt_trace_ray_args *args)
{
   /* 本次光线的参数与下标状态，照 lavapipe 第 752～761 行。实例地址先用加速结构
    * 的地址顶着，命中之前读它时不会落到空指针上（panvk_nir_lower_ray_queries.c
    * 第 370～373 行同）。
    *
    * 载荷：操作数是调用方 RayPayloadKHR 变量的 deref，原样当作被调阶段的载荷基址。
    * lavapipe 的 lvp_trace_ray 同样取 src[10] 的值（第 741 行），第 748 行再减去调用
    * 方的帧大小，是因为它的被调者按栈指针寻址；单体路径没有栈帧，不换算。
    * 调用方的载荷变量是一个函数局部变量：整管线收尾的显式布局给它定暂存区偏移，
    * nir_lower_explicit_io 把这个 deref 的每一处使用（包括这里存进状态变量的值）
    * 换成该偏移；把 deref 当值存下属于"复杂使用"（nir_deref_instr_has_complex_use），
    * 变量因此不会被提升成 SSA，始终留在暂存区里。被调阶段按"基址 + 偏移"读写的
    * 正是调用方的这个变量。
    *
    * 不能按变量的 driver_location 加当前载荷基址算：RADV 的
    * radv_lower_payload_arg_to_offset（radv_nir_lower_hit_attrib_derefs.c 第 113～
    * 128 行）这样算，是因为它同时把光线生成的载荷变量本身也降进同一块载荷存储
    * （radv_nir_lower_ray_payload_derefs，第 203～211 行），driver_location 指的是
    * 那块存储里的位置；本驱动的载荷变量仍是暂存区里的普通局部变量，driver_location
    * 与它的实际位置无关。 */
   nir_store_var(b, state->payload_base, args->payload, 0x1);
   nir_store_var(b, state->flags, args->flags, 0x1);
   nir_store_var(b, state->cull_mask, args->cull_mask, 0x1);
   nir_store_var(b, state->sbt_offset, args->sbt_offset, 0x1);
   nir_store_var(b, state->sbt_stride, args->sbt_stride, 0x1);
   nir_store_var(b, state->miss_index, args->miss_index, 0x1);
   nir_store_var(b, state->origin, args->origin, 0x7);
   nir_store_var(b, state->tmin, args->tmin, 0x1);
   nir_store_var(b, state->dir, args->dir, 0x7);
   nir_store_var(b, state->tmax, args->tmax, 0x1);
   nir_store_var(b, state->hit, nir_imm_false(b), 0x1);
   nir_store_var(b, state->instance_addr, args->accel, 0x1);
}

void
panvk_nir_rt_trace_ray_traverse_args(nir_builder *b,
                                     const struct panvk_nir_rt_trace_opts *opts,
                                     nir_def *accel, nir_def *flags,
                                     nir_def *cull_mask, nir_def *origin,
                                     nir_def *tmin, nir_def *dir)
{
   /* 遍历本体：两个回调里内联任意命中与相交阶段，结果留在状态变量里 */
   panvk_rt_build_traversal(b, opts, accel, flags, cull_mask, origin, tmin, dir);
}

void
panvk_nir_rt_trace_ray_shade(nir_builder *b,
                             const struct panvk_nir_rt_trace_opts *opts,
                             nir_def *flags)
{
   struct panvk_nir_rt_state *state = opts->state;

   /* 有命中且没设 SkipClosestHitShader 时按命中组句柄分派最近命中，否则按未命中
    * 下标分派未命中（lavapipe 第 806～857 行）。设了 SkipClosestHitShader 时两类
    * 都不跑。 */
   nir_push_if(b, nir_load_var(b, state->hit));
   {
      nir_def *skip_chit =
         nir_test_mask(b, flags, SpvRayFlagsSkipClosestHitShaderKHRMask);

      nir_push_if(b, nir_inot(b, skip_chit));
      {
         struct panvk_rt_sbt_entry chit_entry = panvk_nir_rt_load_sbt_entry(
            b, opts->compile, PANVK_RT_SBT_HIT,
            nir_load_var(b, state->sbt_index));

         nir_store_var(b, state->shader_record_ptr, chit_entry.record_ptr, 0x1);

         struct panvk_rt_trace_ctx emit = { .opts = opts };
         panvk_rt_dispatch_by_stage(b, opts->pipeline, chit_entry.handle,
                                    panvk_rt_select_closest_hit,
                                    panvk_rt_key_closest_hit,
                                    panvk_rt_emit_closest_hit, &emit);
      }
      nir_pop_if(b, NULL);
   }
   nir_push_else(b, NULL);
   {
      struct panvk_rt_sbt_entry miss_entry = panvk_nir_rt_load_sbt_entry(
         b, opts->compile, PANVK_RT_SBT_MISS,
         nir_load_var(b, state->miss_index));

      nir_store_var(b, state->shader_record_ptr, miss_entry.record_ptr, 0x1);

      struct panvk_rt_trace_ctx emit = { .opts = opts };
      panvk_rt_dispatch_by_stage(b, opts->pipeline, miss_entry.handle,
                                 panvk_rt_select_miss, panvk_rt_key_general,
                                 panvk_rt_emit_miss, &emit);
   }
   nir_pop_if(b, NULL);
}

void
panvk_nir_rt_trace_ray_inline(nir_builder *b,
                              const struct panvk_nir_rt_trace_opts *opts,
                              nir_intrinsic_instr *instr)
{
   struct panvk_nir_rt_state *state = opts->state;

   /* 操作数的截位，照 lavapipe 第 734～736 行：sbtRecordOffset 与 sbtRecordStride
    * 只取低 4 位、missIndex 只取低 16 位（背景知识第 1 条）。 */
   const struct panvk_rt_trace_ray_args args = {
      .accel = instr->src[0].ssa,
      .flags = instr->src[1].ssa,
      .cull_mask = instr->src[2].ssa,
      .sbt_offset = nir_iand_imm(b, instr->src[3].ssa, 0xfu),
      .sbt_stride = nir_iand_imm(b, instr->src[4].ssa, 0xfu),
      .miss_index = nir_iand_imm(b, instr->src[5].ssa, 0xffffu),
      .origin = instr->src[6].ssa,
      .tmin = instr->src[7].ssa,
      .dir = instr->src[8].ssa,
      .tmax = instr->src[9].ssa,
      .payload = instr->src[10].ssa,
   };

   b->cursor = nir_before_instr(&instr->instr);

   panvk_nir_rt_trace_ray_set_args(b, state, &args);
   panvk_nir_rt_trace_ray_traverse_args(b, opts, args.accel, args.flags,
                                        args.cull_mask, args.origin, args.tmin,
                                        args.dir);
   panvk_nir_rt_trace_ray_shade(b, opts, args.flags);

   nir_instr_remove(&instr->instr);
}

/* ===== 第三段：整条管线的编译（单体路径） ===== */

/* 阶段里的光追调用条数：trace_ray 与命中对象的两条调用（hit_object_trace_ray 做一次
 * 遍历、hit_object_execute_shader 分派到最近命中或未命中，两者都等同于发起一次
 * 跨阶段调用）。路径判定要看：最近命中与未命中里有这类调用时不能内联（RADV 的
 * can_inline，radv_pipeline_rt.c 第 587～634 行）。
 *
 * 命中对象的调用在整条管线内联之后才降（单体路径），但它们要按组句柄分派到最近
 * 命中或未命中，与 trace_ray 一样不能静态展开，因此与 trace_ray 同一处理。 */
static bool
panvk_rt_stage_is_ray_call(nir_intrinsic_op op)
{
   switch (op) {
   case nir_intrinsic_trace_ray:
   case nir_intrinsic_hit_object_trace_ray:
   case nir_intrinsic_hit_object_execute_shader:
      return true;
   default:
      return false;
   }
}

static uint32_t
panvk_rt_stage_trace_ray_count(nir_shader *nir)
{
   uint32_t count = 0;

   if (nir == NULL)
      return 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            if (panvk_rt_stage_is_ray_call(
                   nir_instr_as_intrinsic(instr)->intrinsic))
               count++;
         }
      }
   }

   return count;
}

/* 第一个在任意命中或相交阶段里含 trace_ray 的阶段：返回它在 stages 里的下标，
 * *trace_ray_count 给它里面的 trace_ray 条数；没有这样的阶段时返回 stage_count，
 * 此时 *trace_ray_count 为 0。 */
uint32_t
panvk_rt_pipeline_traversal_trace_ray_stage(const struct panvk_rt_stage *stages,
                                            uint32_t stage_count,
                                            uint32_t *trace_ray_count)
{
   for (uint32_t i = 0; i < stage_count; i++) {
      const mesa_shader_stage stage = stages[i].stage;

      if (stage != MESA_SHADER_ANY_HIT && stage != MESA_SHADER_INTERSECTION)
         continue;

      const uint32_t count = panvk_rt_stage_trace_ray_count(stages[i].nir);

      if (count == 0)
         continue;

      if (trace_ray_count != NULL)
         *trace_ray_count = count;

      return i;
   }

   if (trace_ray_count != NULL)
      *trace_ray_count = 0;

   return stage_count;
}

bool
panvk_rt_pipeline_has_traversal_trace_ray(const struct panvk_rt_stage *stages,
                                          uint32_t stage_count)
{
   return panvk_rt_pipeline_traversal_trace_ray_stage(stages, stage_count,
                                                      NULL) < stage_count;
}

enum panvk_rt_loop_path_reason
panvk_rt_pipeline_loop_path_reason(const struct panvk_rt_pipeline *pipeline,
                                   VkPipelineCreateFlags2KHR flags)
{
   /* 库管线只存各阶段的 NIR，链接时才编成整条管线 */
   if (flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR)
      return PANVK_RT_LOOP_PATH_LIBRARY;

   /* RADV 的界限（第 671～680 行）：阶段再多时整份内联的着色器过大，编译时间与
    * 指令缓存都变差 */
   if (pipeline->stage_count >= 50)
      return PANVK_RT_LOOP_PATH_STAGE_COUNT;

   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      if (pipeline->stages[i].stage == MESA_SHADER_CALLABLE)
         return PANVK_RT_LOOP_PATH_CALLABLE;
   }

   /* RADV 的 can_inline：最近命中与未命中里有 trace_ray 或命中对象的调用时不能静态
    * 内联。任意命中、相交与光线生成里的这类调用不挡单体路径（见
    * panvk_rt_loop_path_reason 的说明）；任意命中与相交里的由
    * panvk_rt_pipeline_has_traversal_trace_ray 单独判定，调用方据此拒绝。 */
   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      const mesa_shader_stage stage = pipeline->stages[i].stage;

      if (stage != MESA_SHADER_CLOSEST_HIT && stage != MESA_SHADER_MISS)
         continue;

      if (panvk_rt_stage_trace_ray_count(pipeline->stages[i].nir) != 0)
         return PANVK_RT_LOOP_PATH_RECURSIVE;
   }

   return PANVK_RT_LOOP_PATH_NONE;
}

bool
panvk_rt_pipeline_is_recursive(const struct panvk_rt_pipeline *pipeline)
{
   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      const mesa_shader_stage stage = pipeline->stages[i].stage;

      if (stage != MESA_SHADER_CLOSEST_HIT && stage != MESA_SHADER_MISS)
         continue;

      if (panvk_rt_stage_trace_ray_count(pipeline->stages[i].nir) != 0)
         return true;
   }

   return false;
}

bool
panvk_rt_pipeline_can_be_monolithic(const struct panvk_rt_pipeline *pipeline,
                                    VkPipelineCreateFlags2KHR flags)
{
   return panvk_rt_pipeline_loop_path_reason(pipeline, flags) ==
          PANVK_RT_LOOP_PATH_NONE;
}

/* 光线生成组的挑选与动作：一般组里的着色器是光线生成阶段。 */
static bool
panvk_rt_select_raygen(uint32_t group_index, const struct panvk_rt_group *group,
                       void *data)
{
   const struct panvk_rt_trace_ctx *ctx = data;

   (void)group_index;

   return group->general != VK_SHADER_UNUSED_KHR &&
          ctx->opts->pipeline->stages[group->general].stage ==
             MESA_SHADER_RAYGEN;
}

static void
panvk_rt_emit_raygen(nir_builder *b, uint32_t group_index,
                     const struct panvk_rt_group *group, void *data)
{
   const struct panvk_rt_trace_ctx *ctx = data;

   (void)group_index;

   panvk_nir_rt_inline_stage(b, ctx->opts, group->general, NULL);
}

/* 第一条还没降低的 trace_ray，没有时返回 NULL。 */
static nir_intrinsic_instr *
panvk_rt_find_trace_ray(nir_function_impl *impl)
{
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic == nir_intrinsic_trace_ray)
            return intr;
      }
   }

   return NULL;
}

/* 把整份着色器里的 trace_ray 逐条换成单体路径的代码。
 *
 * 内联一条 trace_ray 会把任意命中与相交阶段内联进遍历回调，那些阶段自己可能还有
 * trace_ray（再嵌套一层遍历），因此每轮只取一条、从头再扫，直到一条不剩。
 * panvk_rt_pipeline_has_traversal_trace_ray 已排除同一阶段被逐层重复内联的情形，
 * 轮数因此有界。 */
static void
panvk_rt_inline_trace_rays(nir_shader *shader,
                           const struct panvk_nir_rt_trace_opts *opts)
{
   nir_intrinsic_instr *intr;

   while ((intr = panvk_rt_find_trace_ray(nir_shader_get_entrypoint(shader))) !=
          NULL) {
      nir_builder b = nir_builder_at(nir_before_instr(&intr->instr));

      panvk_nir_rt_trace_ray_inline(&b, opts, intr);
   }
}

nir_shader *
panvk_nir_rt_build_monolithic(
   const struct panvk_rt_pipeline *pipeline,
   const struct panvk_rt_compile_options *opts, VkPipelineCreateFlags2KHR flags,
   const struct nir_shader_compiler_options *nir_options,
   uint32_t *scratch_size_out)
{
   assert(scratch_size_out != NULL);
   *scratch_size_out = 0;

   if (panvk_rt_pipeline_has_traversal_trace_ray(pipeline->stages,
                                                 pipeline->stage_count))
      return NULL;

   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE,
                                                  nir_options,
                                                  "ray tracing pipeline");

   /* 工作组 16×1×1（设计第 4 条） */
   b.shader->info.workgroup_size[0] = PANVK_RT_MONOLITHIC_LOCAL_SIZE;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   struct panvk_nir_rt_state state;

   panvk_nir_rt_state_init(b.shader, &state);

   /* 两个基址的初值。命中属性区是暂存区开头的
    * panvk_nir_rt_calls_hit_attrib_reserve 字节（下面显式布局之前把 scratch_size
    * 预置成这个大小，变量排在它之后），基址为 0，与 lavapipe 给命中阶段预置
    * LVP_RAY_HIT_ATTRIBS_SIZE、命中属性的基址取 0 相同
    * （lvp_ray_tracing_pipeline.c 第 169～173、126 行）。单体路径只有光线生成一处
    * trace_ray，最近命中与未命中里没有嵌套的光线，这一块因此不会被内层改写。
    *
    * 载荷基址由每条 trace_ray 写成调用方载荷变量的地址（见
    * panvk_nir_rt_trace_ray_inline）；光线生成阶段不读它，这里置 0 只是为了让它在
    * 每条路径上都有定义。 */
   nir_store_var(&b, state.payload_base, nir_imm_int(&b, 0), 0x1);
   nir_store_var(&b, state.hit_attrib_base, nir_imm_int(&b, 0), 0x1);

   /* 入口：线性下标不小于三个维度的乘积时直接返回（设计第 4 条） */
   nir_def *launch_size = panvk_nir_rt_load_table(
      &b, opts, offsetof(VkTraceRaysIndirectCommand2KHR, width), 3, 32);
   nir_def *linear_index = panvk_nir_rt_linear_index(&b);

   nir_push_if(&b, panvk_nir_rt_launch_out_of_bounds(&b, linear_index,
                                                    launch_size));
   {
      nir_jump(&b, nir_jump_return);
   }
   nir_pop_if(&b, NULL);

   /* 光线生成只有一条记录、没有下标，记录指针先写一次（lavapipe 第 1059～1069
    * 行），再按组句柄分派（第 1071～1082 行同）。 */
   struct panvk_rt_sbt_entry raygen_entry = panvk_nir_rt_load_sbt_entry(
      &b, opts, PANVK_RT_SBT_RAYGEN, NULL);

   nir_store_var(&b, state.shader_record_ptr, raygen_entry.record_ptr, 0x1);

   const struct panvk_nir_rt_trace_opts trace_opts = {
      .pipeline = pipeline,
      .compile = opts,
      .state = &state,
      .flags = flags,
   };

   struct panvk_rt_trace_ctx ctx = { .opts = &trace_opts };

   panvk_rt_dispatch_by_stage(&b, pipeline, raygen_entry.handle,
                              panvk_rt_select_raygen, panvk_rt_key_general,
                              panvk_rt_emit_raygen, &ctx);

   /* trace_ray 的内联、命中对象的调用降低与系统值降低。次序不能颠倒：内联一条
    * trace_ray 会把最近命中、未命中、任意命中与相交阶段一并内联进来，这些阶段里的
    * 系统值要在这之后才降得到；命中对象的 execute_shader 同样会内联最近命中或
    * 未命中，它带来的系统值也要在内联之后再降。降低本身不生成光追指令。 */
   panvk_rt_inline_trace_rays(b.shader, &trace_opts);
   panvk_nir_lower_hit_object_calls(b.shader, &trace_opts);
   panvk_nir_rt_lower_sysvals(b.shader, &state, opts);

   /* 内联进来的指令带着各自临时着色器里的 SSA 号，同一份着色器里会重号。整份重新
    * 编号，后续的几遍与校验都按"定义号随指令次序递增"核对（RADV 的同一处做法，
    * radv_nir_rt_stage_monolithic.c 第 488 行）。 */
   nir_index_ssa_defs(nir_shader_get_entrypoint(b.shader));

   /* 阶段里声明的载荷与命中属性变量在整条管线里没有引用：它们的访问都换成了
    * "基址 + 偏移"的 cast 解引用（T24）。计算阶段的着色器不接受这两种模式的变量
    * （nir_validate_shader 按阶段核对变量模式），去掉。 */
   nir_remove_dead_variables(b.shader,
                             nir_var_shader_call_data | nir_var_ray_hit_attrib,
                             NULL);

   /* 收尾的几遍，照 lavapipe 第 1085～1097 行与 RADV 第 511～515 行的单体收尾 */
   NIR_PASS(_, b.shader, nir_lower_returns);
   NIR_PASS(_, b.shader, nir_inline_functions);
   NIR_PASS(_, b.shader, nir_lower_global_vars_to_local);

   /* 聚合副本拆成逐分量读写。阶段 NIR 里的聚合副本（例如载荷里整个数组的赋值
    * `payload.rec = {0, ...}`）在载荷降低之后两边的解引用都成了"基址 + 偏移"的
    * cast，副本本身还是 nir_intrinsic_copy_deref，带通配数组下标；显式布局之后
    * nir_lower_explicit_io 对这种下标是断言。没有聚合副本的着色器这一遍不改任何
    * 东西。 */
   NIR_PASS(_, b.shader, nir_lower_var_copies);

   /* 暂存区按显式布局降低：开头留出命中属性区（基址 0，见入口处的初值），其余变量
    * 从它之后排起（nir_lower_vars_to_explicit_types 对暂存区两种模式从
    * shader->scratch_size 起排）。布局用自然大小与对齐；PanVK 的预处理随后把整段
    * 暂存区换成按字寻址的数组（bifrost_preprocess_nir 的 nir_lower_scratch_to_var），
    * 数组的长度取这里的 scratch_size，因此所有暂存区访问都必须落在这里声明的范围
    * 之内。 */
   b.shader->scratch_size = panvk_nir_rt_calls_hit_attrib_reserve(pipeline);

   NIR_PASS(_, b.shader, nir_lower_vars_to_explicit_types,
            nir_var_shader_temp | nir_var_function_temp,
            glsl_get_natural_size_align_bytes);

   NIR_PASS(_, b.shader, nir_lower_vars_to_ssa);
   NIR_PASS(_, b.shader, nir_lower_explicit_io,
            nir_var_shader_temp | nir_var_function_temp,
            nir_address_format_32bit_offset);

   *scratch_size_out = b.shader->scratch_size;

   return b.shader;
}
