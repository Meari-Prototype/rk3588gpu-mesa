/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 层级 2 平铺资源的着色器降级（模块文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）。做法、
 * 足迹算法、保守性与限度写在 d3d12_nir_lower_tiled.h 的文件头。
 *
 * 本文件分两部分：足迹算法的 CPU 版纯函数（单测直接调用），与在 NIR 上逐步对应的
 * 构造。两边用同一组常量（头文件），每一步的次序与判定相同，改一边必须同改另一边。
 *
 * 降级先扫一遍：没有 is_sparse 读、带状态码的两种内在函数与 min_lod 时直接回假，
 * 不建 builder、不改元数据，NIR 与输入逐字节相同。有时先把要改的指令收进数组再逐条
 * 改：状态的计算带分支与循环，插在指令之前会拆开所在的块，边遍历边改会走丢指令。
 *
 * 文档：D12-TILE-TIER2
 */

#include "d3d12_nir_lower_tiled.h"

#include "compiler/nir/nir.h"
/* nir_builder.h 有一处缩进告警（上游代码），只关掉这一条，与
 * panvk_d3d12_gfx_shader.c 相同。 */
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#endif
#include "compiler/nir/nir_builder.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif
#include "compiler/nir/nir_builtin_builder.h"
#include "util/u_dynarray.h"

#include "d3d12_bind_layout.h"
#include "d3d12_tile_residency.h"

#include <math.h>

/* ---- CPU 版：足迹的纯函数 ------------------------------------------------ */

static int64_t
tiled_min64(int64_t a, int64_t b)
{
   return a < b ? a : b;
}

static int64_t
tiled_max64(int64_t a, int64_t b)
{
   return a > b ? a : b;
}

static float
tiled_clampf(float v, float lo, float hi)
{
   return v < lo ? lo : (v > hi ? hi : v);
}

void
d3d12_tiled_axis_footprint(float x, float span, int32_t off_lo, int32_t off_hi,
                           enum d3d12_tiled_filter filter, bool sampled,
                           uint32_t size, uint32_t tile,
                           struct d3d12_tiled_axis *out)
{
   const float limit = D3D12_TILED_COORD_LIMIT;
   const int64_t n = size != 0u ? (int64_t)size : 1;
   const int64_t t = tile != 0u ? (int64_t)tile : 1;
   const float xc = tiled_clampf(x, -limit, limit);
   int64_t a, b, ma, mb, wa = 0, wb = 0;
   bool has_wrap = false;

   /* 第 1 步：可能访问的纹素区间 [a, b]。 */
   switch (filter) {
   case D3D12_TILED_FILTER_POINT:
      a = b = (int64_t)floorf(xc);
      break;
   case D3D12_TILED_FILTER_GATHER:
      a = (int64_t)floorf(xc - 0.5f);
      b = a + 1;
      break;
   case D3D12_TILED_FILTER_LINEAR:
   default: {
      const float tc = xc - 0.5f;
      if (span > 0.0f) {
         a = (int64_t)floorf(tiled_clampf(tc - span, -limit, limit));
         b = (int64_t)floorf(tiled_clampf(tc + span, -limit, limit)) + 1;
      } else {
         const float ft = floorf(tc);
         a = (int64_t)ft;
         /* 小数部分恰为 0 时第二个纹素的权重为 0，不计。 */
         b = tc == ft ? a : a + 1;
      }
      break;
   }
   }
   a += off_lo;
   b += off_hi;

   out->known = true;
   if (!sampled) {
      /* ld 与 UAV 读越界时不访问内存，无法对应到块。 */
      if (a < 0 || b > n - 1)
         out->known = false;
      ma = a;
      mb = b;
   } else {
      /* 第 2 步：越出一个周期以内时按 clamp、mirror 并进主区间，wrap 另记一段。 */
      if (a < -n || b > 2 * n - 1)
         out->known = false;
      ma = tiled_max64(tiled_min64(a, n - 1), 0);
      mb = tiled_max64(tiled_min64(b, n - 1), 0);
      if (a < 0) {
         ma = tiled_min64(ma, tiled_max64(-b - 1, 0));
         mb = tiled_max64(mb, -a - 1);
      }
      if (b > n - 1) {
         ma = tiled_min64(ma, 2 * n - 1 - b);
         mb = tiled_max64(mb, 2 * n - 1 - tiled_max64(a, n));
      }
      if (a < 0) {
         wa = a + n;
         wb = tiled_min64(b, -1) + n;
         has_wrap = true;
      }
      if (b > n - 1) {
         const int64_t ra = tiled_max64(a, n) - n;
         const int64_t rb = b - n;
         wa = has_wrap ? tiled_min64(wa, ra) : ra;
         wb = has_wrap ? tiled_max64(wb, rb) : rb;
         has_wrap = true;
      }
   }

   /* 第 3 步：区间换成块。主区间至多两块，wrap 那一段只许一块。 */
   ma = tiled_max64(tiled_min64(ma, n - 1), 0);
   mb = tiled_max64(tiled_min64(mb, n - 1), 0);
   wa = tiled_max64(tiled_min64(wa, n - 1), 0);
   wb = tiled_max64(tiled_min64(wb, n - 1), 0);
   out->tile[0] = (uint32_t)(ma / t);
   out->tile[1] = (uint32_t)(mb / t);
   if (out->tile[1] - out->tile[0] > 1u)
      out->known = false;
   if (has_wrap && wa / t != wb / t)
      out->known = false;
   out->tile[2] = has_wrap ? (uint32_t)(wa / t) : out->tile[0];
}

bool
d3d12_tiled_footprint_2d(float x, float y, float span_x, float span_y,
                         enum d3d12_tiled_filter filter, bool sampled,
                         uint32_t width, uint32_t height, uint32_t tile_width,
                         uint32_t tile_height, uint32_t tiles[9][2],
                         uint32_t *count)
{
   struct d3d12_tiled_axis ax, ay;

   *count = 0;
   d3d12_tiled_axis_footprint(x, span_x, 0, 0, filter, sampled, width,
                              tile_width, &ax);
   d3d12_tiled_axis_footprint(y, span_y, 0, 0, filter, sampled, height,
                              tile_height, &ay);
   if (!ax.known || !ay.known)
      return false;

   for (unsigned i = 0; i < 3; i++) {
      for (unsigned j = 0; j < 3; j++) {
         const uint32_t tx = ax.tile[i];
         const uint32_t ty = ay.tile[j];
         unsigned k;

         for (k = 0; k < *count; k++) {
            if (tiles[k][0] == tx && tiles[k][1] == ty)
               break;
         }
         if (k < *count)
            continue;
         /* 按 (x, y) 升序插入。 */
         for (k = *count; k > 0; k--) {
            if (tiles[k - 1][0] < tx ||
                (tiles[k - 1][0] == tx && tiles[k - 1][1] < ty))
               break;
            tiles[k][0] = tiles[k - 1][0];
            tiles[k][1] = tiles[k - 1][1];
         }
         tiles[k][0] = tx;
         tiles[k][1] = ty;
         (*count)++;
      }
   }
   return true;
}

