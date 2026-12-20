/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 三角形的非实心填充：线框（D3D10/11 的 D3D10_DDI_FILL_WIREFRAME 与 D3D9 的
 * D3DFILL_WIREFRAME，前端译成 PIPE_POLYGON_MODE_LINE）与点填充（D3D9 的
 * D3DFILL_POINT，前端译成 PIPE_POLYGON_MODE_POINT）。
 *
 * v10 的图元描述符与 DCD 没有填充模式字段，硬件只会实心画三角形。照 PanVK 的多边形
 * 模式几何着色器（src/panfrost/vulkan/panvk_polygon_mode_gs.c）的做法，没有应用几何
 * 着色器时给填充模式为 LINE 或 POINT 的三角形绘制绑一份内部几何着色器，经几何链把
 * 每个三角形展开成它的三条边或三个顶点；应用几何着色器输出三角形时，绑由它改写出来
 * 的线框几何着色器，在它的输出端做同一份展开（本文件下半部分）。遍数见 pan_sidefx.h
 * 的 pan_wireframe_passes，缓存与绑定见 pan_gs.c 的 panfrost_gs_polygon_mode_state。
 * 本文件只生成这两种几何着色器的 NIR，每个三角形的展开是同一份
 *（pm_emit_triangle_polygon）：
 *   1. 输入三角形，按裁剪坐标算屏幕空间有向面积的符号（视口缩放取 0 号视口的
 *      sysval），按 FrontCounterClockwise 定正反面。面积为 0 的三角形是背面（功能
 *      规范 15.11.1 节 "Zero area geometry is considered back facing"）；
 *   2. 按 CullMode 剔除。D3D 先剔除再按填充模式画（D3D11.3 功能规范 15.13 节的线框
 *      规则；D3D9 的 D3DRS_CULLMODE 同样作用于各种填充模式的三角形），所以被剔除的
 *      三角形一条边、一个点也不画；面积为 0 的三角形只在剔除背面时不画；
 *   3. LINE：输出线带 v0 v1 v2 v0，三条边，顶点按几何链读到的次序；POINT：输出三个
 *      点 v0、v1、v2（PanVK 的点模式同一做法）；
 *   4. 输出顶点的深度加上原三角形的深度偏移：功能规范 15.10 节 "Depth Bias is not
 *      applied to any point or line primitives, except for lines drawn in wireframe
 *      mode"，按线框画的三角形按三角形算一次偏移、加到各条边上；点填充同样按原
 *      三角形算（Vulkan 规范 Depth Bias 一节对 POINT 模式的多边形同样偏移，PanVK 的
 *      点模式也加）。展开出来的线与点不开硬件偏移（pan_depth_bias.h：线与点图元一律
 *      不开），偏移只在这里加一次。算式照功能规范 15.10 节：Bias = DepthBias × r +
 *      SlopeScaledDepthBias × MaxDepthSlope，再按 DepthBiasClamp 夹；r 是深度附件的
 *      最小可分辨差（定点深度 2^-位数，浮点深度 2^(e − 23)，e 是图元里最大窗口深度的
 *      指数）。
 * 填充模式、剔除方式、绕向与深度偏移的取值是绘制时的光栅化状态，编进键里（struct
 * panfrost_polygon_mode_key），状态不同的绘制各编一份。
 *
 * 与 PanVK 那一份的差别（无参考，按 D3D 的需要定）：
 *  - 剔除、绕向与深度偏移按键编进程序而不读 sysval（gallium 的几何链没有 PanVK 的
 *    图形 sysval 布局）；
 *  - 点模式原样搬来源写的点大小，不改写成 1.0：PanVK 报 polygonModePointSize 为假才
 *    固定 1.0。gallium 的点按来源写的点大小画，来源没写时取光栅化状态的 point_size，
 *    D3D9 前端把 D3DRS_POINTSIZE 换算进 point_size；点填充因此与前端把三角形的顶点
 *    按点图元交给驱动时的点大小相同 [推断]（D3D9 文档没有单独写点填充的点大小）；
 *  - 线与点图元的正反面硬件一律给正面，所以像素着色器读 SV_IsFrontFace（D3D9 的
 *    VFACE）时键的 facing 为真，各输出顶点另写原三角形的朝向（pan_gs.h 的
 *    PAN_POLYGON_FACING_SLOT），片段着色器改读这一项；面积为 0 的三角形给背面。
 */
