/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 窗口的寄存器换算与一层请求的核对（rga3_win.c）的主机单测。
 *
 * 期望值取自参考实现的输出，
 * 不取自被测代码：第 4 节的 16 种朝向，第 5 节的 19 对缩放，第 6 节 J1～J7 的
 * 窗口寄存器，第 7 节的六个窗口一侧的拒绝。J1～J7 的请求按第 6 节各行的说明写。
 *
 * 核对五件事：
 *   - 朝向的 16 种组合换成旋转、水平镜像、垂直镜像三个位。
 *   - 每个轴的缩放系数与直通、放大两个模式位，以及倍数界。
 *   - 七份请求的窗口 0 与 J6 的窗口 1 的 12 个寄存器。
 *   - J1～J7 的各层通过核对；裁剪框、朝向、目标矩形与倍数的每个拒绝给出原因码、
 *     字段名与取值。
 *   - 旋转 90 度时缩放按转置后的源长度算。
 * 文档：VID-D11V-RGA
 */

#include <stdio.h>
#include <string.h>

#include "rga3.h"
#include "rga3_priv.h"
#include "rga3_regs.h"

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

/* 第 4 节：顺时针 90 度步数、水平翻转、垂直翻转 → 三个位。 */
static void
test_orientation (void)
{
   static const struct {
      uint32_t rotation, hflip, vflip;
      uint32_t rot, xmirror, ymirror;
   } cases[] = {
      { 0u, 0u, 0u, 0u, 0u, 0u },
      { 0u, 0u, 1u, 0u, 0u, 1u },
      { 0u, 1u, 0u, 0u, 1u, 0u },
      { 0u, 1u, 1u, 0u, 1u, 1u },
      { 1u, 0u, 0u, 1u, 0u, 0u },
      { 1u, 0u, 1u, 1u, 0u, 1u },
      { 1u, 1u, 0u, 1u, 1u, 0u },
      { 1u, 1u, 1u, 1u, 1u, 1u },
      { 2u, 0u, 0u, 0u, 1u, 1u },
      { 2u, 0u, 1u, 0u, 1u, 0u },
      { 2u, 1u, 0u, 0u, 0u, 1u },
      { 2u, 1u, 1u, 0u, 0u, 0u },
      { 3u, 0u, 0u, 1u, 1u, 1u },
      { 3u, 0u, 1u, 1u, 1u, 0u },
      { 3u, 1u, 0u, 1u, 0u, 1u },
      { 3u, 1u, 1u, 1u, 0u, 0u },
   };
   uint32_t i;

   for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint32_t rot = 0xEEu, xmirror = 0xEEu, ymirror = 0xEEu;

      rga3_orient_bits(cases[i].rotation, cases[i].hflip, cases[i].vflip, &rot,
                       &xmirror, &ymirror);
      CHECK(rot == cases[i].rot && xmirror == cases[i].xmirror &&
            ymirror == cases[i].ymirror,
            "rot %u h %u v %u: %u/%u/%u, expected %u/%u/%u",
            cases[i].rotation, cases[i].hflip, cases[i].vflip, rot, xmirror,
            ymirror, cases[i].rot, cases[i].xmirror, cases[i].ymirror);
   }

   /* 三个出参都可以省。 */
   rga3_orient_bits(3u, 0u, 0u, NULL, NULL, NULL);
}

