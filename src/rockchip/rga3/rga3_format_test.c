/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 格式表、DXGI 格式换算与表面核对（rga3_format.c）的主机单测。
 *
 * 期望值取自参考实现的输出，
 * 不取自被测代码：第 2 节的五项格式，第 7 节前五行与行距、地址的各项拒绝。
 *
 * 核对四件事：
 *   - 五种格式的域、采样、每像素字节、平面数、alpha 与读侧、写侧四个字段。
 *   - DXGI 的值到本库格式，含表外的 0 与 0xFFFFFFFF。
 *   - J1 的输入与输出表面通过核对；格式、行距、地址的每个拒绝给出原因码、
 *     字段名与取值。
 *   - 原因码的短词。
 * 文档：VID-D11V-RGA
 */

#include <stdio.h>
#include <string.h>

#include "rga3.h"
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

/* J1 的源表面：NV12 1920×1080，行距 1920，色度紧接亮度之后（1088 行）。 */
static const struct rga3_surface j1_in = {
   RGA3_FMT_NV12, 0x10000000u, 0x101FE000u, 1920u, 1920u, 1080u,
};

/* J1 的输出表面：B8G8R8A8 1280×720，行距 5120。 */
static const struct rga3_surface j1_out = {
   RGA3_FMT_B8G8R8A8, 0x20000000u, 0u, 5120u, 1280u, 720u,
};

/* 期望的表面核对结果。field 为 NULL 表示通过。 */
static void
expect_surface (const char *name, const struct rga3_surface *surf, uint32_t side,
                uint32_t out, uint32_t reason, const char *field,
                uint32_t value)
{
   struct rga3_reject why;
   uint32_t           got;

   memset(&why, 0xEE, sizeof(why));
   got = rga3_surface_check(surf, side, out, &why);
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

/* 第 2 节的格式表：五项逐值相同。 */
static void
test_format_table (void)
{
   static const struct {
      uint32_t format;
      uint32_t yuv, chroma, bpp, planes, alpha;
      uint32_t rd_pic, rd_layout, rd_swap, rd_yc;
      uint32_t wr_supported, wr_pic, wr_layout, wr_swap, wr_yc;
   } expected[] = {
      { RGA3_FMT_NV12, 1u, RGA3_CHROMA_420, 1u, 2u, 0u,
        0x0u, 1u, 0u, 0u, 1u, 0x0u, 1u, 0u, 0u },
      { RGA3_FMT_YUY2, 1u, RGA3_CHROMA_422, 2u, 1u, 0u,
        0x1u, 2u, 0u, 1u, 0u, 0u, 0u, 0u, 0u },
      { RGA3_FMT_B8G8R8A8, 0u, RGA3_CHROMA_NONE, 4u, 1u, 1u,
        0x6u, 2u, 0u, 0u, 1u, 0x6u, 2u, 0u, 0u },
      { RGA3_FMT_B8G8R8X8, 0u, RGA3_CHROMA_NONE, 4u, 1u, 0u,
        0x6u, 2u, 0u, 0u, 1u, 0x6u, 2u, 0u, 0u },
      { RGA3_FMT_R8G8B8A8, 0u, RGA3_CHROMA_NONE, 4u, 1u, 1u,
        0x8u, 2u, 0u, 0u, 1u, 0x6u, 2u, 1u, 0u },
   };
   struct rga3_format_info info;
   uint32_t               i;

   CHECK(sizeof(expected) / sizeof(expected[0]) == RGA3_FMT_R8G8B8A8,
         "expected table has %u rows", (unsigned)(sizeof(expected) /
                                                  sizeof(expected[0])));
   for (i = 0u; i < sizeof(expected) / sizeof(expected[0]); i++) {
      memset(&info, 0, sizeof(info));
      CHECK(rga3_format_get(expected[i].format, &info) == 1u,
            "format %u is missing", expected[i].format);
      CHECK(info.format == expected[i].format, "format %u: id %u",
            expected[i].format, info.format);
      CHECK(info.yuv == expected[i].yuv, "format %u: yuv %u", expected[i].format,
            info.yuv);
      CHECK(info.chroma == expected[i].chroma, "format %u: chroma %u",
            expected[i].format, info.chroma);
      CHECK(info.bpp == expected[i].bpp, "format %u: bpp %u",
            expected[i].format, info.bpp);
      CHECK(info.planes == expected[i].planes, "format %u: planes %u",
            expected[i].format, info.planes);
      CHECK(info.has_alpha == expected[i].alpha, "format %u: alpha %u",
            expected[i].format, info.has_alpha);
      CHECK(info.rd_pic == expected[i].rd_pic &&
            info.rd_layout == expected[i].rd_layout &&
            info.rd_swap == expected[i].rd_swap &&
            info.rd_yc == expected[i].rd_yc,
            "format %u: read %u/%u/%u/%u, expected %u/%u/%u/%u",
            expected[i].format, info.rd_pic, info.rd_layout, info.rd_swap,
            info.rd_yc, expected[i].rd_pic, expected[i].rd_layout,
            expected[i].rd_swap, expected[i].rd_yc);
      CHECK(info.wr_supported == expected[i].wr_supported,
            "format %u: write side %u, expected %u", expected[i].format,
            info.wr_supported, expected[i].wr_supported);
      CHECK(info.wr_pic == expected[i].wr_pic &&
            info.wr_layout == expected[i].wr_layout &&
            info.wr_swap == expected[i].wr_swap &&
            info.wr_yc == expected[i].wr_yc,
            "format %u: write %u/%u/%u/%u, expected %u/%u/%u/%u",
            expected[i].format, info.wr_pic, info.wr_layout, info.wr_swap,
            info.wr_yc, expected[i].wr_pic, expected[i].wr_layout,
            expected[i].wr_swap, expected[i].wr_yc);
   }

   /* 表外的格式：NONE 与任意值都取不到，出参不动。 */
   memset(&info, 0x5A, sizeof(info));
   CHECK(rga3_format_get(RGA3_FMT_NONE, &info) == 0u, "NONE is in the table");
   CHECK(info.format == 0x5A5A5A5Au, "out parameter changed on a miss");
   CHECK(rga3_format_get(99u, NULL) == 0u, "format 99 with no out parameter");
}

static void
test_from_dxgi (void)
{
   static const struct {
      uint32_t dxgi;
      uint32_t format;
   } cases[] = {
      { 103u,        RGA3_FMT_NV12 },
      { 107u,        RGA3_FMT_YUY2 },
      { 87u,         RGA3_FMT_B8G8R8A8 },
      { 88u,         RGA3_FMT_B8G8R8X8 },
      { 28u,         RGA3_FMT_R8G8B8A8 },
      { 104u,        RGA3_FMT_NONE },   /* P010 */
      { 100u,        RGA3_FMT_NONE },   /* AYUV */
      { 24u,         RGA3_FMT_NONE },   /* R10G10B10A2 */
      { 10u,         RGA3_FMT_NONE },   /* R16G16B16A16_FLOAT */
      { 0u,          RGA3_FMT_NONE },
      { 0xFFFFFFFFu, RGA3_FMT_NONE },
   };
   uint32_t i;

   for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint32_t got = rga3_format_from_dxgi(cases[i].dxgi);

      CHECK(got == cases[i].format, "DXGI %u: format %u, expected %u",
            cases[i].dxgi, got, cases[i].format);
   }
}

