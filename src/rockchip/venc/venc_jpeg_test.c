/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * JPEG 编码配置核对、分段计划、寄存器映像与结果判定的单测：十六组尺寸的分段
 * 计划（编码方向的宏块数、段数、各段行数与首行、DRI、头长、每段的输出缓冲建
 * 议、实际用的量化表），拒绝路径（原因码、字段名、取值、细分与表的下标，并
 * 核对拒绝时计划整个清 0 与判定次序的先后），六种输入的行距与平面偏移的通过
 * 用例，原因码短名；每段的寄存器映像（1080p 不分段与分段、六种输入、旋转、
 * 裁剪填充与映像的拒绝），码流尾，结果环一项的判定与结果原因码短名；映像发成
 * 单元 6 的写表（条目数与偏移、地址标志的条目随用到的平面、输出地址的两条拒
 * 绝）。数值期望取自参考实现第 4、5、6 节；全部在进程内运行，不访问硬件。
 * 文档：VID-ENC-JPEG
 */

#include <stdio.h>
#include <string.h>

#include "vepu121_regs.h"
#include "venc_jpeg.h"
#include "venc_wtab.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* ===================== 分段计划 ===================== */

/*
 * 十六组分段计划：缺省 NV12、行距 = align(Width, 256)、Plane1Offset = 行距 ×
 * align16(Height)（都按输入方向）、Q90，MaxParts 与旋转照各行。行数、首行与
 * 每段缓冲只列实际段数的那些槽，其余槽期望 0。
 */
typedef struct PLAN_CASE {
   uint32_t Width, Height, MaxParts, Rotation;
   uint32_t MbW, MbH, Parts;
   uint32_t Rows[4];
   uint32_t FirstRow[4];
   uint32_t Dri;
   uint32_t PartCap[4];
} PLAN_CASE;

static const PLAN_CASE plan_cases[] = {
   /* 1280×720 是小图（We × He ≤ 1280 × 720 且 He ≤ 720）：不分段。 */
   { 1280,  720, 4, 0,   80,  45, 1, {  45,   0,   0,   0 }, {  0,  0,  0,  0 },
     0, {  1843200,        0,        0,        0 } },
   /* 1080p 分四段每段 17 行；DRI = 120 × 17 = 2040。 */
   { 1920, 1080, 4, 0,  120,  68, 4, {  17,  17,  17,  17 }, {  0, 17, 34, 51 },
     2040, {  1044480,  1044480,  1044480,  1044480 } },
   { 2560, 1440, 4, 0,  160,  90, 4, {  23,  23,  23,  21 }, {  0, 23, 46, 69 },
     3680, {  1884160,  1884160,  1884160,  1720320 } },
   { 3840, 2160, 4, 0,  240, 135, 4, {  34,  34,  34,  33 }, {  0, 34, 68, 102 },
     8160, {  4177920,  4177920,  4177920,  4055040 } },
   /* 8176×8176：四段各 128 行、末段 127；DRI = 511 × 128 = 65408 仍是 16 位。 */
   { 8176, 8176, 4, 0,  511, 511, 4, { 128, 128, 128, 127 }, {  0, 128, 256, 384 },
     65408, { 33488896, 33488896, 33488896, 33230848 } },
   /* 8176×144：末段余 0 行不算，实际 3 段。 */
   { 8176,  144, 4, 0,  511,   9, 3, {   3,   3,   3,   0 }, {  0,  3,  6,  0 },
     1533, {   786432,   786432,   786432,        0 } },
   { 8176,  208, 4, 0,  511,  13, 4, {   4,   4,   4,   1 }, {  0,  4,  8, 12 },
     2044, {  1048576,  1048576,  1048576,   262144 } },
   /* 1280×721 比小图条件高一行：分四段。 */
   { 1280,  721, 4, 0,   80,  46, 4, {  12,  12,  12,  10 }, {  0, 12, 24, 36 },
     960, {   491520,   491520,   491520,   409600 } },
   /* 8176×112 是小图（8176 × 112 ≤ 1280 × 720 且 112 ≤ 720）：不分段。 */
   { 8176,  112, 4, 0,  511,   7, 1, {   7,   0,   0,   0 }, {  0,  0,  0,  0 },
     0, {  1835008,        0,        0,        0 } },
   /* 8176×113 比小图条件高一个像素：分四段每段 2 行。 */
   { 8176,  113, 4, 0,  511,   8, 4, {   2,   2,   2,   2 }, {  0,  2,  4,  6 },
     1022, {   524288,   524288,   524288,   524288 } },
   { 1920, 1080, 2, 0,  120,  68, 2, {  34,  34,   0,   0 }, {  0, 34,  0,  0 },
     4080, {  2088960,  2088960,        0,        0 } },
   { 1920, 1080, 3, 0,  120,  68, 3, {  23,  23,  22,   0 }, {  0, 23, 46,  0 },
     2760, {  1413120,  1413120,  1351680,        0 } },
   { 1920, 1080, 1, 0,  120,  68, 1, {  68,   0,   0,   0 }, {  0,  0,  0,  0 },
     0, {  4177920,        0,        0,        0 } },
   /* 511 × ceil(511 / 2) = 130816 放不进 16 位 Ri：退回一段。 */
   { 8176, 8176, 2, 0,  511, 511, 1, { 511,   0,   0,   0 }, {  0,  0,  0,  0 },
     0, { 133697536,        0,        0,        0 } },
   /* 511 × ceil(511 / 3) = 87381 同样放不下。 */
   { 8176, 8176, 3, 0,  511, 511, 1, { 511,   0,   0,   0 }, {  0,  0,  0,  0 },
     0, { 133697536,        0,        0,        0 } },
   /* 旋转不分段：编码方向换成 68×120，只用一个核。 */
   { 1920, 1080, 4, 90,   68, 120, 1, { 120,   0,   0,   0 }, {  0,  0,  0,  0 },
     0, {  4177920,        0,        0,        0 } },
};

