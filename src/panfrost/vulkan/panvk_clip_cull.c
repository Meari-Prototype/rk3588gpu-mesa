/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 裁剪与剔除距离的着色器降低。顶点、几何与域阶段仍然写剔除距离的原值，另把插值量
 * 写进两个单独的槽（panvk_nir_lower_vs_cull_distances）；片元着色器加"小于 0 就丢弃"
 * （裁剪距离）与"插值量在像素内三个点上都为 0 就丢弃"（剔除距离）两段。格式与掩码的规则见
 * panvk_clip_cull.h。
 */
// 文档：VK-RAST-CLIP

#include "panvk_clip_cull.h"

#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_xfb_info.h"
#include "util/bitscan.h"
#include "util/macros.h"
#include "util/os_misc.h"

/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

/* Vulkan 规范：顶点阶段最多 8 个裁剪距离加 8 个剔除距离，装进 CLIP_DIST0/1 与
 * CULL_DIST0/1 四个 vec4 槽（紧凑数组由 nir_lower_clip_cull_distance_to_vec4s 换成
 * 这四个槽）。设备报名的上限合计 8 个，所以一组最多占两个槽。
 */
#define PANVK_CLIP_DIST_SLOTS 2
#define PANVK_CULL_DIST_SLOTS 2

/* ===================== 紧凑数组换 vec4：裁剪与剔除各自一组槽 ===================== */

/* vk_nir 在送进驱动前调用 nir_merge_clip_cull_distance_vars。剔除变量因此被挪到
 * CLIP_DIST0 + clip_size / 4，location_frac 是 clip_size % 4。上游的 vec4 lowering
 * 只从 CLIP_DIST0 与 CULL_DIST0 识别两组变量，直接再调一次会把 cull-only 当作 clip。
 * 这里先在 PanVK 本地撤销那次搬位置；变量仍保留原始标量数组与应用写的值。
 */

/* 哪些模式的变量要降成 vec4 槽。写 varying 的每个阶段都要降输出一侧：顶点、细分两段、
 * 几何与网格（网格的输出是逐顶点的数组，与顶点着色器同一形状，只是多一层顶点下标）。
 * 网格的阶段号排在几何之后（MESA_SHADER_MESH 大于 MESA_SHADER_GEOMETRY），不能按
 * "小于等于 GEOMETRY" 判。
 */
static nir_variable_mode
clip_cull_variable_modes(const nir_shader *nir)
{
   nir_variable_mode modes = 0;

   if (nir->info.stage <= MESA_SHADER_GEOMETRY ||
       nir->info.stage == MESA_SHADER_MESH)
      modes |= nir_var_shader_out;
   if (nir->info.stage > MESA_SHADER_VERTEX &&
       nir->info.stage <= MESA_SHADER_FRAGMENT)
      modes |= nir_var_shader_in;

   return modes;
}

static bool
is_named_variable(const nir_variable *var, const char *name)
{
   return var->name != NULL && strcmp(var->name, name) == 0;
}

/* 按位置与个数找出合并后的距离变量。匹配不能靠名字：真实应用的 SPIR-V 不带
 * OpName（glslc -O 与 CTS 的 glslang 都不写），内建变量在 NIR 里没有名字，
 * 按名字匹配的降低因此整体落空，开发板上的 64 条 vert_geom 就是这样
 * 带着紧凑标量数组进了 poly 的 rast 段（VERTEX 阶段的二维输入不是标量数组，
 * nir_validate.c:1649 断言）。
 *
 * vk_nir 的 merge 把 cull 搬进 CLIP 区域：clip 在 (CLIP_DIST0, 0)，cull 在
 * (CLIP_DIST0 + clip_size/4, clip_size%4)。只有一组时唯一的变量也停在
 * (CLIP_DIST0, 0)，是哪一组用 shader info 里的个数区分——个数由 vk_nir 在
 * merge 之前按位置收集（nir_gather_clip_cull_distance_sizes_from_vars），不依赖
 * 名字。 */
