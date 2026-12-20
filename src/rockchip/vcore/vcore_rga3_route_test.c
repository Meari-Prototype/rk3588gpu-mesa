/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_rga3_route_test.c -- vcore_rga3_route.h/.c 的主机单测（C 编译，证明
 * C 与 C++ 都能用这份头）。
 *
 * 分组：
 *   1. 基准：一层 NV12 1920×1080、BT.709 有限 → BGRA 1280×720、整幅、不透明。
 *      出参的 rga3_job 与参考实现 rga3_lib_ref.py 的 J1 请求逐项相同（写表
 *      库的单测用它核过 48 条写表，见 rga3_build_test.c 的 J1）。
 *   2. 环境：开关、节点、停用。
 *   3. 层数：0、3。
 *   4. 输出：两种不支持的格式、三种不可用的表面、换不成的色彩空间。
 *   5. 背景：目标矩形超出、目标矩形小于输出目标矩形。
 *   6. 每一层：按场取行、滤镜、传输特性、原色、输入格式（P010、AYUV）、
 *      输入表面不是线性、第 0 层的平面 alpha 与像素 alpha、换不成的色彩空间。
 *   7. alpha 填充：BACKGROUND 背景 alpha 0.5、DESTINATION、SOURCE_STREAM 的
 *      六种情形（第 0 流带 alpha、第 0 流不带 alpha、指定流不在本次的层、
 *      两层中指定的流不带 alpha、只一层而指定的不是第 0 流、指定流 1 而只有
 *      一层）、表外的模式；B8G8R8X8 输出配 DESTINATION 通过并不透明。
 *   8. 两层：参考实现的 J6（NV12 整幅 + BGRA 256×128 放大到 (100,900)、平面
 *      alpha 0.5、逐像素 alpha），出参的 rga3_job 与 J6 逐项相同、global_alpha
 *      为 128。
 *   9. 交库：输出目标矩形起点 (2,0) 的 BGRA（8 字节偏移）→ lib-align；YUY2
 *      旋转 90 度 → lib-rotation；字段与取值取库的出参。
 *  10. 原因码短词逐项。
 *
 * 真实输入：J1、J6 的请求与 rga3_build_test.c 的同一份（参考实现第 6 节）；
 * 库的两种拒绝的字段与取值取参考实现第 7 节的同一组变体；不支持的格式与
 * DXGI 的原值取 shared/dxgiformat.h（P010 104、AYUV 100、R10G10B10A2 24、
 * R16G16B16A16_FLOAT 10）。
 *
 * 构建：src/rockchip/vcore/meson.build 的 rkvcore_rga3_route（仅 x64 host）。
 * 文档：VID-D11V-RGA
 */

#include <stdio.h>
#include <string.h>

#include "rga3.h"
#include "vcore_rga3_route.h"

static int g_pass;
static int g_fail;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (cond) {                                                              \
         g_pass++;                                                             \
      } else {                                                                 \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         g_fail++;                                                             \
      }                                                                        \
   } while (0)

/* ---- 构造中立描述 ---- */

static struct vcore_rga3_surf
mk_surf(uint32_t y_addr, uint32_t c_addr, uint32_t pitch, uint32_t width,
        uint32_t height)
{
   struct vcore_rga3_surf s;

   s.valid = 1u;
   s.linear = 1u;
   s.y_addr = y_addr;
   s.c_addr = c_addr;
   s.pitch = pitch;
   s.width = width;
   s.height = height;
   return s;
}

static void
set_rect(int32_t r[4], int32_t l, int32_t t, int32_t rr, int32_t b)
{
   r[0] = l;
   r[1] = t;
   r[2] = rr;
   r[3] = b;
}

/* J1 的输入：一层 NV12 1920×1080、BT.709 有限 → BGRA 1280×720、整幅、
 * 输出不透明。 */
