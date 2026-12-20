/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 帧缓冲的尺寸下限与绘制范围（pan_fb_size.h），主机单测。
 *
 * 主机上无法创建 panfrost 屏幕与上下文（须有 WDDM 设备），PC 单测档也不编译
 * gallium 的 panfrost，因此描述符的打包本身没有 PC 单测。这里按批次的建立、每次
 * 绘制的范围、几何链 rast 段的处置与提交前片元作业的检查四步，向同一套纯函数输入
 * 取值：
 *   - 尺寸：批次建立时计算一次，宽或高为 0 时取 1；
 *   - 范围：视口与剪刀截到帧缓冲后的范围，视口或剪刀与帧缓冲无交（含没有设视口）
 *     时是 [1, 1)，有没有附件都按这一条；
 *   - rast 段：绘制范围为空时（pan_fb_raster_decide 判 PAN_FB_NO_PIXELS）把范围收成
 *     [0, 1)，画得到像素时不动；
 *   - 片元作业：批累计的范围截到批的尺寸，上界必须大于下界。
 *
 * 开发板实测的取值：`fl11probe -pipe` 的 `so_stat_stream`（MESA_PRIM_POINTS、1 个
 * 顶点、4 个流输出槽，只有流输出、没有渲染目标与深度模板视图；开发板日志的
 * "GS draw #1 (geometry shader #3, static-indexed): MESA_PRIM_POINTS, 1 vertices
 * from 0 -> 1 primitives x 1 instances (start 0); stream output slots 0xf"）没有附件，
 * 视口的 translate 与 scale 全 0。`fl11probe -tess` 的 `tess_domain_so`（开发板上
 * 这一项停在 `emit_fragment_job` 的绘制范围断言；开发板日志的 "tessellation draw #2
 * … GS draw #1 … stream output slots 0x1"）没有附件、没有设视口，批的绘制范围被
 * 剪空。开发板日志只写出附件数（"framebuffer descriptor … attachments=0"），没有
 * 帧缓冲宽高：没有附件时前端在各功能等级都交该等级的最大渲染目标尺寸（d3d10umd 的
 * OutputMerger.cpp，SetRenderTargets；11_x 为 16384×16384，10_x 为 8192×8192），两项
 * 因此按这两种尺寸取值 [推断]。别的前端可能交来 0×0，按 pan_fb_batch_size 取 1×1、
 * 范围仍按同一条规则截。11_x 设备只绑可读写资源时前端给的 16384×16384 与 4000 附近
 * 的视口，取自 fl11-1 的设计文档。
 * 文档：D3D-GSSO-SO
 */

#include <stdio.h>

#include "compiler/shader_enums.h"
#include "pan_fb_size.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 范围逐字段核对。want 四个值按 [minx, miny, maxx, maxy) 写。 */
static void
check_range(const char *what, struct pan_fb_range got, unsigned minx,
            unsigned miny, unsigned maxx, unsigned maxy)
{
   CHECK(got.minx == minx && got.miny == miny && got.maxx == maxx &&
            got.maxy == maxy,
         "%s: range is [%u, %u) x [%u, %u), want [%u, %u) x [%u, %u)", what,
         got.minx, got.maxx, got.miny, got.maxy, minx, maxx, miny, maxy);
}

/* 上界大于下界：上层按上界减 1 填描述符与片元的边界（bound_max、BBOX_MAX），
 * 范围为空时片元任务没有可画的东西。 */
static void
check_nonempty(const char *what, struct pan_fb_range got)
{
   CHECK(got.minx < got.maxx && got.miny < got.maxy,
         "%s: range [%u, %u) x [%u, %u) is empty", what, got.minx, got.maxx,
         got.miny, got.maxy);
}

static void
check_size(const char *what, unsigned width, unsigned height,
           unsigned want_width, unsigned want_height)
{
   struct pan_fb_batch_size size = pan_fb_batch_size(width, height);

   CHECK(size.width == want_width && size.height == want_height,
         "%s: size of %ux%u is %ux%u, want %ux%u", what, width, height,
         size.width, size.height, want_width, want_height);
   CHECK(size.width >= 1 && size.height >= 1,
         "%s: size %ux%u is below the descriptor minimum", what, size.width,
         size.height);
}

/* 单测里的批：与 panfrost_batch 的绘制范围走同一套函数（pan_fb_union_range、
 * pan_fb_job_range），初值与 panfrost_batch_init 相同。 */
