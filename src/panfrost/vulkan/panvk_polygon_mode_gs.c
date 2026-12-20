/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * rk3588gpu-win：多边形模式几何着色器的 NIR 生成与设备级缓存的键。
 *
 * 硬件没有填充模式，应用把 polygonMode 设成 LINE 或 POINT 时走计算路径：生成一个
 * 内部几何着色器，输入三角形，按裁剪坐标算屏幕朝向，按 cullMode 与 frontFace
 * 剔除，LINE 按应用给出的顶点序输出三条边 v0 v1、v1 v2、v2 v0（缺省是线带
 * v0 v1 v2 v0，可改画线段列表作对照），POINT 输出 3 个点；深度
 * 偏移按原三角形算好加在输出顶点的深度上（硬件只对三角形图元加深度偏移）；
 * 片元着色器声明为平直的输出取原三角形 provoking 顶点的值。带邻接的三角形只取
 * 第 0、2、4 个输入顶点。
 * 机制、键与编译路径与直通几何着色器（panvk_passthrough_gs.c）相同，语义上的
 * 差别见 panvk_polygon_mode_gs.h。
 *
 * 应用绑了几何着色器时，同一套朝向、剔除、深度偏移与输出写法并进应用几何着色器
 * 的一份变体（panvk_nir_lower_gs_polygon_mode），两处共用本文件的
 * triangle_facing、biased_positions 与 store_polygon_mode_vertex。
 *
 * 本文件不依赖 PAN_ARCH，也不碰 Vulkan 对象：编译在 panvk_vX_device.c 里，
 * sysval 的字节偏移由调用方经 layout 传入。
 */
// 文档：VK-RAST-FILL

#include "panvk_polygon_mode_gs.h"
#include "panvk_clip_cull.h"
#include "panvk_viewport_array_nir.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/bitscan.h"
#include "util/hash_table.h"
#include "util/log.h"
#include "util/u_atomic.h"
#include "util/u_dynarray.h"
#include "util/macros.h"
#include "util/u_math.h"

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_xfb_info.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "poly/geometry.h"

void
panvk_polygon_mode_gs_key_init(struct panvk_polygon_mode_gs_key *key,
                               enum mesa_prim prim, uint64_t outputs,
                               struct panvk_io16_slots io16,
                               uint8_t clip_distance_array_size,
                               uint8_t cull_distance_array_size, bool point_mode)
{
   /* 整个键清零：字段之间的填隙不参与哈希与比较。 */
   memset(key, 0, sizeof(*key));

   key->prim = prim;
   key->outputs = outputs;
   key->io16 = io16;
   key->clip_distance_array_size = clip_distance_array_size;
   key->cull_distance_array_size = cull_distance_array_size;
   key->point_mode = point_mode;
}

void
panvk_polygon_mode_gs_key_set_xfb(struct panvk_polygon_mode_gs_key *key,
                                  const nir_xfb_info *xfb_info,
                                  const uint16_t xfb_stride[MAX_XFB_BUFFERS])
{
   const uint16_t n = xfb_info != NULL ? xfb_info->output_count : 0;

   if (n == 0)
      return;

   memcpy(key->xfb_stride, xfb_stride, sizeof(key->xfb_stride));
   key->xfb_info.buffers_written = xfb_info->buffers_written;
   key->xfb_info.streams_written = xfb_info->streams_written;
   memcpy(key->xfb_info.buffers, xfb_info->buffers,
          sizeof(key->xfb_info.buffers));
   memcpy(key->xfb_info.buffer_to_stream, xfb_info->buffer_to_stream,
          sizeof(key->xfb_info.buffer_to_stream));
   key->xfb_info.output_count = n;
   memcpy(key->xfb_info.outputs, xfb_info->outputs,
          n * sizeof(nir_xfb_output_info));
}

uint32_t
panvk_polygon_mode_gs_key_hash(const void *key_)
{
   const struct panvk_polygon_mode_gs_key *key = key_;

   return _mesa_hash_data(
      key, panvk_polygon_mode_gs_key_size(key->xfb_info.output_count));
}

bool
panvk_polygon_mode_gs_key_equal(const void *a_, const void *b_)
{
   const struct panvk_polygon_mode_gs_key *a = a_;
   const struct panvk_polygon_mode_gs_key *b = b_;

   if (a->xfb_info.output_count != b->xfb_info.output_count)
      return false;

   return memcmp(a, b,
                 panvk_polygon_mode_gs_key_size(a->xfb_info.output_count)) == 0;
}

/* 带流输出时换法另写的原值槽（说明见 panvk_polygon_mode_gs.h 的
 * PANVK_POLYGON_MODE_XFB_SHADOW_BITS）。
 * - written：换法要另写的原值槽；
 * - of[loc]：输出槽 loc 的原值写在哪个槽，0 表示不另写（原值槽都在 TEX0～TEX7，
 *   不会是 0 号槽）；
 * - not_flat：被捕获、又没分到原值槽的槽，从平直掩码里去掉，流输出仍取各顶点自己
 *   的值。 */
struct xfb_shadows {
   uint64_t written;
   uint64_t not_flat;
   uint8_t of[64];
};

/* 裁剪与剔除距离占多个槽，按数组搬，片元着色器不按平直读，不分原值槽。 */
#define XFB_SHADOW_EXCLUDED                                                    \
   (VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1 | VARYING_BIT_CULL_DIST0 |  \
    VARYING_BIT_CULL_DIST1)

/* 原值槽分完时写一行原因。同一原因只写第一次，此后只计数。 */
static void
report_xfb_shadow_shortage(const char *object, const char *variant,
                           unsigned slot)
{
   static uint32_t count;

   if (p_atomic_inc_return(&count) != 1)
      return;

   mesa_logw("panvk: polygon mode: %s%s: transform feedback captures output "
             "slot %u, but all %u shadow slot(s) for captured outputs are in "
             "use; a flat fragment input in this slot takes the value of each "
             "line's or point's own provoking vertex, not of the triangle's "
             "(only the first occurrence is logged)",
             object, variant, slot, PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_COUNT);
}

/* 改写流输出信息并分原值槽。candidates 是换法逐顶点搬、按平直掩码选源顶点的输出
 * 槽，被捕获的这些槽按槽号从小到大分原值槽；位置总改指 SHADOW_POS；点模式下点
 * 大小改指 SHADOW_PSIZ（psize_written 为假时不改：着色器没写的输出，流输出读它本来
 * 就是未定义值）。object 与 variant 只用于原因行。 */
static void
xfb_redirect_to_shadows(nir_xfb_info *xfb, uint64_t candidates, bool point_mode,
                        bool psize_written, const char *object,
                        const char *variant, struct xfb_shadows *sh)
{
   memset(sh, 0, sizeof(*sh));

   uint64_t captured = 0;

   for (unsigned i = 0; i < xfb->output_count; i++) {
      if (xfb->outputs[i].location < 64)
         captured |= BITFIELD64_BIT(xfb->outputs[i].location);
   }

   unsigned next = 0;

   u_foreach_bit64(loc, captured & candidates & ~XFB_SHADOW_EXCLUDED &
                           ~(VARYING_BIT_POS | VARYING_BIT_PSIZ)) {
      if (next == PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_COUNT) {
         if (sh->not_flat == 0)
            report_xfb_shadow_shortage(object, variant, loc);
         sh->not_flat |= BITFIELD64_BIT(loc);
         continue;
      }

      sh->of[loc] = PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST + next++;
   }

   if (captured & VARYING_BIT_POS)
      sh->of[VARYING_SLOT_POS] = PANVK_POLYGON_MODE_XFB_SHADOW_POS;
   if ((captured & VARYING_BIT_PSIZ) && point_mode && psize_written)
      sh->of[VARYING_SLOT_PSIZ] = PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ;

   for (unsigned i = 0; i < xfb->output_count; i++) {
      nir_xfb_output_info *o = &xfb->outputs[i];

      if (o->location < 64 && sh->of[o->location] != 0) {
         sh->written |= BITFIELD64_BIT(sh->of[o->location]);
         o->location = sh->of[o->location];
      }
   }
}

/* 本图元用的视口变换参数：缩放的三个分量与偏移的 z。朝向取缩放 x、y 的正负；
 * 深度偏移取三个缩放分量（把裁剪坐标换成窗口坐标算斜率）与偏移的 z（浮点深度的
 * 最小可分辨差要用窗口深度本身）。 */
struct viewport_params {
   nir_def *scale_x, *scale_y, *scale_z;
   nir_def *offset_z;
};

/* 应用打开 multiViewport 时按图元的视口号 idx0 从视口数组里取该视口的参数，
 * 越界按 0 号视口（panvk_nir_viewport_array_index）；没打开时视口号
 * 这个槽不存在，调用方传 NULL，只取视口 0 的参数（图形 sysval 里的
 * viewport.scale 与 viewport.offset）。 */
static struct viewport_params
load_viewport_params(struct nir_builder *b, nir_def *idx0,
                     const struct panvk_polygon_mode_gs_layout *layout)
{
   if (idx0 != NULL) {
      nir_def *count = nir_load_push_constant(
         b, 1, 32, nir_imm_int(b, layout->viewport_count_offset),
         .base = layout->sysval_base);

      nir_def *idx = panvk_nir_viewport_array_index(b, idx0, count);

      nir_def *array = nir_load_push_constant(
         b, 1, 64, nir_imm_int(b, layout->viewport_addr_offset),
         .base = layout->sysval_base);

      /* 一条记录 32 字节：前 16 字节是 scale.x、scale.y、scale.z，后 16 字节是
       * offset.x、offset.y、offset.z。数组按 16 字节对齐分配、记录 32 字节，所以
       * 两半的地址都是 16 字节对齐：对齐量写 16、对齐偏移写 0（同
       * panvk_viewport_array.c 的读法）。 */
      nir_def *addr =
         nir_iadd(b, array, nir_u2u64(b, nir_imul_imm(
                                         b, idx, layout->viewport_entry_stride)));
      nir_def *scale = nir_load_global(b, 4, 32, addr, .align_mul = 16,
                                       .align_offset = 0);
      nir_def *offset = nir_load_global(b, 4, 32, nir_iadd_imm(b, addr, 16),
                                        .align_mul = 16, .align_offset = 0);

      return (struct viewport_params){
         .scale_x = nir_channel(b, scale, 0),
         .scale_y = nir_channel(b, scale, 1),
         .scale_z = nir_channel(b, scale, 2),
         .offset_z = nir_channel(b, offset, 2),
      };
   }

   /* scale 与 offset 各是三个连续的 float：z 在第 8 字节。 */
   nir_def *scale_xy = nir_load_push_constant(
      b, 2, 32, nir_imm_int(b, layout->viewport_scale_offset),
      .base = layout->sysval_base);
   nir_def *scale_z = nir_load_push_constant(
      b, 1, 32, nir_imm_int(b, layout->viewport_scale_offset + 8),
      .base = layout->sysval_base);
   nir_def *offset_z = nir_load_push_constant(
      b, 1, 32, nir_imm_int(b, layout->viewport_offset_offset + 8),
      .base = layout->sysval_base);

   return (struct viewport_params){
      .scale_x = nir_channel(b, scale_xy, 0),
      .scale_y = nir_channel(b, scale_xy, 1),
      .scale_z = scale_z,
      .offset_z = offset_z,
   };
}