static struct vcore_rga3_route_in
base(void)
{
   struct vcore_rga3_route_in in;
   struct vcore_rga3_route_layer *l = &in.layer[0];

   memset(&in, 0, sizeof(in));
   in.allowed = 1u;
   in.node = 1u;
   in.disabled = 0u;
   in.layer_count = 1u;

   l->index = 0u;
   l->dxgi_format = 103u; /* DXGI_FORMAT_NV12 */
   l->has_alpha = 0u;
   l->surf = mk_surf(0x10000000u, 0x101FE000u, 1920u, 1920u, 1080u);
   set_rect(l->src, 0, 0, 1920, 1080);
   set_rect(l->dst, 0, 0, 1280, 720);
   l->rotation = 0u;
   l->hflip = 0u;
   l->vflip = 0u;
   l->progressive = 1u;
   l->filters = 0u;
   l->transfer = 0u;
   l->primaries_differ = 0u;
   l->cs = RGA3_CS_709_LIMITED;
   l->plane_alpha = 1.0f;
   l->pixel_alpha = 0u;

   in.out_dxgi_format = 87u; /* DXGI_FORMAT_B8G8R8A8_UNORM */
   in.out_has_alpha = 1u;
   in.out_cs = RGA3_CS_RGB_FULL;
   in.out_surf = mk_surf(0x20000000u, 0u, 5120u, 1280u, 720u);
   set_rect(in.target, 0, 0, 1280, 720);
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_OPAQUE;
   in.alpha_stream = 0u;
   in.background_alpha_one = 1u;
   return in;
}

/* ---- 断言 ---- */

static void
check_reason(const char *name, const struct vcore_rga3_route_in *in,
             uint32_t want)
{
   struct vcore_rga3_route_out out;
   uint32_t got = vcore_rga3_route(in, &out);

   CHECK(got == want && out.reason == want, "%s: reason %u (%s), want %u (%s)",
         name, got, vcore_rga3_route_text(got), want,
         vcore_rga3_route_text(want));
}

static void
check_detail(const char *name, const struct vcore_rga3_route_in *in,
             uint32_t want, const char *want_field, uint32_t want_value,
             uint32_t want_stream)
{
   struct vcore_rga3_route_out out;
   uint32_t got = vcore_rga3_route(in, &out);

   CHECK(got == want && out.reason == want, "%s: reason %u (%s), want %u (%s)",
         name, got, vcore_rga3_route_text(got), want,
         vcore_rga3_route_text(want));
   CHECK(out.field && strcmp(out.field, want_field) == 0,
         "%s: field \"%s\", want \"%s\"", name,
         out.field ? out.field : "(null)", want_field);
   CHECK(out.value == want_value, "%s: value %u, want %u", name, out.value,
         want_value);
   CHECK(out.stream == want_stream, "%s: stream %u, want %u", name,
         out.stream, want_stream);
}

/* J1 的请求，与 rga3_build_test.c 的同一份。 */
static const struct rga3_job JOB_J1 = {
   .layer = { { .src = { RGA3_FMT_NV12, 0x10000000u, 0x101FE000u, 1920u, 1920u,
                         1080u },
                .crop = { 0u, 0u, 1920u, 1080u },
                .dst = { 0u, 0u, 1280u, 720u },
                .cs = RGA3_CS_709_LIMITED,
                .global_alpha = 255u } },
   .layer_count = 1u,
   .out = { RGA3_FMT_B8G8R8A8, 0x20000000u, 0u, 5120u, 1280u, 720u },
   .out_rect = { 0u, 0u, 1280u, 720u },
   .out_cs = RGA3_CS_RGB_FULL,
   .out_alpha = RGA3_ALPHA_OPAQUE,
};

/* J6 的请求：底层 NV12 1920×1080、BT.709 有限 → BGRX 整幅；顶层 BGRA
 * 256×128 放大到 512×128 放在 (100,900)，全局 alpha 128、逐像素参与。 */