static nir_variable *
find_distance_var(nir_shader *nir, nir_variable_mode mode, bool want_cull)
{
   const bool has_clip = nir->info.clip_distance_array_size != 0;
   const bool has_cull = nir->info.cull_distance_array_size != 0;
   nir_variable *at_clip = NULL;
   nir_variable *moved = NULL;

   if (want_cull ? !has_cull : !has_clip)
      return NULL;

   nir_foreach_variable_with_modes(var, nir, mode) {
      if (var->data.location < VARYING_SLOT_CLIP_DIST0 ||
          var->data.location > VARYING_SLOT_CLIP_DIST1)
         continue;

      /* merge 把两组都标成 hidden；SPIR-V 来的还有 compact。 */
      if (!var->data.compact && var->data.how_declared != nir_var_hidden)
         continue;

      if (var->data.location == VARYING_SLOT_CLIP_DIST0 &&
          var->data.location_frac == 0)
         at_clip = var;
      else
         moved = var;
   }

   if (has_clip && has_cull)
      return want_cull ? moved : at_clip;

   return at_clip;
}

/* 剔除输出从合并数组搬回 CULL_DIST0 时，流输出表跟着搬。
 *
 * 通用层收集流输出表（nir_shader_gather_xfb_info）排在合并之后，表里剔除距离的
 * 各项记的是合并数组里的位置：第 i 个剔除距离在合并数组的第 first + i 个分量
 * （first 是搬之前变量的起点，等于裁剪距离的个数），即位置 CLIP_DIST0 +
 * (first + i) / 4 的第 (first + i) % 4 个分量。搬回之后它在 CULL_DIST0 + i / 4 的
 * 第 i % 4 个分量。表不改时，几何链的 rast 段按表去读 CLIP_DIST 槽里没有人写的
 * 分量，捕获到的剔除距离是 0。
 *
 * 表里一项捕获同一个位置上连续的几个分量。合并数组里同一个槽的剔除距离搬回后可能
 * 分在两个剔除槽，这样的项拆成两项，所以新表按"每项最多拆成两项"分配。裁剪距离与
 * 其它输出的项原样保留。
 */
static void
restore_merged_cull_xfb(nir_shader *nir, unsigned first, unsigned count)
{
   const nir_xfb_info *old = nir->xfb_info;

   if (old == NULL || count == 0)
      return;

   nir_xfb_info *xfb =
      rzalloc_size(nir, nir_xfb_info_size(old->output_count * 2));

   if (xfb == NULL)
      return;

   memcpy(xfb, old, nir_xfb_info_size(0));
   xfb->output_count = 0;

   for (unsigned i = 0; i < old->output_count; i++) {
      const nir_xfb_output_info *src = &old->outputs[i];
      const bool in_distance_slots =
         src->location == VARYING_SLOT_CLIP_DIST0 ||
         src->location == VARYING_SLOT_CLIP_DIST1;
      /* 这一项各分量在合并数组里的序号从 slot_base 起。 */
      const unsigned slot_base =
         in_distance_slots ? (src->location - VARYING_SLOT_CLIP_DIST0) * 4 : 0;
      nir_xfb_output_info *dst = NULL;
      unsigned captured = 0;

      u_foreach_bit(c, src->component_mask) {
         const unsigned merged = slot_base + c;
         const bool is_cull = in_distance_slots && merged >= first &&
                              merged < first + count;
         const unsigned location =
            is_cull ? VARYING_SLOT_CULL_DIST0 + (merged - first) / 4
                    : src->location;
         const unsigned component = is_cull ? (merged - first) % 4 : c;

         if (dst == NULL || dst->location != location) {
            dst = &xfb->outputs[xfb->output_count++];
            *dst = *src;
            dst->offset = (uint16_t)(src->offset + captured * 4);
            dst->location = (uint8_t)location;
            dst->component_mask = 0;
            dst->component_offset = (uint8_t)component;
         }

         dst->component_mask |= (uint8_t)BITFIELD_BIT(component);
         captured++;
      }
   }

   ralloc_free(nir->xfb_info);
   nir->xfb_info = xfb;
}

