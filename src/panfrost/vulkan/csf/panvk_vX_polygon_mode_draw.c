/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 线框与点填充的绘制转储的解码（布局与取法见 panvk_polygon_mode_draw.h）。
 * 只做格式化，不碰命令缓冲：单测按开发板上的寄存器值直接调用。
 */
// 文档：VK-RAST-FILL

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "util/macros.h"
#include "util/u_math.h"

#include "panvk_polygon_mode_draw.h"

/* variant 一行带对照变体的说明，INDICES 的说明最长约 900 个字符。 */
struct draw_line {
   char buf[1536];
   int len;
};

static void
line_start(struct draw_line *l, unsigned serial, const char *what)
{
   l->len = snprintf(l->buf, sizeof(l->buf), "panvk: polygon mode draw #%u: %s",
                     serial, what);
}

static void PRINTFLIKE(2, 3)
line_add(struct draw_line *l, const char *fmt, ...)
{
   if (l->len < 0 || (size_t)l->len >= sizeof(l->buf))
      return;

   va_list ap;
   va_start(ap, fmt);
   const int n = vsnprintf(l->buf + l->len, sizeof(l->buf) - l->len, fmt, ap);
   va_end(ap);

   l->len = n < 0 ? n : l->len + n;
}

/* 原始字：每行 16 个，first 是第一个字在转储里的下标，标签写寄存器号或字号。 */
static void
emit_raw(const struct panvk_polygon_mode_draw_dump *d, const char *what,
         unsigned first, unsigned count,
         void (*emit)(void *ctx, const char *line), void *ctx)
{
   for (unsigned i = 0; i < count; i += 16) {
      struct draw_line l;

      line_start(&l, d->serial, what);
      line_add(&l, " [%u..%u]:", i, MIN2(i + 16, count) - 1);
      for (unsigned j = i; j < MIN2(i + 16, count); j++)
         line_add(&l, " %08x", d->words[first + j]);
      emit(ctx, l.buf);
   }
}

#if PAN_ARCH == 10
static uint64_t
word64(const uint32_t *w, unsigned reg)
{
   return w[reg] | ((uint64_t)w[reg + 1] << 32);
}

