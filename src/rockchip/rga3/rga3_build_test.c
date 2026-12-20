/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 一次请求的总核对与写表（rga3_build.c）以及写出段（rga3_wr.c）的主机单测。
 *
 * 期望值不取自被测代码，而是取自入库的 rga3_vectors_data.h（由
 * rga3_vectors_import.py 生成）：J1～J7 的七张完整写表逐条核对偏移、标志与值，
 * 26 个核对用例的原因短词与字段名。请求本身写在下面，顺序与生成的数据相同
 * （用例的说明串也逐项核对，顺序错了会报出来）。
 *
 * 核对六件事：
 *   - J1～J7 经 rga3_build 的 48 条与向量数据逐条相同，表头取单元 7、格式
 *     0x500、条目数 48、标志 0，本地整表核对通过。
 *   - 26 个用例经 rga3_check 的原因短词与字段名与向量数据相同，其中三例通过。
 *   - 同一请求连续调两次 rga3_build，两张表逐字节相同。
 *   - 层数 0 与 3 回 layers、字段 job.layer_count。
 *   - 拒绝时出参的表全 0、条目数 0。
 *   - 第 1 层的目标矩形越出输出矩形（26 个用例数据没有这一条，见
 *     test_layer1_dst）。
 * 文档：VID-D11V-RGA
 */

#include <stdio.h>
#include <string.h>

#include "rga3.h"
#include "rga3_vectors_data.h"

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

/* 第 6 节 J1～J7 的请求，与向量数据里的七张写表一一对应。单层请求的第 1 层
 * 全 0。 */