static bool
restore_merged_cull_vars(nir_shader *nir, nir_variable_mode modes)
{
   bool progress = false;

   /* 输入与输出各有一份，逐个模式找：几何着色器两侧都有，而个数（shader info）
    * 是整个阶段一份的，混在一个扫描里会互相顶掉。 */
   u_foreach_bit(mode_bit, modes) {
      const nir_variable_mode mode = (nir_variable_mode)BITFIELD_BIT(mode_bit);
      nir_variable *cull = find_distance_var(nir, mode, true);
      nir_variable *clip = find_distance_var(nir, mode, false);

      if (cull != NULL &&
          (cull->data.location != VARYING_SLOT_CULL_DIST0 ||
           cull->data.location_frac != 0)) {
         /* 流输出只捕获输出；表要在变量的位置改掉之前按旧位置换算。 */
         if (mode == nir_var_shader_out) {
            const unsigned first =
               (cull->data.location - VARYING_SLOT_CLIP_DIST0) * 4 +
               cull->data.location_frac;

            restore_merged_cull_xfb(nir, first, glsl_array_size(cull->type));
         }

         cull->data.location = VARYING_SLOT_CULL_DIST0;
         cull->data.location_frac = 0;
         progress = true;
      }

      /* 上游降低与后面两趟改名都按内建名匹配，这里把两个内建名补齐；名字在
       * merge 搬位置时没被动过，已有正确名字的变量不动。 */
      if (cull != NULL && !is_named_variable(cull, "gl_CullDistance")) {
         nir_variable_set_name(nir, cull, "gl_CullDistance");
         progress = true;
      }

      if (clip != NULL && !is_named_variable(clip, "gl_ClipDistance")) {
         nir_variable_set_name(nir, clip, "gl_ClipDistance");
         progress = true;
      }
   }

   return progress;
}

/* 上游 lowering 会把 clip 与 cull 合到同一个 vec4 数组，但 PanVK 的生产者与消费者
 * 分开编译，cull 必须始终从 CULL_DIST0 起。这里用两次上游 lowering，一次只让它看见
 * cull，一次只让它看见 clip。临时挪位置并改名的变量既不参与个数扫描，也不参与按名字
 * 替换；所有 deref 仍指向原变量，最终恢复后不需要重写应用的访问。
 *
 * 分开降低也让 GS 的二维输入与 FS 的动态下标直接复用上游实现：cull 的下标从 0 起，
 * 不再需要先加上 clip_size、再在 merge 后的混合 vec4 中拆分量。
 */
bool
panvk_nir_lower_clip_cull_distance_to_vec4s(nir_shader *nir)
{
   const nir_variable_mode modes = clip_cull_variable_modes(nir);
   bool progress = restore_merged_cull_vars(nir, modes);
   bool has_clip = false, has_cull = false;

   nir_foreach_variable_with_modes(var, nir, modes) {
      has_clip |= is_named_variable(var, "gl_ClipDistance");
      has_cull |= is_named_variable(var, "gl_CullDistance");
   }

   if (!has_cull)
      return nir_lower_clip_cull_distance_to_vec4s(nir) || progress;

   if (has_clip) {
      nir_foreach_variable_with_modes(var, nir, modes) {
         if (is_named_variable(var, "gl_ClipDistance")) {
            var->data.location = VARYING_SLOT_CLIP_DIST1;
            var->data.location_frac = 0;
            nir_variable_set_name(nir, var, "panvk_ClipDistance");
         }
      }
   }

   /* clip 暂时不在 CLIP_DIST0、也不使用内建名，这一次只产生 cull 的 vec4 数组。 */
   progress |= nir_lower_clip_cull_distance_to_vec4s(nir);

   nir_foreach_variable_with_modes(var, nir, modes) {
      if (is_named_variable(var, "gl_ClipDistanceMESA") &&
          var->data.location == VARYING_SLOT_CLIP_DIST0) {
         /* 第二次 lowering 也不能把这个新数组算成 cull 的标量声明。 */
         var->data.location = has_clip ? VARYING_SLOT_CLIP_DIST1
                                       : VARYING_SLOT_CULL_DIST0;
      }
   }

   if (has_clip) {
      nir_foreach_variable_with_modes(var, nir, modes) {
         if (is_named_variable(var, "panvk_ClipDistance")) {
            var->data.location = VARYING_SLOT_CLIP_DIST0;
            var->data.location_frac = 0;
            nir_variable_set_name(nir, var, "gl_ClipDistance");
         }
      }

      /* 新的 cull 数组在 CLIP_DIST1，这一次只产生 clip 的 vec4 数组。 */
      progress |= nir_lower_clip_cull_distance_to_vec4s(nir);
   }

   nir_foreach_variable_with_modes(var, nir, modes) {
      if (is_named_variable(var, "gl_ClipDistanceMESA") &&
          var->data.location == VARYING_SLOT_CLIP_DIST1) {
         var->data.location = VARYING_SLOT_CULL_DIST0;
         var->data.location_frac = 0;
         nir_variable_set_name(nir, var, "gl_CullDistanceMESA");
      } else if (!has_clip &&
                 is_named_variable(var, "gl_ClipDistanceMESA") &&
                 var->data.location == VARYING_SLOT_CULL_DIST0) {
         nir_variable_set_name(nir, var, "gl_CullDistanceMESA");
      }
   }

   return progress;
}