float
d3d12_tiled_clamp_bias(float min_lod, float lod, float bias)
{
   const float gap = min_lod - (lod + bias);

   return bias + (gap > 0.0f ? gap : 0.0f);
}

void
d3d12_tiled_implicit_levels(float level, float lod, float bias, uint32_t last,
                            uint32_t *lo, uint32_t *hi)
{
   const float yb = lod + bias;
   const float lower = bias < 0.0f ? fminf(level, yb) : level;
   const float upper = bias > 0.0f ? fmaxf(level, yb) : level;
   const float lo_f =
      floorf(tiled_clampf(lower - D3D12_TILED_LOD_MARGIN, 0.0f, (float)last));
   const float hi_f =
      ceilf(tiled_clampf(upper + D3D12_TILED_LOD_MARGIN, 0.0f, (float)last));

   *lo = (uint32_t)lo_f;
   *hi = (uint32_t)hi_f;
}

bool
d3d12_tiled_typed_buffer_tiles(uint64_t aux, uint32_t e, uint32_t count,
                               uint32_t index,
                               uint32_t tiles[2 * D3D12_TILED_TYPED_ELEMENT_KINDS])
{
   if (index < e || index - e >= count)
      return false;

   /* 与 NIR 版同一拆法：32 位运算，下标 i = ih × 65536 + il，
    * 块号 = 起点块号 + ih × s + (余数 + il × s + 字节在元素内的偏移) / 65536；与
    * d3d12_tile_residency_buffer_aux_tile_at 的 64 位算式相等（单测逐例核对）。 */
   const uint32_t i = index - e;
   const uint32_t ih = i >> 16;
   const uint32_t il = i & 0xffffu;
   const uint32_t rem = d3d12_tile_residency_buffer_aux_remainder(aux);
   const uint32_t tile = d3d12_tile_residency_buffer_aux_tile(aux);
   for (unsigned k = 0; k < D3D12_TILED_TYPED_ELEMENT_KINDS; k++) {
      const uint32_t s = d3d12_tiled_typed_element_bytes[k];

      tiles[2 * k] = tile + ih * s + ((rem + il * s) >> 16);
      tiles[2 * k + 1] = tile + ih * s + ((rem + il * s + s - 1u) >> 16);
   }
   return true;
}

/* ---- NIR 构造 ------------------------------------------------------------ */

struct tiled_ctx {
   nir_address_format ssbo_format;
   bool need_txd_clamp;
};

/* 一个坐标轴的足迹（d3d12_tiled_axis_footprint 的 NIR 版）。known 是 1 位布尔，
 * 三个块号是 32 位。 */
struct tiled_axis_def {
   nir_def *known;
   nir_def *tile[3];
};

/* 辅助数组里堆下标 heap_index 的第 unit 对 32 位字（unit 以 8 字节为单位）。照
 * spirv_to_nir 对 SSBO 块的写法：vulkan_resource_index → load_vulkan_descriptor →
 * 转成 uvec2 数组的指针，再按下标取一项，PanVK 的描述符降低与显式 IO 降低按原样
 * 处理。 */
static nir_def *
tiled_load_aux(nir_builder *b, const struct tiled_ctx *ctx, nir_def *heap_index,
               unsigned unit)
{
   const unsigned comps = nir_address_format_num_components(ctx->ssbo_format);
   const unsigned bits = nir_address_format_bit_size(ctx->ssbo_format);
   nir_def *ridx = nir_vulkan_resource_index(
      b, comps, bits, nir_imm_int(b, 0),
      .desc_set = D3D12_DXIL_BINDING_AUX_SET,
      .binding = D3D12_DXIL_BINDING_AUX_BINDING,
      .desc_type = D3D12_TILED_AUX_DESC_TYPE);
   nir_def *desc = nir_load_vulkan_descriptor(
      b, comps, bits, ridx, .desc_type = D3D12_TILED_AUX_DESC_TYPE);
   const struct glsl_type *array =
      glsl_array_type(glsl_uvec2_type(), 0, D3D12_DXIL_BINDING_AUX_UNIT_BYTES);
   nir_deref_instr *base =
      nir_build_deref_cast(b, desc, nir_var_mem_ssbo, array, 0);
   base->cast.align_mul = D3D12_DXIL_BINDING_AUX_UNIT_BYTES;
   base->cast.align_offset = 0;

   nir_def *elem =
      nir_iadd_imm(b,
                   nir_imul_imm(b, heap_index,
                                D3D12_DXIL_BINDING_AUX_LAYOUT_STRIDE),
                   unit);
   nir_deref_instr *item =
      nir_build_deref_array(b, base, nir_u2uN(b, elem, base->def.bit_size));
   return nir_load_deref_with_access(b, item, ACCESS_NON_WRITEABLE);
}

/* 驻留表里偏移 off（字节，4 字节对齐）处的 32 位字。 */
static nir_def *
tiled_load_u32(nir_builder *b, nir_def *table, nir_def *off)
{
   return nir_load_global(b, 1, 32, nir_iadd(b, table, nir_u2u64(b, off)),
                          .align_mul = 4, .access = ACCESS_NON_WRITEABLE);
}

/* 驻留表里偏移 off 处的一个字节（读它所在的 32 位字再移位）。表按 64 KiB 取整
 * 分配，字所在的 4 字节不会越出分配。 */
static nir_def *
tiled_load_byte(nir_builder *b, nir_def *table, nir_def *off)
{
   nir_def *word = tiled_load_u32(b, table, nir_iand_imm(b, off, ~3u));
   nir_def *shift = nir_ishl_imm(b, nir_iand_imm(b, off, 3u), 3);
   return nir_iand_imm(b, nir_ushr(b, word, shift), 0xffu);
}

/* 描述符是第 0 套 0 号绑定（堆）的一个数组元素时回它的堆下标（32 位），否则回空。 */
static nir_def *
tiled_heap_index(nir_builder *b, nir_def *deref_def)
{
   nir_deref_instr *deref = nir_def_as_deref_or_null(deref_def);

   if (deref == NULL || deref->deref_type != nir_deref_type_array)
      return NULL;
   nir_deref_instr *parent = nir_deref_instr_parent(deref);
   if (parent == NULL || parent->deref_type != nir_deref_type_var)
      return NULL;
   const nir_variable *var = parent->var;
   if (var->data.descriptor_set != D3D12_BIND_SET_CBV_SRV_UAV ||
       var->data.binding != 0)
      return NULL;
   return nir_u2u32(b, deref->arr.index.ssa);
}