struct test_batch {
   struct pan_fb_batch_size fb;
   struct pan_fb_range draw;
};

static struct test_batch
batch_open(unsigned width, unsigned height)
{
   return (struct test_batch){
      .fb = pan_fb_batch_size(width, height),
      .draw = {.minx = ~0u, .miny = ~0u, .maxx = 0, .maxy = 0},
   };
}

/* 一次绘制的范围并进批（panfrost_emit_viewport 的裁剪与
 * panfrost_batch_union_scissor）。 */
static void
batch_draw(struct test_batch *batch, float vp_minx, float vp_miny,
           float vp_maxx, float vp_maxy, const struct pan_fb_range *scissor)
{
   struct pan_fb_range range = pan_fb_clip_range(
      batch->fb, vp_minx, vp_miny, vp_maxx, vp_maxy, scissor);

   batch->draw = pan_fb_union_range(batch->draw, range);
}

/* 提交前片元作业的检查（emit_fragment_job）：范围截到批的尺寸，上界必须大于
 * 下界。返回 false 表示范围为空，片元作业的断言失败。 */
static bool
batch_job_range_ok(struct test_batch *batch, struct pan_fb_range *job)
{
   *job = pan_fb_job_range(batch->fb, batch->draw);
   return !pan_fb_range_empty(*job);
}

/* 几何链 rast 段的处置（pan_cmdstream.c 的 panfrost_batch_empty_fb_rast_range）：
 * 批的范围截到批的尺寸后交给 pan_fb_raster_decide，判为 PAN_FB_NO_PIXELS 时把范围
 * 收成 [0, 1)。返回判定，供逐项核对。 */
static enum pan_fb_raster_action
batch_rast_range(struct test_batch *batch)
{
   struct pan_fb_range draw = pan_fb_job_range(batch->fb, batch->draw);
   const bool empty = pan_fb_range_empty(draw);
   enum pan_fb_raster_action action = pan_fb_raster_decide(
      empty ? 0 : draw.maxx - draw.minx, empty ? 0 : draw.maxy - draw.miny);

   if (action == PAN_FB_NO_PIXELS)
      batch->draw =
         pan_fb_union_range(batch->draw, (struct pan_fb_range){.maxx = 1, .maxy = 1});

   return action;
}

/* 开发板实测的绘制参数：`fl11probe -pipe` 的 `so_stat_stream` 画 MESA_PRIM_POINTS
 * 的 1 个顶点，绑 4 个流输出槽，不绑渲染目标与深度模板视图。批的范围只由帧缓冲、
 * 视口与剪刀定，绘制模式、顶点数与流输出槽不进这个算法；这些取值随绘制记下，断言
 * 失败时一并打出，供与开发板日志对照。 */
struct board_draw {
   enum mesa_prim mode;
   unsigned vertex_count;
   unsigned stream_output_slots;
};

static const char *
board_draw_mode_name(enum mesa_prim mode)
{
   switch (mode) {
   case MESA_PRIM_POINTS:
      return "MESA_PRIM_POINTS";
   default:
      return "another mode";
   }
}

/* `so_stat_stream`（开发板实测的绘制参数，见文件头）：没有附件、视口未设
 * （translate 与 scale 全 0），没有剪刀。前端在 10_x 设备上交 8192×8192。尺寸不改，
 * 绘制范围为空，几何链 rast 段把范围收成 [0, 1)，片元作业截完的上界是 1，提交前的
 * 检查通过。范围为空而不收时 `emit_fragment_job` 的断言 batch->maxx > batch->minx
 * 失败（开发板实测，进程以 -1073740791 退出）。 */
static void
test_board_so_draw(void)
{
   const struct board_draw board = {
      .mode = MESA_PRIM_POINTS,
      .vertex_count = 1,
      .stream_output_slots = 4,
   };
   struct test_batch batch = batch_open(8192, 8192);

   CHECK(batch.fb.width == 8192 && batch.fb.height == 8192,
         "board draw (%s, %u vertices, %u stream output slots, no attachment): "
         "framebuffer 8192x8192 became %ux%u",
         board_draw_mode_name(board.mode), board.vertex_count,
         board.stream_output_slots, batch.fb.width, batch.fb.height);

   batch_draw(&batch, 0.0f, 0.0f, 0.0f, 0.0f, NULL);
   check_range("board draw, no attachment, no viewport", batch.draw, 1, 1, 1, 1);

   CHECK(batch_rast_range(&batch) == PAN_FB_NO_PIXELS,
         "board draw, no attachment, no viewport: the rasterization step does "
         "not report that this draw produces no pixel");

   struct pan_fb_range job = {0};
   bool ok = batch_job_range_ok(&batch, &job);

   CHECK(ok,
         "board draw (%s, %u vertices, %u stream output slots, no attachment): "
         "the fragment job range [%u, %u) x [%u, %u) is empty "
         "(emit_fragment_job would assert batch->maxx > batch->minx)",
         board_draw_mode_name(board.mode), board.vertex_count,
         board.stream_output_slots, job.minx, job.maxx, job.miny, job.maxy);
   check_range("board draw, fragment job", job, 0, 0, 1, 1);
}