/* ===================== 顶点/几何输出：剔除距离另写插值量 ===================== */

/* 一条 store_deref 是不是写剔除 vec4 数组的元素；是时写出数组的两级下标。剔除数组的
 * 下标是槽号；网格的输出外面还多一层顶点下标（nir_is_arrayed_io 对 MESH 的输出为真），
 * 那一层写进 *vertex，其余阶段为 NULL。常量与动态下标都接受：转换每个被写分量即可，
 * 不需要知道它最终对应第几个平面。 */
static bool
store_is_cull_elem(nir_intrinsic_instr *intr, nir_variable *cull,
                   nir_def **vertex, nir_def **slot)
{
   *vertex = NULL;
   *slot = NULL;

   if (intr->intrinsic != nir_intrinsic_store_deref)
      return false;

   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
   if (deref == NULL || deref->deref_type != nir_deref_type_array)
      return false;

   nir_deref_instr *parent = nir_deref_instr_parent(deref);
   if (parent == NULL)
      return false;

   nir_variable *var;

   if (parent->deref_type == nir_deref_type_var) {
      var = nir_deref_instr_get_variable(parent);
   } else if (parent->deref_type == nir_deref_type_array) {
      /* 网格：外层数组的下标是顶点号 */
      nir_deref_instr *grand = nir_deref_instr_parent(parent);

      if (grand == NULL || grand->deref_type != nir_deref_type_var)
         return false;

      var = nir_deref_instr_get_variable(grand);
      *vertex = parent->arr.index.ssa;
   } else {
      return false;
   }

   if (var != cull)
      return false;

   *slot = deref->arr.index.ssa;

   return true;
}

/* store_deref 的源里槽分量 c 对应的值。vec4s 降低造的 store 是整宽 vec4（掩码挑
 * 分量，值的第 c 号分量就是槽的第 c 分量）；值窄于槽宽的来路不该出现，防一手按
 * "第 i 个分量对应掩码第 i 位"读。 */
static nir_def *
store_channel(nir_builder *b, nir_def *val, unsigned write_mask, unsigned c)
{
   if (val->num_components < 4) {
      unsigned i = 0;

      u_foreach_bit(bit, write_mask) {
         if (bit == c)
            break;
         i++;
      }

      return nir_channel(b, val, MIN2(i, val->num_components - 1));
   }

   return nir_channel(b, val, c);
}