/* 屏幕上有向面积的符号：小于 0 是屏幕上的逆时针（帧缓冲坐标 y 向下），大于 0 是
 * 顺时针。算式见 panvk_nir_polygon_mode_gs 的注释。 */
static nir_def *
screen_area_sign(struct nir_builder *b, nir_def *const pos[3],
                 const struct viewport_params *vp)
{
   nir_def *x[3], *y[3], *w[3];

   for (unsigned i = 0; i < 3; i++) {
      x[i] = nir_channel(b, pos[i], 0);
      y[i] = nir_channel(b, pos[i], 1);
      w[i] = nir_channel(b, pos[i], 3);
   }

   /* 不除 w，直接用裁剪坐标算：顶点可以在近平面后面（w 为 0 或负），除了会出
    * NaN。屏幕坐标 = 缩放 × 裁剪坐标 / w + 偏移，代数展开后
    *   sign(屏幕有向面积) = sign(D) · sign·sign · sign(sx·sy)
    * 其中 D = · - ·。
    * w0 只以 w0² 出现、恒为正，不进符号。三个 w 都为正（整个在眼前）时这条
    * 与硬件按变换后坐标算的朝向一致；w 有正有负的三角形（跨近平面）按未裁剪
    * 投影的绕向算，与剔除用的是同一个值，至少自洽。
    */
   nir_def *dx01 = nir_fsub(b, nir_fmul(b, x[1], w[0]), nir_fmul(b, x[0], w[1]));
   nir_def *dy02 = nir_fsub(b, nir_fmul(b, y[2], w[0]), nir_fmul(b, y[0], w[2]));
   nir_def *dy01 = nir_fsub(b, nir_fmul(b, y[1], w[0]), nir_fmul(b, y[0], w[1]));
   nir_def *dx02 = nir_fsub(b, nir_fmul(b, x[2], w[0]), nir_fmul(b, x[0], w[2]));

   nir_def *d = nir_fsub(b, nir_fmul(b, dx01, dy02), nir_fmul(b, dy01, dx02));

   nir_def *w_sign = nir_fmul(b, nir_fsign(b, w[1]), nir_fsign(b, w[2]));

   nir_def *vp_sign =
      nir_fmul(b, nir_fsign(b, vp->scale_x), nir_fsign(b, vp->scale_y));

   return nir_fmul(b, d, nir_fmul(b, w_sign, vp_sign));
}

/* 读深度偏移 sysval 里的一个 32 位字，word 是它在
 * struct panvk_polygon_mode_depth_bias 里的序号。 */
static nir_def *
load_depth_bias_word(struct nir_builder *b,
                     const struct panvk_polygon_mode_gs_layout *layout,
                     unsigned word)
{
   return nir_load_push_constant(
      b, 1, 32, nir_imm_int(b, layout->depth_bias_offset + 4 * word),
      .base = layout->sysval_base);
}

/* 有限值原样返回，无穷与 NaN 换成 0。顶点在 w = 0 上或三角形退化时，斜率与窗口
 * 深度算出来不是有限值，这类图元的斜率项与指数按 0 处理。 */
static nir_def *
finite_or_zero(struct nir_builder *b, nir_def *v)
{
   return nir_bcsel(b, nir_flt(b, nir_fabs(b, v), nir_imm_float(b, FLT_MAX)), v,
                    nir_imm_float(b, 0.0f));
}

/* 原三角形的深度偏移，单位是窗口深度：
 *
 *    o = m × slope + r × constant，clamp 大于 0 时不超过它、小于 0 时不低于它
 *
 * m 取窗口深度对窗口 x、y 的偏导数绝对值的较大者（规范允许的近似）。顶点的窗口
 * 坐标是"缩放 × 裁剪坐标 / w + 偏移"，偏移不进偏导数；偏导数由两条边解 2×2
 * 线性方程组得到。点与线图元自己没有斜率，这里按原三角形算，同一图元的每个
 * 输出顶点加同一个 o，线上各点的深度因此仍落在偏移后的三角形平面上。
 *
 * r 是深度附件的最小可分辨差：定点深度时驱动已把它乘进 constant；浮点深度时
 * （float_r 不为 0）r = 2^(e - 23)，e 是三个顶点里最大窗口深度的指数，直接由
 * 位形构造（指数域减 23，最小取 1，即最小的规格化数）。 */
static nir_def *
depth_bias_offset(struct nir_builder *b, nir_def *const pos[3],
                  const struct viewport_params *vp,
                  const struct panvk_polygon_mode_gs_layout *layout)
{
   nir_def *constant = load_depth_bias_word(b, layout, 0);
   nir_def *slope = load_depth_bias_word(b, layout, 1);
   nir_def *clamp = load_depth_bias_word(b, layout, 2);
   nir_def *float_r = load_depth_bias_word(b, layout, 3);

   nir_def *x[3], *y[3], *z[3];

   for (unsigned i = 0; i < 3; i++) {
      nir_def *inv_w = nir_frcp(b, nir_channel(b, pos[i], 3));

      x[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 0), inv_w),
                      vp->scale_x);
      y[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 1), inv_w),
                      vp->scale_y);
      z[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 2), inv_w),
                      vp->scale_z);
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
      finite_or_zero(b, nir_fmax(b, nir_fabs(b, dzdx), nir_fabs(b, dzdy)));

   nir_def *z_max = nir_imm_float(b, 0.0f);

   for (unsigned i = 0; i < 3; i++) {
      z_max = nir_fmax(
         b, z_max,
         finite_or_zero(b, nir_fabs(b, nir_fadd(b, z[i], vp->offset_z))));
   }

   nir_def *exponent = nir_ushr_imm(b, z_max, 23);
   nir_def *r = nir_ishl_imm(
      b, nir_imax(b, nir_iadd_imm(b, exponent, -23), nir_imm_int(b, 1)), 23);

   nir_def *constant_term = nir_bcsel(b, nir_ine_imm(b, float_r, 0),
                                      nir_fmul(b, constant, r), constant);

   nir_def *o = nir_fadd(b, nir_fmul(b, m, slope), constant_term);
   nir_def *fzero = nir_imm_float(b, 0.0f);

   return nir_bcsel(b, nir_flt(b, fzero, clamp), nir_fmin(b, o, clamp),
                    nir_bcsel(b, nir_flt(b, clamp, fzero),
                              nir_fmax(b, o, clamp), o));
}

/* 一个输入顶点的位置加上深度偏移 o 之后的裁剪坐标。
 *
 * 硬件对位置做透视除法与视口变换：窗口深度 = 缩放 z × (z / w) + 偏移 z，所以
 * 窗口深度加 o 等于裁剪坐标的 z 加 (o / 缩放 z) × w。这是裁剪坐标上的线性变换，
 * 不除 w：顶点在眼后（w 不大于 0）时同样成立，跨近平面的线裁剪后各点的偏移仍是 o。
 *
 * 规范里深度偏移在裁剪之后，偏移不会让片元被近、远平面裁掉；这里偏移加在裁剪
 * 之前的坐标上，所以原来在裁剪体深度范围内的顶点（w 大于 0 且
 * ndc_min × w ≤ z ≤ w），偏移后仍夹在这个范围内。
 *
 * 两种情形按原样搬 z：o 为 0（没开深度偏移，位形要与输入完全相同）；缩放 z 为 0
 * （视口的 minDepth 等于 maxDepth，窗口深度与 z 无关，偏移无法经裁剪坐标表达）。 */
static nir_def *
biased_position(struct nir_builder *b, nir_def *pos, nir_def *o,
                const struct viewport_params *vp, nir_def *ndc_min)
{
   nir_def *z = nir_channel(b, pos, 2);
   nir_def *w = nir_channel(b, pos, 3);
   nir_def *fzero = nir_imm_float(b, 0.0f);

   nir_def *moved =
      nir_fadd(b, z, nir_fmul(b, nir_fdiv(b, o, vp->scale_z), w));

   nir_def *z_low = nir_fmul(b, ndc_min, w);
   nir_def *inside = nir_iand(
      b, nir_flt(b, fzero, w),
      nir_iand(b, nir_fge(b, z, z_low), nir_fge(b, w, z)));

   moved = nir_bcsel(b, inside, nir_fmin(b, nir_fmax(b, moved, z_low), w),
                     moved);

   nir_def *apply = nir_iand(b, nir_fneu(b, vp->scale_z, fzero),
                             nir_fneu(b, o, fzero));

   return nir_vec4(b, nir_channel(b, pos, 0), nir_channel(b, pos, 1),
                   nir_bcsel(b, apply, moved, z), w);
}

/* 把一个输入顶点的输出原样搬到当前输出顶点上。与直通几何着色器的搬法相同：
 * 特殊槽里 LAYER、VIEW_INDEX、VIEWPORT、点大小是单分量，其余是 vec4；裁剪与
 * 剔除距离占四个 vec4 槽（CLIP_DIST0/1、CULL_DIST0/1），每个槽的分量数按个数
 * 截断，序号在个数以外的分量是缓冲里的旧值，片元着色器按个数门槛挡掉。顶点（或
 * 域）着色器写 16 位向量的槽按 16 位读写，其余槽按 32 位搬（见 panvk_io16.h）。
 *
 * vertex 是这个输出顶点的输入顶点号，pv_vertex 是原三角形 provoking 顶点的输入
 * 顶点号；flat_mask（64 位，片元着色器的平直输入槽，nir_load_flat_mask）里置位的
 * 槽取 pv_vertex 的值（panvk_polygon_mode_flat_corner）。sh 不为 NULL 时，分到原值槽
 * 的槽另把 vertex 自己的值写进原值槽，给流输出读。 */
static void
move_outputs(struct nir_builder *b, uint64_t outputs,
             const struct panvk_polygon_mode_gs_key *key, nir_def *vertex,
             nir_def *pv_vertex, nir_def *flat_mask,
             const struct xfb_shadows *sh)
{
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *one = nir_imm_int(b, 1);

   u_foreach_bit64(loc, outputs) {
      unsigned adjusted_loc = loc;
      nir_def *offset = zero;
      unsigned num_slots = 1;

      /* 顶点（或域）着色器写 16 位向量的槽按 16 位读、按 16 位写（见
       * panvk_io16.h），其余槽按 32 位搬。 */
      const bool io16 = panvk_io16_slot_is16(loc, key->io16);

      bool scalar = loc == VARYING_SLOT_LAYER ||
                    loc == VARYING_SLOT_VIEW_INDEX ||
                    loc == VARYING_SLOT_VIEWPORT || loc == VARYING_SLOT_PSIZ;
      unsigned comps = scalar ? 1 : 4;

      /* 裁剪与剔除距离按合在一起的数组搬：第二组占第 0 组后面的槽。 */
      if (loc == VARYING_SLOT_CLIP_DIST1 || loc == VARYING_SLOT_CULL_DIST1) {
         adjusted_loc--;
         offset = one;
      }

      if (adjusted_loc == VARYING_SLOT_CLIP_DIST0 ||
          adjusted_loc == VARYING_SLOT_CULL_DIST0) {
         num_slots = key->cull_distance_array_size + key->clip_distance_array_size;

         if (loc > adjusted_loc)
            comps = num_slots - 4;
         else
            comps = MIN2(num_slots, 4);
      }

      nir_io_semantics sem = {
         .location = adjusted_loc,
         .num_slots = num_slots,
      };

      const nir_alu_type src_type =
         !io16 ? nir_type_uint32
               : (panvk_io16_slot_is_float(loc, key->io16) ? nir_type_float16
                                                           : nir_type_uint16);

      nir_def *flat = nir_ine_imm(
         b, nir_iand_imm(b, flat_mask, BITFIELD64_BIT(loc)), 0);
      nir_def *src = nir_bcsel(b, flat, pv_vertex, vertex);
      nir_def *val = nir_load_per_vertex_input(b, comps, io16 ? 16 : 32, src,
                                               offset, .io_semantics = sem);

      for (unsigned c = 0; c < comps; ++c) {
         nir_store_output(b, nir_channel(b, val, c), offset, .io_semantics = sem,
                          .src_type = src_type, .component = c);
      }

      const unsigned shadow = sh != NULL ? sh->of[loc] : 0;

      if (shadow == 0)
         continue;

      /* 原值槽都是单槽，分到原值槽的输出也都是单槽（裁剪与剔除距离不分），偏移为 0。 */
      nir_def *own = nir_load_per_vertex_input(b, comps, io16 ? 16 : 32, vertex,
                                               offset, .io_semantics = sem);

      for (unsigned c = 0; c < comps; ++c) {
         nir_store_output(b, nir_channel(b, own, c), zero,
                          .io_semantics.location = shadow,
                          .src_type = src_type, .component = c);
      }
   }
}