/* 第 5 节：19 对源长与目标长，逐行的系数、两个模式位与倍数界。 */
static void
test_scale (void)
{
   static const struct {
      uint32_t src, dst;
      uint32_t fac;
      uint32_t bypass, up;
      uint32_t ratio_ok;
   } cases[] = {
      { 1920u, 1280u, 0xAAA0u, 0u, 0u, 1u },
      { 1080u,  720u, 0xAA97u, 0u, 0u, 1u },
      { 1280u,  640u, 0x7FE7u, 0u, 0u, 1u },
      {  720u,  360u, 0x7FD3u, 0u, 0u, 1u },
      {  640u, 1248u, 0x832Eu, 0u, 1u, 1u },
      {  480u,  704u, 0xAE6Du, 0u, 1u, 1u },
      { 1920u, 1920u, 0x0000u, 1u, 0u, 1u },
      {    1u,    1u, 0x0000u, 1u, 0u, 1u },
      {  256u,  512u, 0x7FBFu, 0u, 1u, 1u },
      {  128u,  128u, 0x0000u, 1u, 0u, 1u },
      {  472u,  704u, 0xAB84u, 0u, 1u, 1u },
      {  704u,  472u, 0xAB85u, 0u, 0u, 1u },
      {  720u, 1440u, 0x7FE9u, 0u, 1u, 1u },
      {  480u,  960u, 0x7FDDu, 0u, 1u, 1u },
      { 1920u,  240u, 0x1FE3u, 0u, 0u, 1u },
      { 1920u,  239u, 0x1FC0u, 0u, 0u, 0u },
      {   80u,  647u, 0x1F4Eu, 0u, 1u, 1u },
      {   80u,  648u, 0x1F42u, 0u, 1u, 0u },
      {  129u, 1025u, 0x1FFFu, 0u, 1u, 1u },
   };
   uint32_t i;

   for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint32_t bypass = 0xEEu, up = 0xEEu;
      uint32_t fac = rga3_scale_axis(cases[i].src, cases[i].dst, &bypass, &up);

      CHECK(fac == cases[i].fac, "%u -> %u: fac 0x%04X, expected 0x%04X",
            cases[i].src, cases[i].dst, fac, cases[i].fac);
      CHECK(bypass == cases[i].bypass, "%u -> %u: bypass %u, expected %u",
            cases[i].src, cases[i].dst, bypass, cases[i].bypass);
      CHECK(up == cases[i].up, "%u -> %u: up %u, expected %u", cases[i].src,
            cases[i].dst, up, cases[i].up);
      CHECK(rga3_scale_ratio_ok(cases[i].src, cases[i].dst) ==
            cases[i].ratio_ok, "%u -> %u: ratio %u, expected %u",
            cases[i].src, cases[i].dst,
            rga3_scale_ratio_ok(cases[i].src, cases[i].dst),
            cases[i].ratio_ok);
   }
}

/* 第 6 节的一份请求、要核的窗口与这个窗口的 12 个寄存器。 */
struct win_case {
   const char *name;
   struct rga3_job job;
   uint32_t window;                 /* 0 或 1 */
   uint32_t values[RGA3_WIN_REG_COUNT];
};

/* J6 的两层请求，J6 的窗口 0 与窗口 1 两项各取其中的一个窗口。 */
#define J6_LAYERS                                                              \
   .job.layer[0] = {                                                           \
      .src = { RGA3_FMT_NV12, 0x10000000u, 0x101FE000u, 1920u, 1920u, 1080u }, \
      .crop = { 0u, 0u, 1920u, 1080u },                                        \
      .dst = { 0u, 0u, 1920u, 1080u },                                         \
      .cs = RGA3_CS_709_LIMITED,                                               \
      .global_alpha = 255u,                                                    \
   },                                                                          \
   .job.layer[1] = {                                                           \
      .src = { RGA3_FMT_B8G8R8A8, 0x11400000u, 0u, 1024u, 256u, 128u },        \
      .crop = { 0u, 0u, 256u, 128u },                                          \
      .dst = { 100u, 900u, 512u, 128u },                                       \
      .cs = RGA3_CS_RGB_FULL,                                                  \
      .global_alpha = 128u,                                                    \
      .pixel_alpha = 1u,                                                       \
   },                                                                          \
   .job.layer_count = 2u,                                                      \
   .job.out = { RGA3_FMT_B8G8R8X8, 0x20000000u, 0u, 7680u, 1920u, 1080u },     \
   .job.out_rect = { 0u, 0u, 1920u, 1080u },                                   \
   .job.out_cs = RGA3_CS_RGB_FULL,                                             \
   .job.out_alpha = RGA3_ALPHA_OPAQUE