/* d3d12_tiled_axis_footprint 的 NIR 版。x 是纹素空间的坐标（32 位浮点），span 为空
 * 表示不带各向异性，off_lo 与 off_hi 为空表示没有偏移；size 与 tile 是 32 位无符号
 * 整数。 */
static struct tiled_axis_def
tiled_build_axis(nir_builder *b, nir_def *x, nir_def *span, nir_def *off_lo,
                 nir_def *off_hi, enum d3d12_tiled_filter filter, bool sampled,
                 nir_def *size, nir_def *tile)
{
   const float limit = D3D12_TILED_COORD_LIMIT;
   nir_def *n = nir_umax(b, size, nir_imm_int(b, 1));
   nir_def *t = nir_umax(b, tile, nir_imm_int(b, 1));
   nir_def *n1 = nir_iadd_imm(b, n, -1);
   nir_def *xc = nir_fclamp(b, x, nir_imm_float(b, -limit), nir_imm_float(b, limit));
   nir_def *a, *bb;

   switch (filter) {
   case D3D12_TILED_FILTER_POINT:
      a = bb = nir_f2i32(b, nir_ffloor(b, xc));
      break;
   case D3D12_TILED_FILTER_GATHER:
      a = nir_f2i32(b, nir_ffloor(b, nir_fadd_imm(b, xc, -0.5)));
      bb = nir_iadd_imm(b, a, 1);
      break;
   case D3D12_TILED_FILTER_LINEAR:
   default: {
      nir_def *tc = nir_fadd_imm(b, xc, -0.5);
      nir_def *ft = nir_ffloor(b, tc);
      nir_def *a0 = nir_f2i32(b, ft);
      a = a0;
      bb = nir_bcsel(b, nir_feq(b, tc, ft), a0, nir_iadd_imm(b, a0, 1));
      if (span != NULL) {
         nir_def *lo_f = nir_fclamp(b, nir_fsub(b, tc, span),
                                    nir_imm_float(b, -limit),
                                    nir_imm_float(b, limit));
         nir_def *hi_f = nir_fclamp(b, nir_fadd(b, tc, span),
                                    nir_imm_float(b, -limit),
                                    nir_imm_float(b, limit));
         nir_def *use = nir_flt(b, nir_imm_float(b, 0.0f), span);
         a = nir_bcsel(b, use, nir_f2i32(b, nir_ffloor(b, lo_f)), a);
         bb = nir_bcsel(b, use,
                        nir_iadd_imm(b, nir_f2i32(b, nir_ffloor(b, hi_f)), 1),
                        bb);
      }
      break;
   }
   }
   if (off_lo != NULL)
      a = nir_iadd(b, a, off_lo);
   if (off_hi != NULL)
      bb = nir_iadd(b, bb, off_hi);

   nir_def *zero = nir_imm_int(b, 0);
   nir_def *known;
   nir_def *ma, *mb, *wa, *wb, *has_wrap;

   if (!sampled) {
      known = nir_iand(b, nir_ige(b, a, zero), nir_ige(b, n1, bb));
      ma = a;
      mb = bb;
      wa = wb = a;
      has_wrap = nir_imm_false(b);
   } else {
      nir_def *two_n1 = nir_iadd_imm(b, nir_ishl_imm(b, n, 1), -1);
      known = nir_iand(b, nir_ige(b, a, nir_ineg(b, n)), nir_ige(b, two_n1, bb));
      ma = nir_imax(b, nir_imin(b, a, n1), zero);
      mb = nir_imax(b, nir_imin(b, bb, n1), zero);

      nir_def *left = nir_ilt(b, a, zero);
      nir_def *ml_lo = nir_imax(b, nir_iadd_imm(b, nir_ineg(b, bb), -1), zero);
      nir_def *ml_hi = nir_iadd_imm(b, nir_ineg(b, a), -1);
      ma = nir_bcsel(b, left, nir_imin(b, ma, ml_lo), ma);
      mb = nir_bcsel(b, left, nir_imax(b, mb, ml_hi), mb);

      nir_def *right = nir_ilt(b, n1, bb);
      nir_def *mr_lo = nir_isub(b, two_n1, bb);
      nir_def *mr_hi = nir_isub(b, two_n1, nir_imax(b, a, n));
      ma = nir_bcsel(b, right, nir_imin(b, ma, mr_lo), ma);
      mb = nir_bcsel(b, right, nir_imax(b, mb, mr_hi), mb);

      nir_def *wl_a = nir_iadd(b, a, n);
      nir_def *wl_b = nir_iadd(b, nir_imin(b, bb, nir_imm_int(b, -1)), n);
      nir_def *wr_a = nir_isub(b, nir_imax(b, a, n), n);
      nir_def *wr_b = nir_isub(b, bb, n);
      nir_def *both = nir_iand(b, left, right);
      wa = nir_bcsel(b, left, wl_a, wr_a);
      wb = nir_bcsel(b, left, wl_b, wr_b);
      wa = nir_bcsel(b, both, nir_imin(b, wl_a, wr_a), wa);
      wb = nir_bcsel(b, both, nir_imax(b, wl_b, wr_b), wb);
      has_wrap = nir_ior(b, left, right);
   }

   ma = nir_imax(b, nir_imin(b, ma, n1), zero);
   mb = nir_imax(b, nir_imin(b, mb, n1), zero);
   wa = nir_imax(b, nir_imin(b, wa, n1), zero);
   wb = nir_imax(b, nir_imin(b, wb, n1), zero);

   struct tiled_axis_def out;
   nir_def *tm0 = nir_udiv(b, ma, t);
   nir_def *tm1 = nir_udiv(b, mb, t);
   nir_def *tw0 = nir_udiv(b, wa, t);
   nir_def *tw1 = nir_udiv(b, wb, t);
   known = nir_iand(b, known, nir_uge(b, nir_imm_int(b, 1), nir_isub(b, tm1, tm0)));
   known = nir_iand(b, known,
                    nir_ior(b, nir_inot(b, has_wrap), nir_ieq(b, tw0, tw1)));
   out.known = known;
   out.tile[0] = tm0;
   out.tile[1] = tm1;
   out.tile[2] = nir_bcsel(b, has_wrap, tw0, tm0);
   return out;
}