/* 线带的三个顶点各取哪个输入顶点：order[k] 是线带第 k 个顶点的输入顶点号。
 *
 * 线带按应用给出的顶点序 (i, i+1, i+2, i) 走。几何着色器读到的输入顶点已经过
 * poly 的输入拓扑映射（poly_vertex_id_for_tri_class）：三角形带的奇数号三角形
 * 为了保持绕向换过两个顶点，provoking 顶点取第一个时读到 (i, i+2, i+1)，取最后
 * 一个时读到 (i+1, i, i+2)。这里把换过的两个再换回来；列表、扇与带的偶数号
 * 三角形读到的就是应用的顶点序，原样输出。
 *
 * 原因：同一个三角形无论来自列表、带还是扇，交给硬件的线带都相同（起点与三条
 * 边的方向一致），线框的像素不取决于三角形在带里的序号。按映射后的顶点序出线
 * 时，带的奇数号三角形三条边的方向都与应用给出的相反。开发板实测：两种顶点序
 * 画出的图像相同，这里的次序不改变硬件画线的结果。
 *
 * "这个三角形换过没有"有两个来源，合成一个布尔量：
 * - 没有展开的绘制：输入拓扑是带且图元号为奇数。拓扑、图元号与 provoking 顶点
 *   约定都在运行时取（拓扑与约定是动态状态），用的是 poly 做映射时读的同一组值。
 * - 图元重启打开的索引带：几何着色器之前已由展开内核换成列表，奇数号三角形在
 *   展开时按同一个映射对调过；这里读到的拓扑是 MESA_PRIM_TRIANGLES，图元号是
 *   跨重启段连续计的，段内的奇偶看不出来。展开内核为每个图元另存了一个字节的
 *   对调标志（src/panfrost/libpan/geometry.cl 的 pan_gs_unroll_restart），位置见
 *   src/poly/prim.h 的 poly_unrolled_swapped_flag_address：从展开后索引区的起点
 *   （顶点参数缓冲的 index_buffer）往前数。图形 sysval 的开关为 1 时才有标志区，
 *   才去读（panvk_polygon_mode_swapped_flags）；图元号先夹到图元数以内（几何参数
 *   缓冲的 grid[0]，每实例的输入图元数）：光栅化段会为不属于任何图元的顶点号
 *   运行，那里由顶点号得到的图元号可以越界，不夹就读到标志区之外。 */
static void
line_strip_input_order(struct nir_builder *b,
                       const struct panvk_polygon_mode_gs_layout *layout,
                       nir_def *order[3])
{
   nir_def *prim = nir_load_primitive_id(b);
   nir_def *strip = nir_ieq_imm(b, nir_load_input_topology_poly(b),
                                MESA_PRIM_TRIANGLE_STRIP);
   nir_def *odd = nir_ine_imm(b, nir_iand_imm(b, prim, 1), 0);

   nir_def *has_flags = nir_ine_imm(
      b,
      nir_load_push_constant(b, 1, 32,
                             nir_imm_int(b, layout->swapped_flags_offset),
                             .base = layout->sysval_base),
      0);
   nir_def *no_flag = nir_imm_false(b);
   nir_def *flag;

   nir_push_if(b, has_flags);
   {
      nir_def *index_buffer = nir_load_global(
         b, 1, 64,
         nir_iadd_imm(b, nir_load_vertex_param_buffer_poly(b),
                      offsetof(struct poly_vertex_params, index_buffer)),
         .align_mul = 8);
      nir_def *prims = nir_load_global(
         b, 1, 32,
         nir_iadd_imm(b, nir_load_geometry_param_buffer_poly(b),
                      offsetof(struct poly_geometry_params, grid)),
         .align_mul = 4);
      nir_def *clamped = nir_umin(b, prim, nir_iadd_imm(b, prims, -1));

      /* 与 poly_unrolled_swapped_flag_address 同一个算式。 */
      nir_def *addr = nir_isub(b, nir_iadd_imm(b, index_buffer, -1),
                               nir_u2u64(b, clamped));

      flag = nir_ine_imm(b, nir_load_global(b, 1, 8, addr, .align_mul = 1), 0);
   }
   nir_pop_if(b, NULL);
   flag = nir_if_phi(b, flag, no_flag);

   nir_def *swapped = nir_ior(b, nir_iand(b, strip, odd), flag);
   nir_def *provoking_last = nir_ine_imm(b, nir_load_provoking_last(b), 0);

   for (unsigned k = 0; k < 3; k++) {
      nir_def *in = nir_bcsel(
         b, provoking_last,
         nir_imm_int(b, panvk_polygon_mode_odd_strip_vertex(k, true)),
         nir_imm_int(b, panvk_polygon_mode_odd_strip_vertex(k, false)));

      order[k] = nir_bcsel(b, swapped, in, nir_imm_int(b, k));
   }
}

/* 一个三角形的朝向与剔除结论：front 是按 frontFace 定的正面，culled 是按
 * cullMode 要剔除。多边形模式几何着色器与并进应用几何着色器的换法共用这一份。 */
struct triangle_facing {
   nir_def *front;
   nir_def *culled;
};

/* pos 是三个顶点的裁剪坐标，按绕向排（保持原三角形的绕向），vp 是本图元的视口
 * 参数。 */
static struct triangle_facing
triangle_facing(struct nir_builder *b,
                const struct panvk_polygon_mode_gs_layout *layout,
                nir_def *const pos[3], const struct viewport_params *vp)
{
   /* 朝向：屏幕有向面积小于 0 是屏幕上的逆时针。正面方向取
    * VK_FRONT_FACE_COUNTER_CLOCKWISE 时逆时针是正面，取 VK_FRONT_FACE_CLOCKWISE
    * 时反过来。 */
   nir_def *area = screen_area_sign(b, pos, vp);
   nir_def *front_ccw = nir_flt(b, area, nir_imm_float(b, 0.0f));

   nir_def *front_ccw_state = nir_load_push_constant(
      b, 1, 32, nir_imm_int(b, layout->front_ccw_offset),
      .base = layout->sysval_base);

   nir_def *front =
      nir_bcsel(b, nir_i2b(b, front_ccw_state), front_ccw, nir_inot(b, front_ccw));

   /* 剔除：VK_CULL_MODE_FRONT_BIT = 1、VK_CULL_MODE_BACK_BIT = 2，
    * FRONT_AND_BACK = 3。正面按 FRONT 位判、背面按 BACK 位判，四种剔除模式
    * （NONE、FRONT、BACK、FRONT_AND_BACK）都覆盖。 */
   nir_def *cull_mode = nir_load_push_constant(
      b, 1, 32, nir_imm_int(b, layout->cull_mode_offset),
      .base = layout->sysval_base);

   nir_def *culled = nir_ine_imm(
      b, nir_iand(b, cull_mode, nir_bcsel(b, front, nir_imm_int(b, 1),
                                          nir_imm_int(b, 2))),
      0);

   return (struct triangle_facing){.front = front, .culled = culled};
}

/* 深度偏移按原三角形算一次，三个顶点各加同一个偏移，结果写进 out_pos（与 pos
 * 同序）。偏移只取斜率的绝对值，与 pos 的次序无关。 */
static void
biased_positions(struct nir_builder *b,
                 const struct panvk_polygon_mode_gs_layout *layout,
                 nir_def *const pos[3], const struct viewport_params *vp,
                 nir_def *out_pos[3])
{
   nir_def *bias = depth_bias_offset(b, pos, vp, layout);
   nir_def *ndc_min = nir_load_push_constant(
      b, 1, 32, nir_imm_int(b, layout->depth_ndc_min_offset),
      .base = layout->sysval_base);

   for (unsigned i = 0; i < 3; i++)
      out_pos[i] = biased_position(b, pos[i], bias, vp, ndc_min);
}

/* 一个输出顶点上由换法决定的三项：加过深度偏移的位置；三角形的朝向（平面插值
 * 输出，片元着色器按本图元的取值读，同一图元的每个输出顶点写同一个值，正面
 * 1.0、背面 0.0）；点模式的点大小 1.0。 */
static void
store_polygon_mode_vertex(struct nir_builder *b, nir_def *pos, nir_def *front,
                          bool point_mode)
{
   nir_def *zero = nir_imm_int(b, 0);

   for (unsigned c = 0; c < 4; ++c) {
      nir_store_output(b, nir_channel(b, pos, c), zero,
                       .io_semantics.location = VARYING_SLOT_POS,
                       .src_type = nir_type_uint32, .component = c);
   }

   nir_store_output(b, nir_bcsel(b, front,
                                 nir_imm_float(b, PANVK_POLYGON_MODE_GS_FRONT),
                                 nir_imm_float(b, PANVK_POLYGON_MODE_GS_BACK)),
                    zero, .io_semantics.location = PANVK_POLYGON_MODE_GS_FACING_SLOT,
                    .src_type = nir_type_float32, .component = 0);

   if (point_mode) {
      nir_store_output(b, nir_imm_float(b, 1.0f), zero,
                       .io_semantics.location = VARYING_SLOT_PSIZ,
                       .src_type = nir_type_float32, .component = 0);
   }
}

/* 三个值里按运行时的 k（0～2）取一个。k 是常数时折叠后只剩一个。 */
static nir_def *
select3(struct nir_builder *b, nir_def *const v[3], nir_def *k)
{
   return nir_bcsel(b, nir_ieq_imm(b, k, 0), v[0],
                    nir_bcsel(b, nir_ieq_imm(b, k, 1), v[1], v[2]));
}

/* 带流输出时被剔除的三角形照样发出（流输出捕获剔除之前的三角形），位置的 w 写成
 * NaN，硬件不画它（与 poly 丢弃非光栅化流的顶点同一做法）。 */
static nir_def *
xfb_culled_position(struct nir_builder *b, nir_def *culled, nir_def *pos)
{
   return nir_bcsel(b, culled,
                    nir_vector_insert_imm(b, pos, nir_imm_float(b, NAN), 3),
                    pos);
}