bool
panvk_nir_lower_vs_cull_distances(nir_shader *nir)
{
   /* 写 varying 的顶点阶段：顶点、几何、域与网格。外壳着色器的输出是逐调用数组，
    * 它的剔除距离只经外壳输出缓冲传给域着色器，插值量由域着色器写，这里不处理。
    * 网格的输出是逐顶点的数组（外层是顶点号），规则与顶点着色器相同：规范允许任何
    * 写 varying 的阶段声明的剔除距离，片元端按"在内侧"的插值量判剔除。
    */
   if (nir->info.stage != MESA_SHADER_VERTEX &&
       nir->info.stage != MESA_SHADER_GEOMETRY &&
       nir->info.stage != MESA_SHADER_TESS_EVAL &&
       nir->info.stage != MESA_SHADER_MESH)
      return false;

   nir_variable *cull_var = NULL;

   nir_foreach_shader_out_variable(var, nir) {
      if (var->data.location == VARYING_SLOT_CULL_DIST0 &&
          is_named_variable(var, "gl_CullDistanceMESA"))
         cull_var = var;
   }

   if (cull_var == NULL)
      return false;

   /* 插值量单独占两个槽，形状与剔除的 vec4 数组相同（一个或两个 vec4；网格另带外层
    * 的每顶点数组），下标与分量一一对应。第一次遇到剔除输出的写时才建。 */
   nir_variable *inside_var = NULL;
   bool progress = false;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block_safe(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            nir_def *vertex = NULL, *slot = NULL;

            if (!store_is_cull_elem(intr, cull_var, &vertex, &slot))
               continue;

            if (inside_var == NULL) {
               inside_var = nir_variable_create(nir, nir_var_shader_out,
                                                cull_var->type,
                                                "panvk_CullInsideMESA");
               inside_var->data.location = PANVK_CULL_INSIDE_SLOT0;
            }

            const unsigned write_mask = nir_intrinsic_write_mask(intr);
            nir_def *val = intr->src[1].ssa;
            nir_def *chans[4] = {0};

            nir_builder b = nir_builder_create(impl);
            b.cursor = nir_after_instr(&intr->instr);

            u_foreach_bit(c, write_mask) {
               nir_def *src = store_channel(&b, val, write_mask, c);
               chans[c] =
                  nir_b2f32(&b, nir_fge(&b, src, nir_imm_float(&b, 0.0f)));
            }

            for (unsigned c = 0; c < 4; c++) {
               if (chans[c] == NULL)
                  chans[c] = nir_undef(&b, 1, 32);
            }

            /* 剔除距离原样写，插值量写进同一下标的插值量槽。槽下标可以是常量也可以
             * 是动态值，直接沿用原 store 的那一个；网格再按顶点号取同一层的槽。
             * 空位分量虽然也会被转换，但运行时个数门槛不会使用它们。 */
            nir_deref_instr *root = nir_build_deref_var(&b, inside_var);

            if (vertex != NULL)
               root = nir_build_deref_array(&b, root, vertex);

            nir_deref_instr *dst = nir_build_deref_array(&b, root, slot);

            nir_store_deref(&b, dst, nir_vec(&b, chans, 4), write_mask);
            progress = true;
         }
      }
   }

   if (progress) {
      nir_foreach_function_impl(impl, nir)
         nir_progress(progress, impl, nir_metadata_none);
   }

   return progress;
}

/* ===================== 片元阶段：两组逐个判 ===================== */

/* 一个数组输入是否覆盖相对的 slot。紧凑标量数组每槽四个元素，vec4 lowering 后的
 * 数组每槽一个元素。两个槽可以因此共用同一个变量，不能重复声明同槽输入。 */
static bool
fs_input_covers_slot(const nir_variable *var, unsigned slot)
{
   if (!glsl_type_is_array(var->type))
      return false;

   const struct glsl_type *elem = glsl_get_array_element(var->type);
   const unsigned length = glsl_array_size(var->type);

   if (glsl_type_is_vector(elem))
      return length > slot;

   return length > slot * 4;
}