// 文档：D3D-PIPE-STATE

#include "pan_gs.h"
#include "pan_sidefx.h"

#include <float.h>
#include <math.h>

#include "compiler/nir/nir_builder.h"
#include "util/bitscan.h"
#include "util/format/u_format.h"
#include "util/u_dynarray.h"
#include "util/u_prim.h"

/* 屏幕上有向面积的符号（PanVK 的 screen_area_sign 同一算式）：小于 0 是屏幕上的
 * 逆时针（帧缓冲坐标 y 向下），大于 0 是顺时针。不除 w，直接用裁剪坐标算：
 *   sign(屏幕有向面积) = sign(D) · sign(w1)·sign(w2) · sign(sx·sy)
 * 其中 D = (x1·w0 − x0·w1)·(y2·w0 − y0·w2) − (y1·w0 − y0·w1)·(x2·w0 − x0·w2)。 */
static nir_def *
pm_screen_area_sign(nir_builder *b, nir_def *const pos[3], nir_def *scale)
{
   nir_def *x[3], *y[3], *w[3];

   for (unsigned i = 0; i < 3; i++) {
      x[i] = nir_channel(b, pos[i], 0);
      y[i] = nir_channel(b, pos[i], 1);
      w[i] = nir_channel(b, pos[i], 3);
   }

   nir_def *dx01 = nir_fsub(b, nir_fmul(b, x[1], w[0]), nir_fmul(b, x[0], w[1]));
   nir_def *dy02 = nir_fsub(b, nir_fmul(b, y[2], w[0]), nir_fmul(b, y[0], w[2]));
   nir_def *dy01 = nir_fsub(b, nir_fmul(b, y[1], w[0]), nir_fmul(b, y[0], w[1]));
   nir_def *dx02 = nir_fsub(b, nir_fmul(b, x[2], w[0]), nir_fmul(b, x[0], w[2]));

   nir_def *d = nir_fsub(b, nir_fmul(b, dx01, dy02), nir_fmul(b, dy01, dx02));
   nir_def *w_sign = nir_fmul(b, nir_fsign(b, w[1]), nir_fsign(b, w[2]));
   nir_def *vp_sign = nir_fmul(b, nir_fsign(b, nir_channel(b, scale, 0)),
                               nir_fsign(b, nir_channel(b, scale, 1)));

   return nir_fmul(b, d, nir_fmul(b, w_sign, vp_sign));
}

/* 有限值原样返回，无穷与 NaN 换成 0（顶点在 w = 0 上或三角形退化时） */
static nir_def *
pm_finite_or_zero(nir_builder *b, nir_def *v)
{
   return nir_bcsel(b, nir_flt(b, nir_fabs(b, v), nir_imm_float(b, FLT_MAX)), v,
                    nir_imm_float(b, 0.0f));
}

/* 原三角形的深度偏移，单位是窗口深度（PanVK 的 depth_bias_offset 同一算式）：
 * o = m × slope + r × units，clamp 大于 0 时不超过它、小于 0 时不低于它。m 取窗口
 * 深度对窗口 x、y 的偏导数绝对值的较大者（功能规范允许的近似）。 */
