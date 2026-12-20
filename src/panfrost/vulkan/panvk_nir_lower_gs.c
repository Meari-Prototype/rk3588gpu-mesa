/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器接 MESA_SHADER_GEOMETRY 的 NIR 降低：I/O 降低、poly 拆四段、各段
 * 改成 bifrost 编译前的形态。语义照 gallium 的 panfrost_gs_lower_nir（同一份
 * src/poly，开发板验证过），差别只在调用方的描述符与推常量降低在这之前做一次。
 *
 * 这一段不依赖 PAN_ARCH，也不碰 Vulkan 对象，放在 libpanvk_files 里只编一份。
 */
// 文档：VK-GTS-GEOM

#include "panvk_nir_lower_gs.h"

#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "poly/geometry.h"
#include "util/log.h"
#include "util/os_misc.h"
#include "util/u_call_once.h"

#include "panvk_nir_lower_poly.h"
#include "panvk_polygon_mode_gs.h"

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

void
panvk_nir_lower_gs_io(struct nir_shader *gs)
{
   assert(gs->info.stage == MESA_SHADER_GEOMETRY);

   /* poly 要求每条 store_output 的槽偏移是常量：拆段时按"位置 + 偏移"找输出
    * 变量与统计分量数，直接取 nir_src_as_uint（poly_nir_lower_gs.c 的
    * collect_components 与 lower_store_to_var）。两种来路会留下非常量偏移：
    *
    * 1. 输出数组用动态下标写（例如循环写 gl_ClipDistance[i]）。这里先把输出的
    *    间接 deref 逐元素展开成 if-else 树，每个分支是常量下标。
    * 2. 常量下标在多槽变量上：nir_lower_io 的偏移是 iadd(0, n) 一类没折叠的算式，
    *    只有单槽变量直接给立即数。裁剪或剔除距离超过 4 个时 vec4 数组占两个槽，
    *    就是这种情形，所以降完再做一遍常量折叠。
    *
    * 输入不展开：poly 按"位置 + 偏移"算地址去读顶点输出缓冲
    * （poly_load_per_vertex_input），偏移可以是变量。
    */
   bool progress = nir_opt_constant_folding(gs);
   progress |= nir_lower_indirect_derefs_to_if_else_trees(
      gs, nir_var_shader_out, UINT32_MAX);

   /* poly 认的是 I/O intrinsic：输入 load_per_vertex_input、输出 store_output。
    * 这里不重排 location：poly 的输入按 varying 位置拼地址，输出按 location
    * 排序，与 gallium 一样直接用 SPIR-V 给的 driver_location。
    */
   progress |= nir_lower_io(gs, nir_var_shader_in | nir_var_shader_out,
                            glsl_type_size, 0);
   progress |= nir_opt_constant_folding(gs);
   (void)progress;

   /* 重新收集，poly 按 inputs_read / outputs_written / gs 信息选形状 */
   nir_shader_gather_info(gs, nir_shader_get_entrypoint(gs));
}

static bool xfb_trace_enabled;
static util_once_flag xfb_trace_once = UTIL_ONCE_FLAG_INIT;

static void
xfb_trace_env_init(void)
{
   const char *trace = os_get_option("RK_GS_XFB_TRACE");

   xfb_trace_enabled = trace != NULL && trace[0] != '\0' &&
                       strcmp(trace, "0") != 0;

   if (xfb_trace_enabled) {
      mesa_logi("panvk: RK_GS_XFB_TRACE=%s: geometry shaders with transform "
                "feedback are compiled with the write trace; the first draws "
                "that capture transform feedback log their records when the "
                "command buffer is reset or destroyed (lines start with "
                "\"panvk: xfb trace\")",
                trace);
   }
}

bool
panvk_gs_xfb_trace_enabled(void)
{
   util_call_once(&xfb_trace_once, xfb_trace_env_init);
   return xfb_trace_enabled;
}