/* 一次二维纹理访问的描述（状态计算的输入）。 */
struct tiled_tex_access {
   enum d3d12_tiled_filter filter;
   bool sampled;
   /* coord 是归一化的 vec2（normalized 为真）或整数 ivec2。 */
   bool normalized;
   nir_def *coord;
   /* 视图内的切片号（32 位整数）与它是否合法；不是数组时为 0 与真。 */
   nir_def *layer;
   nir_def *layer_ok;
   /* 视图首级的宽与高（ivec2）。 */
   nir_def *size0;
   /* 各向异性的半跨度（归一化坐标，vec2，不含余量），为空表示不带各向异性。 */
   nir_def *span;
   /* 纹素偏移的最小与最大值（ivec2），为空表示没有偏移。 */
   nir_def *off_lo;
   nir_def *off_hi;
   /* 视图内的级的范围 [lo, hi]（32 位整数，按无符号比较）。 */
   nir_def *lo;
   nir_def *hi;
   /* 视图的末级（32 位整数）。hi 大于它时（例如 ld 的 lod 为负或不小于视图级数）
    * 状态为 0。 */
   nir_def *last;
};

/* 二维纹理的状态（32 位，0 或 1）：按 aux（辅助 0～7 字节的 uvec2）定位驻留表，
 * 逐级查足迹。调用方已判过表地址不为 0。 */
static nir_def *
tiled_build_tex_levels(nir_builder *b, nir_def *aux,
                       const struct tiled_tex_access *acc)
{
   nir_def *lo32 = nir_channel(b, aux, 0);
   nir_def *hi32 = nir_channel(b, aux, 1);
   nir_def *table = nir_pack_64_2x32_split(
      b, nir_iand_imm(b, lo32, (uint32_t)D3D12_TILE_RESIDENCY_AUX_ADDRESS_MASK),
      hi32);
   nir_def *base_mip =
      nir_iand_imm(b, nir_ushr_imm(b, lo32, D3D12_TILE_RESIDENCY_AUX_MIP_SHIFT),
                   D3D12_TILE_RESIDENCY_AUX_MIP_MASK);
   nir_def *base_layer =
      nir_iand_imm(b, nir_ushr_imm(b, lo32, D3D12_TILE_RESIDENCY_AUX_SLICE_SHIFT),
                   D3D12_TILE_RESIDENCY_AUX_SLICE_MASK);

   nir_def *header_bytes = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_HEADER_BYTES));
   nir_def *tile_w = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_TILE_WIDTH));
   nir_def *tile_h = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_TILE_HEIGHT));
   nir_def *standard = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_STANDARD_MIPS));
   nir_def *packed = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_PACKED_MIPS));
   nir_def *array_size = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_ARRAY_SIZE));
   nir_def *slice_bytes = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_SLICE_BYTES));

   nir_def *slice = nir_iadd(b, base_layer, acc->layer);
   nir_def *slice_ok = nir_iand(b, acc->layer_ok, nir_ult(b, slice, array_size));
   nir_def *slice_base =
      nir_iadd(b, header_bytes,
               nir_imul(b, nir_bcsel(b, slice_ok, slice, nir_imm_int(b, 0)),
                        slice_bytes));
   nir_def *packed_off =
      nir_iadd_imm(b, nir_iadd(b, slice_base, slice_bytes), -1);

   /* 级数的上界：视图至多 D3D12_TILE_RESIDENCY_MAX_MIPS 级，循环至多这么多次。 */
   nir_def *hi = nir_umin(b, acc->hi, nir_imm_int(b, D3D12_TILE_RESIDENCY_MAX_MIPS - 1));
   /* 状态的初值是逐级查表的与运算的起点 1，级的范围为空时循环一次也不执行。范围
    * 为空（lo 大于截断后的 hi）或越出视图（hi 大于视图末级）时没有可查的级，访问
    * 不落在任何块上，按"未映射"：初值与这两个比较取与。 */
   nir_def *range_ok = nir_iand(b, nir_uge(b, hi, acc->lo),
                                nir_uge(b, acc->last, acc->hi));

   nir_variable *ok_var = nir_local_variable_create(
      b->impl, glsl_uint_type(), "d3d12_tiled_ok");
   nir_variable *lvl_var = nir_local_variable_create(
      b->impl, glsl_uint_type(), "d3d12_tiled_level");
   nir_store_var(b, ok_var, nir_b2i32(b, nir_iand(b, slice_ok, range_ok)), 0x1);
   nir_store_var(b, lvl_var, acc->lo, 0x1);

   nir_loop *loop = nir_push_loop(b);
   {
      nir_def *level = nir_load_var(b, lvl_var);
      nir_break_if(b, nir_ult(b, hi, level));

      nir_def *mip = nir_iadd(b, base_mip, level);
      nir_def *nx = nir_umax(b, nir_ushr(b, nir_channel(b, acc->size0, 0), level),
                             nir_imm_int(b, 1));
      nir_def *ny = nir_umax(b, nir_ushr(b, nir_channel(b, acc->size0, 1), level),
                             nir_imm_int(b, 1));
      nir_def *x, *y;
      if (acc->normalized) {
         x = nir_fmul(b, nir_channel(b, acc->coord, 0), nir_u2f32(b, nx));
         y = nir_fmul(b, nir_channel(b, acc->coord, 1), nir_u2f32(b, ny));
      } else {
         /* 整数坐标取纹素中心，点采样的 floor 回到它本身。 */
         x = nir_fadd_imm(b, nir_i2f32(b, nir_channel(b, acc->coord, 0)), 0.5);
         y = nir_fadd_imm(b, nir_i2f32(b, nir_channel(b, acc->coord, 1)), 0.5);
      }
      nir_def *span_x = NULL, *span_y = NULL;
      if (acc->span != NULL) {
         span_x = nir_fadd_imm(
            b, nir_fmul(b, nir_channel(b, acc->span, 0), nir_u2f32(b, nx)),
            D3D12_TILED_ANISO_MARGIN);
         span_y = nir_fadd_imm(
            b, nir_fmul(b, nir_channel(b, acc->span, 1), nir_u2f32(b, ny)),
            D3D12_TILED_ANISO_MARGIN);
      }
      nir_def *off_lo_x = acc->off_lo ? nir_channel(b, acc->off_lo, 0) : NULL;
      nir_def *off_lo_y = acc->off_lo ? nir_channel(b, acc->off_lo, 1) : NULL;
      nir_def *off_hi_x = acc->off_hi ? nir_channel(b, acc->off_hi, 0) : NULL;
      nir_def *off_hi_y = acc->off_hi ? nir_channel(b, acc->off_hi, 1) : NULL;
      struct tiled_axis_def ax =
         tiled_build_axis(b, x, span_x, off_lo_x, off_hi_x, acc->filter,
                          acc->sampled, nx, tile_w);
      struct tiled_axis_def ay =
         tiled_build_axis(b, y, span_y, off_lo_y, off_hi_y, acc->filter,
                          acc->sampled, ny, tile_h);

      /* 标准级读本级那一项；打包级的项不读（下标钳在表头之内）。 */
      nir_def *is_packed = nir_uge(b, mip, standard);
      nir_def *packed_ok =
         nir_iand(b, nir_ine_imm(b, packed, 0),
                  nir_ult(b, mip, nir_iadd(b, standard, packed)));
      nir_def *entry = nir_iadd_imm(
         b,
         nir_imul_imm(b, nir_umin(b, mip, nir_imm_int(b, D3D12_TILE_RESIDENCY_MAX_MIPS - 1)),
                      D3D12_TILE_RESIDENCY_MIP_BYTES),
         D3D12_TILE_RESIDENCY_OFF_MIPS);
      nir_def *start = tiled_load_u32(
         b, table, nir_iadd_imm(b, entry, D3D12_TILE_RESIDENCY_MIP_OFF_START));
      nir_def *width = tiled_load_u32(
         b, table, nir_iadd_imm(b, entry, D3D12_TILE_RESIDENCY_MIP_OFF_WIDTH));
      nir_def *height = tiled_load_u32(
         b, table, nir_iadd_imm(b, entry, D3D12_TILE_RESIDENCY_MIP_OFF_HEIGHT));
      nir_def *known = nir_iand(b, ax.known, ay.known);
      nir_def *level_ok = nir_imm_true(b);

      for (unsigned i = 0; i < 3; i++) {
         for (unsigned j = 0; j < 3; j++) {
            nir_def *tx = ax.tile[i];
            nir_def *ty = ay.tile[j];
            nir_def *in_mip = nir_iand(b, nir_ult(b, tx, width),
                                       nir_ult(b, ty, height));
            nir_def *std_off = nir_iadd(
               b, nir_iadd(b, slice_base, start),
               nir_iadd(b, nir_imul(b, ty, width), tx));
            nir_def *valid = nir_bcsel(b, is_packed, packed_ok,
                                       nir_iand(b, known, in_mip));
            nir_def *off = nir_bcsel(b, is_packed, packed_off, std_off);
            nir_def *byte =
               tiled_load_byte(b, table, nir_bcsel(b, valid, off, nir_imm_int(b, 0)));
            level_ok = nir_iand(b, level_ok,
                                nir_iand(b, valid, nir_ine_imm(b, byte, 0)));
         }
      }

      nir_store_var(b, ok_var,
                    nir_iand(b, nir_load_var(b, ok_var), nir_b2i32(b, level_ok)),
                    0x1);
      nir_store_var(b, lvl_var, nir_iadd_imm(b, level, 1), 0x1);
   }
   nir_pop_loop(b, loop);

   return nir_load_var(b, ok_var);
}