static nir_def *
pm_depth_bias(nir_builder *b, nir_def *const pos[3], nir_def *scale,
              nir_def *offset, const struct panfrost_polygon_mode_key *key)
{
   nir_def *x[3], *y[3], *z[3];

   for (unsigned i = 0; i < 3; i++) {
      nir_def *inv_w = nir_frcp(b, nir_channel(b, pos[i], 3));

      x[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 0), inv_w),
                      nir_channel(b, scale, 0));
      y[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 1), inv_w),
                      nir_channel(b, scale, 1));
      z[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 2), inv_w),
                      nir_channel(b, scale, 2));
   }

   nir_def *x1 = nir_fsub(b, x[1], x[0]), *x2 = nir_fsub(b, x[2], x[0]);
   nir_def *y1 = nir_fsub(b, y[1], y[0]), *y2 = nir_fsub(b, y[2], y[0]);
   nir_def *z1 = nir_fsub(b, z[1], z[0]), *z2 = nir_fsub(b, z[2], z[0]);

   nir_def *det = nir_fsub(b, nir_fmul(b, x1, y2), nir_fmul(b, y1, x2));
   nir_def *dzdx = nir_fdiv(
      b, nir_fsub(b, nir_fmul(b, z1, y2), nir_fmul(b, z2, y1)), det);
   nir_def *dzdy = nir_fdiv(
      b, nir_fsub(b, nir_fmul(b, z2, x1), nir_fmul(b, z1, x2)), det);

   nir_def *m =
      pm_finite_or_zero(b, nir_fmax(b, nir_fabs(b, dzdx), nir_fabs(b, dzdy)));

   nir_def *constant = nir_imm_float(b, key->constant);

   if (key->float_r) {
      /* 浮点深度：r = 2^(e − 23)，e 是三个顶点里最大窗口深度的指数，由位形构造
       *（指数域减 23，最小取 1，即最小的规格化数） */
      nir_def *z_max = nir_imm_float(b, 0.0f);

      for (unsigned i = 0; i < 3; i++) {
         z_max = nir_fmax(b, z_max,
                          pm_finite_or_zero(
                             b, nir_fabs(b, nir_fadd(b, z[i],
                                                    nir_channel(b, offset, 2)))));
      }

      nir_def *exponent = nir_ushr_imm(b, z_max, 23);
      nir_def *r = nir_ishl_imm(
         b, nir_imax(b, nir_iadd_imm(b, exponent, -23), nir_imm_int(b, 1)), 23);

      constant = nir_fmul(b, constant, r);
   }

   nir_def *o = nir_fadd(b, nir_fmul_imm(b, m, key->slope), constant);

   if (key->clamp > 0.0f)
      o = nir_fmin(b, o, nir_imm_float(b, key->clamp));
   else if (key->clamp < 0.0f)
      o = nir_fmax(b, o, nir_imm_float(b, key->clamp));

   return o;
}

/* 位置加上深度偏移 o 之后的裁剪坐标（PanVK 的 biased_position 同一写法）：窗口深度
 * 加 o 等于裁剪坐标的 z 加 (o / 缩放 z) × w。偏移前在裁剪体深度范围内的顶点偏移后仍夹
 * 在范围内（功能规范的深度偏移在裁剪之后，不会让片元被近、远平面裁掉）。缩放 z 为 0
 *（视口 MinDepth 等于 MaxDepth）时偏移无法经裁剪坐标表达，按原样搬。 */
static nir_def *
pm_biased_position(nir_builder *b, nir_def *pos, nir_def *o, nir_def *scale,
                   float ndc_min)
{
   nir_def *z = nir_channel(b, pos, 2);
   nir_def *w = nir_channel(b, pos, 3);
   nir_def *fzero = nir_imm_float(b, 0.0f);
   nir_def *scale_z = nir_channel(b, scale, 2);

   nir_def *moved = nir_fadd(b, z, nir_fmul(b, nir_fdiv(b, o, scale_z), w));

   nir_def *z_low = nir_fmul_imm(b, w, ndc_min);
   nir_def *inside = nir_iand(b, nir_flt(b, fzero, w),
                              nir_iand(b, nir_fge(b, z, z_low), nir_fge(b, w, z)));

   moved = nir_bcsel(b, inside, nir_fmin(b, nir_fmax(b, moved, z_low), w),
                     moved);

   nir_def *apply = nir_fneu(b, scale_z, fzero);

   return nir_vec4(b, nir_channel(b, pos, 0), nir_channel(b, pos, 1),
                   nir_bcsel(b, apply, moved, z), w);
}