bool
panvk_nir_lower_gs(struct nir_shader *gs, struct panvk_gs_nir *out)
{
   return panvk_nir_lower_gs_traced(gs, out, panvk_gs_xfb_trace_enabled());
}

bool
panvk_nir_lower_gs_traced(struct nir_shader *gs, struct panvk_gs_nir *out,
                          bool xfb_trace)
{
   const struct panvk_gs_lower_debug debug = {.xfb_trace = xfb_trace};

   return panvk_nir_lower_gs_debug(gs, out, &debug);
}

static bool
trace_rast_position(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   bool *done = data;

   /* poly 在光栅化段的末尾为每个槽写一条完整的输出；位置是一条 vec4。 */
   if (*done || intr->intrinsic != nir_intrinsic_store_output ||
       nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_POS ||
       nir_src_num_components(intr->src[0]) != 4 ||
       nir_src_bit_size(intr->src[0]) != 32)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *pos = intr->src[0].ssa;
   nir_def *id = nir_load_vertex_id(b);
   nir_def *gp = nir_load_geometry_param_buffer_poly(b);

   /* 几何参数缓冲是紧排的结构，这两个字段只保证 4 字节对齐。 */
   nir_def *slots = nir_load_global(
      b, 1, 32,
      nir_iadd_imm(b, gp,
                   offsetof(struct poly_geometry_params, xfb_trace_records)),
      .align_mul = 4);
   nir_def *base = nir_load_global(
      b, 1, 64,
      nir_iadd_imm(b, gp, offsetof(struct poly_geometry_params, xfb_trace)),
      .align_mul = 4);

   nir_push_if(b, nir_ult(b, id, slots));
   {
      nir_def *addr = nir_iadd(
         b, base,
         nir_u2u64(b, nir_imul_imm(
                         b, id, PANVK_POLYGON_MODE_TRACE_SLOT_WORDS * 4)));

      nir_store_global(b, pos, addr, .align_mul = 4);
      nir_store_global(
         b,
         nir_vec4(b, nir_imm_int(b, PANVK_POLYGON_MODE_TRACE_MAGIC), id,
                  nir_load_instance_id(b), nir_imm_int(b, 0)),
         nir_iadd_imm(b, addr, 16), .align_mul = 4);
   }
   nir_pop_if(b, NULL);

   *done = true;
   return true;
}

bool
panvk_nir_trace_rast_positions(struct nir_shader *rast)
{
   bool done = false;

   nir_shader_intrinsics_pass(rast, trace_rast_position, nir_metadata_none,
                              &done);
   return done;
}