/* 带流输出时另写的位置与点大小的原值槽（PANVK_POLYGON_MODE_XFB_SHADOW_POS 与
 * _PSIZ）：流输出捕获换法之前的位置与点大小。shadows 是 xfb_redirect_to_shadows 分出
 * 的原值槽，pos 与 psize 是这个输出顶点的原值（对应的槽不在 shadows 里时不读）。
 * 其余槽的原值由搬输出的地方一起写。 */
static void
store_xfb_shadows(struct nir_builder *b, uint64_t shadows, nir_def *pos,
                  nir_def *psize)
{
   nir_def *zero = nir_imm_int(b, 0);

   if (shadows & BITFIELD64_BIT(PANVK_POLYGON_MODE_XFB_SHADOW_POS)) {
      for (unsigned c = 0; c < 4; c++) {
         nir_store_output(b, nir_channel(b, pos, c), zero,
                          .io_semantics.location =
                             PANVK_POLYGON_MODE_XFB_SHADOW_POS,
                          .src_type = nir_type_float32, .component = c);
      }
   }

   if (shadows & BITFIELD64_BIT(PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ)) {
      nir_store_output(b, nir_channel(b, psize, 0), zero,
                       .io_semantics.location =
                          PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ,
                       .src_type = nir_type_float32, .component = 0);
   }
}

/* 按剔除距离判一个三角形（规则见 panvk_polygon_mode_tri_cull_distance_culled，
 * 这里是同一算式）。inside[v][s] 是第 v 个顶点第 s 个剔除插值量槽的 vec4 原始位
 * （32 位浮点 1.0 或 0.0，panvk_clip_cull.h），count 是剔除距离个数。某个剔除距离
 * 在三个顶点上都小于 0（插值量都为 0）时返回真。 */
static nir_def *
tri_cull_distance_culled(struct nir_builder *b, nir_def *const inside[3][2],
                         unsigned count)
{
   nir_def *culled = nir_imm_false(b);

   for (unsigned i = 0; i < count; i++) {
      nir_def *any_inside = nir_imm_false(b);

      for (unsigned v = 0; v < 3; v++) {
         any_inside = nir_ior(
            b, any_inside,
            nir_ine_imm(b, nir_channel(b, inside[v][i / 4], i % 4), 0));
      }

      culled = nir_ior(b, culled, nir_inot(b, any_inside));
   }

   return culled;
}

/* 剔除插值量槽 loc（PANVK_CULL_INSIDE_SLOT0 或 SLOT1）在输出顶点上写成 1.0（不
 * 剔除）：三角形已按剔除距离判过，换出的线与点不再按各自的端点判。comp_mask 是
 * 要写的分量。 */
static void
store_cull_inside_ones(struct nir_builder *b, nir_io_semantics sem,
                       unsigned offset, unsigned comp_mask)
{
   u_foreach_bit(c, comp_mask) {
      nir_store_output(b, nir_imm_float(b, 1.0f), nir_imm_int(b, offset),
                       .io_semantics = sem, .src_type = nir_type_float32,
                       .component = c);
   }
}

void
panvk_nir_polygon_mode_gs(struct nir_builder *b, const void *key_,
                          const struct panvk_polygon_mode_gs_layout *layout)
{
   nir_shader *s = b->shader;
   const struct panvk_polygon_mode_gs_key *key = key_;

   assert((key->prim == MESA_PRIM_TRIANGLES ||
           key->prim == MESA_PRIM_TRIANGLES_ADJACENCY) &&
          "填充模式只对三角形有意义");
   assert(key->clip_distance_array_size + key->cull_distance_array_size <= 8);

   const enum mesa_prim out =
      panvk_polygon_mode_gs_output_prim(key->point_mode, key->line_list);
   const unsigned vertices_out = panvk_polygon_mode_gs_vertices_out(out);

   /* POINT 模式不搬应用写的点大小：PanVK 报 polygonModePointSize = false，
    * 多边形模式的点大小固定 1.0，不取顶点段写的值。位置也不原样搬：它的 z 要加
    * 原三角形的深度偏移，在下面单独写。剔除插值量也不搬：按三角形判过剔除距离后
    * 写成 1.0（store_cull_inside_ones）。 */
   const uint64_t inside_slots = key->outputs & PANVK_CULL_INSIDE_BITS;
   const uint64_t moved =
      key->outputs &
      ~(VARYING_BIT_POS | (key->point_mode ? VARYING_BIT_PSIZ : 0) |
        inside_slots);

   s->info.stage = MESA_SHADER_GEOMETRY;
   s->info.gs.input_primitive = key->prim;
   s->info.gs.output_primitive = out;
   s->info.gs.vertices_in = mesa_vertices_per_prim(key->prim);
   s->info.gs.vertices_out = vertices_out;
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;
   s->info.clip_distance_array_size = key->clip_distance_array_size;
   s->info.cull_distance_array_size = key->cull_distance_array_size;
   /* 搬的输出位加上剔除插值量、位置与朝向输出；POINT 模式再加固定 1.0 的点大小。下面的
    * store_output 与这几个位一一对应（panvk_nir_lower_gs_io 末尾的 gather 还会按
    * 实际指令收一次）。 */
   s->info.outputs_written =
      moved | inside_slots | VARYING_BIT_POS | VARYING_BIT_FACE |
      (key->point_mode ? VARYING_BIT_PSIZ : 0);
   s->info.inputs_read = key->outputs;

   /* 顶点（或域）着色器带流输出：键里的流输出信息拷进着色器（同直通几何着色器），
    * 捕获位置、点模式下的点大小与其余搬的单槽输出的项改指原值槽
    * （xfb_redirect_to_shadows）。 */
   const bool xfb = key->xfb_info.output_count != 0;
   struct xfb_shadows sh = {0};

   if (xfb) {
      /* poly 按每条线带的前 3 个顶点认流输出的三角形，线段列表对不上。 */
      assert(!key->line_list);

      s->xfb_info = ralloc_memdup(s, &key->xfb_info,
                                  nir_xfb_info_size(key->xfb_info.output_count));
      s->info.has_transform_feedback_varyings = true;
      /* 键是 16 位 dword 步长，shader_info 的同一项是上游的 8 位：逐项写，放不下的
       * 步长夹到 255。真正的字节步长在 xfb_info 里，地址按它算。 */
      for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++)
         s->info.xfb_stride[i] = (uint8_t)MIN2(key->xfb_stride[i], 255u);

      xfb_redirect_to_shadows(s->xfb_info, moved, key->point_mode,
                              key->outputs & VARYING_BIT_PSIZ,
                              "internal polygon mode geometry shader",
                              key->point_mode ? " POINT mode" : " LINE mode",
                              &sh);
      s->info.outputs_written |= sh.written;
   }

   nir_def *zero = nir_imm_int(b, 0);

   nir_def *pos[3];

   /* 三角形的三个顶点；带邻接时是第 0、2、4 个输入顶点
    * （panvk_polygon_mode_corner_input）。 */
   for (unsigned i = 0; i < 3; i++) {
      pos[i] = nir_load_per_vertex_input(
         b, 4, 32,
         nir_imm_int(b, panvk_polygon_mode_corner_input(key->prim, i)), zero,
         .io_semantics.location = VARYING_SLOT_POS);
   }

   /* 视口号取第一个顶点的：顶点或域着色器没写视口号时在这个固定槽里补写 0
    * （panvk_nir_init_viewport_index），槽里总有值。 */
   nir_def *viewport = NULL;

   if (key->outputs & VARYING_BIT_VIEWPORT) {
      viewport = nir_load_per_vertex_input(
         b, 1, 32, nir_imm_int(b, 0), zero,
         .io_semantics.location = VARYING_SLOT_VIEWPORT);
   }

   const struct viewport_params vp = load_viewport_params(b, viewport, layout);
   const struct triangle_facing facing =
      triangle_facing(b, layout, pos, &vp);
   nir_def *front = facing.front;
   nir_def *culled = facing.culled;

   /* 剔除距离按原三角形判：三个顶点的剔除插值量（顶点或域着色器写的）。 */
   if (key->cull_distance_array_size > 0 && inside_slots != 0) {
      nir_def *inside[3][2];
      nir_def *zero4 = nir_imm_ivec4(b, 0, 0, 0, 0);

      for (unsigned v = 0; v < 3; v++) {
         for (unsigned s_i = 0; s_i < 2; s_i++) {
            const gl_varying_slot loc =
               s_i == 0 ? PANVK_CULL_INSIDE_SLOT0 : PANVK_CULL_INSIDE_SLOT1;

            inside[v][s_i] =
               (inside_slots & BITFIELD64_BIT(loc))
                  ? nir_load_per_vertex_input(
                       b, 4, 32,
                       nir_imm_int(b,
                                   panvk_polygon_mode_corner_input(key->prim, v)),
                       zero, .io_semantics.location = loc)
                  : zero4;
         }
      }

      culled = nir_ior(b, culled,
                       tri_cull_distance_culled(b, inside,
                                                key->cull_distance_array_size));
   }

   /* 没有流输出时被剔除的三角形不发出；带流输出时照样发出，位置 w 写 NaN
    * （xfb_culled_position）。 */
   if (!xfb)
      nir_push_if(b, nir_inot(b, culled));

   nir_def *out_pos[3];

   biased_positions(b, layout, pos, &vp, out_pos);

   /* 线模式下三个输出顶点的输入顶点号按应用的顶点序取，运行时才知道；点模式
    * 的点没有方向，按读到的顶点序输出。朝向、剔除与深度偏移在上面已按读到的
    * 顶点序（保持绕向）算完，这里只改输出的次序。
    *
    * 带流输出时按读到的顶点序输出：poly 按发出次序写流输出，读到的次序就是流输出
    * 的次序（三角形带的奇数号三角形 poly 已按规范的分解次序换过，与直通几何着色器
    * 捕获的次序相同）。线带方向在带的奇数号三角形上与应用顶点序相反，开发板实测
    * 两种顶点序画出的图像相同（见 line_strip_input_order）。 */
   nir_def *order[3];

   if (!xfb && panvk_polygon_mode_line_app_order(key->point_mode)) {
      line_strip_input_order(b, layout, order);
   } else {
      for (unsigned k = 0; k < 3; k++)
         order[k] = nir_imm_int(b, k);
   }

   /* 平直输出取原三角形 provoking 顶点的值（panvk_polygon_mode_flat_corner）：
    * provoking 顶点约定是动态状态，运行时取；哪些槽平直由绘制时的片元着色器定。
    * 被捕获而没分到原值槽的槽不按平直取值。 */
   const unsigned corner_scale = panvk_polygon_mode_corner_input(key->prim, 1);
   nir_def *flat_mask = nir_iand_imm(b, nir_load_flat_mask(b), ~sh.not_flat);
   nir_def *pv_vertex = nir_bcsel(
      b, nir_ine_imm(b, nir_load_provoking_last(b), 0),
      nir_imm_int(b, panvk_polygon_mode_corner_input(
                        key->prim, panvk_polygon_mode_flat_corner(true, true, 0))),
      nir_imm_int(b, panvk_polygon_mode_corner_input(
                        key->prim, panvk_polygon_mode_flat_corner(true, false, 0))));

   for (unsigned i = 0; i < vertices_out; ++i) {
      /* 线段列表按 v0 v1、v1 v2、v2 v0 输出三条线段；线带的第 4 个顶点回到第 1 个
       * 顶点。两种做法的三条边与方向相同。 */
      const unsigned k = panvk_polygon_mode_gs_output_corner(out, i);
      nir_def *vertex = order[k];

      move_outputs(b, moved, key, nir_imul_imm(b, vertex, corner_scale),
                   pv_vertex, flat_mask, xfb ? &sh : NULL);

      u_foreach_bit64(loc, inside_slots) {
         store_cull_inside_ones(
            b, (nir_io_semantics){.location = loc, .num_slots = 1}, 0, 0xf);
      }

      nir_def *vertex_pos = select3(b, out_pos, vertex);

      if (xfb) {
         vertex_pos = xfb_culled_position(b, culled, vertex_pos);
         store_xfb_shadows(
            b, sh.written, select3(b, pos, vertex),
            (sh.written & BITFIELD64_BIT(PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ))
               ? nir_load_per_vertex_input(
                    b, 1, 32, nir_imul_imm(b, vertex, corner_scale), zero,
                    .io_semantics.location = VARYING_SLOT_PSIZ)
               : NULL);
      }

      store_polygon_mode_vertex(b, vertex_pos, front, key->point_mode);

      nir_emit_vertex(b, 0);
   }

   if (!xfb)
      nir_pop_if(b, NULL);
}