/* 写一个输出顶点的全部输出：v 是三角形里的第几个顶点（0、1、2），pos 是要写的位置
 *（已加深度偏移）。两种生成器各给一份。 */
typedef void (*pm_write_vertex_fn)(nir_builder *b, unsigned v, nir_def *pos,
                                   void *data);

/* 每个三角形输出几个顶点：线带 v0 v1 v2 v0 是 4 个，点是 3 个 */
static unsigned
pm_vertices_per_triangle(const struct panfrost_polygon_mode_key *key)
{
   return key->point_mode ? 3 : 4;
}

/* 一个三角形（三个顶点的裁剪坐标位置 pos[]）的线框或点填充展开，两种生成器共用：
 *   1. 按裁剪坐标算屏幕空间有向面积的符号（视口缩放取 0 号视口的 sysval），按
 *      FrontCounterClockwise 定正反面。面积为 0 的三角形是背面；
 *   2. 按 CullMode 剔除，被剔除的三角形一条边、一个点也不画；
 *   3. LINE 输出线带 v0 v1 v2 v0，POINT 输出点 v0、v1、v2；各顶点的位置加上原三角形
 *      的深度偏移，片段着色器读正反面时另写原三角形的朝向。 */
static void
pm_emit_triangle_polygon(nir_builder *b, nir_def *const pos[3],
                         const struct panfrost_polygon_mode_key *key,
                         pm_write_vertex_fn write_vertex, void *data)
{
   nir_def *scale = nir_load_viewport_scale(b);
   nir_def *offset = nir_load_viewport_offset(b);
   nir_def *sign = pm_screen_area_sign(b, pos, scale);
   nir_def *fzero = nir_imm_float(b, 0.0f);

   /* 屏幕上逆时针的有向面积小于 0。FrontCounterClockwise 为真时逆时针是正面。
    * 面积为 0 时两个比较都为假，三角形按背面处理 */
   nir_def *front = key->front_ccw ? nir_flt(b, sign, fzero)
                                   : nir_flt(b, fzero, sign);
   nir_def *culled = nir_imm_false(b);

   if (key->cull_face & PIPE_FACE_FRONT)
      culled = nir_ior(b, culled, front);
   if (key->cull_face & PIPE_FACE_BACK)
      culled = nir_ior(b, culled, nir_inot(b, front));

   nir_push_if(b, nir_inot(b, culled));
   {
      nir_def *o = key->bias ? pm_depth_bias(b, pos, scale, offset, key)
                             : fzero;

      for (unsigned i = 0; i < pm_vertices_per_triangle(key); i++) {
         const unsigned v = i % 3;
         nir_def *p = key->bias
                         ? pm_biased_position(b, pos[v], o, scale,
                                              key->clip_halfz ? 0.0f : -1.0f)
                         : pos[v];

         write_vertex(b, v, p, data);
         /* 原三角形的朝向：同一图元的每个输出顶点写同一个值（pan_gs.h 的
          * PAN_POLYGON_FACING_SLOT） */
         if (key->facing) {
            nir_store_output(b, nir_b2i32(b, front), nir_imm_int(b, 0),
                             .write_mask = 0x1,
                             .io_semantics.location = PAN_POLYGON_FACING_SLOT,
                             .io_semantics.num_slots = 1,
                             .src_type = nir_type_uint32);
         }
         nir_emit_vertex(b, 0);
      }

      /* 线带在这里结束；点图元每个顶点自成一个，结束与否结果相同 */
      nir_end_primitive(b, 0);
   }
   nir_pop_if(b, NULL);
}

/* 多边形模式几何着色器的输出顶点：按输入顶点号原样搬来源软件变体的各个输出 */
struct pm_input_vertices {
   uint64_t outputs;
   uint8_t clip_distance_array_size;
   uint8_t cull_distance_array_size;
   unsigned index[3];
};