/* 类型化缓冲的状态（32 位，0 或 1）：aux 是辅助 0～7 字节（缓冲编码），pair 是辅助
 * 8～15 字节的 {e, 元素数}，index 是 NIR 里的下标（已含 e）。调用方已判过表地址不为
 * 0。d3d12_tiled_typed_buffer_tiles 的 NIR 版：块号按 32 位拆开算，
 * 下标 i = ih × 65536 + il，i × s 落在块 tile + ih × s + (余数 + il × s) / 65536。 */
static nir_def *
tiled_build_buffer(nir_builder *b, nir_def *aux, nir_def *pair, nir_def *index)
{
   nir_def *lo32 = nir_channel(b, aux, 0);
   nir_def *hi32 = nir_channel(b, aux, 1);
   nir_def *addr_field = nir_ushr_imm(b, hi32, D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_SHIFT - 32u);
   nir_def *table = nir_ishl_imm(b, nir_u2u64(b, addr_field),
                                 D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_DROP);
   nir_def *rem = nir_iand_imm(b, lo32, D3D12_TILE_RESIDENCY_BUFFER_AUX_REMAINDER_MASK);
   nir_def *tile_field = nir_ior(
      b, nir_ushr_imm(b, lo32, D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_SHIFT),
      nir_ishl_imm(b, nir_iand_imm(b, hi32, 0xffu), 32u - D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_SHIFT));
   nir_def *e = nir_channel(b, pair, 0);
   nir_def *count = nir_channel(b, pair, 1);
   nir_def *i = nir_isub(b, index, e);
   nir_def *ok = nir_iand(b, nir_uge(b, index, e), nir_ult(b, i, count));
   nir_def *ih = nir_ushr_imm(b, i, 16);
   nir_def *il = nir_iand_imm(b, i, 0xffffu);

   nir_def *header_bytes = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_HEADER_BYTES));
   nir_def *tiles = tiled_load_u32(
      b, table, nir_imm_int(b, D3D12_TILE_RESIDENCY_OFF_SLICE_BYTES));

   for (unsigned k = 0; k < D3D12_TILED_TYPED_ELEMENT_KINDS; k++) {
      const uint32_t s = d3d12_tiled_typed_element_bytes[k];

      for (unsigned end = 0; end < 2; end++) {
         nir_def *byte_in = nir_iadd_imm(b, nir_iadd(b, rem, nir_imul_imm(b, il, s)),
                                         end ? s - 1u : 0u);
         nir_def *t = nir_iadd(b, nir_iadd(b, tile_field, nir_imul_imm(b, ih, s)),
                               nir_ushr_imm(b, byte_in, 16));
         nir_def *valid = nir_iand(b, ok, nir_ult(b, t, tiles));
         nir_def *byte = tiled_load_byte(
            b, table, nir_iadd(b, header_bytes,
                               nir_bcsel(b, valid, t, nir_imm_int(b, 0))));
         ok = nir_iand(b, ok, nir_iand(b, valid, nir_ine_imm(b, byte, 0)));
      }
   }
   return nir_b2i32(b, ok);
}

/* 状态的总入口：heap_index 为空（描述符不在堆里）时返回 0；表地址为 0 时返回 1；否则
 * 按访问种类计算。kind：0 二维纹理（acc 有效）、1 类型化缓冲（index 有效）、2 其它
 * 维度（表地址不为 0 即返回 0）。 */
enum tiled_kind {
   TILED_KIND_TEXTURE_2D,
   TILED_KIND_TYPED_BUFFER,
   TILED_KIND_UNSUPPORTED,
};