static void
test_plans (void)
{
   /* Q90 的两张表：前 8 项照参考实现第 2 节；整张与 venc_jpeg_qtable 的输出
    * 一致（质量换算本身在 rkvenc_jpeg_hdr 逐项核过）。 */
   static const uint8_t q90_y_first[8] = { 3, 2, 2, 3, 5, 8, 10, 12 };
   static const uint8_t q90_c_first[8] = { 3, 4, 5, 9, 20, 20, 20, 20 };
   uint8_t q90y[64], q90c[64];
   uint32_t n = sizeof(plan_cases) / sizeof(plan_cases[0]);
   uint32_t k, i;

   venc_jpeg_qtable(venc_jpeg_k1, 90u, q90y);
   venc_jpeg_qtable(venc_jpeg_k2, 90u, q90c);
   for (i = 0; i < 8u; i++) {
      CHECK(q90y[i] == q90_y_first[i]);
      CHECK(q90c[i] == q90_c_first[i]);
   }

   for (k = 0; k < n; k++) {
      const PLAN_CASE *pc = &plan_cases[k];
      VENC_JPEG_CFG cfg;
      VENC_JPEG_PLAN plan;
      uint32_t rc;

      memset(&cfg, 0, sizeof(cfg));
      cfg.Width = pc->Width;
      cfg.Height = pc->Height;
      cfg.Input = VENC_JPEG_IN_NV12;
      cfg.Stride = (pc->Width + 255u) & ~255u;
      cfg.Plane1Offset = cfg.Stride * ((pc->Height + 15u) & ~15u);
      cfg.Rotation = pc->Rotation;
      cfg.Quality = 90u;
      cfg.MaxParts = pc->MaxParts;

      rc = venc_jpeg_plan(&cfg, &plan, NULL);
      CHECK(rc == VENC_JPEG_OK);
      CHECK(plan.MbW == pc->MbW);
      CHECK(plan.MbH == pc->MbH);
      CHECK(plan.Parts == pc->Parts);
      CHECK(plan.Dri == pc->Dri);
      for (i = 0; i < 4u; i++) {
         CHECK(plan.Rows[i] == pc->Rows[i]);
         CHECK(plan.FirstRow[i] == pc->FirstRow[i]);
         CHECK(plan.PartCap[i] == pc->PartCap[i]);
      }
      /* 头长按标志（用例都是 0）与 Dri 算：无 DRI 624、有 DRI 632。 */
      CHECK(plan.HdrSize == venc_jpeg_header_size(0u, plan.Dri));
      CHECK((plan.Dri == 0u && plan.HdrSize == 624u) ||
            (plan.Dri != 0u && plan.HdrSize == 632u));
      for (i = 0; i < 64u; i++) {
         CHECK(plan.QtabY[i] == q90y[i]);
         CHECK(plan.QtabC[i] == q90c[i]);
      }
   }

   /* 质量 0：计划里的表就是调用方的两张表，不换算。 */
   {
      VENC_JPEG_CFG cfg;
      VENC_JPEG_PLAN plan;

      memset(&cfg, 0, sizeof(cfg));
      cfg.Width = 1920u;
      cfg.Height = 1080u;
      cfg.Input = VENC_JPEG_IN_NV12;
      cfg.Stride = 2048u;
      cfg.Plane1Offset = 2048u * 1088u;
      cfg.Quality = 0u;
      cfg.MaxParts = 4u;
      memset(cfg.QtabY, 7u, sizeof(cfg.QtabY));
      memset(cfg.QtabC, 7u, sizeof(cfg.QtabC));
      CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK);
      for (i = 0; i < 64u; i++) {
         CHECK(plan.QtabY[i] == 7u);
         CHECK(plan.QtabC[i] == 7u);
      }
   }
}

/* ===================== 拒绝路径 ===================== */

/* 拒绝用例的缺省配置：NV12 640×480、行距 768、Plane1Offset 368640、Q90、
 * MaxParts 4。 */
static VENC_JPEG_CFG
rej_base (void)
{
   VENC_JPEG_CFG cfg;

   memset(&cfg, 0, sizeof(cfg));
   cfg.Width = 640u;
   cfg.Height = 480u;
   cfg.Input = VENC_JPEG_IN_NV12;
   cfg.Stride = 768u;
   cfg.Plane1Offset = 368640u;
   cfg.Rotation = 0u;
   cfg.Quality = 90u;
   cfg.MaxParts = 4u;
   return cfg;
}

/*
 * 一行拒绝用例：返回值与出参的原因码、字段名、取值一致，细分与表的下标按用
 * 例核对（不涉及的为 0），并且计划整个清 0。
 */
static void
expect_reject (const VENC_JPEG_CFG *Cfg, uint32_t Code, const char *Field,
               uint32_t Value, uint32_t SubCode, uint32_t Reg)
{
   static const VENC_JPEG_PLAN zero_plan;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_ERROR err;
   uint32_t rc;

   memset(&plan, 0xA5, sizeof(plan));
   memset(&err, 0, sizeof(err));
   err.Field = "";

   rc = venc_jpeg_plan(Cfg, &plan, &err);
   CHECK(rc == Code);
   CHECK(err.Code == Code);
   CHECK(err.Field != NULL && strcmp(err.Field, Field) == 0);
   CHECK(err.Value == Value);
   CHECK(err.SubCode == SubCode);
   CHECK(err.Reg == Reg);
   CHECK(memcmp(&plan, &zero_plan, sizeof(plan)) == 0);
}