static const struct rga3_job build_jobs[RGA3_VECTOR_TABLE_COUNT] = {
   /* J1：NV12 1920×1080、BT.709 有限 → BGRA 1280×720、输出不透明。 */
   { .layer = { { .src = { RGA3_FMT_NV12, 0x10000000u, 0x101FE000u, 1920u,
                           1920u, 1080u },
                  .crop = { 0u, 0u, 1920u, 1080u },
                  .dst = { 0u, 0u, 1280u, 720u },
                  .cs = RGA3_CS_709_LIMITED,
                  .global_alpha = 255u } },
     .layer_count = 1u,
     .out = { RGA3_FMT_B8G8R8A8, 0x20000000u, 0u, 5120u, 1280u, 720u },
     .out_rect = { 0u, 0u, 1280u, 720u },
     .out_cs = RGA3_CS_RGB_FULL,
     .out_alpha = RGA3_ALPHA_OPAQUE },

   /* J2：NV12 1280×720、BT.601 有限 → NV12 640×360，两侧同域同色彩空间。 */
   { .layer = { { .src = { RGA3_FMT_NV12, 0x10400000u, 0x104F0000u, 1280u,
                           1280u, 720u },
                  .crop = { 0u, 0u, 1280u, 720u },
                  .dst = { 0u, 0u, 640u, 360u },
                  .cs = RGA3_CS_601_LIMITED,
                  .global_alpha = 255u } },
     .layer_count = 1u,
     .out = { RGA3_FMT_NV12, 0x20000000u, 0x20038400u, 640u, 640u, 360u },
     .out_rect = { 0u, 0u, 640u, 360u },
     .out_cs = RGA3_CS_601_LIMITED,
     .out_alpha = RGA3_ALPHA_OPAQUE },

   /* J3：BGRA 640×480 → NV12 1280×720 的 (16,8) 处 1248×704，BT.709 有限。 */
   { .layer = { { .src = { RGA3_FMT_B8G8R8A8, 0x10800000u, 0u, 2560u, 640u,
                           480u },
                  .crop = { 0u, 0u, 640u, 480u },
                  .dst = { 0u, 0u, 1248u, 704u },
                  .cs = RGA3_CS_RGB_FULL,
                  .global_alpha = 255u } },
     .layer_count = 1u,
     .out = { RGA3_FMT_NV12, 0x20000000u, 0x200E1000u, 1280u, 1280u, 720u },
     .out_rect = { 16u, 8u, 1248u, 704u },
     .out_cs = RGA3_CS_709_LIMITED,
     .out_alpha = RGA3_ALPHA_OPAQUE },

   /* J4：NV12 720×480 裁剪 (8,4,704,472)、BT.601 有限 → RGBA 472×704，旋转
    * 90 度再水平翻转。 */
   { .layer = { { .src = { RGA3_FMT_NV12, 0x10C00000u, 0x10C5A000u, 768u, 720u,
                           480u },
                  .crop = { 8u, 4u, 704u, 472u },
                  .dst = { 0u, 0u, 472u, 704u },
                  .rotation = 1u,
                  .hflip = 1u,
                  .cs = RGA3_CS_601_LIMITED,
                  .global_alpha = 255u } },
     .layer_count = 1u,
     .out = { RGA3_FMT_R8G8B8A8, 0x20000000u, 0u, 1920u, 480u, 720u },
     .out_rect = { 0u, 0u, 472u, 704u },
     .out_cs = RGA3_CS_RGB_FULL,
     .out_alpha = RGA3_ALPHA_OPAQUE },

   /* J5：BGRA 1024×768 裁剪 (10,20,800,600) → BGRA 800×600，不缩放，输出取
    * 输入的逐像素 alpha。 */
   { .layer = { { .src = { RGA3_FMT_B8G8R8A8, 0x11000000u, 0u, 4096u, 1024u,
                           768u },
                  .crop = { 10u, 20u, 800u, 600u },
                  .dst = { 0u, 0u, 800u, 600u },
                  .cs = RGA3_CS_RGB_FULL,
                  .global_alpha = 255u } },
     .layer_count = 1u,
     .out = { RGA3_FMT_B8G8R8A8, 0x20000000u, 0u, 3200u, 800u, 600u },
     .out_rect = { 0u, 0u, 800u, 600u },
     .out_cs = RGA3_CS_RGB_FULL,
     .out_alpha = RGA3_ALPHA_SOURCE },

   /* J6：两层。底层 NV12 1920×1080、BT.709 有限 → BGRX 1920×1080；顶层 BGRA
    * 256×128 放大到 512×128 放在 (100,900)，全局 alpha 128、逐像素参与。 */
   { .layer = { { .src = { RGA3_FMT_NV12, 0x10000000u, 0x101FE000u, 1920u,
                           1920u, 1080u },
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
     .out_alpha = RGA3_ALPHA_OPAQUE },

   /* J7：YUY2 720×480、BT.601 有限 → BGRA 1440×960，旋转 180 度。 */
   { .layer = { { .src = { RGA3_FMT_YUY2, 0x11800000u, 0u, 1440u, 720u, 480u },
                  .crop = { 0u, 0u, 720u, 480u },
                  .dst = { 0u, 0u, 1440u, 960u },
                  .rotation = 2u,
                  .cs = RGA3_CS_601_LIMITED,
                  .global_alpha = 255u } },
     .layer_count = 1u,
     .out = { RGA3_FMT_B8G8R8A8, 0x20000000u, 0u, 5760u, 1440u, 960u },
     .out_rect = { 0u, 0u, 1440u, 960u },
     .out_cs = RGA3_CS_RGB_FULL,
     .out_alpha = RGA3_ALPHA_OPAQUE },
};

/* J1 的请求，第 7 节的 26 个用例都以它为底再改一处。 */
static struct rga3_job
base_job (void)
{
   struct rga3_job job;

   memset(&job, 0, sizeof(job));
   job.layer[0].src.format = RGA3_FMT_NV12;
   job.layer[0].src.y_addr = 0x10000000u;
   job.layer[0].src.c_addr = 0x101FE000u;
   job.layer[0].src.pitch = 1920u;
   job.layer[0].src.width = 1920u;
   job.layer[0].src.height = 1080u;
   job.layer[0].crop.w = 1920u;
   job.layer[0].crop.h = 1080u;
   job.layer[0].dst.w = 1280u;
   job.layer[0].dst.h = 720u;
   job.layer[0].cs = RGA3_CS_709_LIMITED;
   job.layer[0].global_alpha = 255u;
   job.layer_count = 1u;
   job.out.format = RGA3_FMT_B8G8R8A8;
   job.out.y_addr = 0x20000000u;
   job.out.pitch = 5120u;
   job.out.width = 1280u;
   job.out.height = 720u;
   job.out_rect.w = 1280u;
   job.out_rect.h = 720u;
   job.out_cs = RGA3_CS_RGB_FULL;
   job.out_alpha = RGA3_ALPHA_OPAQUE;
   return job;
}

/* 每个用例改动的那一处，顺序与 rga3_vectors_data.h 的 26 个变体相同。格式一类用
 * DXGI 的值经 rga3_format_from_dxgi 换算，与调用方给出的取值路径一致。 */
static void
modify_out_p010 (struct rga3_job *job)
{
   job->out.format = rga3_format_from_dxgi(104u);
}

static void
modify_out_r16g16b16a16_float (struct rga3_job *job)
{
   job->out.format = rga3_format_from_dxgi(10u);
}

static void
modify_in_ayuv (struct rga3_job *job)
{
   job->layer[0].src.format = rga3_format_from_dxgi(100u);
}

static void
modify_in_p010 (struct rga3_job *job)
{
   job->layer[0].src.format = rga3_format_from_dxgi(104u);
}

static void
modify_out_yuy2 (struct rga3_job *job)
{
   job->out.format = RGA3_FMT_YUY2;
}

static void
modify_out_pitch_5128 (struct rga3_job *job)
{
   job->out.pitch = 5128u;
}

static void
modify_in_pitch_32784 (struct rga3_job *job)
{
   job->layer[0].src.pitch = 32784u;
}

static void
modify_in_chroma_unaligned (struct rga3_job *job)
{
   job->layer[0].src.c_addr = 0x10FF0008u;
}

static void
modify_in_luma_at_limit (struct rga3_job *job)
{
   job->layer[0].src.y_addr = 0xFFE00000u;
}

static void
modify_crop_width_66 (struct rga3_job *job)
{
   job->layer[0].crop.w = 66u;
}

static void
modify_crop_odd_x (struct rga3_job *job)
{
   job->layer[0].crop.x = 1u;
   job->layer[0].crop.w = 1918u;
}

static void
modify_crop_odd_height (struct rga3_job *job)
{
   job->layer[0].crop.h = 1079u;
}

/* 1920 → 239：缩小超过 8 倍。目标宽同时写进输出矩形，先过"第 0 层的目标矩形
 * 等于输出矩形"这一步。 */
static void
modify_downscale_239 (struct rga3_job *job)
{
   job->layer[0].dst.w = 239u;
   job->out_rect.w = 239u;
}

static void
modify_downscale_240 (struct rga3_job *job)
{
   job->layer[0].dst.w = 240u;
   job->out_rect.w = 240u;
}

static void
modify_upscale_648 (struct rga3_job *job)
{
   job->layer[0].crop.w = 80u;
   job->layer[0].dst.w = 648u;
   job->out_rect.w = 648u;
}

static void
modify_upscale_647 (struct rga3_job *job)
{
   job->layer[0].crop.w = 80u;
   job->layer[0].dst.w = 647u;
   job->out_rect.w = 647u;
}

static void
modify_cs_709_full (struct rga3_job *job)
{
   job->layer[0].cs = RGA3_CS_709_FULL;
}

static void
modify_out_cs_rgb_limited (struct rga3_job *job)
{
   job->out_cs = RGA3_CS_RGB_LIMITED;
}

static void
modify_dst_not_out_rect (struct rga3_job *job)
{
   job->layer[0].dst.h = 718u;
}

/* 起点 x 2 个像素、每像素 4 字节，即 8 字节，不是 16 的倍数；表面宽与行距跟着
 * 放宽，让前面的核对都通过。 */
static void
modify_out_rect_x_2 (struct rga3_job *job)
{
   job->out.width = 1290u;
   job->out.pitch = 5168u;
   job->out_rect.x = 2u;
}

static void
modify_out_rect_x_4 (struct rga3_job *job)
{
   job->out.width = 1284u;
   job->out.pitch = 5136u;
   job->out_rect.x = 4u;
}

static void
modify_out_alpha_source (struct rga3_job *job)
{
   job->out_alpha = RGA3_ALPHA_SOURCE;
}

static void
modify_layer0_alpha_128 (struct rga3_job *job)
{
   job->layer[0].global_alpha = 128u;
}

/* YUY2 的源旋转 90 度：裁剪与目标矩形跟着换成 4:2:2 的尺寸。 */
static void
modify_yuy2_rot90 (struct rga3_job *job)
{
   job->layer[0].src.format = RGA3_FMT_YUY2;
   job->layer[0].src.y_addr = 0x11800000u;
   job->layer[0].src.c_addr = 0u;
   job->layer[0].src.pitch = 1440u;
   job->layer[0].src.width = 720u;
   job->layer[0].src.height = 480u;
   job->layer[0].crop.x = 0u;
   job->layer[0].crop.w = 720u;
   job->layer[0].crop.h = 480u;
   job->layer[0].dst.w = 720u;
   job->layer[0].dst.h = 720u;
   job->layer[0].rotation = 1u;
   job->layer[0].cs = RGA3_CS_601_LIMITED;
   job->out_rect.w = 720u;
   job->out_rect.h = 720u;
}

/* 输出改成 NV12，矩形宽 1279（奇数）。 */
static void
modify_out_nv12_odd_width (struct rga3_job *job)
{
   job->out.format = RGA3_FMT_NV12;
   job->out.c_addr = 0x20000000u + 1280u * 720u;
   job->out.pitch = 1280u;
   job->layer[0].dst.w = 1279u;
   job->out_rect.w = 1279u;
   job->out_cs = RGA3_CS_709_LIMITED;
}

/* 输出改成 NV12，两侧同域但色彩空间不同。 */
static void
modify_nv12_csc_mismatch (struct rga3_job *job)
{
   job->out.format = RGA3_FMT_NV12;
   job->out.c_addr = 0x20000000u + 1280u * 720u;
   job->out.pitch = 1280u;
   job->out_cs = RGA3_CS_709_LIMITED;
   job->layer[0].cs = RGA3_CS_601_LIMITED;
}

static const struct {
   const char *name;
   void (*modify)(struct rga3_job *job);
} verdict_cases[] = {
   { "out format P010", modify_out_p010 },
   { "out format R16G16B16A16_FLOAT", modify_out_r16g16b16a16_float },
   { "in format AYUV", modify_in_ayuv },
   { "in format P010", modify_in_p010 },
   { "out format YUY2 (write side has no YUY2 in the table)", modify_out_yuy2 },
   { "out pitch 5128 (not 16-aligned)", modify_out_pitch_5128 },
   { "in pitch 32784 (> 32768)", modify_in_pitch_32784 },
   { "in chroma address 0x10FF0008 (not 16-aligned)",
     modify_in_chroma_unaligned },
   { "in luma address 0xFFE00000", modify_in_luma_at_limit },
   { "crop width 66 (< 68)", modify_crop_width_66 },
   { "crop odd x 1 for nv12", modify_crop_odd_x },
   { "crop odd height 1079 for nv12", modify_crop_odd_height },
   { "downscale 1920 -> 239 (below 1/8)", modify_downscale_239 },
   { "downscale 1920 -> 240 (exactly 1/8, allowed)", modify_downscale_240 },
   { "upscale 80 -> 648 (above 8x)", modify_upscale_648 },
   { "upscale 80 -> 647 (allowed)", modify_upscale_647 },
   { "cs 709F (no mode)", modify_cs_709_full },
   { "out cs RGBL (limited RGB)", modify_out_cs_rgb_limited },
   { "layer0 dst not equal to out rect", modify_dst_not_out_rect },
   { "out rect x 2 for bgra (8 bytes, not 16-aligned)", modify_out_rect_x_2 },
   { "out rect x 4 for bgra (16 bytes, allowed)", modify_out_rect_x_4 },
   { "alpha source with nv12 input", modify_out_alpha_source },
   { "layer0 global alpha 128", modify_layer0_alpha_128 },
   { "yuy2 input rot90", modify_yuy2_rot90 },
   { "output nv12 rect odd width 1279", modify_out_nv12_odd_width },
   { "nv12 -> nv12 with 601L -> 709L (same domain, different cs)",
     modify_nv12_csc_mismatch },
};

/* 第 6 节：七张写表逐条核对。 */
static void
test_build_tables (void)
{
   RKG_VID_SUB_PRIV table;
   struct rga3_reject why;
   uint32_t t;
   uint32_t i;

   for (t = 0u; t < RGA3_VECTOR_TABLE_COUNT; t++) {
      const struct rga3_vector_table *vec = &rga3_vector_tables[t];

      memset(&table, 0xEE, sizeof(table));
      memset(&why, 0xEE, sizeof(why));
      CHECK(rga3_build(&build_jobs[t], &table, &why) == RGA3_OK,
            "%s was rejected: %s at %s", vec->name, rga3_reason_text(why.reason),
            why.field != NULL ? why.field : "(null)");
      CHECK(why.reason == RGA3_OK, "%s: out reason %u", vec->name, why.reason);

      CHECK(table.Magic == RKG_VID_SUB_PRIV_MAGIC, "%s: magic 0x%x", vec->name,
            table.Magic);
      CHECK(table.Unit == RKG_VID_SUB_UNIT_RGA3, "%s: unit %u", vec->name,
            table.Unit);
      CHECK(table.Format == RKG_VID_SUB_FMT_RGA3, "%s: format 0x%x", vec->name,
            table.Format);
      CHECK(table.Count == RGA3_VECTOR_ENTRY_COUNT, "%s: count %u", vec->name,
            table.Count);
      CHECK(table.Flags == 0u, "%s: flags 0x%x", vec->name, table.Flags);

      for (i = 0u; i < RGA3_VECTOR_ENTRY_COUNT; i++) {
         const struct rga3_vector_entry *e = &vec->entries[i];

         CHECK(table.Entry[i].Reg == e->offset,
               "%s entry %u: reg 0x%x, expected 0x%x", vec->name, i,
               table.Entry[i].Reg, e->offset);
         CHECK(table.Entry[i].Flags == e->flags,
               "%s entry %u (0x%x): flags 0x%x, expected 0x%x", vec->name, i,
               e->offset, table.Entry[i].Flags, e->flags);
         CHECK(table.Entry[i].Value == e->value,
               "%s entry %u (0x%x): value 0x%08X, expected 0x%08X", vec->name,
               i, e->offset, table.Entry[i].Value, e->value);
      }

      for (i = 1u; i < RGA3_VECTOR_ENTRY_COUNT; i++)
         CHECK(table.Entry[i - 1u].Reg < table.Entry[i].Reg,
               "%s entry %u is not ascending", vec->name, i);
   }
}

/* 第 7 节：26 个用例的原因短词与字段名。 */
static void
test_check_verdicts (void)
{
   uint32_t i;

   CHECK(sizeof(verdict_cases) / sizeof(verdict_cases[0]) ==
         RGA3_VECTOR_VERDICT_COUNT, "the case list has %u items",
         (uint32_t)(sizeof(verdict_cases) / sizeof(verdict_cases[0])));

   for (i = 0u; i < RGA3_VECTOR_VERDICT_COUNT &&
                   i < sizeof(verdict_cases) / sizeof(verdict_cases[0]); i++) {
      const struct rga3_vector_verdict *v = &rga3_vector_verdicts[i];
      struct rga3_job job = base_job();
      struct rga3_reject why;
      uint32_t reason;

      /* 说明串逐项相同：用例的顺序与 rga3_vectors_data.h 的变体顺序一致。 */
      CHECK(strcmp(verdict_cases[i].name, v->name) == 0,
            "case %u is '%s', the reference says '%s'", i, verdict_cases[i].name,
            v->name);

      verdict_cases[i].modify(&job);
      memset(&why, 0xEE, sizeof(why));
      reason = rga3_check(&job, &why);
      CHECK(reason == why.reason, "case %u: reason %u, out reason %u", i, reason,
            why.reason);
      CHECK(strcmp(rga3_reason_text(reason), v->reason) == 0,
            "case %u ('%s'): %s, expected %s", i, v->name,
            rga3_reason_text(reason), v->reason);
      if (v->field[0] == '\0') {
         CHECK(why.field == NULL, "case %u ('%s'): field '%s', expected none", i,
               v->name, why.field != NULL ? why.field : "(null)");
      } else {
         CHECK(why.field != NULL && strcmp(why.field, v->field) == 0,
               "case %u ('%s'): field '%s', expected '%s'", i, v->name,
               why.field != NULL ? why.field : "(null)", v->field);
      }
   }
}

/* 同一请求连续两次写表：两张表逐字节相同，即没有漏写的字段。 */
static void
test_repeatable (void)
{
   RKG_VID_SUB_PRIV first, second;

   memset(&first, 0xEE, sizeof(first));
   memset(&second, 0x55, sizeof(second));
   CHECK(rga3_build(&build_jobs[5], &first, NULL) == RGA3_OK,
         "J6 without an out parameter");
   CHECK(rga3_build(&build_jobs[5], &second, NULL) == RGA3_OK,
         "J6 without an out parameter, second run");
   CHECK(memcmp(&first, &second, sizeof(first)) == 0,
         "two runs on the same request differ");
}

/* 层数只收 1 与 2。 */
static void
test_layer_count (void)
{
   static const uint32_t counts[] = { 0u, 3u };
   RKG_VID_SUB_PRIV table;
   struct rga3_reject why;
   uint32_t i;

   for (i = 0u; i < sizeof(counts) / sizeof(counts[0]); i++) {
      struct rga3_job job = base_job();

      job.layer_count = counts[i];
      memset(&why, 0xEE, sizeof(why));
      CHECK(rga3_check(&job, &why) == RGA3_REJ_LAYERS,
            "layer count %u was accepted", counts[i]);
      CHECK(why.field != NULL && strcmp(why.field, "job.layer_count") == 0,
            "layer count %u: field '%s'", counts[i],
            why.field != NULL ? why.field : "(null)");
      CHECK(why.value == counts[i], "layer count %u: value %u", counts[i],
            why.value);

      memset(&table, 0xEE, sizeof(table));
      CHECK(rga3_build(&job, &table, &why) == RGA3_REJ_LAYERS,
            "layer count %u was accepted by rga3_build", counts[i]);
      CHECK(table.Count == 0u, "layer count %u: count %u", counts[i],
            table.Count);
   }
}

/* 拒绝时出参的表全 0：调用方看到条目数 0 就知道这张表不可用。 */
static void
test_rejected_table (void)
{
   RKG_VID_SUB_PRIV table, zero;
   struct rga3_reject why;
   struct rga3_job job = base_job();

   job.out.pitch = 5128u;                    /* 不是 16 的倍数 */
   memset(&table, 0xEE, sizeof(table));
   memset(&zero, 0, sizeof(zero));
   memset(&why, 0xEE, sizeof(why));
   CHECK(rga3_build(&job, &table, &why) == RGA3_REJ_PITCH,
         "the unaligned pitch was accepted: %s", rga3_reason_text(why.reason));
   CHECK(why.field != NULL && strcmp(why.field, "out.pitch") == 0,
         "field '%s', expected 'out.pitch'",
         why.field != NULL ? why.field : "(null)");
   CHECK(table.Magic == 0u && table.Version == 0u && table.Unit == 0u &&
         table.Format == 0u && table.Count == 0u && table.Flags == 0u,
         "the rejected table has a header: unit %u, format 0x%x, count %u",
         table.Unit, table.Format, table.Count);
   CHECK(memcmp(&table, &zero, sizeof(table)) == 0,
         "the rejected table is not all zero");
}

/* 第 1 层的目标矩形越出输出矩形。26 个用例数据只覆盖第 0 层的
 * 目标矩形不等于输出矩形这一条，因此这一项的期望值按核对次序推出：第 1 层的
 * dst 须落在输出矩形内，越界回 rect、字段 layer1.dst、
 * 取值是起点加尺寸。这里取 J6 的两层请求，把顶层的宽从 512 放到 1824：起点 100
 * 加 1824 得 1924，超过输出宽 1920。 */
static void
test_layer1_dst (void)
{
   RKG_VID_SUB_PRIV table;
   struct rga3_reject why;
   struct rga3_job job = build_jobs[5];

   job.layer[1].dst.w = 1824u;
   memset(&why, 0xEE, sizeof(why));
   CHECK(rga3_check(&job, &why) == RGA3_REJ_RECT,
         "a dst beyond the output rect was accepted: %s",
         rga3_reason_text(why.reason));
   CHECK(why.field != NULL && strcmp(why.field, "layer1.dst") == 0,
         "field '%s', expected 'layer1.dst'",
         why.field != NULL ? why.field : "(null)");
   CHECK(why.value == 1924u, "value %u, expected 1924", why.value);

   /* 拒绝之后同一份请求再写表：表同样清零。 */
   memset(&table, 0xEE, sizeof(table));
   CHECK(rga3_build(&job, &table, &why) == RGA3_REJ_RECT, "build accepted it");
   CHECK(table.Count == 0u, "count %u, expected 0", table.Count);
}

int
main (void)
{
   test_build_tables();
   test_check_verdicts();
   test_repeatable();
   test_layer_count();
   test_rejected_table();
   test_layer1_dst();

   if (failures) {
      printf("rga3_build: %d failed\n", failures);
      return 1;
   }
   printf("rga3_build: all passed\n");
   return 0;
}