static nir_def *
tiled_build_status(nir_builder *b, const struct tiled_ctx *ctx,
                   nir_def *heap_index, enum tiled_kind kind,
                   const struct tiled_tex_access *acc, nir_def *index)
{
   if (heap_index == NULL)
      return nir_imm_int(b, 0);

   nir_def *aux = tiled_load_aux(b, ctx, heap_index,
                                 kind == TILED_KIND_TYPED_BUFFER
                                    ? D3D12_DXIL_BINDING_AUX_LAYOUT_RESIDENCY_TYPED
                                    : D3D12_DXIL_BINDING_AUX_LAYOUT_RESIDENCY_TEXTURE);
   nir_def *tiled;
   if (kind == TILED_KIND_TYPED_BUFFER) {
      tiled = nir_ine_imm(
         b, nir_ushr_imm(b, nir_channel(b, aux, 1),
                         D3D12_TILE_RESIDENCY_BUFFER_AUX_ADDRESS_SHIFT - 32u),
         0);
   } else {
      nir_def *lo = nir_iand_imm(b, nir_channel(b, aux, 0),
                                 (uint32_t)D3D12_TILE_RESIDENCY_AUX_ADDRESS_MASK);
      tiled = nir_ine_imm(b, nir_ior(b, lo, nir_channel(b, aux, 1)), 0);
   }
   if (kind == TILED_KIND_UNSUPPORTED)
      return nir_b2i32(b, nir_inot(b, tiled));

   nir_def *then_val, *else_val;
   nir_if *nif = nir_push_if(b, tiled);
   {
      if (kind == TILED_KIND_TYPED_BUFFER) {
         nir_def *pair = tiled_load_aux(b, ctx, heap_index,
                                        D3D12_DXIL_BINDING_AUX_LAYOUT_TYPED);
         then_val = tiled_build_buffer(b, aux, pair, index);
      } else {
         then_val = tiled_build_tex_levels(b, aux, acc);
      }
   }
   nir_push_else(b, nif);
   {
      else_val = nir_imm_int(b, 1);
   }
   nir_pop_if(b, nif);
   return nir_if_phi(b, then_val, else_val);
}

/* tex 指令的源（没有时回空）。 */
static nir_def *
tiled_tex_src(nir_tex_instr *tex, nir_tex_src_type type)
{
   const int idx = nir_tex_instr_src_index(tex, type);
   return idx >= 0 ? tex->src[idx].src.ssa : NULL;
}

/* 隐式 LOD 的级范围（d3d12_tiled_implicit_levels 的 NIR 版）。lodq 是 nir_texop_lod
 * 的结果，bias 是 32 位浮点偏置，last 是视图末级（32 位整数）。 */
static void
tiled_build_implicit_levels(nir_builder *b, nir_def *lodq, nir_def *bias,
                            nir_def *last, nir_def **lo, nir_def **hi)
{
   nir_def *level = nir_channel(b, lodq, 0);
   nir_def *yb = nir_fadd(b, nir_channel(b, lodq, 1), bias);
   nir_def *zero = nir_imm_float(b, 0.0f);
   nir_def *lower = nir_bcsel(b, nir_flt(b, bias, zero), nir_fmin(b, level, yb), level);
   nir_def *upper = nir_bcsel(b, nir_flt(b, zero, bias), nir_fmax(b, level, yb), level);
   nir_def *last_f = nir_u2f32(b, last);

   *lo = nir_f2u32(b, nir_ffloor(b, nir_fclamp(b, nir_fadd_imm(b, lower, -D3D12_TILED_LOD_MARGIN),
                                               zero, last_f)));
   *hi = nir_f2u32(b, nir_fceil(b, nir_fclamp(b, nir_fadd_imm(b, upper, D3D12_TILED_LOD_MARGIN),
                                              zero, last_f)));
}