static void
test_rejects (void)
{
   static const VENC_JPEG_PLAN zero_plan;
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_ERROR err;
   uint32_t rc;

   /* 入参为空：码 1，字段按空的那个；Cfg 为空时非空的计划仍清 0。 */
   memset(&plan, 0xA5, sizeof(plan));
   memset(&err, 0, sizeof(err));
   err.Field = "";
   rc = venc_jpeg_plan(NULL, &plan, &err);
   CHECK(rc == VENC_JPEG_REJ_INPUT);
   CHECK(err.Code == VENC_JPEG_REJ_INPUT);
   CHECK(strcmp(err.Field, "cfg") == 0);
   CHECK(err.Value == 0u);
   CHECK(memcmp(&plan, &zero_plan, sizeof(plan)) == 0);

   cfg = rej_base();
   memset(&err, 0, sizeof(err));
   err.Field = "";
   rc = venc_jpeg_plan(&cfg, NULL, &err);
   CHECK(rc == VENC_JPEG_REJ_INPUT);
   CHECK(err.Code == VENC_JPEG_REJ_INPUT);
   CHECK(strcmp(err.Field, "plan") == 0);
   CHECK(err.Value == 0u);

   /* 旋转不是 0、90、270。 */
   cfg = rej_base();
   cfg.Rotation = 180u;
   expect_reject(&cfg, VENC_JPEG_REJ_ROTATION, "rotation", 180u, 0u, 0u);

   /* 编码宽与编码高的上下限；字段名按编码尺寸来自哪个字段。 */
   cfg = rej_base();
   cfg.Width = 95u;
   expect_reject(&cfg, VENC_JPEG_REJ_WIDTH, "width", 95u, 0u, 0u);
   cfg = rej_base();
   cfg.Width = 8177u;
   expect_reject(&cfg, VENC_JPEG_REJ_WIDTH, "width", 8177u, 0u, 0u);
   cfg = rej_base();
   cfg.Height = 31u;
   expect_reject(&cfg, VENC_JPEG_REJ_HEIGHT, "height", 31u, 0u, 0u);
   cfg = rej_base();
   cfg.Height = 8177u;
   expect_reject(&cfg, VENC_JPEG_REJ_HEIGHT, "height", 8177u, 0u, 0u);
   cfg = rej_base();
   cfg.Rotation = 90u;
   cfg.Height = 95u;
   expect_reject(&cfg, VENC_JPEG_REJ_WIDTH, "height", 95u, 0u, 0u);
   cfg = rej_base();
   cfg.Rotation = 90u;
   cfg.Width = 31u;
   cfg.Height = 480u;
   expect_reject(&cfg, VENC_JPEG_REJ_HEIGHT, "width", 31u, 0u, 0u);

   /* 输入格式。 */
   cfg = rej_base();
   cfg.Input = 6u;
   expect_reject(&cfg, VENC_JPEG_REJ_FORMAT, "input", 6u, 0u, 0u);

   /* 行距三项：低于 Width × Bpp、不是对齐的倍数、行长超 14 位。 */
   cfg = rej_base();
   cfg.Stride = 636u;
   expect_reject(&cfg, VENC_JPEG_REJ_STRIDE, "stride", 636u, 1u, 0u);
   cfg = rej_base();
   cfg.Stride = 644u;
   expect_reject(&cfg, VENC_JPEG_REJ_STRIDE, "stride", 644u, 2u, 0u);
   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_I420;
   cfg.Stride = 648u;
   cfg.Plane1Offset = 311040u;
   cfg.Plane2Offset = 388800u;
   expect_reject(&cfg, VENC_JPEG_REJ_STRIDE, "stride", 648u, 2u, 0u);
   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_YUY2;
   cfg.Stride = 1288u;
   expect_reject(&cfg, VENC_JPEG_REJ_STRIDE, "stride", 1288u, 2u, 0u);
   cfg = rej_base();
   cfg.Width = 96u;
   cfg.Stride = 16384u;
   cfg.Plane1Offset = 16384u * 480u;
   expect_reject(&cfg, VENC_JPEG_REJ_STRIDE, "stride", 16384u, 3u, 0u);
   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_BGRA;
   cfg.Width = 96u;
   cfg.Stride = 65568u;
   expect_reject(&cfg, VENC_JPEG_REJ_STRIDE, "stride", 65568u, 3u, 0u);

   /* 平面偏移：用不到的偏移非 0、不是 8 的倍数、低于下限；先判 1 号平面。 */
   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_YUY2;
   cfg.Stride = 1280u;
   cfg.Plane1Offset = 4096u;
   expect_reject(&cfg, VENC_JPEG_REJ_PLANE, "plane1_offset", 4096u, 1u, 0u);
   cfg = rej_base();
   cfg.Plane2Offset = 8u;
   expect_reject(&cfg, VENC_JPEG_REJ_PLANE, "plane2_offset", 8u, 1u, 0u);
   cfg = rej_base();
   cfg.Plane1Offset = 368644u;
   expect_reject(&cfg, VENC_JPEG_REJ_PLANE, "plane1_offset", 368644u, 2u, 0u);
   cfg = rej_base();
   cfg.Plane1Offset = 368632u;
   expect_reject(&cfg, VENC_JPEG_REJ_PLANE, "plane1_offset", 368632u, 3u, 0u);
   /* 高 472 对齐到 16 行是 480：下限按 480 行算，按 472 算的偏移不够。 */
   cfg = rej_base();
   cfg.Height = 472u;
   cfg.Plane1Offset = 768u * 472u;
   expect_reject(&cfg, VENC_JPEG_REJ_PLANE, "plane1_offset", 362496u, 3u, 0u);
   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_I420;
   cfg.Plane1Offset = 368640u;
   cfg.Plane2Offset = 460792u;
   expect_reject(&cfg, VENC_JPEG_REJ_PLANE, "plane2_offset", 460792u, 3u, 0u);

   /* 质量：大于 100；质量 0 时表里有 0（先亮度后色度，下标放在 Reg）。 */
   cfg = rej_base();
   cfg.Quality = 101u;
   expect_reject(&cfg, VENC_JPEG_REJ_QUALITY, "quality", 101u, 0u, 0u);
   cfg = rej_base();
   cfg.Quality = 0u;
   memset(cfg.QtabY, 7u, sizeof(cfg.QtabY));
   memset(cfg.QtabC, 7u, sizeof(cfg.QtabC));
   cfg.QtabY[5] = 0u;
   expect_reject(&cfg, VENC_JPEG_REJ_QUALITY, "qtab_y", 0u, 0u, 5u);
   cfg = rej_base();
   cfg.Quality = 0u;
   memset(cfg.QtabY, 7u, sizeof(cfg.QtabY));
   memset(cfg.QtabC, 7u, sizeof(cfg.QtabC));
   cfg.QtabC[63] = 0u;
   expect_reject(&cfg, VENC_JPEG_REJ_QUALITY, "qtab_c", 0u, 0u, 63u);

   /* 分段数与标志位。 */
   cfg = rej_base();
   cfg.MaxParts = 0u;
   expect_reject(&cfg, VENC_JPEG_REJ_PARTS, "max_parts", 0u, 0u, 0u);
   cfg = rej_base();
   cfg.MaxParts = 5u;
   expect_reject(&cfg, VENC_JPEG_REJ_PARTS, "max_parts", 5u, 0u, 0u);
   cfg = rej_base();
   cfg.Flags = 2u;
   expect_reject(&cfg, VENC_JPEG_REJ_FLAGS, "flags", 2u, 0u, 0u);

   /* 判定次序：同时违反两项时先判编号小的。 */
   cfg = rej_base();
   cfg.Width = 95u;
   cfg.Input = 9u;
   expect_reject(&cfg, VENC_JPEG_REJ_WIDTH, "width", 95u, 0u, 0u);
   cfg = rej_base();
   cfg.Input = 9u;
   cfg.Stride = 1u;
   expect_reject(&cfg, VENC_JPEG_REJ_FORMAT, "input", 9u, 0u, 0u);
   cfg = rej_base();
   cfg.Stride = 644u;
   cfg.Plane1Offset = 1u;
   expect_reject(&cfg, VENC_JPEG_REJ_STRIDE, "stride", 644u, 2u, 0u);
}

/* ===================== 通过的输入 ===================== */

/*
 * 六种输入的行距与平面偏移各一行：MaxParts 1，只核返回 OK 与段数为 1（出参
 * Err 可省）。
 */
static void
test_accepts (void)
{
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;

   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_I420;
   cfg.Plane2Offset = 460800u;
   cfg.MaxParts = 1u;
   CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK && plan.Parts == 1u);

   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_YUY2;
   cfg.Stride = 1280u;
   cfg.Plane1Offset = 0u;
   cfg.MaxParts = 1u;
   CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK && plan.Parts == 1u);

   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_UYVY;
   cfg.Stride = 1280u;
   cfg.Plane1Offset = 0u;
   cfg.MaxParts = 1u;
   CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK && plan.Parts == 1u);

   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_BGRA;
   cfg.Stride = 2560u;
   cfg.Plane1Offset = 0u;
   cfg.MaxParts = 1u;
   CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK && plan.Parts == 1u);

   cfg = rej_base();
   cfg.Input = VENC_JPEG_IN_RGBA;
   cfg.Stride = 2560u;
   cfg.Plane1Offset = 0u;
   cfg.MaxParts = 1u;
   CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK && plan.Parts == 1u);

   cfg = rej_base();
   cfg.Width = 96u;
   cfg.Height = 32u;
   cfg.Stride = 256u;
   cfg.Plane1Offset = 8192u;
   cfg.MaxParts = 1u;
   CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK && plan.Parts == 1u);

   cfg = rej_base();
   cfg.Width = 8176u;
   cfg.Height = 8176u;
   cfg.Stride = 8192u;
   cfg.Plane1Offset = 8192u * 8176u;
   cfg.MaxParts = 1u;
   CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK && plan.Parts == 1u);
}