/* J1 的输入与输出表面通过；两处各自的拒绝（第 7 节的前五行与行距、地址）。 */
static void
test_surface_check (void)
{
   struct rga3_surface s;

   expect_surface("J1 input", &j1_in, RGA3_SIDE_LAYER0, 0u, RGA3_OK, NULL, 0u);
   expect_surface("J1 output", &j1_out, RGA3_SIDE_OUT, 1u, RGA3_OK, NULL, 0u);

   /* 输出侧不收的格式：P010、R16G16B16A16_FLOAT 与 YUY2。前两种在
    * rga3_format_from_dxgi 里已经变成 NONE，YUY2 是表里的格式而写侧不收。 */
   s = j1_out;
   s.format = rga3_format_from_dxgi(104u);
   expect_surface("out P010", &s, RGA3_SIDE_OUT, 1u, RGA3_REJ_FORMAT,
                  "out.format", RGA3_FMT_NONE);
   s.format = rga3_format_from_dxgi(10u);
   expect_surface("out R16G16B16A16_FLOAT", &s, RGA3_SIDE_OUT, 1u,
                  RGA3_REJ_FORMAT, "out.format", RGA3_FMT_NONE);
   s.format = RGA3_FMT_YUY2;
   expect_surface("out YUY2", &s, RGA3_SIDE_OUT, 1u, RGA3_REJ_FORMAT,
                  "out.format", RGA3_FMT_YUY2);

   /* 输入侧不收的格式：AYUV 与 P010。 */
   s = j1_in;
   s.format = rga3_format_from_dxgi(100u);
   expect_surface("in AYUV", &s, RGA3_SIDE_LAYER0, 0u, RGA3_REJ_FORMAT,
                  "layer0.format", RGA3_FMT_NONE);
   s.format = rga3_format_from_dxgi(104u);
   expect_surface("in P010", &s, RGA3_SIDE_LAYER0, 0u, RGA3_REJ_FORMAT,
                  "layer0.format", RGA3_FMT_NONE);

   /* 行距：不是 16 的倍数、超过 32768、小于宽 × 每像素字节。 */
   s = j1_out;
   s.pitch = 5128u;
   expect_surface("out pitch 5128", &s, RGA3_SIDE_OUT, 1u, RGA3_REJ_PITCH,
                  "out.pitch", 5128u);
   s = j1_in;
   s.pitch = 32784u;
   expect_surface("in pitch 32784", &s, RGA3_SIDE_LAYER0, 0u, RGA3_REJ_PITCH,
                  "layer0.pitch", 32784u);
   s = j1_out;
   s.pitch = 5104u;                        /* < 1280 × 4 */
   expect_surface("out pitch below the width", &s, RGA3_SIDE_OUT, 1u,
                  RGA3_REJ_PITCH, "out.pitch", 5104u);

   /* 地址：色度不是 16 字节对齐；亮度到了保留给 SRAM 行缓冲的上限。 */
   s = j1_in;
   s.c_addr = 0x10FF0008u;
   expect_surface("in chroma 0x10ff0008", &s, RGA3_SIDE_LAYER0, 0u,
                  RGA3_REJ_ADDRESS, "layer0.c", 0x10FF0008u);
   s = j1_in;
   s.y_addr = 0xFFE00000u;
   expect_surface("in luma 0xffe00000", &s, RGA3_SIDE_LAYER0, 0u,
                  RGA3_REJ_ADDRESS, "layer0.y", 0xFFE00000u);
   s = j1_out;
   s.y_addr = 0u;
   expect_surface("out address 0", &s, RGA3_SIDE_OUT, 1u, RGA3_REJ_ADDRESS,
                  "out.y", 0u);
   s = j1_in;
   s.c_addr = 0u;
   expect_surface("in chroma 0", &s, RGA3_SIDE_LAYER0, 0u, RGA3_REJ_ADDRESS,
                  "layer0.c", 0u);

   /* 第 1 层用 layer1.* 的字段名。 */
   s = j1_in;
   s.pitch = 1912u;
   expect_surface("layer 1 pitch", &s, RGA3_SIDE_LAYER1, 0u, RGA3_REJ_PITCH,
                  "layer1.pitch", 1912u);

   /* 次序：格式先于行距，行距先于地址。 */
   s = j1_in;
   s.format = RGA3_FMT_NONE;
   s.pitch = 1912u;
   s.y_addr = 0u;
   expect_surface("format before pitch and address", &s, RGA3_SIDE_LAYER0, 0u,
                  RGA3_REJ_FORMAT, "layer0.format", RGA3_FMT_NONE);
   s = j1_in;
   s.pitch = 1912u;
   s.y_addr = 0u;
   expect_surface("pitch before address", &s, RGA3_SIDE_LAYER0, 0u,
                  RGA3_REJ_PITCH, "layer0.pitch", 1912u);
}