static void
emit_decoded(const struct panvk_polygon_mode_draw_dump *d,
             void (*emit)(void *ctx, const char *line), void *ctx)
{
   const uint32_t *sr = d->words;
   struct draw_line l;

   /* 绘制参数与索引缓冲。VERTEX_OFFSET 是有符号数，硬件的顶点号是索引值加它。 */
   line_start(&l, d->serial, "draw:");
   line_add(&l,
            " index_count %u instance_count %u index_offset %u "
            "vertex_offset %d instance_offset %u global_attribute_offset %u "
            "index_buffer 0x%016" PRIx64 " index_buffer_size %u",
            sr[MALI_IDVS_SR_INDEX_COUNT], sr[MALI_IDVS_SR_INSTANCE_COUNT],
            sr[MALI_IDVS_SR_INDEX_OFFSET],
            (int32_t)sr[MALI_IDVS_SR_VERTEX_OFFSET],
            sr[MALI_IDVS_SR_INSTANCE_OFFSET],
            sr[MALI_IDVS_SR_GLOBAL_ATTRIBUTE_OFFSET],
            word64(sr, MALI_IDVS_SR_INDEX_BUFFER),
            sr[MALI_IDVS_SR_INDEX_BUFFER_SIZE]);
   emit(ctx, l.buf);

   /* TILER_FLAGS 寄存器与 RUN_IDVS 的覆盖位分开写：覆盖位只含明确设过的字段
    * （索引类型），其余位取寄存器。 */
   struct mali_primitive_flags_packed pf_packed = {
      .opaque = {sr[MALI_IDVS_SR_TILER_FLAGS]},
   };
   struct mali_primitive_flags_packed ov_packed = {
      .opaque = {d->flags_override},
   };
   pan_unpack(&pf_packed, PRIMITIVE_FLAGS, pf);
   pan_unpack(&ov_packed, PRIMITIVE_FLAGS, ov);

   line_start(&l, d->serial, "primitive flags:");
   line_add(&l,
            " register %08x override %08x (index_type %s) draw_mode %s "
            "index_type %s point_size_array_format %u primitive_index_enable "
            "%u primitive_index_override %u allow_rotating_primitives %u "
            "low_depth_cull %u high_depth_cull %u secondary_shader %u "
            "primitive_restart %u layer_index_enable %u scissor_array_enable "
            "%u position_fifo_format %u view_mask %02x",
            pf_packed.opaque[0], d->flags_override,
            mali_index_type_as_str(ov.index_type),
            mali_draw_mode_as_str(pf.draw_mode),
            mali_index_type_as_str(pf.index_type),
            (unsigned)pf.point_size_array_format, pf.primitive_index_enable,
            pf.primitive_index_override, pf.allow_rotating_primitives,
            pf.low_depth_cull, pf.high_depth_cull, pf.secondary_shader,
            pf.primitive_restart, pf.layer_index_enable,
            pf.scissor_array_enable, (unsigned)pf.position_fifo_format,
            pf.view_mask);
   emit(ctx, l.buf);

   struct mali_dcd_flags_0_packed dcd0_packed = {.opaque = {sr[MALI_IDVS_SR_DCD0]}};
   struct mali_dcd_flags_1_packed dcd1_packed = {.opaque = {sr[MALI_IDVS_SR_DCD1]}};
   struct mali_dcd_flags_2_packed dcd2_packed = {.opaque = {sr[MALI_IDVS_SR_DCD2]}};
   pan_unpack(&dcd0_packed, DCD_FLAGS_0, dcd0);
   pan_unpack(&dcd1_packed, DCD_FLAGS_1, dcd1);
   pan_unpack(&dcd2_packed, DCD_FLAGS_2, dcd2);

   line_start(&l, d->serial, "dcd0:");
   line_add(&l,
            " %08x allow_fpk %u allow_fpk_killed %u pixel_kill %u zs_update %u "
            "allow_primitive_reorder %u overdraw_alpha0 %u overdraw_alpha1 %u "
            "clean_fragment_write %u primitive_barrier %u evaluate_per_sample "
            "%u aligned_line_ends %u occlusion_query %u front_face_ccw %u "
            "cull_front_face %u cull_back_face %u multisample_enable %u "
            "shader_modifies_coverage %u alpha_to_coverage_invert %u "
            "alpha_to_coverage %u scissor_to_bounding_box %u",
            dcd0_packed.opaque[0], dcd0.allow_forward_pixel_to_kill,
            dcd0.allow_forward_pixel_to_be_killed,
            (unsigned)dcd0.pixel_kill_operation,
            (unsigned)dcd0.zs_update_operation, dcd0.allow_primitive_reorder,
            dcd0.overdraw_alpha0, dcd0.overdraw_alpha1,
            dcd0.clean_fragment_write, dcd0.primitive_barrier,
            dcd0.evaluate_per_sample, dcd0.aligned_line_ends,
            (unsigned)dcd0.occlusion_query, dcd0.front_face_ccw,
            dcd0.cull_front_face, dcd0.cull_back_face, dcd0.multisample_enable,
            dcd0.shader_modifies_coverage, dcd0.alpha_to_coverage_invert,
            dcd0.alpha_to_coverage, dcd0.scissor_to_bounding_box);
   emit(ctx, l.buf);

   line_start(&l, d->serial, "dcd1:");
   line_add(&l,
            " %08x sample_mask %04x render_target_mask %02x; dcd2: %08x "
            "read_mask %03x write_mask %03x",
            dcd1_packed.opaque[0], dcd1.sample_mask, dcd1.render_target_mask,
            dcd2_packed.opaque[0], dcd2.read_mask, dcd2.write_mask);
   emit(ctx, l.buf);

   /* 剪刀框是包含两端的像素坐标；深度夹取与线宽是 float 位形。 */
   struct mali_scissor_packed sc_packed = {
      .opaque = {sr[MALI_IDVS_SR_SCISSOR_BOX], sr[MALI_IDVS_SR_SCISSOR_BOX + 1]},
   };
   pan_unpack(&sc_packed, SCISSOR, sc);

   line_start(&l, d->serial, "raster:");
   line_add(&l,
            " scissor_box min (%u,%u) max (%u,%u) low_depth_clamp %08x (%g) "
            "high_depth_clamp %08x (%g) primitive_size %08x (%g) vary_size %u",
            sc.scissor_minimum_x, sc.scissor_minimum_y, sc.scissor_maximum_x,
            sc.scissor_maximum_y, sr[MALI_IDVS_SR_LOW_DEPTH_CLAMP],
            uif(sr[MALI_IDVS_SR_LOW_DEPTH_CLAMP]),
            sr[MALI_IDVS_SR_HIGH_DEPTH_CLAMP],
            uif(sr[MALI_IDVS_SR_HIGH_DEPTH_CLAMP]),
            sr[MALI_IDVS_SR_PRIMITIVE_SIZE],
            uif(sr[MALI_IDVS_SR_PRIMITIVE_SIZE]), sr[MALI_IDVS_SR_VARY_SIZE]);
   emit(ctx, l.buf);

   /* tiler 描述符：采样图样、首顶点约定与帧缓冲尺寸决定光栅化的规则与原点。 */
   /* 只取了前 16 个字（私有状态之前的字段都在里面），其余按 0 解码。 */
   struct mali_tiler_context_packed tc_packed = {0};
   memcpy(&tc_packed, d->words + PANVK_POLYGON_MODE_DRAW_TILER_OFFSET,
          MIN2(sizeof(tc_packed),
               PANVK_POLYGON_MODE_DRAW_TILER_WORDS * sizeof(uint32_t)));
   pan_unpack(&tc_packed, TILER_CONTEXT, tc);

   line_start(&l, d->serial, "tiler context");
   line_add(&l,
            " @0x%016" PRIx64 ": polygon_list 0x%016" PRIx64
            " hierarchy_mask %03x sample_pattern %s sample_test_disable %u "
            "first_provoking_vertex %u fb_width %u fb_height %u layer_count %u "
            "layer_offset %d heap 0x%016" PRIx64,
            word64(sr, MALI_IDVS_SR_TILER_CTX), tc.polygon_list,
            tc.hierarchy_mask, mali_sample_pattern_as_str(tc.sample_pattern),
            tc.sample_test_disable, tc.first_provoking_vertex, tc.fb_width,
            tc.fb_height, tc.layer_count, tc.layer_offset, tc.heap);
   emit(ctx, l.buf);

   /* 其余寄存器是指针：资源表、推常量、着色器程序、线程存储、混合、深度模板与
    * 遮挡查询。内容不解码，只写地址，供两次绘制对照。 */
   static const struct {
      const char *name;
      unsigned reg;
   } ptrs[] = {
      {"srt0", MALI_IDVS_SR_SRT_0}, {"srt1", MALI_IDVS_SR_SRT_1},
      {"srt2", MALI_IDVS_SR_SRT_2}, {"srt3", MALI_IDVS_SR_SRT_3},
      {"fau0", MALI_IDVS_SR_FAU_0}, {"fau1", MALI_IDVS_SR_FAU_1},
      {"fau2", MALI_IDVS_SR_FAU_2}, {"fau3", MALI_IDVS_SR_FAU_3},
      {"spd0", MALI_IDVS_SR_SPD_0}, {"spd1", MALI_IDVS_SR_SPD_1},
      {"spd2", MALI_IDVS_SR_SPD_2}, {"spd3", MALI_IDVS_SR_SPD_3},
      {"tsd0", MALI_IDVS_SR_TSD_0}, {"tsd1", MALI_IDVS_SR_TSD_1},
      {"tsd2", MALI_IDVS_SR_TSD_2}, {"tsd3", MALI_IDVS_SR_TSD_3},
      {"blend", MALI_IDVS_SR_BLEND_DESC}, {"zsd", MALI_IDVS_SR_ZSD},
      {"oq", MALI_IDVS_SR_OQ},
   };

   line_start(&l, d->serial, "pointers:");
   for (unsigned i = 0; i < ARRAY_SIZE(ptrs); i++)
      line_add(&l, " %s %016" PRIx64, ptrs[i].name, word64(sr, ptrs[i].reg));
   emit(ctx, l.buf);
}
#endif