/* 收集片元着色器里已有的一组输入（slot0、slot1 是两个 varying 槽号）。 */
static void
collect_fs_inputs(nir_shader *nir, nir_variable *in[2],
                  gl_varying_slot slot0, gl_varying_slot slot1)
{
   in[0] = NULL;
   in[1] = NULL;

   nir_foreach_variable_with_modes(var, nir, nir_var_shader_in) {
      if (var->data.location == slot0)
         in[0] = var;
      if (var->data.location == slot1)
         in[1] = var;
   }

   if (in[0] != NULL && in[1] == NULL && fs_input_covers_slot(in[0], 1))
      in[1] = in[0];
}

/* 一组两个 vec4 输入：缺的新建。smooth 为真时按位置透视插值（裁剪距离的判据是
 * "插值后小于 0"，与 nir_lower_clip_fs 的读法相同），为假时按线性插值（剔除距离
 * 的插值量照 agx 的读法）。已有的输入（应用自己读裁剪距离的声明）保持原样，不改
 * 插值方式。剔除插值量的两个槽只有驱动用，总是新建。 */
static void
ensure_fs_inputs(nir_shader *nir, nir_variable *in[2], gl_varying_slot slot0,
                 bool smooth, const char *name)
{
   for (unsigned slot = 0; slot < 2; slot++) {
      if (in[slot] != NULL)
         continue;

      in[slot] = nir_variable_create(nir, nir_var_shader_in, glsl_vec4_type(),
                                     name);
      in[slot]->data.location = slot0 + slot;
      if (!smooth)
         in[slot]->data.interpolation = INTERP_MODE_NOPERSPECTIVE;
   }
}

/* 读一个输入元素。offset 为空时按变量自己的插值位置读；不为空时是相对像素中心的
 * 偏移（vec2，单位像素），按 interpolateAtOffset 的方式在这一点求值。 */
static nir_def *
load_fs_elem(nir_builder *b, nir_deref_instr *deref, nir_def *offset)
{
   if (offset == NULL)
      return nir_load_deref(b, deref);

   return nir_interp_deref_at_offset(b, glsl_get_vector_elements(deref->type),
                                     32, &deref->def, offset);
}

/* 读一组中的一个逻辑 vec4 槽。不能对数组变量直接 nir_load_var：紧凑标量数组要逐
 * 元素读，vec4 数组要读对应元素；两种形状都返回一个 vec4 给后面的逐分量判断。
 * offset 的含义见 load_fs_elem。 */
static nir_def *
load_fs_slot(nir_builder *b, nir_variable *var, gl_varying_slot slot0,
             unsigned slot, nir_def *offset)
{
   if (!glsl_type_is_array(var->type))
      return load_fs_elem(b, nir_build_deref_var(b, var), offset);

   const struct glsl_type *elem = glsl_get_array_element(var->type);
   const unsigned base_slot = var->data.location - slot0;

   if (glsl_type_is_vector(elem)) {
      nir_deref_instr *deref = nir_build_deref_var(b, var);
      deref = nir_build_deref_array_imm(b, deref, slot - base_slot);
      return load_fs_elem(b, deref, offset);
   }

   nir_def *chans[4];
   const unsigned length = glsl_array_size(var->type);

   for (unsigned c = 0; c < 4; c++) {
      const unsigned index = (slot - base_slot) * 4 + c;

      if (index < length) {
         nir_deref_instr *deref = nir_build_deref_var(b, var);
         deref = nir_build_deref_array_imm(b, deref, index);
         chans[c] = load_fs_elem(b, deref, offset);
      } else {
         chans[c] = nir_undef(b, 1, 32);
      }
   }

   return nir_vec(b, chans, 4);
}

/* "距离序号小于个数"的门槛：个数以外的槽里是缓冲里的旧值（顶点阶段没写这个槽），
 * 拿去判会丢掉不该丢的片元。 */
static nir_def *
plane_enabled(nir_builder *b, unsigned plane, nir_def *count)
{
   return nir_ult(b, nir_imm_int(b, plane), count);
}