/* ===================== 原因码短名 ===================== */

static void
test_reason_names (void)
{
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_OK), "OK") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_INPUT), "INPUT") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_ROTATION), "ROTATION") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_WIDTH), "WIDTH") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_HEIGHT), "HEIGHT") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_FORMAT), "FORMAT") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_STRIDE), "STRIDE") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_PLANE), "PLANE") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_QUALITY), "QUALITY") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_PARTS), "PARTS") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_FLAGS), "FLAGS") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_PART), "PART") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_ADDRESS), "ADDRESS") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(VENC_JPEG_REJ_OUT_CAP), "OUT_CAP") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(14u), "?") == 0);
   CHECK(strcmp(venc_jpeg_reason_name(0xFFFFFFFFu), "?") == 0);
}

/* ===================== 寄存器映像 ===================== */

/*
 * 构造 NV12 Q90 的配置与计划：行距 align(Width, 256)、Plane1Offset = 行距 ×
 * align16(Height)（都按输入方向），MaxParts 与旋转照调用。返回 venc_jpeg_plan
 * 的返回值（用例的尺寸都合法，应为 OK）。
 */
static uint32_t
img_cfg (VENC_JPEG_CFG *Cfg, VENC_JPEG_PLAN *Plan, uint32_t Width,
         uint32_t Height, uint32_t MaxParts, uint32_t Rotation)
{
   memset(Cfg, 0, sizeof(*Cfg));
   Cfg->Width = Width;
   Cfg->Height = Height;
   Cfg->Input = VENC_JPEG_IN_NV12;
   Cfg->Stride = (Width + 255u) & ~255u;
   Cfg->Plane1Offset = Cfg->Stride * ((Height + 15u) & ~15u);
   Cfg->Rotation = Rotation;
   Cfg->Quality = 90u;
   Cfg->MaxParts = MaxParts;
   return venc_jpeg_plan(Cfg, Plan, NULL);
}

/* 映像的 184 个寄存器是否全 0（拒绝路径核对用）。 */
static int
img_is_zero (const VENC_JPEG_IMG *Img)
{
   uint32_t i;

   for (i = 0; i < VEPU121_REG_COUNT; i++) {
      if (Img->R[i] != 0u)
         return 0;
   }
   return 1;
}

/*
 * 1920×1080 NV12 Q90 不分段：非零项共 47 个（32 个量化表字加 15 个其余），其
 * 余 152 个为 0；逐项核对 15 个非零寄存器与量化表的首、末字（[R] 第 4 节）。
 */
static void
test_img_single (void)
{
   static const uint32_t off[15] = {
      0x0C0u, 0x0C4u, 0x0D4u, 0x0D8u, 0x0F0u, 0x0F4u, 0x128u, 0x134u,
      0x17Cu, 0x180u, 0x184u, 0x19Cu, 0x1A4u, 0x1ACu, 0x1B4u,
   };
   static const uint32_t val[15] = {
      0x10000000u, 0x10220000u, 0x003FFD90u, 0x00001000u, 0x00000008u,
      0x00000800u, 0x00000010u, 0x20000270u, 0x962B4C85u, 0x90901D50u,
      0x0000B694u, 0x04407860u, 0xFC000000u, 0x0000FFD0u, 0x00001400u,
   };
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   uint32_t rc, n, i;

   rc = img_cfg(&cfg, &plan, 1920u, 1080u, 1u, 0u);
   CHECK(rc == VENC_JPEG_OK && plan.Parts == 1u);
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u, 0x003FFD90u,
                      &img, NULL);
   CHECK(rc == VENC_JPEG_OK);

   n = 0u;
   for (i = 0; i < VEPU121_REG_COUNT; i++) {
      if (img.R[i] != 0u)
         n++;
   }
   CHECK(n == 47u);

   CHECK(img.R[0x000u / 4u] == 0x03020303u);
   CHECK(img.R[0x03Cu / 4u] == 0x0F121414u);
   CHECK(img.R[0x040u / 4u] == 0x03040509u);
   for (i = 0; i < 15u; i++)
      CHECK(img.R[off[i] / 4u] == val[i]);
}

/*
 * 同一张图分四段：各段的平面地址按首行推进、第 0 段输出接在头之后、非末段
 * 写 RST 与片完成中断（[R] 第 4 节）。
 */
static void
test_img_parts (void)
{
   static const uint32_t out_gpu[4] = {
      0x20000270u, 0x30000000u, 0x30200000u, 0x30400000u,
   };
   static const uint32_t out_cap[4] = {
      0x001FFD90u, 0x00200000u, 0x00200000u, 0x00200000u,
   };
   static const uint32_t c0[4] = {
      0x10000000u, 0x10088000u, 0x10110000u, 0x10198000u,
   };
   static const uint32_t c4[4] = {
      0x10220000u, 0x10264000u, 0x102A8000u, 0x102EC000u,
   };
   static const uint32_t f0[4] = { 0u, 0u, 0u, 0x00000008u };
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   uint32_t rc, p;

   rc = img_cfg(&cfg, &plan, 1920u, 1080u, 4u, 0u);
   CHECK(rc == VENC_JPEG_OK && plan.Parts == 4u);
   for (p = 0; p < 4u; p++) {
      rc = venc_jpeg_img(&cfg, &plan, p, 0x10000000u, out_gpu[p], out_cap[p],
                         &img, NULL);
      CHECK(rc == VENC_JPEG_OK);
      CHECK(img.R[0x0C0u / 4u] == c0[p]);
      CHECK(img.R[0x0C4u / 4u] == c4[p]);
      CHECK(img.R[0x0D4u / 4u] == out_cap[p]);
      CHECK(img.R[0x0F0u / 4u] == f0[p]);
      CHECK(img.R[0x134u / 4u] == out_gpu[p]);
      CHECK(img.R[0x19Cu / 4u] == 0x01107860u);
      CHECK(img.R[0x1ACu / 4u] ==
            ((p == 3u) ? 0x0000FFD3u : (0x01000000u | (0xFFD0u + p))));
      CHECK(img.R[0x1B4u / 4u] == ((p == 3u) ? 0x00001400u : 0x00011400u));
   }
}

/*
 * 六种输入，640×480 Q50：行距 = align(640 × 每像素字节数, 256)，格式码、行长、
 * 色度平面地址、RGB 掩码与交换位各照格式（[R] 第 4 节）。
 */