static void
pm_write_input_vertex(nir_builder *b, unsigned v, nir_def *pos, void *data)
{
   const struct pm_input_vertices *in = data;

   pan_nir_passthrough_vertex(b, in->outputs, NULL, in->clip_distance_array_size,
                              in->cull_distance_array_size,
                              nir_imm_int(b, in->index[v]), pos);
}

nir_shader *
panfrost_polygon_mode_gs_nir(const nir_shader_compiler_options *options,
                             const struct panfrost_polygon_mode_key *key,
                             enum mesa_prim in_prim, uint64_t outputs,
                             uint8_t clip_distance_array_size,
                             uint8_t cull_distance_array_size)
{
   nir_builder builder = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, options, "panfrost polygon mode GS");
   nir_builder *b = &builder;
   nir_shader *s = b->shader;
   const bool adjacency = in_prim == MESA_PRIM_TRIANGLES_ADJACENCY;

   assert(in_prim == MESA_PRIM_TRIANGLES || adjacency);

   s->info.inputs_read = outputs;
   s->info.outputs_written =
      outputs | (key->facing ? BITFIELD64_BIT(PAN_POLYGON_FACING_SLOT) : 0);
   s->info.clip_distance_array_size = clip_distance_array_size;
   s->info.cull_distance_array_size = cull_distance_array_size;
   s->info.gs.input_primitive = in_prim;
   s->info.gs.output_primitive =
      key->point_mode ? MESA_PRIM_POINTS : MESA_PRIM_LINE_STRIP;
   s->info.gs.vertices_in = adjacency ? 6 : 3;
   s->info.gs.vertices_out = pm_vertices_per_triangle(key);
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;

   /* 顶点着色器不写位置时没有边或点可画：不输出顶点（软件顶点变体的副作用仍然执行） */
   if (!(outputs & BITFIELD64_BIT(VARYING_SLOT_POS)))
      return s;

   /* 带邻接的三角形只有第 0、2、4 个顶点属于三角形本身，其余是邻接信息（同
    * pan_nir_passthrough_gs 的取法） */
   struct pm_input_vertices in = {
      .outputs = outputs,
      .clip_distance_array_size = clip_distance_array_size,
      .cull_distance_array_size = cull_distance_array_size,
      .index = {0, adjacency ? 2 : 1, adjacency ? 4 : 2},
   };
   nir_def *pos[3];

   for (unsigned i = 0; i < 3; i++) {
      pos[i] = nir_load_per_vertex_input(
         b, 4, 32, nir_imm_int(b, in.index[i]), nir_imm_int(b, 0),
         .io_semantics.location = VARYING_SLOT_POS,
         .io_semantics.num_slots = 1);
   }

   pm_emit_triangle_polygon(b, pos, key, pm_write_input_vertex, &in);
   return s;
}

/* ---- 由应用几何着色器改写的线框几何着色器 ----
 *
 * 无参考：PanVK 与 asahi 都没有对应用几何着色器输出的三角形做线框展开（PanVK 按实心
 * 画，asahi 的硬件有填充模式）。做法是把三角形展开挪到应用几何着色器的输出端：
 * 应用的程序照旧执行，store_output 改写进当前顶点的局部变量，每次 EmitVertex 把当前
 * 顶点推进一个两项的历史；条带里凑满三个顶点时按条带的绕向取出这个三角形（第 k 个
 * 三角形，k 为偶数时是 (k, k+1, k+2)，奇数时是 (k+1, k, k+2)，与硬件对三角形带的
 * 取法相同），交给与多边形模式几何着色器同一份展开（pm_emit_triangle_polygon，
 * 按键的填充模式输出三条边或三个点）；
 * CutVertex（end_primitive）清零条带的顶点数。功能规范 15.13 节写明线框的三角形带
 * 与逐个画其中的三角形没有区别，所以逐个三角形展开即可。
 *
 * 只留送光栅化的那一条流：别的流的 EmitVertex 与 CutVertex 去掉，输出只写流 0。
 * 流输出声明去掉（流输出由捕获遍写，见 pan_sidefx.h 的 pan_wireframe_passes），结果
 * 不被读的外部内存写也去掉（由捕获遍执行一次）。 */

