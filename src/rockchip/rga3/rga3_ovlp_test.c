/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 色彩转换的判定、叠加段的 8 个寄存器与 alpha 的核对（rga3_ovlp.c）的主机单测。
 *
 * 期望值取自参考实现的输出，
 * 不取自被测代码：第 3 节的 12 组色彩转换，第 6 节 J1～J7 的 0x180～0x19C，
 * 第 7 节的三个色彩转换拒绝与两个 alpha 拒绝。J1～J7 的请求按第 6 节各行的
 * 说明写。另有一份请求（顶层 B8G8R8X8、全局 alpha 255）的期望值取自参考实现
 * 副本的输出：该副本的 JOBS 末尾加了这一项，其余不变。第 7 节没有以下四项，
 * 它们的期望值由设计文档的"色彩转换"与"叠加与 alpha"两节推出：第 1 层的
 * 色彩转换拒绝、第 0 层的逐像素 alpha、第 1 层的全局 alpha 越界、out_alpha
 * 越界。
 *
 * 核对四件事：
 *   - 12 组色彩转换的 Y2R、R2Y、模式，或原因码。
 *   - 八份请求的叠加段 8 个寄存器。
 *   - 色彩转换拒绝的字段名与取值，即 layer0.cs 与 layer1.cs。
 *   - out_alpha 与各层 alpha 的拒绝；通过时三个出参归零、出参可省。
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

/* 第 3 节：窗口格式与色彩空间、输出格式与色彩空间 → 两个使能位与模式，或原因码。 */
static void
test_csc_bits (void)
{
   static const struct {
      uint32_t win_fmt, win_cs, out_fmt, out_cs;
      uint32_t y2r, r2y, mode;
      uint32_t reason;
   } cases[] = {
      /* YUV 转 RGB：输出全幅 RGB，模式取窗口一侧。 */
      { RGA3_FMT_NV12,     RGA3_CS_601_LIMITED,  RGA3_FMT_B8G8R8A8,
        RGA3_CS_RGB_FULL,  1u, 0u, 0u, RGA3_OK },
      { RGA3_FMT_NV12,     RGA3_CS_601_FULL,     RGA3_FMT_B8G8R8A8,
        RGA3_CS_RGB_FULL,  1u, 0u, 2u, RGA3_OK },
      { RGA3_FMT_NV12,     RGA3_CS_709_LIMITED,  RGA3_FMT_B8G8R8A8,
        RGA3_CS_RGB_FULL,  1u, 0u, 1u, RGA3_OK },
      { RGA3_FMT_NV12,     RGA3_CS_2020_LIMITED, RGA3_FMT_B8G8R8A8,
        RGA3_CS_RGB_FULL,  1u, 0u, 3u, RGA3_OK },
      /* BT.709 全幅没有模式。 */
      { RGA3_FMT_NV12,     RGA3_CS_709_FULL,     RGA3_FMT_B8G8R8A8,
        RGA3_CS_RGB_FULL,  0u, 0u, 0u, RGA3_REJ_CSC_MODE },
      /* 硬件没有有限范围的 RGB 输出。 */
      { RGA3_FMT_NV12,     RGA3_CS_601_LIMITED,  RGA3_FMT_B8G8R8A8,
        RGA3_CS_RGB_LIMITED, 0u, 0u, 0u, RGA3_REJ_RGB_RANGE },
      /* RGB 转 YUV：窗口一侧全幅 RGB，模式取输出一侧。 */
      { RGA3_FMT_B8G8R8A8, RGA3_CS_RGB_FULL,     RGA3_FMT_NV12,
        RGA3_CS_709_LIMITED, 0u, 1u, 1u, RGA3_OK },
      { RGA3_FMT_B8G8R8A8, RGA3_CS_RGB_FULL,     RGA3_FMT_NV12,
        RGA3_CS_601_FULL,  0u, 1u, 2u, RGA3_OK },
      /* 输入是有限范围 RGB，硬件没有这个域。 */
      { RGA3_FMT_B8G8R8A8, RGA3_CS_RGB_LIMITED,  RGA3_FMT_NV12,
        RGA3_CS_709_LIMITED, 0u, 0u, 0u, RGA3_REJ_RGB_RANGE },
      /* 同一个域：不转换，两侧色彩空间相同。 */
      { RGA3_FMT_NV12,     RGA3_CS_709_LIMITED,  RGA3_FMT_NV12,
        RGA3_CS_709_LIMITED, 0u, 0u, 0u, RGA3_OK },
      { RGA3_FMT_NV12,     RGA3_CS_601_LIMITED,  RGA3_FMT_NV12,
        RGA3_CS_709_LIMITED, 0u, 0u, 0u, RGA3_REJ_CSC_SAME_DOMAIN },
      { RGA3_FMT_B8G8R8A8, RGA3_CS_RGB_FULL,     RGA3_FMT_R8G8B8A8,
        RGA3_CS_RGB_FULL,  0u, 0u, 0u, RGA3_OK },
   };
   uint32_t i;

   for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint32_t y2r = 0xEEu, r2y = 0xEEu, mode = 0xEEu;
      uint32_t got = rga3_csc_bits(cases[i].win_fmt, cases[i].win_cs,
                                   cases[i].out_fmt, cases[i].out_cs, &y2r,
                                   &r2y, &mode);

      CHECK(got == cases[i].reason, "csc %u: reason %u (%s), expected %u (%s)",
            i, got, rga3_reason_text(got), cases[i].reason,
            rga3_reason_text(cases[i].reason));
      CHECK(y2r == cases[i].y2r && r2y == cases[i].r2y && mode == cases[i].mode,
            "csc %u: y2r %u r2y %u mode %u, expected %u/%u/%u", i, y2r, r2y,
            mode, cases[i].y2r, cases[i].r2y, cases[i].mode);
   }

   /* 三个出参都可以省。 */
   (void)rga3_csc_bits(RGA3_FMT_NV12, RGA3_CS_601_LIMITED, RGA3_FMT_B8G8R8A8,
                       RGA3_CS_RGB_FULL, NULL, NULL, NULL);
}