void
panvk_per_arch(polygon_mode_draw_format)(
   const struct panvk_polygon_mode_draw_dump *d,
   void (*emit)(void *ctx, const char *line), void *ctx)
{
   struct draw_line l;
   bool captured = false;

   /* 命令流执行过存寄存器那几条指令时，至少 TILER_CTX 与索引数不为 0。全 0 说明
    * 这次绘制没有执行（命令缓冲没有提交，或在那之前出错）。 */
   for (unsigned i = 0; i < PANVK_POLYGON_MODE_DRAW_WORDS && !captured; i++)
      captured = d->words[i] != 0;

   line_start(&l, d->serial, "variant");
   line_add(&l,
            " %s, flags override %08x, driver viewport sysvals scale %08x "
            "%08x %08x (%g %g %g) offset %08x %08x %08x (%g %g %g)%s",
            d->variant, d->flags_override, fui(d->viewport_scale[0]),
            fui(d->viewport_scale[1]), fui(d->viewport_scale[2]),
            d->viewport_scale[0], d->viewport_scale[1], d->viewport_scale[2],
            fui(d->viewport_offset[0]), fui(d->viewport_offset[1]),
            fui(d->viewport_offset[2]), d->viewport_offset[0],
            d->viewport_offset[1], d->viewport_offset[2],
            captured ? "" : ", registers not captured (the command stream "
                            "did not run this draw)");
   emit(ctx, l.buf);

   if (!captured)
      return;

#if PAN_ARCH == 10
   emit_decoded(d, emit, ctx);
#endif

   emit_raw(d, "idvs sr", 0, PANVK_POLYGON_MODE_DRAW_SR_COUNT, emit, ctx);
   emit_raw(d, "tiler context words", PANVK_POLYGON_MODE_DRAW_TILER_OFFSET,
            PANVK_POLYGON_MODE_DRAW_TILER_WORDS, emit, ctx);
}