/* 第 6 节 J1～J7 的请求与寄存器。单层请求的第 1 层全 0。 */
static const struct win_case win_cases[] = {
   { .name = "J1",
     .job.layer[0] = {
        .src = { RGA3_FMT_NV12, 0x10000000u, 0x101FE000u, 1920u, 1920u, 1080u },
        .crop = { 0u, 0u, 1920u, 1080u },
        .dst = { 0u, 0u, 1280u, 720u },
        .cs = RGA3_CS_709_LIMITED,
        .global_alpha = 255u,
     },
     .job.layer_count = 1u,
     .job.out = { RGA3_FMT_B8G8R8A8, 0x20000000u, 0u, 5120u, 1280u, 720u },
     .job.out_rect = { 0u, 0u, 1280u, 720u },
     .job.out_cs = RGA3_CS_RGB_FULL,
     .job.out_alpha = RGA3_ALPHA_OPAQUE,
     .window = 0u,
     .values = { 0x05000501u, 0x10000000u, 0x101FE000u, 0x00000000u, 0x000001E0u,
                 0x00000000u, 0x04400780u, 0x00000000u, 0x04380780u, 0x02D00500u,
                 0xAA97AAA0u, 0x000001E0u } },

   { .name = "J2",
     .job.layer[0] = {
        .src = { RGA3_FMT_NV12, 0x10400000u, 0x104F0000u, 1280u, 1280u, 720u },
        .crop = { 0u, 0u, 1280u, 720u },
        .dst = { 0u, 0u, 640u, 360u },
        .cs = RGA3_CS_601_LIMITED,
        .global_alpha = 255u,
     },
     .job.layer_count = 1u,
     .job.out = { RGA3_FMT_NV12, 0x20000000u, 0x20038400u, 640u, 640u, 360u },
     .job.out_rect = { 0u, 0u, 640u, 360u },
     .job.out_cs = RGA3_CS_601_LIMITED,
     .job.out_alpha = RGA3_ALPHA_OPAQUE,
     .window = 0u,
     .values = { 0x00000501u, 0x10400000u, 0x104F0000u, 0x00000000u, 0x00000140u,
                 0x00000000u, 0x02D00500u, 0x00000000u, 0x02D00500u, 0x01680280u,
                 0x7FD37FE7u, 0x00000140u } },

   { .name = "J3",
     .job.layer[0] = {
        .src = { RGA3_FMT_B8G8R8A8, 0x10800000u, 0u, 2560u, 640u, 480u },
        .crop = { 0u, 0u, 640u, 480u },
        .dst = { 0u, 0u, 1248u, 704u },
        .cs = RGA3_CS_RGB_FULL,
        .global_alpha = 255u,
     },
     .job.layer_count = 1u,
     .job.out = { RGA3_FMT_NV12, 0x20000000u, 0x200E1000u, 1280u, 1280u, 720u },
     .job.out_rect = { 16u, 8u, 1248u, 704u },
     .job.out_cs = RGA3_CS_709_LIMITED,
     .job.out_alpha = RGA3_ALPHA_OPAQUE,
     .window = 0u,
     .values = { 0x06A00661u, 0x10800000u, 0x00000000u, 0x00000000u, 0x00000280u,
                 0x00000000u, 0x01E00280u, 0x00000000u, 0x01E00280u, 0x02C004E0u,
                 0xAE6D832Eu, 0x00000280u } },

   { .name = "J4",
     .job.layer[0] = {
        .src = { RGA3_FMT_NV12, 0x10C00000u, 0x10C5A000u, 768u, 720u, 480u },
        .crop = { 8u, 4u, 704u, 472u },
        .dst = { 0u, 0u, 472u, 704u },
        .rotation = 1u,
        .hflip = 1u,
        .cs = RGA3_CS_601_LIMITED,
        .global_alpha = 255u,
     },
     .job.layer_count = 1u,
     .job.out = { RGA3_FMT_R8G8B8A8, 0x20000000u, 0u, 1920u, 480u, 720u },
     .job.out_rect = { 0u, 0u, 472u, 704u },
     .job.out_cs = RGA3_CS_RGB_FULL,
     .job.out_alpha = RGA3_ALPHA_OPAQUE,
     .window = 0u,
     .values = { 0x01530501u, 0x10C00000u, 0x10C5A000u, 0x00000000u, 0x000000C0u,
                 0x00000000u, 0x01E002D0u, 0x00040008u, 0x01D802C0u, 0x02C001D8u,
                 0x00000000u, 0x000000C0u } },

   { .name = "J5",
     .job.layer[0] = {
        .src = { RGA3_FMT_B8G8R8A8, 0x11000000u, 0u, 4096u, 1024u, 768u },
        .crop = { 10u, 20u, 800u, 600u },
        .dst = { 0u, 0u, 800u, 600u },
        .cs = RGA3_CS_RGB_FULL,
        .global_alpha = 255u,
     },
     .job.layer_count = 1u,
     .job.out = { RGA3_FMT_B8G8R8A8, 0x20000000u, 0u, 3200u, 800u, 600u },
     .job.out_rect = { 0u, 0u, 800u, 600u },
     .job.out_cs = RGA3_CS_RGB_FULL,
     .job.out_alpha = RGA3_ALPHA_SOURCE,
     .window = 0u,
     .values = { 0x00500661u, 0x11000000u, 0x00000000u, 0x00000000u, 0x00000400u,
                 0x00000000u, 0x02700330u, 0x0014000Au, 0x02580320u, 0x02580320u,
                 0x00000000u, 0x00000400u } },

   { .name = "J6 win0", J6_LAYERS,
     .window = 0u,
     .values = { 0x05500501u, 0x10000000u, 0x101FE000u, 0x00000000u, 0x000001E0u,
                 0x00000000u, 0x04400780u, 0x00000000u, 0x04380780u, 0x04380780u,
                 0x00000000u, 0x000001E0u } },

   { .name = "J6 win1", J6_LAYERS,
     .window = 1u,
     .values = { 0x00600661u, 0x11400000u, 0x00000000u, 0x00000000u, 0x00000100u,
                 0x00000000u, 0x00800100u, 0x00000000u, 0x00800100u, 0x00800200u,
                 0x00007FBFu, 0x00000100u } },

   { .name = "J7",
     .job.layer[0] = {
        .src = { RGA3_FMT_YUY2, 0x11800000u, 0u, 1440u, 720u, 480u },
        .crop = { 0u, 0u, 720u, 480u },
        .dst = { 0u, 0u, 1440u, 960u },
        .rotation = 2u,
        .cs = RGA3_CS_601_LIMITED,
        .global_alpha = 255u,
     },
     .job.layer_count = 1u,
     .job.out = { RGA3_FMT_B8G8R8A8, 0x20000000u, 0u, 5760u, 1440u, 960u },
     .job.out_rect = { 0u, 0u, 1440u, 960u },
     .job.out_cs = RGA3_CS_RGB_FULL,
     .job.out_alpha = RGA3_ALPHA_OPAQUE,
     .window = 0u,
     .values = { 0x01A62611u, 0x11800000u, 0x00000000u, 0x00000000u, 0x00000168u,
                 0x00000000u, 0x01E002D0u, 0x00000000u, 0x01E002D0u, 0x03C005A0u,
                 0x7FDD7FE9u, 0x00000168u } },
};