/* 第 6 节的一份请求、它的名字与叠加段 8 个寄存器的期望值。单层请求的第 1 层
 * 全 0。 */
struct ovlp_case {
   const char *name;
   struct rga3_job job;
   uint32_t values[RGA3_OVLP_REG_COUNT];
};

/* 两层的请求：底层 NV12 1920×1080，顶层 256×128 放大一倍、放在 (100,900)、
 * 全局 alpha 与逐像素 alpha 由参数给出。输出是 B8G8R8X8。 */
#define TWO_LAYERS(top_format, galpha_value, palpha_value)                     \
   .job.layer[0] = {                                                           \
      .src = { RGA3_FMT_NV12, 0x10000000u, 0x101FE000u, 1920u, 1920u, 1080u }, \
      .crop = { 0u, 0u, 1920u, 1080u },                                        \
      .dst = { 0u, 0u, 1920u, 1080u },                                         \
      .cs = RGA3_CS_709_LIMITED,                                               \
      .global_alpha = 255u,                                                    \
   },                                                                          \
   .job.layer[1] = {                                                           \
      .src = { top_format, 0x11400000u, 0u, 1024u, 256u, 128u },               \
      .crop = { 0u, 0u, 256u, 128u },                                          \
      .dst = { 100u, 900u, 512u, 128u },                                       \
      .cs = RGA3_CS_RGB_FULL,                                                  \
      .global_alpha = galpha_value,                                            \
      .pixel_alpha = palpha_value,                                             \
   },                                                                          \
   .job.layer_count = 2u,                                                      \
   .job.out = { RGA3_FMT_B8G8R8X8, 0x20000000u, 0u, 7680u, 1920u, 1080u },     \
   .job.out_rect = { 0u, 0u, 1920u, 1080u },                                   \
   .job.out_cs = RGA3_CS_RGB_FULL,                                             \
   .job.out_alpha = RGA3_ALPHA_OPAQUE

/* J1～J7 与"顶层 B8G8R8X8、全局 255"一份。期望的第二项到第七项是叠加偏移、
 * 色键下限、色键上限、顶层控制、底层控制、顶层 alpha、底层 alpha。 */
static const struct ovlp_case ovlp_cases[] = {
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
     .values = { 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
                 0x00000000u, 0x00FF0000u, 0x00000000u, 0x00000000u } },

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
     .values = { 0x00000004u, 0x00000000u, 0x00000000u, 0x00000000u,
                 0x00000000u, 0x00FF0000u, 0x00000000u, 0x00000000u } },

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
     .values = { 0x00000004u, 0x00000000u, 0x00000000u, 0x00000000u,
                 0x00000000u, 0x00FF0000u, 0x00000000u, 0x00000000u } },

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
     .values = { 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
                 0x00000000u, 0x00FF0000u, 0x00000000u, 0x00000000u } },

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
     .values = { 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
                 0x00000000u, 0x00000000u, 0x00000000u, 0x00000014u } },

   { .name = "J6", TWO_LAYERS(RGA3_FMT_B8G8R8A8, 128u, 1u),
     .values = { 0x00000010u, 0x03840064u, 0x00000000u, 0x00000000u,
                 0x00800029u, 0x00FF0061u, 0x00000028u, 0x00000060u } },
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
     .values = { 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
                 0x00000000u, 0x00FF0000u, 0x00000000u, 0x00000000u } },

   /* J6 的第 1 层换成 B8G8R8X8：格式带不了逐像素 alpha，全局 alpha 255。混合
    * 方式因此是全局 alpha，顶层控制的不预乘位、因子 1 与全局 255 三处合起来
    * 是 0x00FF0021，顶层 alpha 的因子 1 是 0x20，底层与 J6 相同。 */
   { .name = "two layers, top B8G8R8X8, global 255",
     TWO_LAYERS(RGA3_FMT_B8G8R8X8, 255u, 0u),
     .values = { 0x00000010u, 0x03840064u, 0x00000000u, 0x00000000u,
                 0x00FF0021u, 0x00FF0061u, 0x00000020u, 0x00000060u } },
};