/* ===================== 应用几何着色器的多边形模式变体 ===================== */

/* 换法记下的输出槽按"位置 + 常量偏移"编号，几何着色器的输出槽都在 64 以内
 * （16 位的槽此时已放宽成 32 位，见 panvk_nir_lower_gs_debug）。 */
#define APP_GS_MAX_SLOTS 64

/* 一个输出槽的写法：照这个槽第一条 store_output 的语义与偏移重新写出，
 * comp_mask 是各条写过的分量的并集，type[c] 是写第 c 个分量的那条 store_output 的
 * 源类型（同一个槽的不同分量可以来自类型不同的两个变量，各分量按自己的类型写回）。 */
struct app_gs_slot {
   nir_io_semantics sem;
   unsigned offset;
   nir_alu_type type[4];
   uint8_t comp_mask;
};

/* 条带里最近的三个顶点：0 前前一个、1 前一个、2 当前（还没发出的那一个）。 */
#define APP_GS_VERTICES 3

struct app_gs_state {
   const struct panvk_polygon_mode_app_gs_options *opts;
   enum mesa_prim out;

   uint64_t slots;
   struct app_gs_slot slot[APP_GS_MAX_SLOTS];
   nir_variable *vars[APP_GS_VERTICES][APP_GS_MAX_SLOTS];

   /* 当前条带已发出的顶点数（换法之前的计数）。 */
   nir_variable *count;

   /* 几何着色器带流输出：被剔除的三角形照样发出、顶点按流输出的次序发出；
    * sh 是原值槽的分配（xfb_redirect_to_shadows）。 */
   bool xfb;
   struct xfb_shadows sh;

   struct util_dynarray instrs;
};

static enum panvk_polygon_mode_app_gs_lower
app_gs_refuse(struct panvk_polygon_mode_app_gs_refusal *refusal,
              enum panvk_polygon_mode_app_gs_lower reason, unsigned slot,
              unsigned value)
{
   *refusal = (struct panvk_polygon_mode_app_gs_refusal){
      .reason = reason,
      .slot = slot,
      .value = value,
   };
   return reason;
}

/* 收集要改写的指令，同时核对换法能不能并进去（条件见
 * panvk_nir_lower_gs_polygon_mode 的声明）。 */
static enum panvk_polygon_mode_app_gs_lower
app_gs_collect(nir_function_impl *impl, struct app_gs_state *st,
               struct panvk_polygon_mode_app_gs_refusal *refusal)
{
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         switch (intr->intrinsic) {
         case nir_intrinsic_store_output: {
            const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

            if (!nir_src_is_const(intr->src[1])) {
               return app_gs_refuse(refusal,
                                    PANVK_PM_APP_GS_LOWER_INDIRECT_OFFSET,
                                    sem.location, 0);
            }

            const unsigned offset = nir_src_as_uint(intr->src[1]);
            const unsigned loc = sem.location + offset;

            if (nir_src_bit_size(intr->src[0]) != 32) {
               return app_gs_refuse(refusal, PANVK_PM_APP_GS_LOWER_BIT_SIZE,
                                    loc, nir_src_bit_size(intr->src[0]));
            }

            if (loc >= APP_GS_MAX_SLOTS) {
               return app_gs_refuse(refusal, PANVK_PM_APP_GS_LOWER_SLOT_RANGE,
                                    loc, loc);
            }

            if (!(st->slots & BITFIELD64_BIT(loc))) {
               st->slots |= BITFIELD64_BIT(loc);
               st->slot[loc] = (struct app_gs_slot){
                  .sem = sem,
                  .offset = offset,
               };
            }

            const unsigned mask = nir_intrinsic_write_mask(intr)
                                  << nir_intrinsic_component(intr);

            st->slot[loc].comp_mask |= mask;
            u_foreach_bit(c, mask & 0xf)
               st->slot[loc].type[c] = nir_intrinsic_src_type(intr);
            break;
         }

         case nir_intrinsic_emit_vertex:
         case nir_intrinsic_end_primitive:
            if (nir_intrinsic_stream_id(intr) != 0) {
               return app_gs_refuse(refusal, PANVK_PM_APP_GS_LOWER_STREAM, 0,
                                    nir_intrinsic_stream_id(intr));
            }
            break;

         default:
            continue;
         }

         util_dynarray_append_typed(&st->instrs, nir_intrinsic_instr *, intr);
      }
   }

   if (!(st->slots & VARYING_BIT_POS))
      return app_gs_refuse(refusal, PANVK_PM_APP_GS_LOWER_NO_POSITION,
                           VARYING_SLOT_POS, 0);

   return PANVK_PM_APP_GS_LOWER_OK;
}

/* 应用的一条 store_output 改成写"当前顶点"的那组变量。 */
static void
app_gs_rewrite_store(nir_builder *b, struct app_gs_state *st,
                     nir_intrinsic_instr *intr)
{
   b->cursor = nir_before_instr(&intr->instr);

   const unsigned loc = nir_intrinsic_io_semantics(intr).location +
                        nir_src_as_uint(intr->src[1]);
   const unsigned component = nir_intrinsic_component(intr);
   const unsigned mask = nir_intrinsic_write_mask(intr);
   nir_variable *var = st->vars[APP_GS_VERTICES - 1][loc];
   nir_def *src = intr->src[0].ssa;
   nir_def *v = nir_load_var(b, var);

   for (unsigned c = 0; c < src->num_components; c++) {
      if (mask & BITFIELD_BIT(c))
         v = nir_vector_insert_imm(b, v, nir_channel(b, src, c), component + c);
   }

   nir_store_var(b, var, v, 0xf);
   nir_instr_remove(&intr->instr);
}

/* 条带里第 k 个顶点（k 是运行时的值：0 前前一个、1 前一个、2 当前）记下的第
 * loc 槽。k 是常数时折叠后只剩一个变量的读取。 */
static nir_def *
app_gs_load_vertex(nir_builder *b, const struct app_gs_state *st, unsigned loc,
                   nir_def *k)
{
   nir_def *v0 = nir_load_var(b, st->vars[0][loc]);
   nir_def *v1 = nir_load_var(b, st->vars[1][loc]);
   nir_def *v2 = nir_load_var(b, st->vars[2][loc]);

   return nir_bcsel(b, nir_ieq_imm(b, k, 0), v0,
                    nir_bcsel(b, nir_ieq_imm(b, k, 1), v1, v2));
}

/* 把第 k 个顶点（0 前前一个、1 前一个、2 当前）记下的输出写到输出顶点上。位置
 * 与朝向由 store_polygon_mode_vertex 写；点模式不搬应用写的点大小（PanVK 报
 * polygonModePointSize = false，多边形模式的点大小固定 1.0）。剔除插值量已按
 * 三角形判过，写成 1.0（store_cull_inside_ones）。flat_mask（片元着色器的平直输入
 * 槽）里置位的槽取原三角形 provoking 顶点 pv 的值（panvk_polygon_mode_flat_corner），
 * 被捕获而没分到原值槽的槽除外；分到原值槽的槽另把第 k 个顶点自己的值写进原值槽。 */
static void
app_gs_copy_vertex(nir_builder *b, const struct app_gs_state *st, nir_def *k,
                   nir_def *pv, nir_def *flat_mask)
{
   const uint64_t skip = VARYING_BIT_POS | VARYING_BIT_FACE |
                         PANVK_POLYGON_MODE_XFB_SHADOW_BITS |
                         (st->opts->point_mode ? VARYING_BIT_PSIZ : 0);

   u_foreach_bit64(loc, st->slots & ~skip) {
      const struct app_gs_slot *slot = &st->slot[loc];

      if (PANVK_CULL_INSIDE_BITS & BITFIELD64_BIT(loc)) {
         store_cull_inside_ones(b, slot->sem, slot->offset, slot->comp_mask);
         continue;
      }

      nir_def *flat = nir_ine_imm(
         b,
         nir_iand_imm(b, flat_mask,
                      BITFIELD64_BIT(loc) & ~st->sh.not_flat),
         0);
      nir_def *v = app_gs_load_vertex(b, st, loc, nir_bcsel(b, flat, pv, k));

      u_foreach_bit(c, slot->comp_mask) {
         nir_store_output(b, nir_channel(b, v, c),
                          nir_imm_int(b, slot->offset),
                          .io_semantics = slot->sem, .src_type = slot->type[c],
                          .component = c);
      }

      const unsigned shadow = st->sh.of[loc];

      if (shadow == 0)
         continue;

      nir_def *own = app_gs_load_vertex(b, st, loc, k);

      u_foreach_bit(c, slot->comp_mask) {
         nir_store_output(b, nir_channel(b, own, c), nir_imm_int(b, 0),
                          .io_semantics.location = shadow,
                          .src_type = slot->type[c], .component = c);
      }
   }
}

/* 带流输出时另写的原值槽：取第 k 个顶点记下的原位置与原点大小。 */
static void
app_gs_store_xfb_shadows(nir_builder *b, const struct app_gs_state *st,
                         nir_def *k)
{
   const bool pos = st->sh.written &
                    BITFIELD64_BIT(PANVK_POLYGON_MODE_XFB_SHADOW_POS);
   const bool psize = st->sh.written &
                      BITFIELD64_BIT(PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ);

   store_xfb_shadows(
      b, st->sh.written,
      pos ? app_gs_load_vertex(b, st, VARYING_SLOT_POS, k) : NULL,
      psize ? app_gs_load_vertex(b, st, VARYING_SLOT_PSIZ, k) : NULL);
}

/* 应用的一次 emit_vertex：攒够三个顶点时换出这个三角形，再把三个顶点的记录
 * 往前挪一格。 */