/* 改写一条 tex 指令：先做逐采样钳制，再算状态。 */
static void
tiled_lower_tex(nir_builder *b, struct tiled_ctx *ctx, nir_tex_instr *tex)
{
   b->cursor = nir_before_instr(&tex->instr);

   const bool implicit = tex->op == nir_texop_tex || tex->op == nir_texop_txb;
   const bool derivatives = nir_shader_supports_implicit_lod(b->shader);
   nir_def *min_lod = tiled_tex_src(tex, nir_tex_src_min_lod);
   nir_def *orig_bias = tiled_tex_src(tex, nir_tex_src_bias);
   nir_def *bias32 = orig_bias ? nir_f2f32(b, orig_bias) : nir_imm_float(b, 0.0f);
   nir_def *lodq = NULL;

   /* nir_texop_lod 取在改写之前：它不带偏置与钳制，第二分量是未钳制的 λ'。 */
   if (implicit && derivatives && (min_lod != NULL || tex->is_sparse))
      lodq = nir_build_texture_query(b, tex, nir_texop_lod, 2, nir_type_float32,
                                     true, false);

   /* 逐采样钳制。 */
   if (min_lod != NULL) {
      nir_def *min32 = nir_f2f32(b, min_lod);

      if (implicit && lodq != NULL) {
         nir_def *gap = nir_fsub(b, min32, nir_fadd(b, nir_channel(b, lodq, 1), bias32));
         bias32 = nir_fadd(b, bias32, nir_fmax(b, gap, nir_imm_float(b, 0.0f)));
         nir_tex_instr_remove_src(tex, nir_tex_instr_src_index(tex, nir_tex_src_min_lod));
         const int bias_idx = nir_tex_instr_src_index(tex, nir_tex_src_bias);
         if (bias_idx >= 0) {
            nir_src_rewrite(&tex->src[bias_idx].src,
                            nir_f2fN(b, bias32, orig_bias->bit_size));
         } else {
            nir_tex_instr_add_src(tex, nir_tex_src_bias, bias32);
            tex->op = nir_texop_txb;
         }
      } else if (implicit) {
         /* 没有隐式导数的阶段：隐式 LOD 按 0 处理（nir_lower_tex 的
          * lower_invalid_implicit_lod 同一口径），改成 txl，lod = max(偏置, 钳制值)。 */
         nir_tex_instr_remove_src(tex, nir_tex_instr_src_index(tex, nir_tex_src_min_lod));
         const int bias_idx = nir_tex_instr_src_index(tex, nir_tex_src_bias);
         if (bias_idx >= 0)
            nir_tex_instr_remove_src(tex, bias_idx);
         nir_tex_instr_add_src(tex, nir_tex_src_lod, nir_fmax(b, bias32, min32));
         tex->op = nir_texop_txl;
      } else if (tex->op == nir_texop_txl) {
         const int lod_idx = nir_tex_instr_src_index(tex, nir_tex_src_lod);
         nir_def *lod = tex->src[lod_idx].src.ssa;
         nir_src_rewrite(&tex->src[lod_idx].src,
                         nir_f2fN(b, nir_fmax(b, nir_f2f32(b, lod), min32),
                                  lod->bit_size));
         nir_tex_instr_remove_src(tex, nir_tex_instr_src_index(tex, nir_tex_src_min_lod));
      } else if (tex->op == nir_texop_txd) {
         /* 留给 nir_lower_tex 的 lower_txd_clamp：状态的级范围先按钳制值取下界。 */
         ctx->need_txd_clamp = true;
      }
   }

   if (!tex->is_sparse)
      return;

   /* ---- 状态 ---- */
   nir_def *tex_deref = tiled_tex_src(tex, nir_tex_src_texture_deref);
   nir_def *heap_index = tex_deref ? tiled_heap_index(b, tex_deref) : NULL;
   nir_def *coord = tiled_tex_src(tex, nir_tex_src_coord);
   nir_def *code;

   if (tex->sampler_dim == GLSL_SAMPLER_DIM_BUF && tex->op == nir_texop_txf &&
       coord != NULL) {
      code = tiled_build_status(b, ctx, heap_index, TILED_KIND_TYPED_BUFFER, NULL,
                                nir_channel(b, coord, 0));
   } else if (tex->sampler_dim != GLSL_SAMPLER_DIM_2D || coord == NULL ||
              tex->op == nir_texop_txf_ms ||
              (tex->op != nir_texop_tex && tex->op != nir_texop_txb &&
               tex->op != nir_texop_txl && tex->op != nir_texop_txd &&
               tex->op != nir_texop_tg4 && tex->op != nir_texop_txf)) {
      code = tiled_build_status(b, ctx, heap_index, TILED_KIND_UNSUPPORTED, NULL,
                                NULL);
   } else {
      struct tiled_tex_access acc = { 0 };
      nir_def *size = nir_build_texture_query(b, tex, nir_texop_txs,
                                              tex->is_array ? 3 : 2,
                                              nir_type_int32, false, true);
      nir_def *levels = nir_build_texture_query(b, tex, nir_texop_query_levels, 1,
                                                nir_type_int32, false, false);
      nir_def *last = nir_isub(b, nir_umax(b, levels, nir_imm_int(b, 1)),
                               nir_imm_int(b, 1));

      acc.size0 = nir_channels(b, size, 0x3);
      acc.last = last;
      acc.normalized = tex->op != nir_texop_txf;
      acc.sampled = tex->op != nir_texop_txf;
      acc.filter = tex->op == nir_texop_txf   ? D3D12_TILED_FILTER_POINT
                   : tex->op == nir_texop_tg4 ? D3D12_TILED_FILTER_GATHER
                                              : D3D12_TILED_FILTER_LINEAR;
      acc.coord = nir_channels(b, coord, 0x3);
      if (acc.normalized)
         acc.coord = nir_f2f32(b, acc.coord);

      if (tex->is_array) {
         nir_def *layers = nir_channel(b, size, 2);
         if (acc.normalized) {
            nir_def *z = nir_fround_even(b, nir_f2f32(b, nir_channel(b, coord, 2)));
            z = nir_fclamp(b, z, nir_imm_float(b, 0.0f),
                           nir_u2f32(b, nir_iadd_imm(b, nir_umax(b, layers, nir_imm_int(b, 1)), -1)));
            acc.layer = nir_f2u32(b, z);
            acc.layer_ok = nir_imm_true(b);
         } else {
            acc.layer = nir_channel(b, coord, 2);
            acc.layer_ok = nir_ult(b, acc.layer, layers);
         }
      } else {
         acc.layer = nir_imm_int(b, 0);
         acc.layer_ok = nir_imm_true(b);
      }

      nir_def *offset = tiled_tex_src(tex, nir_tex_src_offset);
      if (offset != NULL) {
         acc.off_lo = acc.off_hi = nir_channels(b, offset, 0x3);
      } else if (tex->op == nir_texop_tg4 &&
                 nir_tex_instr_has_explicit_tg4_offsets(tex)) {
         int32_t lo[2] = { INT32_MAX, INT32_MAX }, hi[2] = { INT32_MIN, INT32_MIN };
         for (unsigned i = 0; i < 4; i++) {
            for (unsigned c = 0; c < 2; c++) {
               lo[c] = MIN2(lo[c], (int32_t)tex->tg4_offsets[i][c]);
               hi[c] = MAX2(hi[c], (int32_t)tex->tg4_offsets[i][c]);
            }
         }
         acc.off_lo = nir_imm_ivec2(b, lo[0], lo[1]);
         acc.off_hi = nir_imm_ivec2(b, hi[0], hi[1]);
      }

      nir_def *xy = acc.normalized ? acc.coord : NULL;
      switch (tex->op) {
      case nir_texop_tex:
      case nir_texop_txb:
         if (lodq != NULL) {
            nir_def *dx = nir_ddx(b, xy);
            nir_def *dy = nir_ddy(b, xy);
            acc.span = nir_fmul_imm(b, nir_fadd(b, nir_fabs(b, dx), nir_fabs(b, dy)), 0.5);
            tiled_build_implicit_levels(b, lodq, bias32, last, &acc.lo, &acc.hi);
         } else {
            acc.lo = nir_imm_int(b, 0);
            acc.hi = last;
         }
         break;
      case nir_texop_txd: {
         nir_def *dx = nir_f2f32(b, nir_channels(b, tiled_tex_src(tex, nir_tex_src_ddx), 0x3));
         nir_def *dy = nir_f2f32(b, nir_channels(b, tiled_tex_src(tex, nir_tex_src_ddy), 0x3));
         acc.span = nir_fmul_imm(b, nir_fadd(b, nir_fabs(b, dx), nir_fabs(b, dy)), 0.5);
      }
         FALLTHROUGH;
      case nir_texop_txl:
         /* 采样器的 MipLODBias 与 MinLOD、MaxLOD 不可知，从视图首级扫起。带
          * min_lod 也不以它作下界：钳制在加采样器偏置之前做（见文件头的限度），
          * 采样器偏置为负时实际级可低于 min_lod。 */
         acc.lo = nir_imm_int(b, 0);
         acc.hi = last;
         break;
      case nir_texop_tg4:
         acc.lo = acc.hi = nir_imm_int(b, 0);
         break;
      case nir_texop_txf:
      default: {
         nir_def *lod = tiled_tex_src(tex, nir_tex_src_lod);
         acc.lo = acc.hi = lod ? nir_u2u32(b, lod) : nir_imm_int(b, 0);
         break;
      }
      }

      code = tiled_build_status(b, ctx, heap_index, TILED_KIND_TEXTURE_2D, &acc,
                                NULL);
   }

   /* 去掉状态分量：结果少一个分量，原来的状态分量改为算出的值。 */
   tex->is_sparse = false;
   const unsigned n = tex->def.num_components - 1;
   tex->def.num_components = n;
   b->cursor = nir_after_instr(&tex->instr);
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];
   for (unsigned i = 0; i < n; i++)
      comps[i] = nir_channel(b, &tex->def, i);
   comps[n] = nir_u2uN(b, code, tex->def.bit_size);
   nir_def *vec = nir_vec(b, comps, n + 1);
   nir_def_rewrite_uses_after(&tex->def, vec);
}