/* 原因码的短词与"设计总述"第 2 条逐字相同；表外的取值回 unknown。 */
static void
test_reason_text (void)
{
   static const struct {
      uint32_t code;
      const char *text;
   } names[] = {
      { RGA3_OK,                  "ok" },
      { RGA3_REJ_LAYERS,          "layers" },
      { RGA3_REJ_FORMAT,          "format" },
      { RGA3_REJ_PITCH,           "pitch" },
      { RGA3_REJ_ADDRESS,         "address" },
      { RGA3_REJ_RECT,            "rect" },
      { RGA3_REJ_SIZE,            "size" },
      { RGA3_REJ_PARITY,          "parity" },
      { RGA3_REJ_ALIGN,           "align" },
      { RGA3_REJ_ALPHA,           "alpha" },
      { RGA3_REJ_ROTATION,        "rotation" },
      { RGA3_REJ_SCALE,           "scale" },
      { RGA3_REJ_CSC_MODE,        "csc-mode" },
      { RGA3_REJ_RGB_RANGE,       "rgb-range" },
      { RGA3_REJ_CSC_SAME_DOMAIN, "csc-same-domain" },
      { RGA3_REJ_TABLE,           "table" },
   };
   uint32_t i;

   for (i = 0u; i < sizeof(names) / sizeof(names[0]); i++)
      CHECK(strcmp(rga3_reason_text(names[i].code), names[i].text) == 0,
            "reason %u: '%s', expected '%s'", names[i].code,
            rga3_reason_text(names[i].code), names[i].text);
   CHECK(strcmp(rga3_reason_text(0xFFFFFFFFu), "unknown") == 0,
         "an out-of-table reason: '%s'", rga3_reason_text(0xFFFFFFFFu));

   /* 15 个拒绝的号连续，与共享头的表的写法一致。 */
   CHECK(RGA3_REJ_TABLE == 15u, "table reason %u", RGA3_REJ_TABLE);
}

int
main (void)
{
   test_format_table();
   test_from_dxgi();
   test_surface_check();
   test_reason_text();

   if (failures) {
      printf("rga3_format: %d failed\n", failures);
      return 1;
   }
   printf("rga3_format: all passed\n");
   return 0;
}