static const struct rga3_job JOB_J6 = {
   .layer = { { .src = { RGA3_FMT_NV12, 0x10000000u, 0x101FE000u, 1920u, 1920u,
                         1080u },
                .crop = { 0u, 0u, 1920u, 1080u },
                .dst = { 0u, 0u, 1920u, 1080u },
                .cs = RGA3_CS_709_LIMITED,
                .global_alpha = 255u },
              { .src = { RGA3_FMT_B8G8R8A8, 0x11400000u, 0u, 1024u, 256u,
                         128u },
                .crop = { 0u, 0u, 256u, 128u },
                .dst = { 100u, 900u, 512u, 128u },
                .cs = RGA3_CS_RGB_FULL,
                .global_alpha = 128u,
                .pixel_alpha = 1u } },
   .layer_count = 2u,
   .out = { RGA3_FMT_B8G8R8X8, 0x20000000u, 0u, 7680u, 1920u, 1080u },
   .out_rect = { 0u, 0u, 1920u, 1080u },
   .out_cs = RGA3_CS_RGB_FULL,
   .out_alpha = RGA3_ALPHA_OPAQUE,
};

static void
test_baseline(void)
{
   struct vcore_rga3_route_in in = base();
   struct vcore_rga3_route_out out;
   uint32_t got = vcore_rga3_route(&in, &out);

   CHECK(got == VCORE_RGA3_ROUTE_OK && out.reason == VCORE_RGA3_ROUTE_OK,
         "baseline: reason %u (%s)", got, vcore_rga3_route_text(got));
   CHECK(out.field == NULL, "baseline: field should be null");
   CHECK(out.stream == VCORE_RGA3_ROUTE_STREAM_OUTPUT,
         "baseline: stream %u", out.stream);
   CHECK(memcmp(&out.job, &JOB_J1, sizeof(JOB_J1)) == 0,
         "baseline: job differs from the reference J1 request");
}