/* 改写 image_deref_sparse_load：换成 image_deref_load，状态分量改为算出的值。 */
static void
tiled_lower_image(nir_builder *b, struct tiled_ctx *ctx,
                  nir_intrinsic_instr *intrin)
{
   b->cursor = nir_before_instr(&intrin->instr);

   const enum glsl_sampler_dim dim = nir_intrinsic_image_dim(intrin);
   const bool is_array = nir_intrinsic_image_array(intrin);
   nir_def *deref = intrin->src[0].ssa;
   nir_def *coord = intrin->src[1].ssa;
   nir_def *heap_index = tiled_heap_index(b, deref);
   nir_def *code;

   if (dim == GLSL_SAMPLER_DIM_BUF) {
      code = tiled_build_status(b, ctx, heap_index, TILED_KIND_TYPED_BUFFER, NULL,
                                nir_channel(b, coord, 0));
   } else if (dim == GLSL_SAMPLER_DIM_2D) {
      struct tiled_tex_access acc = { 0 };
      nir_def *size = nir_image_deref_size(b, is_array ? 3 : 2, 32, deref,
                                           nir_imm_int(b, 0), .image_dim = dim,
                                           .image_array = is_array);

      acc.filter = D3D12_TILED_FILTER_POINT;
      acc.sampled = false;
      acc.normalized = false;
      acc.coord = nir_channels(b, coord, 0x3);
      acc.size0 = nir_channels(b, size, 0x3);
      if (is_array) {
         acc.layer = nir_channel(b, coord, 2);
         acc.layer_ok = nir_ult(b, acc.layer, nir_channel(b, size, 2));
      } else {
         acc.layer = nir_imm_int(b, 0);
         acc.layer_ok = nir_imm_true(b);
      }
      /* UAV 只有一级：视图的 MipSlice 就是辅助取值里的起始 mip。 */
      acc.lo = acc.hi = acc.last = nir_imm_int(b, 0);
      code = tiled_build_status(b, ctx, heap_index, TILED_KIND_TEXTURE_2D, &acc,
                                NULL);
   } else {
      code = tiled_build_status(b, ctx, heap_index, TILED_KIND_UNSUPPORTED, NULL,
                                NULL);
   }

   b->cursor = nir_before_instr(&intrin->instr);
   const unsigned n = intrin->def.num_components - 1;
   nir_intrinsic_instr *load =
      nir_intrinsic_instr_create(b->shader, nir_intrinsic_image_deref_load);
   for (unsigned i = 0; i < nir_intrinsic_infos[load->intrinsic].num_srcs; i++)
      load->src[i] = nir_src_for_ssa(intrin->src[i].ssa);
   nir_intrinsic_set_image_dim(load, dim);
   nir_intrinsic_set_image_array(load, is_array);
   nir_intrinsic_set_format(load, nir_intrinsic_format(intrin));
   nir_intrinsic_set_access(load, nir_intrinsic_access(intrin));
   nir_intrinsic_set_dest_type(load, nir_intrinsic_dest_type(intrin));
   load->num_components = n;
   nir_def_init(&load->instr, &load->def, n, intrin->def.bit_size);
   nir_builder_instr_insert(b, &load->instr);

   nir_def *comps[NIR_MAX_VEC_COMPONENTS];
   for (unsigned i = 0; i < n; i++)
      comps[i] = nir_channel(b, &load->def, i);
   comps[n] = nir_u2uN(b, code, intrin->def.bit_size);
   nir_def_replace(&intrin->def, nir_vec(b, comps, n + 1));
}

/* 两种消费方：状态不为 0 即全部映射；合并按位与。 */
static void
tiled_lower_consumer(nir_builder *b, nir_intrinsic_instr *intrin)
{
   b->cursor = nir_before_instr(&intrin->instr);
   nir_def *res;

   if (intrin->intrinsic == nir_intrinsic_is_sparse_texels_resident) {
      res = nir_ine_imm(b, intrin->src[0].ssa, 0);
      if (intrin->def.bit_size != 1)
         res = nir_b2bN(b, res, intrin->def.bit_size);
   } else {
      res = nir_iand(b, intrin->src[0].ssa, intrin->src[1].ssa);
   }
   nir_def_replace(&intrin->def, res);
}

/* 要改的指令：带 is_sparse 或 min_lod 的 tex、image_deref_sparse_load 与两种消费方。 */
static bool
tiled_instr_needs_lowering(const nir_instr *instr)
{
   if (instr->type == nir_instr_type_tex) {
      const nir_tex_instr *tex = nir_instr_as_tex(instr);
      return tex->is_sparse ||
             nir_tex_instr_src_index(tex, nir_tex_src_min_lod) >= 0;
   }
   if (instr->type == nir_instr_type_intrinsic) {
      switch (nir_instr_as_intrinsic(instr)->intrinsic) {
      case nir_intrinsic_image_deref_sparse_load:
      case nir_intrinsic_is_sparse_texels_resident:
      case nir_intrinsic_sparse_residency_code_and:
         return true;
      default:
         return false;
      }
   }
   return false;
}

bool
d3d12_nir_lower_tiled(struct nir_shader *nir, uint32_t ssbo_addr_format)
{
   struct tiled_ctx ctx = {
      .ssbo_format = (nir_address_format)ssbo_addr_format,
      .need_txd_clamp = false,
   };
   bool progress = false;

   nir_foreach_function_impl(impl, nir) {
      struct util_dynarray todo;
      util_dynarray_init(&todo, NULL);

      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (tiled_instr_needs_lowering(instr))
               util_dynarray_append_typed(&todo, nir_instr *, instr);
         }
      }
      if (util_dynarray_num_elements(&todo, nir_instr *) == 0) {
         util_dynarray_fini(&todo);
         continue;
      }

      nir_builder b = nir_builder_create(impl);
      util_dynarray_foreach(&todo, nir_instr *, pinstr) {
         nir_instr *instr = *pinstr;

         if (instr->type == nir_instr_type_tex) {
            tiled_lower_tex(&b, &ctx, nir_instr_as_tex(instr));
         } else {
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic == nir_intrinsic_image_deref_sparse_load)
               tiled_lower_image(&b, &ctx, intrin);
            else
               tiled_lower_consumer(&b, intrin);
         }
      }
      util_dynarray_fini(&todo);
      /* 状态的分支与循环插在指令之前，指令落进新的块，它用的纹理与图像解引用
       * 留在原来的块里；照 spirv_to_nir 的约定把解引用重建到使用它的块。 */
      nir_rematerialize_derefs_in_use_blocks_impl(impl);
      nir_progress(true, impl, nir_metadata_none);
      progress = true;
   }

   if (ctx.need_txd_clamp) {
      const nir_lower_tex_options opts = { .lower_txd_clamp = true };
      nir_lower_tex(nir, &opts);
   }
   return progress;
}