typedef struct IMG_FMT_CASE {
   uint32_t Input;
   uint32_t Stride, P1, P2;             /* 行距与两个平面偏移 */
   uint32_t C4, C8, F4, InCtrl, Mask, Endian;
} IMG_FMT_CASE;

static const IMG_FMT_CASE img_fmt_cases[] = {
   { VENC_JPEG_IN_NV12, 768, 368640, 0,
     0x1005A000u, 0, 0x00000300u, 0x00000010u, 0, 0xFC000000u },
   { VENC_JPEG_IN_I420, 768, 368640, 460800,
     0x1005A000u, 0x10070800u, 0x00000300u, 0x00000000u, 0, 0xFC000000u },
   { VENC_JPEG_IN_YUY2, 1280, 0, 0,
     0, 0, 0x00000280u, 0x00000020u, 0, 0xFC000000u },
   { VENC_JPEG_IN_UYVY, 1280, 0, 0,
     0, 0, 0x00000280u, 0x00000030u, 0, 0xFC000000u },
   { VENC_JPEG_IN_BGRA, 2560, 0, 0,
     0, 0, 0x00000280u, 0x00000070u, 0x00070F17u, 0x3C000000u },
   { VENC_JPEG_IN_RGBA, 2560, 0, 0,
     0, 0, 0x00000280u, 0x00000070u, 0x00170F07u, 0x3C000000u },
};

static void
test_img_formats (void)
{
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   uint32_t rc, i;
   uint32_t n = sizeof(img_fmt_cases) / sizeof(img_fmt_cases[0]);

   for (i = 0; i < n; i++) {
      const IMG_FMT_CASE *fc = &img_fmt_cases[i];

      memset(&cfg, 0, sizeof(cfg));
      cfg.Width = 640u;
      cfg.Height = 480u;
      cfg.Input = fc->Input;
      cfg.Stride = fc->Stride;
      cfg.Plane1Offset = fc->P1;
      cfg.Plane2Offset = fc->P2;
      cfg.Quality = 50u;
      cfg.MaxParts = 1u;
      CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK);

      rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u,
                         0x00100000u, &img, NULL);
      CHECK(rc == VENC_JPEG_OK);
      CHECK(img.R[0x0C0u / 4u] == 0x10000000u);
      CHECK(img.R[0x0C4u / 4u] == fc->C4);
      CHECK(img.R[0x0C8u / 4u] == fc->C8);
      CHECK(img.R[0x0F4u / 4u] == fc->F4);
      CHECK(img.R[0x128u / 4u] == fc->InCtrl);
      CHECK(img.R[0x188u / 4u] == fc->Mask);
      CHECK(img.R[0x1A4u / 4u] == fc->Endian);
   }
}

/*
 * 旋转：计划的 MbW/MbH 按编码方向（旋转后 30×40），而硬件寄存器 0x19C 的宏块宽
 * 高、0x0F0 的 x_fill/y_fill、0x0F4 的行长与输入平面地址均按旋转前的输入方向填
 * 写，旋转字段取 VENC_JPEG_ROT_FIELD_*。
 */
static void
test_img_rotation (void)
{
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   uint32_t rc, rot;

   for (rot = 0; rot < 2u; rot++) {
      rc = img_cfg(&cfg, &plan, 640u, 480u, 1u, rot == 0u ? 90u : 270u);
      CHECK(rc == VENC_JPEG_OK && plan.Parts == 1u);
      CHECK(plan.MbW == 30u && plan.MbH == 40u);
      rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u,
                         0x00100000u, &img, NULL);
      CHECK(rc == VENC_JPEG_OK);
      CHECK(img.R[0x128u / 4u] == (rot == 0u ? 0x00000014u : 0x00000018u));
      CHECK(img.R[0x19Cu / 4u] == 0x01E02860u);   /* 输入方向宏块宽 40、高 30 */
      CHECK(img.R[0x0F0u / 4u] == 0u);
      CHECK(img.R[0x0F4u / 4u] == 0x00000300u);
      CHECK(img.R[0x1ACu / 4u] == 0x0000FFD0u);
      CHECK(img.R[0x1B4u / 4u] == 0x00001400u);
   }

   /* 1916×1076 旋转 90°：计划按编码方向为 68×120；寄存器按输入方向宽 1916
    * （x_fill 1、宏块宽 120）、高 1076（y_fill 12、宏块高 68）。 */
   rc = img_cfg(&cfg, &plan, 1916u, 1076u, 1u, 90u);
   CHECK(rc == VENC_JPEG_OK && plan.Parts == 1u);
   CHECK(plan.MbW == 68u && plan.MbH == 120u);
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u, 0x00100000u,
                      &img, NULL);
   CHECK(rc == VENC_JPEG_OK);
   CHECK(img.R[0x19Cu / 4u] == 0x04407860u);
   CHECK(img.R[0x0F0u / 4u] == 0x0000001Cu);
   CHECK(img.R[0x128u / 4u] == 0x00000014u);
}

/*
 * 裁剪填充：x_fill 每段都写、y_fill 只末段写（[R] 第 4 节）。96×32 与
 * 8176×8176 都是 16 的倍数，两种填充都为 0。
 */
static void
test_img_crop (void)
{
   static const struct {
      uint32_t Width, Height, MaxParts;
      uint32_t F0[4];                        /* 各段的 0x0F0 */
   } cases[] = {
      { 1918u, 1078u, 1u, { 0x0000000Au, 0, 0, 0 } },
      { 1916u, 1076u, 1u, { 0x0000001Cu, 0, 0, 0 } },
      { 100u,    50u, 1u, { 0x0000003Eu, 0, 0, 0 } },
      {   96u,    32u, 1u, { 0u, 0, 0, 0 } },
      { 8176u, 8176u, 4u, { 0u, 0, 0, 0 } },
      { 1916u, 1076u, 4u, { 0x00000010u, 0x00000010u, 0x00000010u,
                            0x0000001Cu } },
   };
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   uint32_t rc, i, p;
   uint32_t n = sizeof(cases) / sizeof(cases[0]);

   for (i = 0; i < n; i++) {
      rc = img_cfg(&cfg, &plan, cases[i].Width, cases[i].Height,
                   cases[i].MaxParts, 0u);
      CHECK(rc == VENC_JPEG_OK);
      for (p = 0; p < plan.Parts; p++) {
         rc = venc_jpeg_img(&cfg, &plan, p, 0x10000000u,
                            0x20000000u + p * 0x1000u, plan.PartCap[p],
                            &img, NULL);
         CHECK(rc == VENC_JPEG_OK);
         CHECK(img.R[0x0F0u / 4u] == cases[i].F0[p]);
      }
   }
}

/*
 * 映像的拒绝（接配置核对的码 11～13）：返回值与出参的原因码、字段名、取值，
 * 拒绝时映像整个清 0，同时违反两项时先判编号小的。
 */