/* 第 6 节：七份请求的窗口 0 与 J6 的窗口 1 的 12 个寄存器。色彩转换的三项按
 * 第 6 节的读控制取值作入参传入。 */
static void
test_window_regs (void)
{
   uint32_t i;

   for (i = 0u; i < sizeof(win_cases) / sizeof(win_cases[0]); i++) {
      const struct win_case *c = &win_cases[i];
      uint32_t y2r = (c->values[0] >> RGA3_WIN_Y2R_SHIFT) & 1u;
      uint32_t r2y = (c->values[0] >> RGA3_WIN_R2Y_SHIFT) & 1u;
      uint32_t mode = (c->values[0] >> RGA3_WIN_CSC_MODE_SHIFT) & 3u;
      uint32_t got[RGA3_WIN_REG_COUNT];
      uint32_t k;

      memset(got, 0xEE, sizeof(got));
      rga3_window_regs(&c->job.layer[c->window], y2r, r2y, mode, got);
      for (k = 0u; k < RGA3_WIN_REG_COUNT; k++) {
         CHECK(got[k] == c->values[k], "%s reg %u: 0x%08X, expected 0x%08X",
               c->name, k, got[k], c->values[k]);
      }
   }
}

/* 期望的一层核对结果。field 为 NULL 表示通过。 */
static void
expect_layer (const char *name, const struct rga3_job *job, uint32_t index,
              uint32_t reason, const char *field, uint32_t value)
{
   struct rga3_reject why;
   uint32_t           got;

   memset(&why, 0xEE, sizeof(why));
   got = rga3_layer_check(job, index, &why);
   CHECK(got == reason, "%s: reason %u (%s), expected %u (%s)", name, got,
         rga3_reason_text(got), reason, rga3_reason_text(reason));
   CHECK(why.reason == reason, "%s: out reason %u, expected %u", name,
         why.reason, reason);
   if (field == NULL) {
      CHECK(why.field == NULL, "%s: field '%s', expected none", name,
            why.field != NULL ? why.field : "(null)");
      CHECK(why.value == 0u, "%s: value 0x%x, expected 0", name, why.value);
   } else {
      CHECK(why.field != NULL && strcmp(why.field, field) == 0,
            "%s: field '%s', expected '%s'", name,
            why.field != NULL ? why.field : "(null)", field);
      CHECK(why.value == value, "%s: value 0x%x, expected 0x%x", name,
            why.value, value);
   }
}