static void
test_environment(void)
{
   struct vcore_rga3_route_in in;

   in = base();
   in.allowed = 0u;
   check_detail("switch", &in, VCORE_RGA3_ROUTE_SWITCH, "allowed", 0u,
                VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.node = 0u;
   check_detail("no-node", &in, VCORE_RGA3_ROUTE_NO_NODE, "node", 0u,
                VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.disabled = 1u;
   check_detail("disabled", &in, VCORE_RGA3_ROUTE_DISABLED, "disabled", 1u,
                VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   /* 三个原因同时成立时按次序取第一个：开关在前。 */
   in = base();
   in.allowed = 0u;
   in.node = 0u;
   in.disabled = 1u;
   check_reason("order switch first", &in, VCORE_RGA3_ROUTE_SWITCH);
}

static void
test_layers(void)
{
   struct vcore_rga3_route_in in;

   in = base();
   in.layer_count = 0u;
   check_detail("no-layer", &in, VCORE_RGA3_ROUTE_NO_LAYER, "layer_count", 0u,
                VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.layer_count = 3u;
   in.layer[1] = in.layer[0];
   in.layer[1].index = 1u;
   in.layer[2] = in.layer[0];
   in.layer[2].index = 2u;
   check_detail("layers", &in, VCORE_RGA3_ROUTE_LAYERS, "layer_count", 3u,
                VCORE_RGA3_ROUTE_STREAM_OUTPUT);
}

static void
test_output(void)
{
   struct vcore_rga3_route_in in;

   in = base();
   in.out_dxgi_format = 24u; /* DXGI_FORMAT_R10G10B10A2_UNORM */
   check_detail("out R10G10B10A2", &in, VCORE_RGA3_ROUTE_OUT_FORMAT,
                "output.format", 24u, VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.out_dxgi_format = 10u; /* DXGI_FORMAT_R16G16B16A16_FLOAT */
   check_detail("out RGBA16F", &in, VCORE_RGA3_ROUTE_OUT_FORMAT,
                "output.format", 10u, VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.out_dxgi_format = 107u; /* DXGI_FORMAT_YUY2：库的写侧不收 */
   check_detail("out YUY2", &in, VCORE_RGA3_ROUTE_OUT_FORMAT, "output.format",
                107u, VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.out_surf.valid = 0u;
   check_detail("out surface invalid", &in, VCORE_RGA3_ROUTE_OUT_SURFACE,
                "output.surface", 1u, VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.out_surf.linear = 0u;
   check_detail("out surface not linear", &in, VCORE_RGA3_ROUTE_OUT_SURFACE,
                "output.surface", 2u, VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.out_surf.y_addr = 0u;
   check_detail("out surface no address", &in, VCORE_RGA3_ROUTE_OUT_SURFACE,
                "output.surface", 3u, VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.out_dxgi_format = 103u; /* NV12 输出没有色度地址 */
   in.out_surf = mk_surf(0x20000000u, 0u, 1280u, 1280u, 720u);
   in.out_cs = RGA3_CS_601_LIMITED;
   check_detail("out surface no chroma address", &in,
                VCORE_RGA3_ROUTE_OUT_SURFACE, "output.surface", 3u,
                VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.out_cs = VCORE_RGA3_CS_NONE;
   check_detail("out cs", &in, VCORE_RGA3_ROUTE_CS, "output.cs",
                VCORE_RGA3_CS_NONE, VCORE_RGA3_ROUTE_STREAM_OUTPUT);
}

static void
test_background(void)
{
   struct vcore_rga3_route_in in;

   in = base();
   set_rect(in.layer[0].dst, 0, 0, 1282, 720); /* 右边超出 2 像素 */
   check_detail("clip", &in, VCORE_RGA3_ROUTE_CLIP, "layer.dst", 4u, 0u);

   in = base();
   set_rect(in.layer[0].dst, 0, 36, 1280, 684); /* 上下各留 36 像素 */
   check_detail("background", &in, VCORE_RGA3_ROUTE_BACKGROUND, "layer.dst",
                2u | 8u, 0u);
}

static void
test_layer_flags(void)
{
   struct vcore_rga3_route_in in;

   in = base();
   in.layer[0].progressive = 0u;
   check_detail("deinterlace", &in, VCORE_RGA3_ROUTE_DEINTERLACE,
                "layer.progressive", 0u, 0u);

   in = base();
   in.layer[0].filters = VCORE_RGA3_ROUTE_FILTER_BRIGHTNESS;
   check_detail("filter", &in, VCORE_RGA3_ROUTE_FILTER, "layer.filters", 1u,
                0u);

   in = base();
   in.layer[0].transfer = 1u;
   check_detail("transfer", &in, VCORE_RGA3_ROUTE_TRANSFER, "layer.transfer",
                1u, 0u);

   in = base();
   in.layer[0].primaries_differ = 1u;
   check_detail("primaries", &in, VCORE_RGA3_ROUTE_PRIMARIES,
                "layer.primaries", 1u, 0u);

   /* 第 1 层的流号写进 stream，字段与取值仍是这一层的。 */
   in = base();
   in.layer_count = 2u;
   in.layer[1] = in.layer[0];
   in.layer[1].index = 1u;
   in.layer[1].filters = VCORE_RGA3_ROUTE_FILTER_SATURATION;
   check_detail("layer1 filter", &in, VCORE_RGA3_ROUTE_FILTER, "layer.filters",
                8u, 1u);
}

static void
test_layer_inputs(void)
{
   struct vcore_rga3_route_in in;

   in = base();
   in.layer[0].dxgi_format = 104u; /* DXGI_FORMAT_P010 */
   check_detail("in P010", &in, VCORE_RGA3_ROUTE_IN_FORMAT, "layer.format",
                104u, 0u);

   in = base();
   in.layer[0].dxgi_format = 100u; /* DXGI_FORMAT_AYUV */
   check_detail("in AYUV", &in, VCORE_RGA3_ROUTE_IN_FORMAT, "layer.format",
                100u, 0u);

   in = base();
   in.layer[0].surf.linear = 0u;
   check_detail("in surface not linear", &in, VCORE_RGA3_ROUTE_IN_SURFACE,
                "layer.surface", 2u, 0u);

   in = base();
   in.layer[0].surf.valid = 0u;
   check_detail("in surface invalid", &in, VCORE_RGA3_ROUTE_IN_SURFACE,
                "layer.surface", 1u, 0u);

   in = base();
   in.layer[0].surf.c_addr = 0u;
   check_detail("in surface no chroma", &in, VCORE_RGA3_ROUTE_IN_SURFACE,
                "layer.surface", 3u, 0u);

   in = base();
   in.layer[0].plane_alpha = 0.5f;
   check_detail("layer0 plane alpha", &in, VCORE_RGA3_ROUTE_BLEND,
                "layer.alpha", 128u, 0u);

   in = base();
   in.layer[0].pixel_alpha = 1u;
   check_detail("layer0 pixel alpha", &in, VCORE_RGA3_ROUTE_BLEND,
                "layer.alpha", 1u, 0u);

   in = base();
   in.layer[0].cs = VCORE_RGA3_CS_NONE;
   check_detail("layer cs", &in, VCORE_RGA3_ROUTE_CS, "layer.cs",
                VCORE_RGA3_CS_NONE, 0u);

   /* 第 1 层的平面 alpha 与像素 alpha 允许。 */
   in = base();
   in.layer_count = 2u;
   in.layer[1] = in.layer[0];
   in.layer[1].index = 1u;
   in.layer[1].plane_alpha = 0.5f;
   in.layer[1].pixel_alpha = 1u;
   check_reason("layer1 alpha allowed", &in, VCORE_RGA3_ROUTE_OK);
}

static void
test_alpha_fill(void)
{
   struct vcore_rga3_route_in in;
   struct vcore_rga3_route_out out;
   uint32_t got;

   in = base();
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_BACKGROUND;
   in.background_alpha_one = 0u;
   check_detail("alpha background 0.5", &in, VCORE_RGA3_ROUTE_ALPHA_FILL,
                "alpha_fill", (uint32_t)VCORE_RGA3_ROUTE_ALPHA_BACKGROUND,
                VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_BACKGROUND;
   in.background_alpha_one = 1u;
   check_reason("alpha background 1", &in, VCORE_RGA3_ROUTE_OK);

   in = base();
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_DESTINATION;
   check_detail("alpha destination", &in, VCORE_RGA3_ROUTE_ALPHA_FILL,
                "alpha_fill", (uint32_t)VCORE_RGA3_ROUTE_ALPHA_DESTINATION,
                VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   in = base();
   in.alpha_fill = 4u; /* 表外的模式 */
   check_detail("alpha bad mode", &in, VCORE_RGA3_ROUTE_ALPHA_FILL,
                "alpha_fill", 4u, VCORE_RGA3_ROUTE_STREAM_OUTPUT);

   /* 流号与 layer[] 的下标不同时按流号找指定的层。
    * (a) 只启用流 1，SOURCE_STREAM 指定流 0（不在本次的层）→ alpha-fill。 */
   in = base();
   in.layer[0].index = 1u;
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM;
   in.alpha_stream = 0u;
   check_detail("alpha stream not in layers", &in, VCORE_RGA3_ROUTE_ALPHA_FILL,
                "alpha_stream", 0u, 0u);

   /* (b) 两层分别为流 0 与流 1，指定流 1、流 1 是 NV12 不带 alpha → 不透明。 */
   in = base();
   in.layer_count = 2u;
   in.layer[1] = in.layer[0];
   in.layer[1].index = 1u;
   set_rect(in.layer[1].src, 0, 0, 256, 128);
   set_rect(in.layer[1].dst, 100, 100, 356, 228);
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM;
   in.alpha_stream = 1u;
   got = vcore_rga3_route(&in, &out);
   CHECK(got == VCORE_RGA3_ROUTE_OK && out.job.out_alpha == RGA3_ALPHA_OPAQUE,
         "alpha stream 1 without alpha: reason %u (%s), out_alpha %u", got,
         vcore_rga3_route_text(got), out.job.out_alpha);

   /* (c) 只启用流 1、只一层、流 1 输入 BGRA 带 alpha，指定流 1 → alpha-fill：
    * 指定的不是第 0 流。 */
   in = base();
   in.layer[0].index = 1u;
   in.layer[0].dxgi_format = 87u; /* BGRA */
   in.layer[0].has_alpha = 1u;
   in.layer[0].surf = mk_surf(0x10000000u, 0u, 5120u, 1280u, 720u);
   in.layer[0].cs = RGA3_CS_RGB_FULL;
   set_rect(in.layer[0].src, 0, 0, 1280, 720);
   set_rect(in.layer[0].dst, 0, 0, 1280, 720);
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM;
   in.alpha_stream = 1u;
   check_detail("alpha stream 1 not stream 0", &in,
                VCORE_RGA3_ROUTE_ALPHA_FILL, "alpha_stream", 1u, 1u);

   /* (d) SOURCE_STREAM：流 0、只一层、输入 BGRA 带 alpha → 取输入。 */
   in = base();
   in.layer[0].dxgi_format = 87u; /* BGRA */
   in.layer[0].has_alpha = 1u;
   in.layer[0].surf = mk_surf(0x10000000u, 0u, 5120u, 1280u, 720u);
   in.layer[0].cs = RGA3_CS_RGB_FULL;
   set_rect(in.layer[0].src, 0, 0, 1280, 720);
   set_rect(in.layer[0].dst, 0, 0, 1280, 720);
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM;
   in.alpha_stream = 0u;
   got = vcore_rga3_route(&in, &out);
   CHECK(got == VCORE_RGA3_ROUTE_OK && out.job.out_alpha == RGA3_ALPHA_SOURCE,
         "alpha source stream: reason %u (%s), out_alpha %u", got,
         vcore_rga3_route_text(got), out.job.out_alpha);

   /* SOURCE_STREAM：流 0 是 NV12，不带 alpha → 不透明。 */
   in = base();
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM;
   in.alpha_stream = 0u;
   got = vcore_rga3_route(&in, &out);
   CHECK(got == VCORE_RGA3_ROUTE_OK && out.job.out_alpha == RGA3_ALPHA_OPAQUE,
         "alpha source stream no alpha: reason %u (%s), out_alpha %u", got,
         vcore_rga3_route_text(got), out.job.out_alpha);

   /* SOURCE_STREAM：指定流 1 而只有一层 → alpha-fill。 */
   in = base();
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM;
   in.alpha_stream = 1u;
   check_detail("alpha stream missing", &in, VCORE_RGA3_ROUTE_ALPHA_FILL,
                "alpha_stream", 1u, 1u);

   /* 输出 B8G8R8X8（不带 alpha）配 DESTINATION → 通过，不透明。 */
   in = base();
   in.out_dxgi_format = 88u; /* DXGI_FORMAT_B8G8R8X8_UNORM */
   in.out_has_alpha = 0u;
   in.out_surf = mk_surf(0x20000000u, 0u, 7680u, 1920u, 1080u);
   set_rect(in.layer[0].dst, 0, 0, 1920, 1080);
   set_rect(in.target, 0, 0, 1920, 1080);
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_DESTINATION;
   got = vcore_rga3_route(&in, &out);
   CHECK(got == VCORE_RGA3_ROUTE_OK && out.job.out_alpha == RGA3_ALPHA_OPAQUE,
         "x8r8g8b8 destination: reason %u (%s), out_alpha %u", got,
         vcore_rga3_route_text(got), out.job.out_alpha);
}

static void
test_two_layers(void)
{
   struct vcore_rga3_route_in in = base();
   struct vcore_rga3_route_out out;
   uint32_t got;

   in.layer_count = 2u;
   in.layer[0].dst[2] = 1920;
   in.layer[0].dst[3] = 1080;
   in.layer[1] = in.layer[0];
   in.layer[1].index = 1u;
   in.layer[1].dxgi_format = 87u; /* BGRA */
   in.layer[1].has_alpha = 1u;
   in.layer[1].surf = mk_surf(0x11400000u, 0u, 1024u, 256u, 128u);
   set_rect(in.layer[1].src, 0, 0, 256, 128);
   set_rect(in.layer[1].dst, 100, 900, 612, 1028);
   in.layer[1].cs = RGA3_CS_RGB_FULL;
   in.layer[1].plane_alpha = 0.5f;
   in.layer[1].pixel_alpha = 1u;

   in.out_dxgi_format = 88u; /* BGRX */
   in.out_has_alpha = 0u;
   in.out_surf = mk_surf(0x20000000u, 0u, 7680u, 1920u, 1080u);
   set_rect(in.target, 0, 0, 1920, 1080);

   got = vcore_rga3_route(&in, &out);
   CHECK(got == VCORE_RGA3_ROUTE_OK && out.reason == VCORE_RGA3_ROUTE_OK,
         "two layers: reason %u (%s)", got, vcore_rga3_route_text(got));
   CHECK(memcmp(&out.job, &JOB_J6, sizeof(JOB_J6)) == 0,
         "two layers: job differs from the reference J6 request");
   CHECK(out.job.layer[1].global_alpha == 128u, "two layers: global_alpha %u",
         out.job.layer[1].global_alpha);
}

static void
test_library(void)
{
   struct vcore_rga3_route_in in;
   struct vcore_rga3_route_out out;
   uint32_t got;

   /* 输出目标矩形起点 (2,0) 的 BGRA：8 字节偏移，不是 16 的倍数。 */
   in = base();
   set_rect(in.layer[0].dst, 2, 0, 1282, 720);
   set_rect(in.target, 2, 0, 1282, 720);
   in.out_surf = mk_surf(0x20000000u, 0u, 5168u, 1292u, 720u);
   got = vcore_rga3_route(&in, &out);
   CHECK(got == VCORE_RGA3_ROUTE_LIB && out.lib_reason == RGA3_REJ_ALIGN,
         "lib-align: reason %u (%s), lib %u (%s)", got,
         vcore_rga3_route_text(got), out.lib_reason,
         rga3_reason_text(out.lib_reason));
   CHECK(out.field && strcmp(out.field, "out.rect.x") == 0,
         "lib-align: field \"%s\"", out.field ? out.field : "(null)");
   CHECK(out.value == 2u, "lib-align: value %u", out.value);
   CHECK(out.stream == VCORE_RGA3_ROUTE_STREAM_OUTPUT, "lib-align: stream %u",
         out.stream);

   /* YUY2 源旋转 90 度：库不收 4:2:2 的旋转。 */
   in = base();
   in.layer[0].dxgi_format = 107u; /* YUY2 */
   in.layer[0].surf = mk_surf(0x11800000u, 0u, 1440u, 720u, 480u);
   set_rect(in.layer[0].src, 0, 0, 720, 480);
   set_rect(in.layer[0].dst, 0, 0, 480, 720);
   set_rect(in.target, 0, 0, 480, 720);
   in.layer[0].rotation = 1u;
   in.layer[0].cs = RGA3_CS_601_LIMITED;
   in.out_surf = mk_surf(0x20000000u, 0u, 1920u, 480u, 720u);
   got = vcore_rga3_route(&in, &out);
   CHECK(got == VCORE_RGA3_ROUTE_LIB && out.lib_reason == RGA3_REJ_ROTATION,
         "lib-rotation: reason %u (%s), lib %u (%s)", got,
         vcore_rga3_route_text(got), out.lib_reason,
         rga3_reason_text(out.lib_reason));
   CHECK(out.field && strcmp(out.field, "layer0.rotation") == 0,
         "lib-rotation: field \"%s\"", out.field ? out.field : "(null)");
   CHECK(out.value == 1u, "lib-rotation: value %u", out.value);
   CHECK(out.stream == 0u, "lib-rotation: stream %u", out.stream);
}

static void
test_reason_text(void)
{
   static const char *const texts[VCORE_RGA3_ROUTE_REASON_COUNT] = {
      "ok",          "switch",    "no-node",   "disabled", "no-layer",
      "layers",      "out-format", "out-surface", "cs",     "clip",
      "background",  "deinterlace", "filter",  "transfer", "primaries",
      "in-format",   "in-surface", "blend",    "alpha-fill", "lib",
   };

   for (uint32_t i = 0; i < VCORE_RGA3_ROUTE_REASON_COUNT; i++)
      CHECK(strcmp(vcore_rga3_route_text(i), texts[i]) == 0,
            "text(%u) = \"%s\", want \"%s\"", i, vcore_rga3_route_text(i),
            texts[i]);
   CHECK(strcmp(vcore_rga3_route_text(0x1234u), "unknown") == 0,
         "text(out of table) should be unknown");
}

int
main(void)
{
   test_baseline();
   test_environment();
   test_layers();
   test_output();
   test_background();
   test_layer_flags();
   test_layer_inputs();
   test_alpha_fill();
   test_two_layers();
   test_library();
   test_reason_text();

   if (g_fail) {
      printf("vcore_rga3_route: %d check(s) failed\n", g_fail);
      return 1;
   }
   printf("vcore_rga3_route: all passed\n");
   return 0;
}