static void
test_img_rejects (void)
{
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   VENC_JPEG_ERROR err;
   uint32_t rc;

   /* Part 4（四段的计划）→ 11。 */
   rc = img_cfg(&cfg, &plan, 1920u, 1080u, 4u, 0u);
   CHECK(rc == VENC_JPEG_OK);
   memset(&img, 0xA5, sizeof(img));
   memset(&err, 0, sizeof(err));
   err.Field = "";
   rc = venc_jpeg_img(&cfg, &plan, 4u, 0x10000000u, 0x20000270u, 0x00200000u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_PART);
   CHECK(err.Code == VENC_JPEG_REJ_PART);
   CHECK(strcmp(err.Field, "part") == 0);
   CHECK(err.Value == 4u);
   CHECK(img_is_zero(&img));

   /* 段号先于地址：Part 4 且 InGpu 不对齐，判 11。 */
   rc = venc_jpeg_img(&cfg, &plan, 4u, 0x10000004u, 0x20000270u, 0x00200000u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_PART && strcmp(err.Field, "part") == 0);

   /* InGpu 不对齐、OutGpu 不对齐、OutGpu 为 0 → 12。 */
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000004u, 0x20000270u, 0x00200000u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_ADDRESS);
   CHECK(err.Code == VENC_JPEG_REJ_ADDRESS);
   CHECK(strcmp(err.Field, "in_gpu") == 0);
   CHECK(err.Value == 0x10000004u);
   CHECK(img_is_zero(&img));
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000271u, 0x00200000u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_ADDRESS);
   CHECK(strcmp(err.Field, "out_gpu") == 0);
   CHECK(err.Value == 0x20000271u);
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0u, 0x00200000u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_ADDRESS);
   CHECK(strcmp(err.Field, "out_gpu") == 0);
   CHECK(err.Value == 0u);

   /* 地址先于容量：InGpu 不对齐且 OutCap 4，判 12。 */
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000004u, 0x20000270u, 4u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_ADDRESS && strcmp(err.Field, "in_gpu") == 0);

   /* 输入地址加平面偏移与本段偏移超出 32 位：8176×8176 NV12 的 Plane1Offset
    * 是 8192 × 8176，InGpu 0xFFFFF000 加它超过 0xFFFFFFFF。 */
   rc = img_cfg(&cfg, &plan, 8176u, 8176u, 4u, 0u);
   CHECK(rc == VENC_JPEG_OK);
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0xFFFFF000u, 0x20000270u, 0x00200000u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_ADDRESS);
   CHECK(strcmp(err.Field, "in_gpu") == 0);
   CHECK(err.Value == 0xFFFFF000u);
   CHECK(img_is_zero(&img));

   /* 容量小于 8 → 13。 */
   rc = img_cfg(&cfg, &plan, 1920u, 1080u, 1u, 0u);
   CHECK(rc == VENC_JPEG_OK);
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u, 4u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_OUT_CAP);
   CHECK(err.Code == VENC_JPEG_REJ_OUT_CAP);
   CHECK(strcmp(err.Field, "out_cap") == 0);
   CHECK(err.Value == 4u);
   CHECK(img_is_zero(&img));

   /* 入参为空 → 1，字段按空的那个。 */
   rc = venc_jpeg_img(NULL, &plan, 0u, 0x10000000u, 0x20000270u, 0x00200000u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_INPUT);
   CHECK(strcmp(err.Field, "cfg") == 0);
   rc = venc_jpeg_img(&cfg, NULL, 0u, 0x10000000u, 0x20000270u, 0x00200000u,
                      &img, &err);
   CHECK(rc == VENC_JPEG_REJ_INPUT);
   CHECK(strcmp(err.Field, "plan") == 0);
   rc = venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u, 0x00200000u,
                      NULL, &err);
   CHECK(rc == VENC_JPEG_REJ_INPUT);
   CHECK(err.Code == VENC_JPEG_REJ_INPUT);
   CHECK(strcmp(err.Field, "img") == 0);
   CHECK(err.Value == 0u);
}

/* ===================== 码流尾 ===================== */

/*
 * VENC_JPEG_HW_WRITES_EOI 为 1（缺省）时返回 0、缓冲不变；常量为 0 时期望写
 * 出 FF D9、返回 2，Cap 装不下时返回 0。期望按常量的当前值分两支。
 */
static void
test_trailer (void)
{
   uint8_t buf[4];

#if VENC_JPEG_HW_WRITES_EOI
   memset(buf, 0xA5u, sizeof(buf));
   CHECK(venc_jpeg_trailer(buf, 1u) == 0u);
   CHECK(buf[0] == 0xA5u && buf[1] == 0xA5u);
   CHECK(venc_jpeg_trailer(buf, sizeof(buf)) == 0u);
   CHECK(buf[0] == 0xA5u && buf[1] == 0xA5u);
#else
   memset(buf, 0xA5u, sizeof(buf));
   CHECK(venc_jpeg_trailer(buf, 1u) == 0u);
   CHECK(buf[0] == 0xA5u);
   CHECK(venc_jpeg_trailer(NULL, sizeof(buf)) == 0u);
   memset(buf, 0xA5u, sizeof(buf));
   CHECK(venc_jpeg_trailer(buf, sizeof(buf)) == 2u);
   CHECK(buf[0] == 0xFFu && buf[1] == 0xD9u);
   CHECK(buf[2] == 0xA5u && buf[3] == 0xA5u);
#endif
}

/* ===================== 结果判定 ===================== */

/*
 * 结果环一项的判定（[R] 第 6 节）：返回值与出参的原因码、字段名、取值、细分
 * 与容量，通过时 *Bytes 给出字节数、不通过时写 0。
 */
typedef struct RES_CASE {
   uint32_t Verdict, Status, BsBytes, ReadOk, Last;
   uint32_t Code;                       /* 期望的原因码 */
   const char *Field;                   /* 期望的字段名；通过的行为 NULL */
   uint32_t Value, SubCode, Reg;
   uint32_t Bytes;                      /* 期望的 *Bytes */
} RES_CASE;