/* 第 7 节里窗口一侧的六项拒绝；J1～J7 的各层都通过。 */
static void
test_layer_check (void)
{
   struct rga3_job job;
   uint32_t i;

   for (i = 0u; i < sizeof(win_cases) / sizeof(win_cases[0]); i++) {
      const struct win_case *c = &win_cases[i];

      expect_layer(c->name, &c->job, 0u, RGA3_OK, NULL, 0u);
      if (c->job.layer_count == 2u)
         expect_layer(c->name, &c->job, 1u, RGA3_OK, NULL, 0u);
   }

   /* 裁剪宽 66：低于输入的宽度下限 68。 */
   job = win_cases[0].job;
   job.layer[0].crop.x = 0u;
   job.layer[0].crop.y = 0u;
   job.layer[0].crop.w = 66u;
   job.layer[0].crop.h = 1080u;
   expect_layer("crop width 66", &job, 0u, RGA3_REJ_SIZE, "layer0.crop", 66u);

   /* 4:2:0 的裁剪起点 x 是 1。 */
   job = win_cases[0].job;
   job.layer[0].crop.x = 1u;
   job.layer[0].crop.w = 1918u;
   expect_layer("crop odd x", &job, 0u, RGA3_REJ_PARITY, "layer0.crop", 1u);

   /* 4:2:0 的裁剪高是 1079。 */
   job = win_cases[0].job;
   job.layer[0].crop.h = 1079u;
   expect_layer("crop odd height", &job, 0u, RGA3_REJ_PARITY, "layer0.crop",
                1079u);

   /* 4:2:2 的源不能旋转 90 度。 */
   job = win_cases[0].job;
   job.layer[0].src.format = RGA3_FMT_YUY2;
   job.layer[0].src.y_addr = 0x11800000u;
   job.layer[0].src.c_addr = 0u;
   job.layer[0].src.pitch = 1440u;
   job.layer[0].src.width = 720u;
   job.layer[0].src.height = 480u;
   job.layer[0].crop.x = 0u;
   job.layer[0].crop.y = 0u;
   job.layer[0].crop.w = 720u;
   job.layer[0].crop.h = 480u;
   job.layer[0].dst.w = 720u;
   job.layer[0].dst.h = 720u;
   job.layer[0].rotation = 1u;
   job.out_rect.w = 720u;
   job.out_rect.h = 720u;
   expect_layer("yuy2 rot90", &job, 0u, RGA3_REJ_ROTATION, "layer0.rotation",
                1u);

   /* 1920 缩到 239：小于八分之一。 */
   job = win_cases[0].job;
   job.layer[0].dst.w = 239u;
   job.out_rect.w = 239u;
   expect_layer("downscale to 239", &job, 0u, RGA3_REJ_SCALE, "layer0.dst",
                239u);

   /* 80 放大到 648：大于八倍。 */
   job = win_cases[0].job;
   job.layer[0].crop.w = 80u;
   job.layer[0].dst.w = 648u;
   job.out_rect.w = 648u;
   expect_layer("upscale to 648", &job, 0u, RGA3_REJ_SCALE, "layer0.dst", 648u);
}