struct pm_wire_slot {
   bool used;
   /* 第一次写这一槽时的语义与常量偏移，重写输出时照用；gs_streams 清 0（只写流 0） */
   nir_io_semantics sem;
   unsigned offset;
   nir_alu_type type;
   uint8_t mask;
   nir_variable *cur, *prev1, *prev2;
   /* 当前三角形的三个顶点（emit 时临时取） */
   nir_def *tri[3];
};

struct pm_wire_state {
   struct pm_wire_slot slots[VARYING_SLOT_MAX];
   nir_variable *count;
};

static void
pm_write_wire_vertex(nir_builder *b, unsigned v, nir_def *pos, void *data)
{
   struct pm_wire_state *st = data;

   for (unsigned i = 0; i < VARYING_SLOT_MAX; i++) {
      const struct pm_wire_slot *s = &st->slots[i];

      if (!s->used)
         continue;

      const bool is_pos = i == VARYING_SLOT_POS;
      nir_def *val = is_pos ? pos : s->tri[v];

      u_foreach_bit(c, s->mask) {
         nir_store_output(b, nir_channel(b, val, c), nir_imm_int(b, s->offset),
                          .io_semantics = s->sem,
                          .src_type = is_pos ? nir_type_float32 : s->type,
                          .component = c, .write_mask = 0x1);
      }
   }
}

/* 收集各输出槽的写法；改写不了的形式返回原因 */
static const char *
pm_wire_gather(nir_function_impl *impl, struct pm_wire_state *st)
{
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         switch (intr->intrinsic) {
         case nir_intrinsic_emit_vertex_with_counter:
         case nir_intrinsic_end_primitive_with_counter:
         case nir_intrinsic_set_vertex_and_primitive_count:
            return "the geometry shader intrinsics are already lowered";
         case nir_intrinsic_store_output:
            break;
         default:
            continue;
         }

         if (!nir_src_is_const(intr->src[1]))
            return "an output is written with a dynamic array index";
         if (nir_src_bit_size(intr->src[0]) != 32)
            return "an output is not 32-bit";

         nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
         const unsigned offset = nir_src_as_uint(intr->src[1]);
         const unsigned idx = sem.location + offset;

         if (idx >= VARYING_SLOT_MAX || idx == PAN_POLYGON_FACING_SLOT)
            return "an output slot is outside the generic and fixed slots";

         struct pm_wire_slot *s = &st->slots[idx];

         if (!s->used) {
            s->used = true;
            sem.gs_streams = 0;
            s->sem = sem;
            s->offset = offset;
            s->type = nir_intrinsic_src_type(intr);
         }

         s->mask |= (nir_intrinsic_write_mask(intr)
                     << nir_intrinsic_component(intr)) & 0xf;
      }
   }

   return NULL;
}

/* store_output 改写进当前顶点的局部变量 */
static void
pm_wire_lower_store(nir_builder *b, nir_intrinsic_instr *intr,
                    struct pm_wire_state *st)
{
   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   const unsigned idx = sem.location + nir_src_as_uint(intr->src[1]);
   const unsigned comp = nir_intrinsic_component(intr);
   const unsigned wrmask = nir_intrinsic_write_mask(intr);
   nir_def *val = intr->src[0].ssa;
   nir_def *chans[4];

   b->cursor = nir_before_instr(&intr->instr);

   for (unsigned j = 0; j < 4; j++) {
      const bool written = j >= comp && j < comp + val->num_components &&
                           (wrmask & BITFIELD_BIT(j - comp));

      chans[j] = written ? nir_channel(b, val, j - comp) : nir_undef(b, 1, 32);
   }

   nir_store_var(b, st->slots[idx].cur, nir_vec(b, chans, 4),
                 (wrmask << comp) & 0xf);
   nir_instr_remove(&intr->instr);
}