/* 没有附件、设了 64×64 的视口与落在视口里的剪刀：按视口与剪刀正常截，与有附件的
 * 帧缓冲同一条规则（改前 10_x 的 0×0 一律收成 [0, 1) 并剪掉全部图元，遮挡查询因此
 * 恒为 0）。别的前端交来 0×0 时尺寸取 1×1，范围截到这一格。 */
static void
test_no_attachment_with_viewport(void)
{
   struct test_batch batch = batch_open(8192, 8192);
   const struct pan_fb_range scissor = {.minx = 16,
                                        .miny = 16,
                                        .maxx = 48,
                                        .maxy = 48};

   batch_draw(&batch, 0.0f, 0.0f, 64.0f, 64.0f, NULL);
   check_range("no attachment, 64x64 viewport", batch.draw, 0, 0, 64, 64);
   check_nonempty("no attachment, 64x64 viewport", batch.draw);

   struct test_batch with_scissor = batch_open(8192, 8192);
   batch_draw(&with_scissor, 0.0f, 0.0f, 64.0f, 64.0f, &scissor);
   check_range("no attachment, 64x64 viewport, scissor inside",
               with_scissor.draw, 16, 16, 48, 48);

   struct pan_fb_range job = {0};
   CHECK(batch_job_range_ok(&with_scissor, &job),
         "no attachment, 64x64 viewport, scissor inside: the fragment job range "
         "[%u, %u) x [%u, %u) is empty",
         job.minx, job.maxx, job.miny, job.maxy);
   check_range("no attachment, 64x64 viewport, scissor inside, fragment job",
               job, 16, 16, 48, 48);

   /* 别的前端的 0×0：尺寸 1×1，64×64 的视口截成 [0, 1) */
   check_size("0x0 from another frontend", 0, 0, 1, 1);
   struct test_batch zero = batch_open(0, 0);
   batch_draw(&zero, 0.0f, 0.0f, 64.0f, 64.0f, NULL);
   check_range("0x0, 64x64 viewport", zero.draw, 0, 0, 1, 1);
}

/* 11_x 设备只绑可读写资源时前端给 16384×16384：尺寸与范围都不改，视口落在 4000
 * 附近时范围也只有视口那么大，片元作业截到同一个尺寸。 */
static void
test_no_attachment_11x(void)
{
   check_size("16384 square, no attachment", 16384, 16384, 16384, 16384);

   struct test_batch batch = batch_open(16384, 16384);
   batch_draw(&batch, 3996.0f, 3996.0f, 4004.0f, 4004.0f, NULL);
   check_range("16384 square, patch at 4000", batch.draw, 3996, 3996, 4004,
               4004);

   struct pan_fb_range job = {0};
   CHECK(batch_job_range_ok(&batch, &job),
         "16384 square, patch at 4000: the fragment job range is empty");
   check_range("16384 square, fragment job", job, 3996, 3996, 4004, 4004);
}

/* 绘制范围为空的这一笔在几何链 rast 段的处置：范围收成 [0, 1)，收完之后必须过提交
 * 前的片元作业检查，只核判决与 [1, 1) 不算数。开发板上停在 `emit_fragment_job` 的
 * 绘制范围断言（进程以 -1073740791 退出）的 `fl11probe -tess` 的 `tess_domain_so`
 * 就是这一形态：16384×16384 的帧缓冲没有附件、没有设视口，绑着像素着色器、只写流
 * 输出。 */
