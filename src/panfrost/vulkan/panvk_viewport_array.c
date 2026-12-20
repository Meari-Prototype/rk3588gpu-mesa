/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 多视口：视口变换按视口号取参数、片元着色器按视口号判裁剪框、没写视口号的着色器
 * 补写 0。
 *
 * 前两项的做法（记录格式、越界规则、取数的写法、视口号先于位置的次序）在编译器的
 * pan_nir_lower_viewport_index.c，Vulkan 驱动与 gallium 驱动共用一份。这里只给出
 * Vulkan 驱动读数组地址与活动视口个数的方式：两项都是图形 sysval 里的推常量，位置
 * 由 panvk_viewport_array_layout 与 panvk_fs_viewport_scissor_layout 给出。
 */
// 文档：VK-RAST-VPORT

#include "panvk_viewport_array.h"
#include "panvk_viewport_array_nir.h"

/* 记录格式只有编译器里的一份，驱动写数组时用的常量与它相同 */
static_assert(PANVK_VIEWPORT_ARRAY_ENTRY_SIZE == PAN_NIR_VIEWPORT_RECORD_SIZE,
              "viewport record size");
static_assert(PANVK_VIEWPORT_ARRAY_SCALE_OFFSET == PAN_NIR_VIEWPORT_RECORD_SCALE,
              "scale half first");
static_assert(PANVK_VIEWPORT_ARRAY_OFFSET_OFFSET ==
                 PAN_NIR_VIEWPORT_RECORD_OFFSET,
              "offset half second");
static_assert(PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE ==
                 PAN_NIR_VIEWPORT_SCISSOR_RECORD_SIZE,
              "one scissor record per array entry");
static_assert(PANVK_FS_VIEWPORT_DEPTH_ENTRY_SIZE ==
                 PAN_NIR_VIEWPORT_DEPTH_RECORD_SIZE,
              "one depth range record per array entry");

static nir_def *
vs_load_addr(nir_builder *b, const void *data)
{
   const struct panvk_viewport_array_layout *layout = data;

   return nir_load_push_constant(b, 1, 64, nir_imm_int(b, layout->addr_offset),
                                 .base = layout->sysval_base);
}

static nir_def *
vs_load_count(nir_builder *b, const void *data)
{
   const struct panvk_viewport_array_layout *layout = data;

   return nir_load_push_constant(b, 1, 32, nir_imm_int(b, layout->count_offset),
                                 .base = layout->sysval_base);
}

bool
panvk_nir_lower_viewport_index(nir_shader *nir,
                               const struct panvk_viewport_array_layout *layout,
                               bool per_view)
{
   assert(layout->entry_stride == PAN_NIR_VIEWPORT_RECORD_SIZE);

   const struct pan_nir_viewport_array array = {
      .load_addr = vs_load_addr,
      .load_count = vs_load_count,
      .data = layout,
      .per_view = per_view,
   };

   return pan_nir_lower_viewport_index(nir, &array);
}

/* 没写视口号的着色器在视口号那个固定槽里写 0。
 *
 * 应用没写 gl_ViewportIndex 时，规范把所有图元当视口 0。打开 multiViewport 时视口号
 * 占 varying 缓冲的固定槽（见 panvk_viewport_array.h），片元着色器按这个槽里的号取
 * 裁剪框；槽里若是缓冲里的旧值，取到的就是别人的框。所以每个可能是"最后一个写
 * varying 的阶段"的着色器，自己没写视口号时都在这里写一个 0：顶点着色器、域着色器
 * 与几何着色器。外壳着色器的输出只进外壳输出缓冲，不处理。
 *
 * 写的是 NIR 输出变量加 store_var，由后面的 nir_lower_io 变成 store_output（调用点
 * 排在 nir_assign_io_var_locations 之前，这条输出会分到驱动位置）。输出置 flat：它是
 * 整数 varying，片元着色器也按 flat 读。
 *
 * 顶点与域着色器写在入口块的开头：每个顶点都执行一次，不受后面的分支影响。几何
 * 着色器写在每条发射顶点的指令之前：发射之后输出变量的值未定义，要逐个顶点写。
 */
static bool
is_emit_vertex(const nir_instr *instr)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   const nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;

   return op == nir_intrinsic_emit_vertex ||
          op == nir_intrinsic_emit_vertex_with_counter;
}

bool
panvk_nir_init_viewport_index(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_VERTEX &&
       nir->info.stage != MESA_SHADER_TESS_EVAL &&
       nir->info.stage != MESA_SHADER_GEOMETRY)
      return false;

   if (nir->info.outputs_written & VARYING_BIT_VIEWPORT)
      return false;

   nir_variable *var = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_int_type(),
                                           "gl_ViewportIndex");
   var->data.location = VARYING_SLOT_VIEWPORT;
   var->data.interpolation = INTERP_MODE_FLAT;

   nir->info.outputs_written |= VARYING_BIT_VIEWPORT;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);

   if (nir->info.stage != MESA_SHADER_GEOMETRY) {
      b.cursor = nir_before_block(nir_start_block(impl));
      nir_store_var(&b, var, nir_imm_int(&b, 0), 0x1);
      return true;
   }

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (!is_emit_vertex(instr))
            continue;

         b.cursor = nir_before_instr(instr);
         nir_store_var(&b, var, nir_imm_int(&b, 0), 0x1);
      }
   }

   return true;
}