static void
app_gs_rewrite_emit(nir_builder *b, struct app_gs_state *st,
                    nir_intrinsic_instr *intr)
{
   const struct panvk_polygon_mode_gs_layout *layout = st->opts->layout;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *n = nir_load_var(b, st->count);

   nir_push_if(b, nir_uge_imm(b, n, 2));
   {
      /* 条带里第 n - 2 个三角形，奇偶与 n 相同。 */
      nir_def *odd = nir_ine_imm(b, nir_iand_imm(b, n, 1), 0);
      nir_def *pos[APP_GS_VERTICES], *winding[APP_GS_VERTICES];

      for (unsigned k = 0; k < APP_GS_VERTICES; k++)
         pos[k] = nir_load_var(b, st->vars[k][VARYING_SLOT_POS]);

      for (unsigned k = 0; k < APP_GS_VERTICES; k++) {
         const unsigned even_k = panvk_polygon_mode_strip_winding_vertex(0, k);
         const unsigned odd_k = panvk_polygon_mode_strip_winding_vertex(1, k);

         winding[k] = even_k == odd_k
                         ? pos[even_k]
                         : nir_bcsel(b, odd, pos[odd_k], pos[even_k]);
      }

      /* 视口号取 provoking 顶点的：条带三角形的 provoking 顶点取第一个时是
       * 前前一个，取最后一个时是当前。多视口没打开时没有这个槽。 */
      nir_def *viewport = NULL;

      if (st->slots & VARYING_BIT_VIEWPORT) {
         nir_def *first =
            nir_channel(b, nir_load_var(b, st->vars[0][VARYING_SLOT_VIEWPORT]), 0);
         nir_def *last =
            nir_channel(b, nir_load_var(b, st->vars[2][VARYING_SLOT_VIEWPORT]), 0);

         viewport = nir_bcsel(b, nir_i2b(b, nir_load_provoking_last(b)), last,
                              first);
      }

      const struct viewport_params vp = load_viewport_params(b, viewport, layout);
      const struct triangle_facing facing =
         triangle_facing(b, layout, winding, &vp);
      nir_def *culled = facing.culled;

      /* 剔除距离按三角形判：三个顶点记下的剔除插值量（几何着色器写剔除距离时
       * panvk_nir_lower_vs_cull_distances 另写的那两个槽）。 */
      const uint64_t inside_slots = st->slots & PANVK_CULL_INSIDE_BITS;

      if (st->opts->cull_distance_array_size > 0 && inside_slots != 0) {
         nir_def *inside[APP_GS_VERTICES][2];
         nir_def *zero4 = nir_imm_ivec4(b, 0, 0, 0, 0);

         for (unsigned k = 0; k < APP_GS_VERTICES; k++) {
            for (unsigned i = 0; i < 2; i++) {
               const unsigned loc = PANVK_CULL_INSIDE_SLOT0 + i;

               inside[k][i] = (inside_slots & BITFIELD64_BIT(loc))
                                 ? nir_load_var(b, st->vars[k][loc])
                                 : zero4;
            }
         }

         culled = nir_ior(
            b, culled,
            tri_cull_distance_culled(b, inside,
                                     st->opts->cull_distance_array_size));
      }

      /* 平直输出取原三角形 provoking 顶点的值：条带三角形的 provoking 顶点取第一个
       * 时是前前一个，取最后一个时是当前（panvk_polygon_mode_flat_corner）。 */
      nir_def *provoking_last = nir_ine_imm(b, nir_load_provoking_last(b), 0);
      nir_def *pv = nir_bcsel(
         b, provoking_last,
         nir_imm_int(b, panvk_polygon_mode_flat_corner(true, true, 0)),
         nir_imm_int(b, panvk_polygon_mode_flat_corner(true, false, 0)));
      nir_def *flat_mask = nir_load_flat_mask(b);

      /* 没有流输出时被剔除的三角形不发出。带流输出时照样发出，poly 按发出的条带
       * 记账与写，位置 w 写成 NaN（xfb_culled_position）。 */
      if (!st->xfb)
         nir_push_if(b, nir_inot(b, culled));
      {
         nir_def *out_pos[APP_GS_VERTICES];

         biased_positions(b, layout, pos, &vp, out_pos);

         /* 没有流输出时按应用的顶点序输出：线带 v0 v1 v2 v0、线段列表 v0 v1 |
          * v1 v2 | v2 v0、点 v0 v1 v2，与多边形模式几何着色器把带的奇数号三角形
          * 换回应用顶点序之后的输出相同。带流输出时三个顶点按流输出的次序
          * （panvk_polygon_mode_xfb_strip_vertex），线带的第 4 个顶点回到第 1 个。
          * 每个三角形单独结束一条条带，下一个三角形不接上来。 */
         const unsigned vertices = panvk_polygon_mode_gs_vertices_out(st->out);

         for (unsigned i = 0; i < vertices; i++) {
            const unsigned c = panvk_polygon_mode_gs_output_corner(st->out, i);
            nir_def *k = nir_imm_int(b, c);

            if (st->xfb) {
               nir_def *odd_k = nir_bcsel(
                  b, provoking_last,
                  nir_imm_int(b, panvk_polygon_mode_xfb_strip_vertex(true, true, c)),
                  nir_imm_int(b,
                              panvk_polygon_mode_xfb_strip_vertex(true, false, c)));

               k = nir_bcsel(
                  b, odd, odd_k,
                  nir_imm_int(b, panvk_polygon_mode_xfb_strip_vertex(false, false, c)));
            }

            app_gs_copy_vertex(b, st, k, pv, flat_mask);

            nir_def *vertex_pos = select3(b, out_pos, k);

            if (st->xfb) {
               vertex_pos = xfb_culled_position(b, culled, vertex_pos);
               app_gs_store_xfb_shadows(b, st, k);
            }

            store_polygon_mode_vertex(b, vertex_pos, facing.front,
                                      st->opts->point_mode);
            nir_emit_vertex(b, 0);
         }

         if (st->out != MESA_PRIM_POINTS)
            nir_end_primitive(b, 0);
      }
      if (!st->xfb)
         nir_pop_if(b, NULL);
   }
   nir_pop_if(b, NULL);

   u_foreach_bit64(loc, st->slots) {
      for (unsigned k = 0; k + 1 < APP_GS_VERTICES; k++) {
         nir_store_var(b, st->vars[k][loc],
                       nir_load_var(b, st->vars[k + 1][loc]), 0xf);
      }
   }

   nir_store_var(b, st->count, nir_iadd_imm(b, n, 1), 0x1);
   nir_instr_remove(&intr->instr);
}

enum panvk_polygon_mode_app_gs_lower
panvk_nir_lower_gs_polygon_mode(
   struct nir_shader *gs, const struct panvk_polygon_mode_app_gs_options *opts,
   struct panvk_polygon_mode_app_gs_refusal *refusal)
{
   assert(gs->info.stage == MESA_SHADER_GEOMETRY);
   assert(gs->info.gs.output_primitive == MESA_PRIM_TRIANGLE_STRIP);

   struct panvk_polygon_mode_app_gs_refusal unused;

   if (refusal == NULL)
      refusal = &unused;

   nir_function_impl *impl = nir_shader_get_entrypoint(gs);
   struct app_gs_state *st = calloc(1, sizeof(*st));

   if (st == NULL)
      return app_gs_refuse(refusal, PANVK_PM_APP_GS_LOWER_NO_MEMORY, 0, 0);

   st->opts = opts;
   st->out = panvk_polygon_mode_gs_output_prim(opts->point_mode, opts->line_list);
   st->xfb = gs->xfb_info != NULL;
   util_dynarray_init(&st->instrs, NULL);

   /* poly 按每条线带的前 3 个顶点认流输出的三角形，线段列表对不上。 */
   assert(!(st->xfb && opts->line_list));

   const enum panvk_polygon_mode_app_gs_lower collected =
      app_gs_collect(impl, st, refusal);

   if (collected != PANVK_PM_APP_GS_LOWER_OK) {
      util_dynarray_fini(&st->instrs);
      free(st);
      return collected;
   }

   nir_builder b = nir_builder_at(nir_before_impl(impl));
   const struct glsl_type *vec4 = glsl_vector_type(GLSL_TYPE_UINT, 4);

   u_foreach_bit64(loc, st->slots) {
      for (unsigned k = 0; k < APP_GS_VERTICES; k++)
         st->vars[k][loc] = nir_local_variable_create(impl, vec4, NULL);
   }

   st->count = nir_local_variable_create(impl, glsl_uint_type(), NULL);
   nir_store_var(&b, st->count, nir_imm_int(&b, 0), 0x1);

   /* 带流输出时把流输出信息里被捕获的位置、点模式下的点大小与其余逐顶点搬的槽改指
    * 原值槽，换法另写原值（app_gs_store_xfb_shadows 与 app_gs_copy_vertex）。朝向与
    * 剔除插值量由换法自己写，不是应用的输出，不分原值槽。 */
   if (st->xfb) {
      char object[96];

      snprintf(object, sizeof(object), "geometry shader '%s'",
               gs->info.name != NULL ? gs->info.name : "unnamed");
      xfb_redirect_to_shadows(
         gs->xfb_info,
         st->slots & ~(VARYING_BIT_FACE | PANVK_POLYGON_MODE_XFB_SHADOW_BITS |
                       PANVK_CULL_INSIDE_BITS),
         opts->point_mode, st->slots & VARYING_BIT_PSIZ, object,
         opts->point_mode ? " POINT variant" : " LINE variant", &st->sh);
   }

   /* 先收集、后改写：改写会插入控制流、拆开基本块，不能边遍历边改。 */
   util_dynarray_foreach(&st->instrs, nir_intrinsic_instr *, it) {
      nir_intrinsic_instr *intr = *it;

      switch (intr->intrinsic) {
      case nir_intrinsic_store_output:
         app_gs_rewrite_store(&b, st, intr);
         break;
      case nir_intrinsic_emit_vertex:
         app_gs_rewrite_emit(&b, st, intr);
         break;
      default:
         /* end_primitive：结束当前条带，下一个顶点从新条带的第 0 个算起。 */
         b.cursor = nir_before_instr(&intr->instr);
         nir_store_var(&b, st->count, nir_imm_int(&b, 0), 0x1);
         nir_instr_remove(&intr->instr);
         break;
      }
   }

   gs->info.gs.output_primitive = st->out;
   gs->info.gs.vertices_out =
      panvk_polygon_mode_app_gs_vertices_out(gs->info.gs.vertices_out, st->out);
   gs->info.outputs_written |=
      VARYING_BIT_POS | VARYING_BIT_FACE |
      (opts->point_mode ? VARYING_BIT_PSIZ : 0) | st->sh.written;

   util_dynarray_fini(&st->instrs);
   free(st);

   nir_progress(true, impl, nir_metadata_none);
   *refusal = (struct panvk_polygon_mode_app_gs_refusal){0};
   return PANVK_PM_APP_GS_LOWER_OK;
}

uint64_t
panvk_fs_flat_input_slots(const struct nir_shader *fs)
{
   uint64_t slots = 0;

   nir_foreach_shader_in_variable(var, (nir_shader *)fs) {
      if (var->data.interpolation != INTERP_MODE_FLAT || var->data.location < 0)
         continue;

      const unsigned n = glsl_count_attribute_slots(var->type, false);

      for (unsigned i = 0; i < n; i++) {
         const unsigned loc = var->data.location + i;

         if (loc < 64)
            slots |= BITFIELD64_BIT(loc);
      }
   }

   return slots;
}

/* ===================== 选路的诊断行 ===================== */