bool
panvk_nir_lower_gs_debug(struct nir_shader *gs, struct panvk_gs_nir *out,
                         const struct panvk_gs_lower_debug *lower_debug)
{
   /* 项目给 poly 加的两项选项：
    * - 流输出写记录：只在 RK_GS_XFB_TRACE 打开时非 0，关着时生成的 NIR 与没有这个
    *   参数时相同。
    * - 原子返回值转交：结果被用到的原子只在主 GS 里执行，rast 读回同一个返回值。
    *   绘制一侧按 poly_gs_info::atomic_result_words 填转交区，见
    *   csf/panvk_vX_cmd_gs.c 的 gs_set_atomic_results。 */
   struct poly_gs_debug debug = {
      .xfb_trace = lower_debug->xfb_trace,
      .forward_atomic_results = true,
      /* rk3588gpu-win：重心坐标与按顶点读的输入。三项都为缺省时生成的 NIR 与没有这些
       * 选项时相同（见 poly_gs_debug 的说明）。 */
      .barycentric = lower_debug->barycentric,
      .per_vertex_slots = lower_debug->per_vertex_slots,
      .bary_slots = lower_debug->bary_slots,
   };

   memset(out, 0, sizeof(*out));
   out->main = gs;
   debug.count_layout_out = &out->count_layout;

   /* 多边形模式变体：每个三角形一条 4 个顶点的线带（或 3 个点），按它收紧索引槽，
    * 计数缓冲按应用几何着色器的布局读。 */
   if (lower_debug->polygon_mode != NULL) {
      debug.min_strip_vertices = panvk_polygon_mode_app_gs_strip_vertices(
         panvk_polygon_mode_gs_output_prim(lower_debug->polygon_mode->point_mode,
                                           lower_debug->polygon_mode->line_list));
      debug.count_layout = lower_debug->count_layout;
   }

   /* 多边形模式变体与内部多边形模式几何着色器带流输出时，流输出仍按换法之前的
    * 三角形记账与写（xfb_polygon_mode_triangles），换法另写的原值槽只给流输出。 */
   if ((lower_debug->polygon_mode != NULL || lower_debug->polygon_mode_gs) &&
       gs->xfb_info != NULL) {
      debug.xfb_polygon_mode_triangles = true;
      debug.xfb_only_outputs = PANVK_POLYGON_MODE_XFB_SHADOW_BITS;
   }

   panvk_nir_lower_gs_io(gs);

   /* poly 的输入输出只按 32 位处理：16 位的读写先放宽，原来写 16 位的槽记下来，
    * rast 写硬件 varying 时收窄回去（见 panvk_io16.h）。 */
   const struct panvk_io16_slots io16 = panvk_nir_collect_io16_outputs(gs);
   panvk_nir_widen_io16(gs, panvk_io16_route_get(MESA_SHADER_GEOMETRY, false));

   /* 多边形模式的换法要在 I/O 降成 store_output、16 位放宽之后、poly 拆段之前并进
    * 去：它按 store_output 记下每个顶点的输出，换出的线或点再交给 poly 按普通的
    * 几何着色器拆段。新加的朝向与点大小是 32 位输出，不在上面记下的 16 位槽里。 */
   if (lower_debug->polygon_mode != NULL &&
       panvk_nir_lower_gs_polygon_mode(gs, lower_debug->polygon_mode,
                                       lower_debug->polygon_mode_refusal) !=
          PANVK_PM_APP_GS_LOWER_OK)
      return false;

   if (!poly_nir_lower_gs(gs, &out->count, &out->rast, &out->pre, &out->info,
                          &debug))
      return false;

   /* 主 GS 与 count：网格（图元，实例），工作组 64×1×1 */
   panvk_nir_lower_poly_to_compute(gs, PANVK_POLY_WG_SIZE);
   panvk_nir_guard_poly_threads(gs, false);
   panvk_nir_lower_poly_intrinsics(gs);

   if (out->count != NULL) {
      panvk_nir_lower_poly_to_compute(out->count, PANVK_POLY_WG_SIZE);
      panvk_nir_guard_poly_threads(out->count, false);
      panvk_nir_lower_poly_intrinsics(out->count);
   }

   /* pre-GS：poly 建成的是 1×1×1 计算程序，只运行一个线程 */
   out->pre->info.workgroup_size[0] = 1;
   out->pre->info.workgroup_size[1] = 1;
   out->pre->info.workgroup_size[2] = 1;
   panvk_nir_lower_poly_intrinsics(out->pre);

   /* rast：硬件 VS。几何着色器自己的内存写已由 poly 去掉（结果被用到的原子换成从
    * 转交区读回），只剩流输出写；它不写
    * shader output，只在 IDVS 的位置段执行，否则同一个顶点写两遍。poly 从拆分前的
    * NIR 克隆、又新建了临时变量与循环，调用方编译前要对它再运行一遍
    * pan_preprocess_nir，见头文件。
    */
   if (lower_debug->rast_positions && !panvk_nir_trace_rast_positions(out->rast))
      mesa_logw("panvk: polygon mode positions: shader '%s' has no vec4 "
                "position output in its rast segment, no record is written",
                gs->info.name ? gs->info.name : "unnamed");

   panvk_nir_lower_poly_intrinsics(out->rast);
   panvk_nir_fixup_rast_outputs(out->rast, io16);
   panvk_nir_guard_rast_writes(out->rast);

   return true;
}