static void
check_empty_rast(const char *what)
{
   char label[128];

   struct test_batch batch = batch_open(16384, 16384);
   batch_draw(&batch, 0.0f, 0.0f, 0.0f, 0.0f, NULL);

   snprintf(label, sizeof(label), "%s, drawn range", what);
   check_range(label, batch.draw, 1, 1, 1, 1);

   /* 改前：范围为空，片元作业的断言失败 */
   struct pan_fb_range broken = {0};
   CHECK(!batch_job_range_ok(&batch, &broken),
         "%s: the fragment job range [%u, %u) x [%u, %u) before the "
         "rasterization step is not empty",
         what, broken.minx, broken.maxx, broken.miny, broken.maxy);

   CHECK(batch_rast_range(&batch) == PAN_FB_NO_PIXELS,
         "%s: the rasterization step does not report that this draw produces no "
         "pixel",
         what);

   snprintf(label, sizeof(label), "%s, after the rasterization step", what);
   check_range(label, batch.draw, 0, 0, 1, 1);

   struct pan_fb_range job = {0};
   CHECK(batch_job_range_ok(&batch, &job),
         "%s: the fragment job range [%u, %u) x [%u, %u) after the rasterization"
         " step is empty (emit_fragment_job would assert)",
         what, job.minx, job.maxx, job.miny, job.maxy);

   snprintf(label, sizeof(label), "%s, fragment job", what);
   check_range(label, job, 0, 0, 1, 1);
}

static void
test_empty_fb_rast(void)
{
   /* 绑着像素着色器而画不到像素：几何链这一路的普通几何着色器绘制必经 pan_gs.c 的
    * panfrost_gs_draw_supported，那里要求像素着色器已编好，开发板上停住的这一笔
    * 就是它。判据不看有没有像素着色器，范围照样收成 [0, 1) */
   check_empty_rast("16384 square, no attachment, no viewport, pixel shader bound");

   /* 11_x 只绑可读写资源时的 16384×16384：视口落在里面时画得到像素，范围不动 */
   struct test_batch uav = batch_open(16384, 16384);
   batch_draw(&uav, 3996.0f, 3996.0f, 4004.0f, 4004.0f, NULL);
   CHECK(batch_rast_range(&uav) == PAN_FB_RASTER,
         "16384 square, patch at 4000: the rasterization step produces no pixel");
   check_range("16384 square, patch at 4000, after the rasterization step",
               uav.draw, 3996, 3996, 4004, 4004);

   /* 别的前端交来 0×0、没有设视口：尺寸取 1×1，范围按同一条规则为空，与
    * 16384×16384 不设视口同样收成 [0, 1) */
   struct test_batch small = batch_open(0, 0);
   batch_draw(&small, 0.0f, 0.0f, 0.0f, 0.0f, NULL);
   CHECK(batch_rast_range(&small) == PAN_FB_NO_PIXELS,
         "0x0, no viewport: the rasterization step does not report that this "
         "draw produces no pixel");
   check_range("0x0, no viewport, after the rasterization step", small.draw, 0,
               0, 1, 1);

   /* 有附件而这一笔整个被剪掉：范围同样为空，同样收成 [0, 1) 让片元作业发得出去。
    * 硬件剪刀框是 pan_fb_scissor_box 收成的一格，这一笔的 IDVS 剔除全部图元、不运行
    * 像素着色器（pan_csf.c 的 csf_emit_draw_state），附件的可见内容不因这次收范围
    * 而变 */
   struct test_batch attached = batch_open(1920, 1080);
   batch_draw(&attached, -100.0f, 0.0f, -50.0f, 1080.0f, NULL);
   check_range("attached, viewport left of the framebuffer", attached.draw, 1, 1,
               1, 1);
   CHECK(batch_rast_range(&attached) == PAN_FB_NO_PIXELS,
         "attached, viewport left of the framebuffer: the rasterization step "
         "does not report that this draw produces no pixel");
   check_range("attached, viewport left of the framebuffer, after the "
               "rasterization step",
               attached.draw, 0, 0, 1, 1);

   struct pan_fb_range job = {0};
   CHECK(batch_job_range_ok(&attached, &job),
         "attached, viewport left of the framebuffer: the fragment job range "
         "[%u, %u) x [%u, %u) after the rasterization step is empty",
         job.minx, job.maxx, job.miny, job.maxy);
   check_range("attached, viewport left of the framebuffer, fragment job", job, 0,
               0, 1, 1);

   /* 有附件、画得到像素：范围不动，可见内容不因上面的处置被丢 */
   struct test_batch visible = batch_open(1920, 1080);
   batch_draw(&visible, 0.0f, 0.0f, 1920.0f, 1080.0f, NULL);
   CHECK(batch_rast_range(&visible) == PAN_FB_RASTER,
         "attached, full viewport: the rasterization step reports that this draw "
         "produces no pixel");
   check_range("attached, full viewport, after the rasterization step",
               visible.draw, 0, 0, 1920, 1080);

   struct pan_fb_range full_job = {0};
   CHECK(batch_job_range_ok(&visible, &full_job),
         "attached, full viewport: the fragment job range is empty");
   check_range("attached, full viewport, fragment job", full_job, 0, 0, 1920,
               1080);
}