unsigned
panvk_polygon_mode_diag_slot(const struct panvk_polygon_mode_diag *diag)
{
   unsigned topology;

   switch (diag->topology) {
   case MESA_PRIM_TRIANGLES:
      topology = 0;
      break;
   case MESA_PRIM_TRIANGLE_STRIP:
      topology = 1;
      break;
   case MESA_PRIM_TRIANGLE_FAN:
      topology = 2;
      break;
   default:
      topology = 3;
      break;
   }

   STATIC_ASSERT(PANVK_POLYGON_MODE_DIAG_SLOTS == 64);

   return topology | (diag->point_mode ? 4 : 0) |
          (diag->provoking_last ? 8 : 0) | (diag->from_tes ? 16 : 0) |
          (diag->primitive_restart ? 32 : 0);
}

/* 输入拓扑在日志里的名字。三角形类以外的写成编号，放在调用方给的 other 里。 */
static const char *
topology_name(enum mesa_prim topology, char *other, size_t other_size)
{
   switch (topology) {
   case MESA_PRIM_TRIANGLES:
      return "TRIANGLE_LIST";
   case MESA_PRIM_TRIANGLE_STRIP:
      return "TRIANGLE_STRIP";
   case MESA_PRIM_TRIANGLE_FAN:
      return "TRIANGLE_FAN";
   default:
      snprintf(other, other_size, "mesa_prim %u", (unsigned)topology);
      return other;
   }
}

int
panvk_polygon_mode_positions_format(char *buf, size_t size, unsigned serial,
                                    enum mesa_prim topology, unsigned primitive,
                                    const uint32_t *slots, unsigned vertices)
{
   char other[32];
   int len = snprintf(buf, size,
                      "panvk: polygon mode positions #%u: topology %s, "
                      "primitive %u, rast output xyzw:",
                      serial, topology_name(topology, other, sizeof(other)),
                      primitive);

   for (unsigned v = 0; v < vertices && len >= 0; v++) {
      const uint32_t *s = slots + v * PANVK_POLYGON_MODE_TRACE_SLOT_WORDS;
      const size_t used = MIN2((size_t)len, size);
      int n;

      if (s[4] == PANVK_POLYGON_MODE_TRACE_MAGIC) {
         n = snprintf(buf + used, size - used, "%s %08x %08x %08x %08x",
                      v ? " |" : "", s[0], s[1], s[2], s[3]);
      } else {
         n = snprintf(buf + used, size - used, "%s not shaded", v ? " |" : "");
      }

      len = n < 0 ? n : len + n;
   }

   return len;
}

enum panvk_polygon_mode_variant
panvk_polygon_mode_variant_pick(bool indices, bool shift_last, bool keep_last,
                                bool keep_set, bool far_edge, bool last_first)
{
   if (indices)
      return PANVK_POLYGON_MODE_VARIANT_INDICES;
   if (shift_last)
      return PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST;
   if (keep_last)
      return PANVK_POLYGON_MODE_VARIANT_KEEP_LAST;
   if (keep_set)
      return PANVK_POLYGON_MODE_VARIANT_KEEP_SET;
   if (far_edge)
      return PANVK_POLYGON_MODE_VARIANT_FAR_EDGE;
   if (last_first)
      return PANVK_POLYGON_MODE_VARIANT_LAST_FIRST;

   return PANVK_POLYGON_MODE_VARIANT_NONE;
}

const char *
panvk_polygon_mode_variant_name(enum panvk_polygon_mode_variant variant)
{
   switch (variant) {
   case PANVK_POLYGON_MODE_VARIANT_KEEP_LAST:
      return "keep_last";
   case PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST:
      return "shift_last";
   case PANVK_POLYGON_MODE_VARIANT_KEEP_SET:
      return "keep";
   case PANVK_POLYGON_MODE_VARIANT_LAST_FIRST:
      return "last_first";
   case PANVK_POLYGON_MODE_VARIANT_FAR_EDGE:
      return "far_edge";
   case PANVK_POLYGON_MODE_VARIANT_INDICES:
      return "indices";
   default:
      return "none";
   }
}

const char *
panvk_polygon_mode_keep_parse(const char *text, uint32_t *mask)
{
   *mask = 0;

   if (text == NULL)
      return PANVK_POLYGON_MODE_KEEP_ENV " is not set";

   uint32_t m = 0;
   const char *p = text;

   while (*p != '\0') {
      if (*p == ',' || *p == ' ') {
         p++;
         continue;
      }
      if (*p < '0' || *p > '9')
         return PANVK_POLYGON_MODE_KEEP_ENV " has a character other than "
                                            "digits, commas and spaces";

      unsigned v = 0;
      while (*p >= '0' && *p <= '9') {
         v = v * 10 + (unsigned)(*p - '0');
         if (v > 31)
            return PANVK_POLYGON_MODE_KEEP_ENV " names a primitive above 31";
         p++;
      }
      m |= BITFIELD_BIT(v);
   }

   if (m == 0)
      return PANVK_POLYGON_MODE_KEEP_ENV " names no primitive";

   *mask = m;
   return NULL;
}

const char *
panvk_polygon_mode_variant_reject(enum panvk_polygon_mode_variant variant,
                                  enum mesa_prim output_prim,
                                  uint32_t keep_mask, uint32_t instance_count,
                                  uint32_t primitives, uint32_t max_indices,
                                  bool dynamic_indexed)
{
   if (variant == PANVK_POLYGON_MODE_VARIANT_NONE)
      return NULL;

   /* 点模式没有线带的顶点号与重启值，变体是给线框对照用的。 */
   if (output_prim == MESA_PRIM_POINTS)
      return "polygonMode is POINT, the variants only apply to LINE";
   /* SHIFT_LAST 按线带的"图元号 × 4 + 第几个顶点"改写索引，线段列表的步长与
    * 顶点数不同。 */
   if (variant == PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST &&
       output_prim != MESA_PRIM_LINE_STRIP)
      return "shift_last only applies to the line strip (the default; "
             "PANVK_DEBUG=polygon_mode_line_list is set)";
   if (!dynamic_indexed)
      return "the rast segment does not read 32-bit indices written by the "
             "main geometry segment";
   /* 只改实例 0 的索引；别的实例的图元仍在，结果不能当"只剩这些图元"读。 */
   if (instance_count != 1)
      return "instance count is not 1";
   if (primitives == 0)
      return "no input primitive";
   if (max_indices < panvk_polygon_mode_gs_vertices_out(output_prim))
      return "fewer index slots per primitive than output vertices";
   if ((uint64_t)primitives * max_indices > PANVK_POLYGON_MODE_VARIANT_MAX_WORDS)
      return "more than 96 index words";
   if (variant == PANVK_POLYGON_MODE_VARIANT_KEEP_SET) {
      if (keep_mask == 0)
         return "the keep set is empty (" PANVK_POLYGON_MODE_KEEP_ENV
                " is not set or not valid)";
      /* 保留集合里有这次绘制没有的图元时，读者会以为它被画了。 */
      if (primitives < 32 && (keep_mask >> primitives) != 0)
         return "the keep set names a primitive the draw does not have";
   }
   if (panvk_polygon_mode_variant_copies(variant) && primitives < 2)
      return "fewer than 2 input primitives, the order cannot change";

   return NULL;
}

bool
panvk_polygon_mode_variant_index(enum panvk_polygon_mode_variant variant,
                                 uint32_t keep_mask, uint32_t primitives,
                                 uint32_t max_indices, uint32_t word,
                                 uint32_t *value)
{
   if (variant == PANVK_POLYGON_MODE_VARIANT_NONE ||
       panvk_polygon_mode_variant_copies(variant) || max_indices == 0 ||
       word >= primitives * max_indices)
      return false;

   const uint32_t prim = word / max_indices;
   const uint32_t slot = word % max_indices;

   if (variant == PANVK_POLYGON_MODE_VARIANT_KEEP_SET) {
      if (prim < 32 && (keep_mask & BITFIELD_BIT(prim)))
         return false;

      *value = 0xffffffffu;
      return true;
   }

   if (prim + 1 != primitives) {
      *value = 0xffffffffu;
      return true;
   }

   if (variant == PANVK_POLYGON_MODE_VARIANT_KEEP_LAST)
      return false;

   /* 主几何段给线带写的索引是"图元号 × 4 + 第几个顶点"（实例 0），其后是重启值。 */
   const unsigned stride =
      panvk_polygon_mode_gs_vertex_stride(MESA_PRIM_LINE_STRIP);

   *value = slot < stride ? prim * stride + slot + PANVK_POLYGON_MODE_VARIANT_SHIFT
                          : 0xffffffffu;
   return true;
}

bool
panvk_polygon_mode_variant_copies(enum panvk_polygon_mode_variant variant)
{
   return variant == PANVK_POLYGON_MODE_VARIANT_LAST_FIRST ||
          variant == PANVK_POLYGON_MODE_VARIANT_FAR_EDGE;
}

/* LAST_FIRST 与 FAR_EDGE 的次序：改写后第 q 个图元取原有的第几个图元。 */
static uint32_t
last_first_source_prim(uint32_t primitives, uint32_t q)
{
   return q == 0 ? primitives - 1 : q - 1;
}

bool
panvk_polygon_mode_variant_copy_source(enum panvk_polygon_mode_variant variant,
                                       uint32_t primitives,
                                       uint32_t max_indices, uint32_t word,
                                       uint32_t *src)
{
   if (!panvk_polygon_mode_variant_copies(variant) || max_indices == 0 ||
       primitives < 2 || word >= primitives * max_indices)
      return false;

   const uint32_t q = word / max_indices;
   const uint32_t slot = word % max_indices;

   *src = last_first_source_prim(primitives, q) * max_indices + slot;
   return true;
}

int32_t
panvk_polygon_mode_variant_vertex_offset(enum panvk_polygon_mode_variant variant)
{
   return variant == PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST
             ? -(int32_t)PANVK_POLYGON_MODE_VARIANT_SHIFT
             : 0;
}

/* snprintf 追加到 buf 的已用长度 len 之后；空间不够时只累计长度。 */
#define DESCRIBE_APPEND(...)                                                   \
   do {                                                                        \
      const int n_ = snprintf(buf + MIN2((size_t)len, size),                   \
                              size > (size_t)len ? size - len : 0,             \
                              __VA_ARGS__);                                    \
      if (n_ > 0)                                                              \
         len += n_;                                                            \
   } while (0)

int
panvk_polygon_mode_variant_describe(char *buf, size_t size,
                                    enum panvk_polygon_mode_variant variant,
                                    uint32_t keep_mask, uint32_t primitives)
{
   int len = 0;

   DESCRIBE_APPEND("%s", panvk_polygon_mode_variant_name(variant));

   if (variant == PANVK_POLYGON_MODE_VARIANT_KEEP_SET) {
      bool first = true;

      DESCRIBE_APPEND(" (primitives");
      u_foreach_bit(p, keep_mask) {
         DESCRIBE_APPEND("%s%u", first ? " " : ",", p);
         first = false;
      }
      DESCRIBE_APPEND(" of %u)", primitives);
   } else if (panvk_polygon_mode_variant_copies(variant) && primitives >= 2) {
      DESCRIBE_APPEND(" (%s", variant == PANVK_POLYGON_MODE_VARIANT_FAR_EDGE
                                 ? "culling off, primitive order"
                                 : "primitive order");
      for (uint32_t q = 0; q < primitives && q < 32; q++)
         DESCRIBE_APPEND(" %u", last_first_source_prim(primitives, q));
      DESCRIBE_APPEND(")");
   }

   return len;
}