/* 个数 sysval 的读取（32 位），offset 是它在图形 sysval 里的字节偏移。 */
static nir_def *
load_count(nir_builder *b, const struct panvk_fs_clip_cull_layout *layout,
           uint32_t offset)
{
   return nir_load_push_constant(b, 1, 32, nir_imm_int(b, offset),
                                 .base = layout->sysval_base);
}

/* 诊断开关 RK_VK_CULL_DERIV=1：剔除插值量另外两点的值改用屏幕空间导数代替（判据
 * 变成"插值量为 0 且两个方向的导数都为 0"），片元着色器因此带辅助线程。只用于在
 * 开发板上对照 interpolateAtOffset 的读法，缺省不用。 */
static bool
cull_probes_use_derivatives(void)
{
   static int enabled = -1;

   /* 两个线程同时第一次进来时各读一次环境变量，取到的值相同。 */
   if (enabled < 0) {
      const char *env = os_get_option("RK_VK_CULL_DERIV");

      enabled = env != NULL && strcmp(env, "1") == 0;
   }

   return enabled;
}

bool
panvk_fs_wants_clip_cull_checks(const nir_shader *nir, bool clip_enabled,
                                bool cull_enabled)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT)
      return false;

   /* 驱动内部建的着色器不加，原因见头文件。 */
   if (nir->info.internal)
      return false;

   return clip_enabled || cull_enabled;
}