/* 第 6 节：七份请求与"顶层 B8G8R8X8"一份的 0x180～0x19C。 */
static void
test_ovlp_regs (void)
{
   uint32_t i;

   for (i = 0u; i < sizeof(ovlp_cases) / sizeof(ovlp_cases[0]); i++) {
      const struct ovlp_case *c = &ovlp_cases[i];
      uint32_t got[RGA3_OVLP_REG_COUNT];
      uint32_t k;

      memset(got, 0xEE, sizeof(got));
      rga3_ovlp_regs(&c->job, got);
      for (k = 0u; k < RGA3_OVLP_REG_COUNT; k++) {
         CHECK(got[k] == c->values[k], "%s reg %u: 0x%08X, expected 0x%08X",
               c->name, k, got[k], c->values[k]);
      }
   }

   /* 出参可省。 */
   rga3_ovlp_regs(&ovlp_cases[0].job, NULL);
}

/* 期望的拒绝结果。field 为 NULL 表示通过。 */
static void
expect_reject (const char *name, uint32_t got, const struct rga3_reject *why,
               uint32_t reason, const char *field, uint32_t value)
{
   CHECK(got == reason, "%s: reason %u (%s), expected %u (%s)", name, got,
         rga3_reason_text(got), reason, rga3_reason_text(reason));
   CHECK(why->reason == reason, "%s: out reason %u, expected %u", name,
         why->reason, reason);
   if (field == NULL) {
      CHECK(why->field == NULL, "%s: field '%s', expected none", name,
            why->field != NULL ? why->field : "(null)");
      CHECK(why->value == 0u, "%s: value 0x%x, expected 0", name, why->value);
   } else {
      CHECK(why->field != NULL && strcmp(why->field, field) == 0,
            "%s: field '%s', expected '%s'", name,
            why->field != NULL ? why->field : "(null)", field);
      CHECK(why->value == value, "%s: value 0x%x, expected 0x%x", name,
            why->value, value);
   }
}

/* 第 7 节的三项色彩转换拒绝，字段名取 layer0.cs。 */
static void
test_csc_check (void)
{
   struct rga3_job job;
   struct rga3_reject why;
   uint32_t got;

   /* BT.709 全幅：没有对应的模式。 */
   job = ovlp_cases[0].job;
   job.layer[0].cs = RGA3_CS_709_FULL;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_layer_csc_check(&job, 0u, &why);
   expect_reject("cs 709F", got, &why, RGA3_REJ_CSC_MODE, "layer0.cs",
                 RGA3_CS_709_FULL);

   /* 输出要有限范围的 RGB。 */
   job = ovlp_cases[0].job;
   job.out_cs = RGA3_CS_RGB_LIMITED;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_layer_csc_check(&job, 0u, &why);
   expect_reject("out cs RGBL", got, &why, RGA3_REJ_RGB_RANGE, "layer0.cs",
                 RGA3_CS_709_LIMITED);

   /* NV12 转 NV12：同一个域，两侧的色彩空间不同。 */
   job = ovlp_cases[0].job;
   job.out.format = RGA3_FMT_NV12;
   job.out.c_addr = 0x20000000u + 1280u * 720u;
   job.out.pitch = 1280u;
   job.out_cs = RGA3_CS_709_LIMITED;
   job.layer[0].cs = RGA3_CS_601_LIMITED;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_layer_csc_check(&job, 0u, &why);
   expect_reject("nv12 601L to 709L", got, &why, RGA3_REJ_CSC_SAME_DOMAIN,
                 "layer0.cs", RGA3_CS_601_LIMITED);

   /* 第 1 层的拒绝用 layer1.cs：输出改为 NV12，第 1 层是有限范围 RGB。 */
   job = ovlp_cases[5].job;
   job.out.format = RGA3_FMT_NV12;
   job.out.c_addr = 0x20000000u + 1920u * 1080u;
   job.out_cs = RGA3_CS_709_LIMITED;
   job.layer[1].cs = RGA3_CS_RGB_LIMITED;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_layer_csc_check(&job, 1u, &why);
   expect_reject("J6 layer1 limited RGB", got, &why, RGA3_REJ_RGB_RANGE,
                 "layer1.cs", RGA3_CS_RGB_LIMITED);

   /* 各层通过：第 0 层都做颜色转换，J6 的第 1 层同域。 */
   {
      uint32_t i;

      for (i = 0u; i < sizeof(ovlp_cases) / sizeof(ovlp_cases[0]); i++) {
         const struct ovlp_case *c = &ovlp_cases[i];

         memset(&why, 0xEE, sizeof(why));
         got = rga3_layer_csc_check(&c->job, 0u, &why);
         expect_reject(c->name, got, &why, RGA3_OK, NULL, 0u);
         if (c->job.layer_count == 2u) {
            memset(&why, 0xEE, sizeof(why));
            got = rga3_layer_csc_check(&c->job, 1u, &why);
            expect_reject(c->name, got, &why, RGA3_OK, NULL, 0u);
         }
      }
   }
}