/* 送光栅化那条流的一次 EmitVertex：凑满三角形时展开，然后推进历史 */
static void
pm_wire_lower_emit(nir_builder *b, nir_intrinsic_instr *intr,
                   struct pm_wire_state *st,
                   const struct panfrost_polygon_mode_key *key)
{
   b->cursor = nir_before_instr(&intr->instr);

   nir_def *n = nir_iadd_imm(b, nir_load_var(b, st->count), 1);
   nir_store_var(b, st->count, n, 0x1);

   if (st->slots[VARYING_SLOT_POS].used) {
      nir_push_if(b, nir_uge_imm(b, n, 3));
      {
         /* 条带里的第 k = n − 3 个三角形：k 为奇数时前两个顶点对调 */
         nir_def *odd = nir_i2b(b, nir_iand_imm(b, nir_iadd_imm(b, n, -3), 1));

         for (unsigned i = 0; i < VARYING_SLOT_MAX; i++) {
            struct pm_wire_slot *s = &st->slots[i];

            if (!s->used)
               continue;

            nir_def *p2 = nir_load_var(b, s->prev2);
            nir_def *p1 = nir_load_var(b, s->prev1);

            s->tri[0] = nir_bcsel(b, odd, p1, p2);
            s->tri[1] = nir_bcsel(b, odd, p2, p1);
            s->tri[2] = nir_load_var(b, s->cur);
         }

         nir_def *pos[3];
         for (unsigned v = 0; v < 3; v++)
            pos[v] = st->slots[VARYING_SLOT_POS].tri[v];

         pm_emit_triangle_polygon(b, pos, key, pm_write_wire_vertex, st);
      }
      nir_pop_if(b, NULL);
   }

   for (unsigned i = 0; i < VARYING_SLOT_MAX; i++) {
      struct pm_wire_slot *s = &st->slots[i];

      if (!s->used)
         continue;

      nir_store_var(b, s->prev2, nir_load_var(b, s->prev1), 0xf);
      nir_store_var(b, s->prev1, nir_load_var(b, s->cur), 0xf);
   }

   nir_instr_remove(&intr->instr);
}