int
panvk_polygon_mode_indices_describe(char *buf, size_t size,
                                    const uint32_t *values, uint32_t count,
                                    uint32_t slots)
{
   int len = 0;

   DESCRIBE_APPEND("indices (%u slots:", slots);
   for (uint32_t w = 0; w < slots; w++)
      DESCRIBE_APPEND(" %08x", w < count ? values[w] : 0xffffffffu);
   DESCRIBE_APPEND(")");

   return len;
}

#undef DESCRIBE_APPEND

static int
hex_digit(char c)
{
   if (c >= '0' && c <= '9')
      return c - '0';
   if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
   if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
   return -1;
}

const char *
panvk_polygon_mode_indices_parse(const char *text, uint32_t *values,
                                 uint32_t max, uint32_t *count)
{
   *count = 0;

   if (text == NULL)
      return PANVK_POLYGON_MODE_INDICES_ENV " is not set";

   uint32_t n = 0;
   const char *p = text;

   while (*p != '\0') {
      if (*p == ',' || *p == ' ') {
         p++;
         continue;
      }
      if (hex_digit(*p) < 0)
         return PANVK_POLYGON_MODE_INDICES_ENV " has a character other than "
                                               "hex digits, commas and spaces";
      if (n == max)
         return PANVK_POLYGON_MODE_INDICES_ENV " has more than 96 values";

      uint32_t v = 0;
      unsigned digits = 0;

      while (hex_digit(*p) >= 0) {
         if (++digits > 8)
            return PANVK_POLYGON_MODE_INDICES_ENV " has a value with more "
                                                  "than 8 hex digits";
         v = (v << 4) | (uint32_t)hex_digit(*p);
         p++;
      }
      values[n++] = v;
   }

   if (n == 0)
      return PANVK_POLYGON_MODE_INDICES_ENV " has no value";

   *count = n;
   return NULL;
}

const char *
panvk_polygon_mode_indices_reject(const uint32_t *values, uint32_t count,
                                  enum mesa_prim output_prim,
                                  uint32_t primitives, uint32_t max_indices)
{
   if (count > primitives * max_indices)
      return PANVK_POLYGON_MODE_INDICES_ENV " has more values than the draw "
                                            "has index slots";

   /* 超出实例 0 顶点号的值会让光栅化段去算不存在的顶点。 */
   const uint32_t ids =
      primitives * panvk_polygon_mode_gs_vertex_stride(output_prim);

   for (uint32_t i = 0; i < count; i++) {
      if (values[i] != 0xffffffffu && values[i] >= ids)
         return PANVK_POLYGON_MODE_INDICES_ENV " names a vertex id the rast "
                                               "segment does not have";
   }

   return NULL;
}

bool
panvk_polygon_mode_variant_word(
   const struct panvk_polygon_mode_variant_args *args, uint32_t word,
   uint32_t *value)
{
   if (args->variant == PANVK_POLYGON_MODE_VARIANT_INDICES) {
      if (args->max_indices == 0 ||
          word >= args->primitives * args->max_indices)
         return false;

      *value = word < args->index_count ? args->indices[word] : 0xffffffffu;
      return true;
   }

   if (panvk_polygon_mode_variant_copies(args->variant))
      return panvk_polygon_mode_variant_copy_source(
         args->variant, args->primitives, args->max_indices, word, value);

   return panvk_polygon_mode_variant_index(args->variant, args->keep_mask,
                                           args->primitives, args->max_indices,
                                           word, value);
}

uint32_t
panvk_polygon_mode_variant_group(
   const struct panvk_polygon_mode_variant_args *args, uint32_t base,
   uint32_t values[PANVK_POLYGON_MODE_VARIANT_GROUP])
{
   uint32_t mask = 0;

   for (uint32_t j = 0; j < PANVK_POLYGON_MODE_VARIANT_GROUP; j++) {
      if (panvk_polygon_mode_variant_word(args, base + j, &values[j]))
         mask |= BITFIELD_BIT(j);
   }

   return mask;
}

unsigned
panvk_polygon_mode_store_runs(uint32_t mask,
                              struct panvk_polygon_mode_store_run *runs,
                              unsigned max_runs)
{
   unsigned n = 0;

   while (mask != 0 && n < max_runs) {
      const unsigned first = ffs(mask) - 1;
      unsigned count = 0;

      while (first + count < 32 && (mask & BITFIELD_BIT(first + count)))
         count++;

      runs[n++] = (struct panvk_polygon_mode_store_run){
         .first = (uint8_t)first,
         .count = (uint8_t)count,
      };
      mask &= ~BITFIELD_RANGE(first, count);
   }

   return n;
}

uint32_t
panvk_polygon_mode_split_count(bool point_mode, bool dynamic_indexed,
                               bool gpu_counts, bool multi_tiler_desc,
                               uint32_t rast_instance_count,
                               uint32_t rast_index_count, uint32_t max_indices,
                               const char **why)
{
   *why = NULL;

   if (point_mode)
      *why = "polygonMode is POINT, the split only applies to LINE";
   else if (!dynamic_indexed)
      *why = "the rast segment does not read 32-bit indices written by the "
             "main geometry segment";
   else if (gpu_counts)
      *why = "the index count is only known on the GPU (indirect draw or "
             "primitive restart)";
   else if (multi_tiler_desc)
      *why = "the draw loops over more than one tiler descriptor (layered "
             "rendering or a secondary command buffer)";
   else if (rast_instance_count != 1)
      *why = "the rast segment instance count is not 1";
   else if (max_indices == 0 || rast_index_count == 0 ||
            rast_index_count % max_indices != 0)
      *why = "the index count is not a multiple of the index slots per "
             "primitive";

   return *why ? 0 : rast_index_count / max_indices;
}

unsigned
panvk_polygon_mode_fifo_find(const uint32_t *words, unsigned count, float x,
                             float y, float tolerance, bool exact,
                             unsigned *hits, unsigned max_hits)
{
   unsigned found = 0;

   for (unsigned i = 0; i + 1 < count; i++) {
      bool match;

      if (exact) {
         match = words[i] == fui(x) && words[i + 1] == fui(y);
      } else {
         const float fx = uif(words[i]);
         const float fy = uif(words[i + 1]);

         match = isfinite(fx) && isfinite(fy) && fabsf(fx - x) < tolerance &&
                 fabsf(fy - y) < tolerance;
      }

      if (!match)
         continue;

      if (found < max_hits)
         hits[found] = i;
      found++;
   }

   return found;
}

int
panvk_polygon_mode_diag_format(char *buf, size_t size,
                               const struct panvk_polygon_mode_diag *diag)
{
   char other[32];
   const char *topology =
      topology_name(diag->topology, other, sizeof(other));

   /* 线带的顶点序一项：线模式写带的奇数号三角形换回，以及"换过没有"取自哪里；
    * 点模式写不适用。 */
   const char *order;

   if (!panvk_polygon_mode_line_app_order(diag->point_mode))
      order = "n/a (points keep the order the shader reads)";
   else if (diag->primitive_restart)
      order = "yes (non-indexed draws: topology and primitive id; indexed "
              "triangle strips: unroll swap flags)";
   else
      order = "yes (topology and primitive id)";

   return snprintf(
      buf, size,
      "panvk: polygon mode route: internal polygon mode GS bound, input from "
      "the %s shader, topology %s (class triangles), polygonMode %s, provoking "
      "vertex %s, primitive restart %s, odd strip triangles emitted in "
      "application vertex order: %s",
      diag->from_tes ? "tess eval" : "vertex", topology,
      diag->point_mode ? "POINT" : "LINE",
      diag->provoking_last ? "last" : "first",
      diag->primitive_restart ? "on" : "off", order);
}

/* ===================== 片元阶段：gl_FrontFacing 的朝向开关 ===================== */

/* 朝向开关 sysval 的读取（32 位），offset 是它在图形 sysval 里的字节偏移。 */
static nir_def *
load_facing_switch(nir_builder *b,
                   const struct panvk_fs_polygon_facing_layout *layout)
{
   return nir_load_push_constant(b, 1, 32, nir_imm_int(b, layout->facing_offset),
                                 .base = layout->sysval_base);
}

bool
panvk_nir_lower_fs_polygon_facing(
   nir_shader *nir, const struct panvk_fs_polygon_facing_layout *layout)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT)
      return false;

   /* 只在用了 gl_FrontFacing 的程序里加判断：没有的程序返回"没有改动"，一条
    * 指令不加，二进制不变。Vulkan 的 OpIsFrontFace 生成 1 位布尔，其它
    * 位宽的取法不动（Vulkan 出不来，留着原样最稳）。 */
   bool used = false;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_load_front_face &&
                intr->def.bit_size == 1)
               used = true;
         }
      }
   }

   if (!used)
      return false;

   /* 朝向槽的输入：VARYING_SLOT_FACE，平插（同一图元的每个输出顶点写同一个值）。
    * Vulkan 的片元阶段声明不了这个槽，正常是新建；已有同槽输入时按原样用。
    * 缓冲里是 32 位的 1.0f / 0.0f，按位不变；平插的读取按 uint 走（同裁剪与剔除
    * 距离槽的收集规则），两个位图案都不是 0 / 是 0，按整数比零判即可。 */
   nir_variable *face = NULL;

   nir_foreach_variable_with_modes(var, nir, nir_var_shader_in) {
      if (var->data.location == PANVK_POLYGON_MODE_GS_FACING_SLOT)
         face = var;
   }

   if (face == NULL) {
      face = nir_variable_create(nir, nir_var_shader_in, glsl_uint_type(),
                                 "gl_FrontFacing.panvk");
      face->data.location = PANVK_POLYGON_MODE_GS_FACING_SLOT;
      face->data.interpolation = INTERP_MODE_FLAT;
   }

   nir->info.inputs_read |= VARYING_BIT_FACE;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);

   b.cursor = nir_before_block(nir_start_block(impl));

   nir_def *sel = load_facing_switch(&b, layout);
   nir_def *face_val = nir_load_var(&b, face);
   nir_def *poly_facing = nir_ine(&b, face_val, nir_imm_int(&b, 0));
   nir_def *switch_on = nir_ine(&b, sel, nir_imm_int(&b, 0));

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block_safe(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_load_front_face ||
                intr->def.bit_size != 1)
               continue;

            nir_builder b2 = nir_builder_create(impl);

            b2.cursor = nir_before_instr(&intr->instr);
            /* 硬件朝向在这里另读一次：旧值在本条之后，bcsel 的 else 边不能再
             * 引用它，否则改写时往回走找不到旧定义、走出块头（开发板 nir.c
             * 的断言，Godot 与 CTS 读 gl_FrontFacing 的片元着色器触发），而且
             * bcsel 自己的旧值来源会被改写成它自己。 */
            nir_def *hw_facing = nir_load_front_face(&b2, 1);
            nir_def *replacement =
               nir_bcsel(&b2, switch_on, poly_facing, hw_facing);

            nir_def_rewrite_uses(&intr->def, replacement);
         }
      }
   }

   /* 开关为 0 的绘制读硬件的 PRIMITIVE_FLAGS；为 1 的读朝向槽。两者都比照原来
    * 的取法少不了一次分支，后端自己处理。 */
   nir_progress(true, nir_shader_get_entrypoint(nir), nir_metadata_none);

   return true;
}