static const RES_CASE res_cases[] = {
   { 1, 0x00001403u, 20000, 1, 1,  VENC_JPEG_RES_OK, NULL,
     0, 0, 0, 20000 },
   { 1, 0x00011405u, 20000, 1, 0,  VENC_JPEG_RES_OK, NULL,
     0, 0, 0, 20000 },
   { 1, 0x00001405u, 20000, 1, 1,  VENC_JPEG_RES_OK, NULL,
     0, 0, 0, 20000 },
   { 1, 0x00011403u, 20000, 1, 0,  VENC_JPEG_RES_OK, NULL,
     0, 0, 0, 20000 },
   { 2, 0x00001421u, 0,     1, 1,  VENC_JPEG_RES_VERDICT, "result.verdict",
     2, 0, 0, 0 },
   /* 开发板实测缓冲满读数：内核按带状态的完成回写 0x1B4 = 0x00001421、
    * BsBytes = 524288，库按 Status 的 bit5 返回 STATUS。 */
   { 1, 0x00001421u, 524288u, 1, 1, VENC_JPEG_RES_STATUS, "result.status",
     0x00001421u, 0x20u, 0, 0 },
   { 1, 0x00001441u, 5,     1, 1,  VENC_JPEG_RES_STATUS, "result.status",
     0x00001441u, 0x40u, 0, 0 },
   { 3, 0x00001441u, 0,     1, 1,  VENC_JPEG_RES_VERDICT, "result.verdict",
     3, 0, 0, 0 },
   { 1, 0x00001401u, 100,   1, 1,  VENC_JPEG_RES_NOT_DONE, "result.status",
     0x00001401u, 0x06u, 0, 0 },
   { 1, 0x00001403u, 0,     1, 1,  VENC_JPEG_RES_LENGTH_ZERO,
     "result.bs_bytes", 0, 0, 0, 0 },
   { 1, 0x00001403u, 0x100001u, 1, 1, VENC_JPEG_RES_LENGTH_MAX,
     "result.bs_bytes", 0x100001u, 0, 0x100000u, 0 },
   { 1, 0x00001403u, 0x100000u, 1, 1, VENC_JPEG_RES_OK, NULL,
     0, 0, 0, 0x100000u },
   { 0, 0,            0,     1, 1,  VENC_JPEG_RES_VERDICT, "result.verdict",
     0, 0, 0, 0 },
   { 4, 0x00001401u, 0,     1, 1,  VENC_JPEG_RES_VERDICT, "result.verdict",
     4, 0, 0, 0 },
   { 5, 0x00001403u, 10,    1, 1,  VENC_JPEG_RES_VERDICT, "result.verdict",
     5, 0, 0, 0 },
   { 1, 0x00001403u, 10,    0, 1,  VENC_JPEG_RES_READ, "result.read_ok",
     0, 0, 0, 0 },
};

static void
test_results (void)
{
   VENC_JPEG_ERROR err;
   uint32_t bytes, rc, i;
   uint32_t n = sizeof(res_cases) / sizeof(res_cases[0]);

   for (i = 0; i < n; i++) {
      const RES_CASE *tc = &res_cases[i];
      rkgpu_video_enc_result r;

      memset(&r, 0, sizeof(r));
      r.Size = (uint32_t)sizeof(r);
      r.Version = RKGPU_VIDEO_ENC_RESULT_VERSION;
      r.Verdict = tc->Verdict;
      r.Status = tc->Status;
      r.BsBytes = tc->BsBytes;
      r.ReadOk = tc->ReadOk;

      memset(&err, 0, sizeof(err));
      err.Field = "";
      bytes = 0xFFFFFFFFu;
      rc = venc_jpeg_result(&r, tc->Last, 0x100000u, &bytes, &err);
      CHECK(rc == tc->Code);
      if (tc->Field == NULL) {
         CHECK(bytes == tc->Bytes);
      } else {
         CHECK(err.Code == tc->Code);
         CHECK(err.Field != NULL && strcmp(err.Field, tc->Field) == 0);
         CHECK(err.Value == tc->Value);
         CHECK(err.SubCode == tc->SubCode);
         CHECK(err.Reg == tc->Reg);
         CHECK(bytes == 0u);
      }
   }

   /* 出参结构的版本与长度、指针为空。 */
   {
      rkgpu_video_enc_result r;

      memset(&r, 0, sizeof(r));
      r.Size = 60u;
      r.Version = RKGPU_VIDEO_ENC_RESULT_VERSION;
      bytes = 0xFFFFFFFFu;
      rc = venc_jpeg_result(&r, 1u, 0x100000u, &bytes, &err);
      CHECK(rc == VENC_JPEG_RES_INPUT);
      CHECK(strcmp(err.Field, "result.size") == 0);
      CHECK(err.Value == 60u);
      CHECK(bytes == 0u);

      memset(&r, 0, sizeof(r));
      r.Size = (uint32_t)sizeof(r);
      r.Version = 0u;
      rc = venc_jpeg_result(&r, 1u, 0x100000u, &bytes, &err);
      CHECK(rc == VENC_JPEG_RES_INPUT);
      CHECK(strcmp(err.Field, "result.version") == 0);
      CHECK(err.Value == 0u);

      rc = venc_jpeg_result(NULL, 1u, 0x100000u, &bytes, &err);
      CHECK(rc == VENC_JPEG_RES_INPUT);
      CHECK(strcmp(err.Field, "result") == 0);
      CHECK(err.Value == 0u);

      memset(&r, 0, sizeof(r));
      r.Size = (uint32_t)sizeof(r);
      r.Version = RKGPU_VIDEO_ENC_RESULT_VERSION;
      rc = venc_jpeg_result(&r, 1u, 0x100000u, NULL, &err);
      CHECK(rc == VENC_JPEG_RES_INPUT);
      CHECK(strcmp(err.Field, "bytes") == 0);
   }
}

static void
test_result_reason_names (void)
{
   CHECK(strcmp(venc_jpeg_result_reason_name(VENC_JPEG_RES_OK), "OK") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(VENC_JPEG_RES_INPUT),
                "INPUT") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(VENC_JPEG_RES_READ),
                "READ") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(VENC_JPEG_RES_VERDICT),
                "VERDICT") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(VENC_JPEG_RES_STATUS),
                "STATUS") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(VENC_JPEG_RES_NOT_DONE),
                "NOT_DONE") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(VENC_JPEG_RES_LENGTH_ZERO),
                "LENGTH_ZERO") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(VENC_JPEG_RES_LENGTH_MAX),
                "LENGTH_MAX") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(8u), "?") == 0);
   CHECK(strcmp(venc_jpeg_result_reason_name(0xFFFFFFFFu), "?") == 0);
}

/* ===================== 写表 ===================== */

/*
 * 一份映像发成单元 6 的写表：核头（单元号、格式号）、条目数、偏移的升序，并数出
 * 带地址标志的条目（偏移按升序收进 AddrReg，最多 8 个）。返回 venc_jpeg_emit 的
 * 返回值。
 */
static uint32_t
emit_check (const VENC_JPEG_IMG *Img, VENC_WTAB_PRIV *Priv,
            VENC_WTAB_ERROR *Err, uint32_t *AddrReg, uint32_t *AddrCount)
{
   uint32_t I;
   uint32_t N = 0u;
   uint32_t Ret;

   memset(Err, 0xAA, sizeof(*Err));
   Ret = venc_jpeg_emit(Img, Priv, 0x40000000ull, 0x01000000ull, Err);
   *AddrCount = 0u;
   if (Ret != VENC_WTAB_OK)
      return Ret;

   CHECK(Priv->Unit == VENC_WTAB_UNIT_VEPU121);
   CHECK(Priv->Format == VENC_WTAB_FMT_JPEGE);
   CHECK(Priv->Count == VEPU121_REG_COUNT);
   for (I = 0u; I < Priv->Count; I++) {
      CHECK((uint32_t)Priv->Entry[I].Reg == VEPU121_REG(I));
      if ((Priv->Entry[I].Flags & RKG_VID_REG_F_IOVA) != 0u) {
         if (N < 8u)
            AddrReg[N] = Priv->Entry[I].Reg;
         N++;
      }
   }
   *AddrCount = N;
   return Ret;
}