/* 片元着色器按视口号丢弃（做法见 pan_nir_lower_viewport_index.c）。视口号与顶点
 * 着色器写的 VARYING_SLOT_VIEWPORT 是同一个槽；v10 上这个槽里总有值，顶点、域、几何
 * 着色器没写视口号时驱动补写 0（panvk_nir_init_viewport_index）。"槽里没值时链接留成
 * PIPE_FORMAT_NONE、描述符是汇点、读回 0"那一支只在 v6/v7 的 link_shaders 里，那一档
 * 不报多视口。数组由绘制准备写进命令缓冲内存，见 panvk_vX_cmd_draw.c。
 *
 * 这一步排在 nir_assign_io_var_locations 与 I/O 降低之前，视口号按输入变量读。 */
static nir_def *
fs_load_index(nir_builder *b, const void *data)
{
   nir_shader *nir = b->shader;

   /* 应用声明的片段输入里不会有它（Vulkan 里视口号只是顶点或几何阶段的输出），
    * 正常是新建一个；已经有同槽的输入时按原样用，不改它的插值方式。 */
   nir_variable *index_var = NULL;

   nir_foreach_variable_with_modes(var, nir, nir_var_shader_in) {
      if (var->data.location == VARYING_SLOT_VIEWPORT)
         index_var = var;
   }

   if (index_var == NULL) {
      index_var = nir_variable_create(nir, nir_var_shader_in, glsl_int_type(),
                                      "gl_ViewportIndex");
      index_var->data.location = VARYING_SLOT_VIEWPORT;
      /* 整数 varying 按平面插值读，取值是图元某个顶点的值，不做插值 */
      index_var->data.interpolation = INTERP_MODE_FLAT;
   }

   return nir_load_var(b, index_var);
}

static nir_def *
fs_load_addr(nir_builder *b, const void *data)
{
   const struct panvk_fs_viewport_scissor_layout *layout = data;

   return nir_load_push_constant(b, 1, 64, nir_imm_int(b, layout->addr_offset),
                                 .base = layout->sysval_base);
}

static nir_def *
fs_load_count(nir_builder *b, const void *data)
{
   const struct panvk_fs_viewport_scissor_layout *layout = data;

   return nir_load_push_constant(b, 1, 32, nir_imm_int(b, layout->count_offset),
                                 .base = layout->sysval_base);
}

bool
panvk_nir_lower_fs_viewport_scissor(
   nir_shader *nir, const struct panvk_fs_viewport_scissor_layout *layout)
{
   assert(layout->entry_stride == PAN_NIR_VIEWPORT_SCISSOR_RECORD_SIZE);

   const struct pan_nir_viewport_scissor scissor = {
      .load_index = fs_load_index,
      .load_addr = fs_load_addr,
      .load_count = fs_load_count,
      .data = layout,
   };

   return pan_nir_lower_fs_viewport_scissor(nir, &scissor);
}

/* 片元着色器按视口号判深度（做法见 pan_nir_lower_viewport_index.c）：夹取时把深度值
 * 夹进本视口的范围，裁剪时把范围外的片元丢弃。视口号与上面逐视口裁剪框读的是同一个
 * 槽、同一个输入变量；数组由绘制准备写进命令缓冲内存，见 panvk_vX_cmd_draw.c。 */
static nir_def *
fs_depth_load_addr(nir_builder *b, const void *data)
{
   const struct panvk_fs_viewport_depth_clamp_layout *layout = data;

   return nir_load_push_constant(b, 1, 64, nir_imm_int(b, layout->addr_offset),
                                 .base = layout->sysval_base);
}

static nir_def *
fs_depth_load_count(nir_builder *b, const void *data)
{
   const struct panvk_fs_viewport_depth_clamp_layout *layout = data;

   return nir_load_push_constant(b, 1, 32, nir_imm_int(b, layout->count_offset),
                                 .base = layout->sysval_base);
}

/* 模式字：0 按视口号夹深度（深度夹取），非 0 按视口号丢弃范围外的片元（深度裁剪） */
static nir_def *
fs_depth_load_mode(nir_builder *b, const void *data)
{
   const struct panvk_fs_viewport_depth_clamp_layout *layout = data;

   return nir_load_push_constant(b, 1, 32, nir_imm_int(b, layout->mode_offset),
                                 .base = layout->sysval_base);
}

bool
panvk_nir_lower_fs_viewport_depth_clamp(
   nir_shader *nir, const struct panvk_fs_viewport_depth_clamp_layout *layout)
{
   assert(layout->entry_stride == PAN_NIR_VIEWPORT_DEPTH_RECORD_SIZE);

   const struct pan_nir_viewport_depth_clamp clamp = {
      .load_index = fs_load_index,
      .load_addr = fs_depth_load_addr,
      .load_count = fs_depth_load_count,
      .load_mode = fs_depth_load_mode,
      .data = layout,
   };

   return pan_nir_lower_fs_viewport_depth_clamp(nir, &clamp);
}