bool
panvk_nir_lower_fs_clip_distances(
   nir_shader *nir, const struct panvk_fs_clip_cull_layout *layout,
   bool clip_enabled, bool cull_enabled)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT)
      return false;
   if (!clip_enabled && !cull_enabled)
      return false;

   /* 四个逻辑 vec4 输入：裁剪距离的 CLIP_DIST0/1 与剔除插值量的
    * PANVK_CULL_INSIDE_SLOT0/1。裁剪距离在应用没有读取时新建；已有输入可以是
    * 独立 vec4、紧凑标量数组或 lowering 后的 vec4 数组，读取时分别处理，不能把
    * 数组当成一个 SSA 值加载。应用读 gl_CullDistance 用的是 CULL_DIST0/1 上它
    * 自己的输入（原值），与这里读的插值量槽不相干。
    */
   nir_variable *clip_in[PANVK_CLIP_DIST_SLOTS];
   nir_variable *cull_in[PANVK_CULL_DIST_SLOTS];

   collect_fs_inputs(nir, clip_in, VARYING_SLOT_CLIP_DIST0,
                     VARYING_SLOT_CLIP_DIST1);
   collect_fs_inputs(nir, cull_in, PANVK_CULL_INSIDE_SLOT0,
                     PANVK_CULL_INSIDE_SLOT1);

   if (clip_enabled)
      ensure_fs_inputs(nir, clip_in, VARYING_SLOT_CLIP_DIST0, true,
                       "gl_ClipDistance");
   if (cull_enabled)
      ensure_fs_inputs(nir, cull_in, PANVK_CULL_INSIDE_SLOT0, false,
                       "panvk_CullInsideMESA");

   if (clip_enabled)
      nir->info.inputs_read |= VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1;
   if (cull_enabled)
      nir->info.inputs_read |= PANVK_CULL_INSIDE_BITS;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);

   b.cursor = nir_before_block(nir_start_block(impl));

   /* 个数为 0 时整段跳过：命令流里这个 sysval 总是写当前绘制实际要判的个数，
    * 没有对应距离的绘制写 0，插值的读取也就不执行。
    */
   if (clip_enabled) {
      nir_def *count = load_count(&b, layout, layout->clip_count_offset);

      nir_push_if(&b, nir_ine(&b, count, nir_imm_int(&b, 0)));
      {
         nir_def *cond = NULL;

         for (unsigned slot = 0; slot < PANVK_CLIP_DIST_SLOTS; slot++) {
            nir_def *dist =
               load_fs_slot(&b, clip_in[slot], VARYING_SLOT_CLIP_DIST0, slot,
                            NULL);

            for (unsigned c = 0; c < 4; c++) {
               const unsigned plane = slot * 4 + c;

               nir_def *negative =
                  nir_flt(&b, nir_channel(&b, dist, c),
                          nir_imm_float(&b, 0.0f));
               nir_def *this_cond =
                  nir_iand(&b, negative, plane_enabled(&b, plane, count));

               cond = cond ? nir_ior(&b, cond, this_cond) : this_cond;
            }
         }

         nir_discard_if(&b, cond);
      }
      nir_pop_if(&b, NULL);
   }

   /* 剔除距离：顶点端在插值量槽里写的是"在内侧"插值量（在内 1.0、在外 0.0）。
    * "所有顶点都在剔除平面外"等价于插值量在图元上处处为 0。只看片元自己位置上的值
    * 不够：图元边上的片元，对面那个顶点的权重是 0，只有那个顶点在内侧时这里的值
    * 也是 0。插值量在屏幕上是仿射函数的比值，分子在三个不共线的点上都为 0 才处处
    * 为 0，所以在像素中心与像素内另外两点上各求一次值，三处都为 0 才丢弃。
    *
    * 另外两点用 interpolateAtOffset 的读法，由硬件按图元的平面方程在给定偏移上
    * 求值，不取邻近像素的值。不用屏幕空间导数（agx_nir_lower_cull_distance.c 的
    * 判法）：导数要硬件为 2x2 像素块里没被覆盖的像素启动辅助线程，应用的每个片元
    * 着色器都会因此带上辅助线程，见头文件。
    */
   if (cull_enabled) {
      nir_def *count = load_count(&b, layout, layout->cull_count_offset);

      nir_push_if(&b, nir_ine(&b, count, nir_imm_int(&b, 0)));
      {
         nir_def *cond = NULL;

         const bool derivatives = cull_probes_use_derivatives();
         nir_def *probe_x =
            nir_imm_vec2(&b, PANVK_CULL_PROBE_OFFSET, 0.0f);
         nir_def *probe_y =
            nir_imm_vec2(&b, 0.0f, PANVK_CULL_PROBE_OFFSET);

         for (unsigned slot = 0; slot < PANVK_CULL_DIST_SLOTS; slot++) {
            nir_def *q = load_fs_slot(&b, cull_in[slot],
                                      PANVK_CULL_INSIDE_SLOT0, slot, NULL);
            nir_def *qx, *qy;

            if (derivatives) {
               qx = nir_ddx(&b, q);
               qy = nir_ddy(&b, q);
            } else {
               qx = load_fs_slot(&b, cull_in[slot], PANVK_CULL_INSIDE_SLOT0,
                                 slot, probe_x);
               qy = load_fs_slot(&b, cull_in[slot], PANVK_CULL_INSIDE_SLOT0,
                                 slot, probe_y);
            }

            for (unsigned c = 0; c < 4; c++) {
               const unsigned plane = slot * 4 + c;
               nir_def *zero = nir_imm_float(&b, 0.0f);

               /* 三个点上的插值量都为 0（诊断开关打开时后两项是导数）。 */
               nir_def *flat = nir_iand(
                  &b, nir_feq(&b, nir_channel(&b, q, c), zero),
                  nir_iand(&b, nir_feq(&b, nir_channel(&b, qx, c), zero),
                           nir_feq(&b, nir_channel(&b, qy, c), zero)));
               nir_def *this_cond =
                  nir_iand(&b, flat, plane_enabled(&b, plane, count));

               cond = cond ? nir_ior(&b, cond, this_cond) : this_cond;
            }
         }

         nir_discard_if(&b, cond);
      }
      nir_pop_if(&b, NULL);
   }

   /* 后端按这一位决定是否走"片元可能被丢弃"的那条路（提前深度测试等），驱动自己
    * 插进来的 discard 要自己置上。
    */
   nir->info.fs.uses_discard = true;

   /* 上面新建了 if（两个运行时开关的分支），块的索引与支配树信息不再有效，标记
    * 一遍，后面的 nir_validate 与优化循环会按需重算。 */
   nir_foreach_function_impl(impl, nir)
      nir_progress(true, impl, nir_metadata_none);

   return true;
}