/*
 * 1080p NV12 Q90 的映像发成写表：不分段一份、四段各一份，条目数 184、偏移
 * 0x000～0x2DC 各一条；带地址标志的条目随用到的平面（[R] 第 5 节）。
 */
static void
test_emit_plans (void)
{
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   VENC_WTAB_PRIV priv;
   VENC_WTAB_ERROR err;
   uint32_t addr[8];
   uint32_t n = 0u;
   uint32_t k;

   /* 不分段：输入两个平面与输出三处，三条带地址标志。 */
   CHECK(img_cfg(&cfg, &plan, 1920u, 1080u, 1u, 0u) == VENC_JPEG_OK);
   CHECK(venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u, 0x003FFD90u,
                       &img, NULL) == VENC_JPEG_OK);
   CHECK(emit_check(&img, &priv, &err, addr, &n) == VENC_WTAB_OK);
   CHECK(err.Code == VENC_WTAB_OK);
   CHECK(err.Field == NULL);
   CHECK(n == 3u);
   CHECK(addr[0] == VEPU121_IN_PLANE0);
   CHECK(addr[1] == VEPU121_IN_PLANE1);
   CHECK(addr[2] == VEPU121_OUT_STRM);

   /* 四段：第 0 段接在头之后，第 k 段各写一块 2 MiB 的区域，四份都通过。 */
   CHECK(img_cfg(&cfg, &plan, 1920u, 1080u, 4u, 0u) == VENC_JPEG_OK);
   CHECK(plan.Parts == 4u);
   for (k = 0u; k < plan.Parts; k++) {
      uint32_t out = (k == 0u) ? 0x20000270u : 0x30000000u + (k - 1u) * 0x200000u;
      uint32_t cap = (k == 0u) ? 0x001FFD90u : 0x00200000u;

      CHECK(venc_jpeg_img(&cfg, &plan, k, 0x10000000u, out, cap, &img,
                          NULL) == VENC_JPEG_OK);
      CHECK(emit_check(&img, &priv, &err, addr, &n) == VENC_WTAB_OK);
      CHECK(err.Code == VENC_WTAB_OK);
      CHECK(n == 3u);
      CHECK(addr[0] == VEPU121_IN_PLANE0);
      CHECK(addr[1] == VEPU121_IN_PLANE1);
      CHECK(addr[2] == VEPU121_OUT_STRM);
   }
}

/*
 * 六种输入的映像发成写表：I420 三个平面都用，地址条目四条；单平面与 32 位 RGB
 * 只用平面 0，地址条目两条。
 */
static void
test_emit_formats (void)
{
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   VENC_WTAB_PRIV priv;
   VENC_WTAB_ERROR err;
   uint32_t addr[8];
   uint32_t n = 0u;
   uint32_t i;
   uint32_t Count = sizeof(img_fmt_cases) / sizeof(img_fmt_cases[0]);

   for (i = 0u; i < Count; i++) {
      const IMG_FMT_CASE *fc = &img_fmt_cases[i];

      memset(&cfg, 0, sizeof(cfg));
      cfg.Width = 640u;
      cfg.Height = 480u;
      cfg.Input = fc->Input;
      cfg.Stride = fc->Stride;
      cfg.Plane1Offset = fc->P1;
      cfg.Plane2Offset = fc->P2;
      cfg.Quality = 50u;
      cfg.MaxParts = 1u;
      CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK);
      CHECK(venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u,
                          0x00100000u, &img, NULL) == VENC_JPEG_OK);

      CHECK(emit_check(&img, &priv, &err, addr, &n) == VENC_WTAB_OK);
      CHECK(err.Code == VENC_WTAB_OK);
      if (fc->Input == VENC_JPEG_IN_I420) {
         CHECK(n == 4u);
         CHECK(addr[0] == VEPU121_IN_PLANE0);
         CHECK(addr[1] == VEPU121_IN_PLANE1);
         CHECK(addr[2] == VEPU121_IN_PLANE2);
         CHECK(addr[3] == VEPU121_OUT_STRM);
      } else if (fc->Input == VENC_JPEG_IN_NV12) {
         CHECK(n == 3u);
         CHECK(addr[0] == VEPU121_IN_PLANE0);
         CHECK(addr[1] == VEPU121_IN_PLANE1);
         CHECK(addr[2] == VEPU121_OUT_STRM);
      } else {
         CHECK(n == 2u);
         CHECK(addr[0] == VEPU121_IN_PLANE0);
         CHECK(addr[1] == VEPU121_OUT_STRM);
      }
   }
}

/*
 * 写表的拒绝：输出地址落在本进程的预留区、越过地址上限，都报在 0x134 上，字段
 * 名是 entry.value（[R] 第 5 节的写表在 1080p 不分段那一份上改输出地址）。
 */
static void
test_emit_rejects (void)
{
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   VENC_WTAB_PRIV priv;
   VENC_WTAB_ERROR err;
   uint32_t Ret;

   CHECK(img_cfg(&cfg, &plan, 1920u, 1080u, 1u, 0u) == VENC_JPEG_OK);

   /* 输出地址 0x40000100 落在预留区 [0x40000000, 0x41000000)。 */
   CHECK(venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x40000100u, 0x00100000u,
                       &img, NULL) == VENC_JPEG_OK);
   memset(&err, 0xAA, sizeof(err));
   Ret = venc_jpeg_emit(&img, &priv, 0x40000000ull, 0x01000000ull, &err);
   CHECK(Ret == VENC_WTAB_REJ_IOVA_RESV);
   CHECK(err.Code == Ret);
   CHECK(err.Reg == VEPU121_OUT_STRM);
   CHECK(err.Field != NULL && strcmp(err.Field, "entry.value") == 0);

   /* 输出地址 0xFFE00000 不小于地址上限。 */
   CHECK(venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0xFFE00000u, 0x00100000u,
                       &img, NULL) == VENC_JPEG_OK);
   memset(&err, 0xAA, sizeof(err));
   Ret = venc_jpeg_emit(&img, &priv, 0x40000000ull, 0x01000000ull, &err);
   CHECK(Ret == VENC_WTAB_REJ_IOVA_HI);
   CHECK(err.Code == Ret);
   CHECK(err.Reg == VEPU121_OUT_STRM);
   CHECK(err.Field != NULL && strcmp(err.Field, "entry.value") == 0);
}

int
main (void)
{
   test_plans();
   test_rejects();
   test_accepts();
   test_reason_names();
   test_img_single();
   test_img_parts();
   test_img_formats();
   test_img_rotation();
   test_img_crop();
   test_img_rejects();
   test_trailer();
   test_results();
   test_result_reason_names();
   test_emit_plans();
   test_emit_formats();
   test_emit_rejects();

   if (failures != 0) {
      printf("venc_jpeg: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_jpeg: all passed\n");
   return 0;
}