/* out_alpha 与各层 alpha 的核对：第 7 节的两项拒绝，加上通过的各份请求。 */
static void
test_alpha_check (void)
{
   struct rga3_job job;
   struct rga3_reject why;
   uint32_t got;
   uint32_t i;

   /* NV12 输入配输出取输入 alpha：输入格式不带 alpha。 */
   job = ovlp_cases[0].job;
   job.out_alpha = RGA3_ALPHA_SOURCE;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_out_alpha_check(&job, &why);
   expect_reject("alpha source with nv12 input", got, &why, RGA3_REJ_ALPHA,
                 "job.out_alpha", RGA3_ALPHA_SOURCE);

   /* 第 0 层的全局 alpha 是 128：底层只能是不透明的 255。 */
   job = ovlp_cases[0].job;
   job.layer[0].global_alpha = 128u;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_layer_alpha_check(&job, 0u, &why);
   expect_reject("layer0 global alpha 128", got, &why, RGA3_REJ_ALPHA,
                 "layer0.alpha", 128u);

   /* 第 0 层请求逐像素 alpha：底层不参与混合。 */
   job = ovlp_cases[0].job;
   job.layer[0].pixel_alpha = 1u;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_layer_alpha_check(&job, 0u, &why);
   expect_reject("layer0 pixel alpha", got, &why, RGA3_REJ_ALPHA,
                 "layer0.alpha", 1u);

   /* 第 1 层的全局 alpha 是 256：写不进 8 位字段。 */
   job = ovlp_cases[5].job;
   job.layer[1].global_alpha = 256u;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_layer_alpha_check(&job, 1u, &why);
   expect_reject("layer1 global alpha 256", got, &why, RGA3_REJ_ALPHA,
                 "layer1.alpha", 256u);

   /* out_alpha 不是枚举里的两个取值。 */
   job = ovlp_cases[0].job;
   job.out_alpha = 2u;
   memset(&why, 0xEE, sizeof(why));
   got = rga3_out_alpha_check(&job, &why);
   expect_reject("out alpha 2", got, &why, RGA3_REJ_ALPHA, "job.out_alpha", 2u);

   /* 各份请求的 alpha 都通过：J5 取输入的 alpha，J6 的第 1 层全局 128 合法。 */
   for (i = 0u; i < sizeof(ovlp_cases) / sizeof(ovlp_cases[0]); i++) {
      const struct ovlp_case *c = &ovlp_cases[i];

      memset(&why, 0xEE, sizeof(why));
      got = rga3_out_alpha_check(&c->job, &why);
      expect_reject(c->name, got, &why, RGA3_OK, NULL, 0u);
      memset(&why, 0xEE, sizeof(why));
      got = rga3_layer_alpha_check(&c->job, 0u, &why);
      expect_reject(c->name, got, &why, RGA3_OK, NULL, 0u);
      if (c->job.layer_count == 2u) {
         memset(&why, 0xEE, sizeof(why));
         got = rga3_layer_alpha_check(&c->job, 1u, &why);
         expect_reject(c->name, got, &why, RGA3_OK, NULL, 0u);
      }
   }

   /* 出参可省。 */
   (void)rga3_out_alpha_check(&ovlp_cases[0].job, NULL);
   (void)rga3_layer_alpha_check(&ovlp_cases[0].job, 0u, NULL);
   (void)rga3_layer_csc_check(&ovlp_cases[0].job, 0u, NULL);
}

int
main (void)
{
   test_csc_bits();
   test_ovlp_regs();
   test_csc_check();
   test_alpha_check();

   if (failures) {
      printf("rga3_ovlp: %d failed\n", failures);
      return 1;
   }
   printf("rga3_ovlp: all passed\n");
   return 0;
}