/* 旋转 90 度时水平轴对源的高、垂直轴对源的宽：裁剪 704×472 旋转后是 472×704，
 * 目标 704×472 即横向 472→704、纵向 704→472。两个系数取自第 5 节的两行，
 * 高低半字的位序取自第 6 节各行的缩放系数。 */
static void
test_rotated_scale (void)
{
   struct rga3_job job;
   uint32_t got[RGA3_WIN_REG_COUNT];

   memset(&job, 0, sizeof(job));
   job.layer[0].src.format = RGA3_FMT_NV12;
   job.layer[0].src.y_addr = 0x10000000u;
   job.layer[0].src.c_addr = 0x10051200u;      /* 亮度之后 704 × 472 字节 */
   job.layer[0].src.pitch = 704u;
   job.layer[0].src.width = 704u;
   job.layer[0].src.height = 472u;
   job.layer[0].crop.w = 704u;
   job.layer[0].crop.h = 472u;
   job.layer[0].dst.w = 704u;
   job.layer[0].dst.h = 472u;
   job.layer[0].rotation = 1u;
   job.layer[0].cs = RGA3_CS_601_LIMITED;
   job.layer[0].global_alpha = 255u;
   job.layer_count = 1u;
   job.out.format = RGA3_FMT_B8G8R8A8;
   job.out.y_addr = 0x20000000u;
   job.out.pitch = 2816u;
   job.out.width = 704u;
   job.out.height = 472u;
   job.out_rect.w = 704u;
   job.out_rect.h = 472u;
   job.out_cs = RGA3_CS_RGB_FULL;
   job.out_alpha = RGA3_ALPHA_OPAQUE;

   expect_layer("rot90 scale", &job, 0u, RGA3_OK, NULL, 0u);

   memset(got, 0, sizeof(got));
   rga3_window_regs(&job.layer[0], 1u, 0u, 0u, got);
   CHECK(got[10] == 0xAB85AB84u,
         "rot90 scale: SCL_FAC 0x%08X, expected 0xAB85AB84", got[10]);
   /* 使能、半平面、紧凑位、旋转位、水平放大位、Y2R，模式 0；纵向是缩小，
    * 直通与放大两位都是 0。 */
   CHECK(got[0] == 0x01210501u,
         "rot90 scale: RD_CTRL 0x%08X, expected 0x01210501", got[0]);
}

int
main (void)
{
   test_orientation();
   test_scale();
   test_window_regs();
   test_layer_check();
   test_rotated_scale();

   if (failures) {
      printf("rga3_win: %d failed\n", failures);
      return 1;
   }
   printf("rga3_win: all passed\n");
   return 0;
}