/* 有附件的常见取值：视口取整张帧缓冲，范围原样；批的范围超出帧缓冲时截到它。 */
static void
test_attached(void)
{
   check_size("1920x1080", 1920, 1080, 1920, 1080);

   struct test_batch batch = batch_open(1920, 1080);
   batch_draw(&batch, 0.0f, 0.0f, 1920.0f, 1080.0f, NULL);
   check_range("1920x1080, full viewport", batch.draw, 0, 0, 1920, 1080);

   struct pan_fb_range job = {0};
   CHECK(batch_job_range_ok(&batch, &job),
         "1920x1080, full viewport: the fragment job range is empty");
   check_range("1920x1080, fragment job", job, 0, 0, 1920, 1080);

   check_size("1x1", 1, 1, 1, 1);
   struct test_batch one = batch_open(1, 1);
   batch_draw(&one, 0.0f, 0.0f, 1.0f, 1.0f, NULL);
   check_range("1x1, full viewport", one.draw, 0, 0, 1, 1);
}

/* 视口与帧缓冲无交（全在左边界之外）：范围为空，整次绘制不产生片元。 */
static void
test_viewport_outside(void)
{
   struct test_batch batch = batch_open(800, 600);
   batch_draw(&batch, -100.0f, 0.0f, -50.0f, 600.0f, NULL);

   check_range("viewport left of the framebuffer", batch.draw, 1, 1, 1, 1);
}

/* 剪刀：落在视口里时取交集，剪成 0 宽时范围为空。 */
static void
test_scissor(void)
{
   const struct pan_fb_range inside = {.minx = 10,
                                       .miny = 20,
                                       .maxx = 30,
                                       .maxy = 40};
   const struct pan_fb_range zero_width = {.minx = 0,
                                           .miny = 0,
                                           .maxx = 0,
                                           .maxy = 0};

   struct test_batch batch = batch_open(800, 600);
   batch_draw(&batch, 0.0f, 0.0f, 800.0f, 600.0f, &inside);
   check_range("scissor inside", batch.draw, 10, 20, 30, 40);

   struct test_batch zero = batch_open(800, 600);
   batch_draw(&zero, 0.0f, 0.0f, 8.0f, 6.0f, &zero_width);
   check_range("scissor with zero width", zero.draw, 1, 1, 1, 1);
}

/* 视口的浮点坐标按整数截断，并且截到帧缓冲的宽高以内。 */
static void
test_viewport_rounding(void)
{
   struct test_batch fractional = batch_open(800, 600);
   batch_draw(&fractional, 90.75f, 49.5f, 111.25f, 50.5f, NULL);
   check_range("fractional viewport", fractional.draw, 90, 49, 111, 50);

   struct test_batch beyond = batch_open(800, 600);
   batch_draw(&beyond, 0.0f, 0.0f, 1000.0f, 1000.0f, NULL);
   check_range("viewport beyond the framebuffer", beyond.draw, 0, 0, 800, 600);
}

/* 一次绘制跨出帧缓冲（带附件）时，片元作业的范围截到帧缓冲；多次绘制取并。 */
static void
test_job_range_trim(void)
{
   struct test_batch batch = batch_open(800, 600);
   batch_draw(&batch, 0.0f, 0.0f, 1000.0f, 500.0f, NULL);
   batch_draw(&batch, 100.0f, 200.0f, 300.0f, 400.0f, NULL);

   struct pan_fb_range job = {0};
   CHECK(batch_job_range_ok(&batch, &job),
         "trim: the fragment job range is empty");
   check_range("trim, two draws", job, 0, 0, 800, 500);
}

int
main(void)
{
   test_board_so_draw();
   test_no_attachment_with_viewport();
   test_no_attachment_11x();
   test_empty_fb_rast();
   test_attached();
   test_viewport_outside();
   test_scissor();
   test_viewport_rounding();
   test_job_range_trim();

   if (failures) {
      printf("pan_fb_size: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_fb_size: all passed\n");
   return 0;
}