nir_shader *
panfrost_gs_wireframe_nir(const nir_shader *gs,
                          const struct panfrost_polygon_mode_key *key,
                          unsigned stream, const char **why)
{
   *why = NULL;

   if (gs->info.stage != MESA_SHADER_GEOMETRY ||
       gs->info.gs.output_primitive != MESA_PRIM_TRIANGLE_STRIP) {
      *why = "the geometry shader does not output a triangle strip";
      return NULL;
   }

   if (!(gs->info.gs.active_stream_mask & BITFIELD_BIT(stream))) {
      *why = "the rasterized stream is not written by the geometry shader";
      return NULL;
   }

   nir_shader *s = nir_shader_clone(NULL, gs);
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   struct pm_wire_state *st = calloc(1, sizeof(*st));

   if (!st) {
      ralloc_free(s);
      *why = "out of memory";
      return NULL;
   }

   *why = pm_wire_gather(impl, st);
   if (*why) {
      free(st);
      ralloc_free(s);
      return NULL;
   }

   for (unsigned i = 0; i < VARYING_SLOT_MAX; i++) {
      struct pm_wire_slot *slot = &st->slots[i];

      if (!slot->used)
         continue;

      slot->cur = nir_local_variable_create(impl, glsl_uvec4_type(), "wire_cur");
      slot->prev1 =
         nir_local_variable_create(impl, glsl_uvec4_type(), "wire_prev1");
      slot->prev2 =
         nir_local_variable_create(impl, glsl_uvec4_type(), "wire_prev2");
   }

   st->count = nir_local_variable_create(impl, glsl_uint_type(), "wire_count");

   nir_builder builder = nir_builder_at(nir_before_impl(impl));
   nir_builder *b = &builder;

   nir_store_var(b, st->count, nir_imm_int(b, 0), 0x1);

   /* 先收齐要改的指令，再逐条改：展开时新插的 emit_vertex 与 store_output 不再处理 */
   struct util_dynarray todo;
   util_dynarray_init(&todo, NULL);

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic == nir_intrinsic_store_output ||
             intr->intrinsic == nir_intrinsic_emit_vertex ||
             intr->intrinsic == nir_intrinsic_end_primitive ||
             (nir_intrinsic_writes_external_memory(intr) &&
              (intr->def.num_components == 0 ||
               list_is_empty(&intr->def.uses))))
            util_dynarray_append(&todo, intr);
      }
   }

   util_dynarray_foreach(&todo, nir_intrinsic_instr *, p) {
      nir_intrinsic_instr *intr = *p;

      switch (intr->intrinsic) {
      case nir_intrinsic_store_output:
         pm_wire_lower_store(b, intr, st);
         break;
      case nir_intrinsic_emit_vertex:
         if (nir_intrinsic_stream_id(intr) == stream)
            pm_wire_lower_emit(b, intr, st, key);
         else
            nir_instr_remove(&intr->instr);
         break;
      case nir_intrinsic_end_primitive:
         if (nir_intrinsic_stream_id(intr) == stream) {
            b->cursor = nir_before_instr(&intr->instr);
            nir_store_var(b, st->count, nir_imm_int(b, 0), 0x1);
         }
         nir_instr_remove(&intr->instr);
         break;
      default:
         /* 结果不被读的外部内存写：由捕获遍执行 */
         nir_instr_remove(&intr->instr);
         break;
      }
   }

   util_dynarray_fini(&todo);
   free(st);

   nir_progress(true, impl, nir_metadata_none);

   /* 第三个起每个输入顶点至多凑成一个三角形，展开成 4 个（线带）或 3 个（点）输出
    * 顶点 */
   const unsigned max_in = s->info.gs.vertices_out;
   const unsigned per_tri = pm_vertices_per_triangle(key);

   s->info.name = ralloc_asprintf(s, "%s %s",
                                  gs->info.name ? gs->info.name : "gs",
                                  key->point_mode ? "point fill" : "wireframe");
   s->info.gs.output_primitive =
      key->point_mode ? MESA_PRIM_POINTS : MESA_PRIM_LINE_STRIP;
   s->info.gs.vertices_out = max_in >= 3 ? per_tri * (max_in - 2) : per_tri;
   s->info.gs.active_stream_mask = 1;
   if (key->facing)
      s->info.outputs_written |= BITFIELD64_BIT(PAN_POLYGON_FACING_SLOT);

   s->xfb_info = NULL;
   s->info.has_transform_feedback_varyings = false;
   memset(s->info.xfb_stride, 0, sizeof(s->info.xfb_stride));

   return s;
}

struct panfrost_polygon_mode_key
panfrost_polygon_mode_key_init(const struct pipe_rasterizer_state *rast,
                               enum pipe_format zs_format)
{
   struct panfrost_polygon_mode_key key;

   memset(&key, 0, sizeof(key));
   key.point_mode = pan_polygon_fill_mode(rast->fill_front, rast->fill_back) ==
                    PIPE_POLYGON_MODE_POINT;
   key.cull_face = rast->cull_face;
   key.front_ccw = rast->front_ccw;
   key.clip_halfz = rast->clip_halfz;

   if (!rast->offset_tri || zs_format == PIPE_FORMAT_NONE)
      return key;

   const struct util_format_description *desc =
      util_format_description(zs_format);

   if (!desc || !util_format_has_depth(desc))
      return key;

   /* 深度通道总在 swizzle[0]（u_format 对 ZS 色彩空间的约定） */
   const struct util_format_channel_description *z =
      &desc->channel[desc->swizzle[0]];

   key.bias = true;
   key.float_r = z->type == UTIL_FORMAT_TYPE_FLOAT;
   key.constant = key.float_r ? rast->offset_units
                              : ldexpf(rast->offset_units, -(int)z->size);
   key.slope = rast->offset_scale;
   key.clamp = rast->offset_clamp;

   return key;
}
