/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoB10State_test.cpp --
 *    10 位输出纯逻辑（VideoB10State.h）的逐值单测：CPU 参照拆包、解码单元的输出
 *    地址、每层两次绘制的规划与拒绝。meson test 名 d3d10umd_video_b10_state。
 *
 *    真实输入：VP9 profile 2 码流 vp9-conf-10bit-yuv420 关键帧在开发板上由硬件写出
 *    的输出面亮度第 0 行与色度第 0 行前 32 字节（开发板实测原样字节），期望值是
 *    参照解码器 MSVP9DEC 对同一帧解出的 P010 第 0 行前 25 个样本。这组字节与直接
 *    提交探针的拆包单测（vp9-unpack10）是同一组，两边的拆包对同一输入结果相同。
 *    设想值：手排的紧凑 10 位行，宽除以 4 余 0～3 各一行，排法写在各用例的注释里。
 * 文档：VID-D11V-B10
 */
#include <stdio.h>
#include <string.h>

#include "VideoB10State.h"
#include "VideoFormatLayout.h"

static int g_fail = 0;
static int g_pass = 0;
#define CHECK(expr) do { if (expr) g_pass++; else { g_fail++; \
   printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); } } while (0)

/* 一行拆成 P010 后与期望样值逐个比（期望给 10 位或 8 位原值，按位深左移）。 */
static void check_row(const uint8_t *src, uint32_t samples, uint32_t bits,
                      const uint16_t *want_raw)
{
   uint8_t out[128];
   const uint32_t shift = bits == B10_SRC_BITS_8 ? 8u : 6u;
   memset(out, 0xCD, sizeof out);
   b10UnpackPlane(src, 0, 1, samples, bits, out, 0);
   for (uint32_t s = 0; s < samples; s++) {
      const uint16_t want = (uint16_t)(want_raw[s] << shift);
      CHECK(b10Sample(src, s, bits) == want);
      CHECK(out[2u * s] == (uint8_t)(want & 0xFFu));
      CHECK(out[2u * s + 1u] == (uint8_t)(want >> 8));
   }
   /* 只写 samples 个样本的 2 × samples 字节，之后不动。 */
   CHECK(out[2u * samples] == 0xCD);
}

/* 设想值：8 个样本 0x3FF、0、0x155、0x2AA、1、0x200、0x3FF、0x3FF 按低位在前的
 * 连续 10 位手排成 10 字节；P010 字节逐个手写。 */
static void test_made_row(void)
{
   static const uint8_t src[10] = { 0xFFu, 0x03u, 0x50u, 0x95u, 0xAAu,
                                    0x01u, 0x00u, 0xF8u, 0xFFu, 0xFFu };
   static const uint16_t want[8] = { 0x3FFu, 0u, 0x155u, 0x2AAu, 1u, 0x200u,
                                     0x3FFu, 0x3FFu };
   /* 0x3FF << 6 = 0xFFC0、0x155 << 6 = 0x5540、0x2AA << 6 = 0xAA80、
    * 1 << 6 = 0x0040、0x200 << 6 = 0x8000，按 16 位小端写。 */
   static const uint8_t p010[16] = { 0xC0u, 0xFFu, 0x00u, 0x00u, 0x40u, 0x55u,
                                     0x80u, 0xAAu, 0x40u, 0x00u, 0x00u, 0x80u,
                                     0xC0u, 0xFFu, 0xC0u, 0xFFu };
   uint8_t out[16];
   b10UnpackPlane(src, 0, 1, 8, B10_SRC_BITS_10, out, 0);
   CHECK(memcmp(out, p010, sizeof p010) == 0);
   check_row(src, 8, B10_SRC_BITS_10, want);
   CHECK(b10SourceRowBytes(8, B10_SRC_BITS_10) == 10);
}

/* 开发板实测：亮度与色度第 0 行前 32 字节装 25 个完整样本。 */
static void test_board_rows(void)
{
   static const uint8_t board_y[32] = {
      0xB6u, 0x11u, 0x69u, 0xE9u, 0x6Du, 0x64u, 0x65u, 0x67u, 0xABu, 0xCBu, 0x06u,
      0x57u, 0x7Bu, 0x9Cu, 0x28u, 0x94u, 0x38u, 0x52u, 0x88u, 0x1Fu, 0x78u, 0xD0u,
      0xF1u, 0x06u, 0x1Bu, 0x6Cu, 0xBCu, 0x41u, 0x87u, 0x1Cu, 0x6Au, 0x94u
   };
   static const uint8_t board_uv[32] = {
      0x53u, 0xCDu, 0x27u, 0x15u, 0x79u, 0x5Au, 0x91u, 0x87u, 0x54u, 0x7Cu, 0x49u,
      0xE1u, 0x07u, 0x19u, 0x7Fu, 0xEAu, 0x15u, 0x88u, 0x1Eu, 0x82u, 0xF1u, 0x19u,
      0x18u, 0x1Fu, 0x81u, 0xF1u, 0x11u, 0x18u, 0x1Fu, 0x81u, 0xF1u, 0x11u
   };
   static const uint16_t ref_y[25] = {
      438u, 580u, 662u, 439u, 356u, 473u, 694u, 814u, 774u, 725u, 455u, 162u, 148u,
      142u, 133u, 126u, 120u, 116u, 111u, 108u, 108u, 111u, 116u, 114u, 106u
   };
   static const uint16_t ref_uv[25] = {
      339u, 499u, 338u, 484u, 346u, 484u, 328u, 497u, 329u, 504u, 400u, 508u, 490u,
      517u, 488u, 520u, 497u, 518u, 497u, 516u, 497u, 516u, 497u, 516u, 497u
   };
   check_row(board_y, 25, B10_SRC_BITS_10, ref_y);
   check_row(board_uv, 25, B10_SRC_BITS_10, ref_uv);
   /* 色度：第 0 个 P010 像素的两个分量是 Cb0 = 339、Cr0 = 499。 */
   CHECK(b10Sample(board_uv, 0, B10_SRC_BITS_10) == (uint16_t)(339u << 6));
   CHECK(b10Sample(board_uv, 1, B10_SRC_BITS_10) == (uint16_t)(499u << 6));
}

/* 宽除以 4 余 0～3：样本按位串手排（样本 S 的位 k 落在第 (10S + k) / 8 字节的
 * 第 (10S + k) % 8 位）。例：宽 4 的 1、2、3、4：1 在第 0 位 → 字节 0 = 0x01；
 * 2 在第 11 位 → 字节 1 = 0x08；3 在第 20、21 位 → 字节 2 = 0x30；4 在第 32 位 →
 * 字节 4 = 0x01。 */
static void test_width_mod4(void)
{
   static const uint8_t w4[5] = { 0x01u, 0x08u, 0x30u, 0x00u, 0x01u };
   static const uint16_t w4s[4] = { 1u, 2u, 3u, 4u };
   /* 宽 5：前 4 个同上，第 5 个 0x3FF 占第 40～49 位 → 字节 5 = 0xFF、字节 6 = 0x03。 */
   static const uint8_t w5[7] = { 0x01u, 0x08u, 0x30u, 0x00u, 0x01u, 0xFFu, 0x03u };
   static const uint16_t w5s[5] = { 1u, 2u, 3u, 4u, 0x3FFu };
   static const uint8_t w6[8] = { 0xFFu, 0x03u, 0x58u, 0x95u, 0xAAu, 0x01u,
                                  0x00u, 0x04u };
   static const uint16_t w6s[6] = { 0x3FFu, 0x200u, 0x155u, 0x2AAu, 1u, 0x100u };
   static const uint8_t w7[9] = { 0x11u, 0x88u, 0x30u, 0x03u, 0x11u, 0x55u,
                                  0x98u, 0xF1u, 0x3Fu };
   static const uint16_t w7s[7] = { 0x011u, 0x022u, 0x033u, 0x044u, 0x055u,
                                    0x066u, 0x3FFu };
   check_row(w4, 4, B10_SRC_BITS_10, w4s);
   check_row(w5, 5, B10_SRC_BITS_10, w5s);
   check_row(w6, 6, B10_SRC_BITS_10, w6s);
   check_row(w7, 7, B10_SRC_BITS_10, w7s);
   CHECK(b10SourceRowBytes(4, B10_SRC_BITS_10) == 5);
   CHECK(b10SourceRowBytes(5, B10_SRC_BITS_10) == 7);
   CHECK(b10SourceRowBytes(6, B10_SRC_BITS_10) == 8);
   CHECK(b10SourceRowBytes(7, B10_SRC_BITS_10) == 9);

   /* 每个样本读的第二个字节都在一行的字节宽之内（着色器取同两个字节）。 */
   uint32_t past = 0;
   for (uint32_t w = 1; w <= 8192; w++) {
      const uint32_t last = ((10u * (w - 1u)) >> 3) + 1u;
      if (last >= b10SourceRowBytes(w, B10_SRC_BITS_10))
         past++;
   }
   CHECK(past == 0);
}

/* 8 位源（HEVC Main10 解码器收到 8 位码流，紧凑区按 NV12 写）：一个样本一个
 * 字节，P010 = v << 8。 */
static void test_8bit_source(void)
{
   static const uint8_t row[6] = { 0x00u, 0x01u, 0x80u, 0xFFu, 0x10u, 0xEBu };
   static const uint16_t want[6] = { 0x00u, 0x01u, 0x80u, 0xFFu, 0x10u, 0xEBu };
   check_row(row, 6, B10_SRC_BITS_8, want);
   CHECK(b10Sample(row, 3, B10_SRC_BITS_8) == 0xFF00u);
   CHECK(b10SourceRowBytes(1920, B10_SRC_BITS_8) == 1920);
}

/* 多行：源行距与目标行距都大于一行的有效字节，行与行之间的空隙不读不写。 */
static void test_plane_pitch(void)
{
   uint8_t src[2 * 16];
   uint8_t dst[2 * 24];
   memset(src, 0, sizeof src);
   memset(dst, 0xCD, sizeof dst);
   /* 第 0 行宽 4：1、2、3、4；第 1 行：0x3FF、0、0、0x3FF（第 30～39 位 → 字节 3
    * 高 2 位 0xC0、字节 4 = 0xFF）。 */
   const uint8_t r0[5] = { 0x01u, 0x08u, 0x30u, 0x00u, 0x01u };
   const uint8_t r1[5] = { 0xFFu, 0x03u, 0x00u, 0xC0u, 0xFFu };
   memcpy(src, r0, 5);
   memcpy(src + 16, r1, 5);
   b10UnpackPlane(src, 16, 2, 4, B10_SRC_BITS_10, dst, 24);
   CHECK(dst[0] == 0x40 && dst[1] == 0x00);    /* 1 << 6 */
   CHECK(dst[6] == 0x00 && dst[7] == 0x01);    /* 4 << 6 = 0x0100 */
   CHECK(dst[8] == 0xCD);                      /* 行尾之后不写 */
   CHECK(dst[24] == 0xC0 && dst[25] == 0xFF);  /* 0x3FF << 6 */
   CHECK(dst[26] == 0x00 && dst[27] == 0x00);
   CHECK(dst[30] == 0xC0 && dst[31] == 0xFF);
   CHECK(dst[32] == 0xCD);
}

/* 解码单元的输出地址：P010 指紧凑区，NV12 指自己的平面；两种都满足
 * "色度 = 亮度 + 行距 × 对齐高度"。 */
static void test_decode_target(void)
{
   struct VfmtLayout L;
   struct B10DecodeTarget t;

   /* P010 1920×1080 17 层的第 16 层：层大小 10,444,800，紧凑偏移 6,266,880 与
    * 9,052,160，紧凑行距 2,560、对齐高 1,088。 */
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), 1920, 1080, 17, 1, &L);
   b10DecodeTarget(&L, 16, &t);
   CHECK(t.compact == 1);
   CHECK(t.stride == 2560);
   CHECK(t.aligned_height == 1088);
   CHECK(t.luma_offset == 16ULL * 10444800 + 6266880);
   CHECK(t.chroma_offset == 16ULL * 10444800 + 9052160);
   CHECK(t.chroma_offset == t.luma_offset + t.stride * t.aligned_height);

   /* P010 176×144 单层：紧凑偏移 147,456 与 196,608，行距 256、对齐高 192。 */
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), 176, 144, 1, 1, &L);
   b10DecodeTarget(&L, 0, &t);
   CHECK(t.compact == 1 && t.stride == 256 && t.aligned_height == 192);
   CHECK(t.luma_offset == 147456 && t.chroma_offset == 196608);
   CHECK(t.chroma_offset == t.luma_offset + t.stride * t.aligned_height);

   /* NV12 1920×1080 两层的第 1 层：层大小 3,342,336，行距 2,048，色度偏移
    * 2,228,224。 */
   vfmtComputeLayout(vfmtGetInfo(DXGIF_NV12), 1920, 1080, 2, 1, &L);
   b10DecodeTarget(&L, 1, &t);
   CHECK(t.compact == 0);
   CHECK(t.stride == 2048);
   CHECK(t.luma_offset == 3342336);
   CHECK(t.chroma_offset == 3342336ULL + 2228224);
   CHECK(t.chroma_offset == t.luma_offset + t.stride * t.aligned_height);
}

/* NV12 解码纹理给解码单元的地址与改前的算法逐值相同：亮度 = 层距 × 层号 +
 * 平面偏移 0，行距 = 平面行距（H.264 与 VP9 profile 0 的结束帧取的就是它）。 */
static void test_decode_target_nv12_unchanged(void)
{
   static const uint32_t sizes[][2] = {
      { 64, 64 }, { 176, 144 }, { 320, 240 }, { 1280, 720 }, { 1920, 1080 },
      { 3840, 2160 }
   };
   unsigned bad = 0;
   for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
      for (uint32_t arr = 1; arr <= 17; arr += 16) {
         struct VfmtLayout L;
         vfmtComputeLayout(vfmtGetInfo(DXGIF_NV12), sizes[i][0], sizes[i][1], arr,
                           1, &L);
         for (uint32_t layer = 0; layer < arr; layer++) {
            struct B10DecodeTarget t;
            b10DecodeTarget(&L, layer, &t);
            const uint64_t old_luma =
               (L.array_stride != 0 ? L.array_stride * layer : 0) + L.plane_offset[0];
            if (t.compact != 0 || t.luma_offset != old_luma ||
                t.chroma_offset != old_luma + L.plane_offset[1] ||
                t.stride != L.row_pitch || t.aligned_height != L.aligned_height)
               bad++;
         }
      }
   }
   CHECK(bad == 0);
}

static void test_compact_extent(void)
{
   uint32_t w = 0, h = 0;
   b10CompactExtent(1920, 1080, 0, &w, &h);
   CHECK(w == 2400 && h == 1080);
   b10CompactExtent(1920, 1080, 1, &w, &h);
   CHECK(w == 2400 && h == 540);
   b10CompactExtent(176, 144, 0, &w, &h);
   CHECK(w == 220 && h == 144);
   b10CompactExtent(176, 144, 1, &w, &h);
   CHECK(w == 220 && h == 72);
}

static void test_plan(void)
{
   struct VfmtLayout L;
   struct B10LayerPlan plan;

   /* 1920×1080 单层、10 位：亮度画 1920×1080、每像素 1 个样本，色度画 960×540、
    * 每像素 2 个样本，两者一行都读 2,400 字节，左移 6 位。 */
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), 1920, 1080, 1, 1, &L);
   CHECK(b10PlanLayer(&L, 1920, 1080, 1, 0, B10_SRC_BITS_10, &plan) == B10_PLAN_OK);
   CHECK(plan.layer == 0 && plan.src_bits == 10 && plan.shift == 6);
   CHECK(plan.draw[0].plane == 0 && plan.draw[0].dst_width == 1920 &&
         plan.draw[0].dst_height == 1080 && plan.draw[0].samples_per_pixel == 1 &&
         plan.draw[0].src_row_bytes == 2400);
   CHECK(plan.draw[1].plane == 1 && plan.draw[1].dst_width == 960 &&
         plan.draw[1].dst_height == 540 && plan.draw[1].samples_per_pixel == 2 &&
         plan.draw[1].src_row_bytes == 2400);

   /* 8 位源：左移 8 位，一行读 1,920 字节。 */
   CHECK(b10PlanLayer(&L, 1920, 1080, 1, 0, B10_SRC_BITS_8, &plan) == B10_PLAN_OK);
   CHECK(plan.shift == 8 && plan.draw[0].src_row_bytes == 1920 &&
         plan.draw[1].src_row_bytes == 1920);

   /* 17 层：第 16 层成立，第 17 层拒绝。 */
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), 1920, 1080, 17, 1, &L);
   CHECK(b10PlanLayer(&L, 1920, 1080, 17, 16, B10_SRC_BITS_10, &plan) == B10_PLAN_OK);
   CHECK(plan.layer == 16);
   CHECK(b10PlanLayer(&L, 1920, 1080, 17, 17, B10_SRC_BITS_10, &plan) == B10_PLAN_LAYER);

   /* 位深只收 8 与 10。 */
   CHECK(b10PlanLayer(&L, 1920, 1080, 17, 0, 0, &plan) == B10_PLAN_SRC_BITS);
   CHECK(b10PlanLayer(&L, 1920, 1080, 17, 0, 9, &plan) == B10_PLAN_SRC_BITS);
   CHECK(b10PlanLayer(&L, 1920, 1080, 17, 0, 12, &plan) == B10_PLAN_SRC_BITS);
   CHECK(b10PlanLayer(&L, 1922, 1080, 17, 0, 10, &plan) == B10_PLAN_OK);
   CHECK(b10PlanLayer(&L, 1921, 1080, 17, 0, 10, &plan) == B10_PLAN_SIZE);
   CHECK(b10PlanLayer(&L, 1920, 0, 17, 0, 10, &plan) == B10_PLAN_SIZE);

   /* 没有紧凑区的布局（NV12 解码纹理、P010 暂存）拒绝。 */
   vfmtComputeLayout(vfmtGetInfo(DXGIF_NV12), 1920, 1080, 1, 1, &L);
   CHECK(b10PlanLayer(&L, 1920, 1080, 1, 0, 10, &plan) == B10_PLAN_NO_COMPACT);
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), 1920, 1080, 1, 0, &L);
   CHECK(b10PlanLayer(&L, 1920, 1080, 1, 0, 10, &plan) == B10_PLAN_NO_COMPACT);

   CHECK(strcmp(b10PlanFieldText(B10_PLAN_NO_COMPACT), "layout.compact_pitch") == 0);
   CHECK(strcmp(b10PlanFieldText(B10_PLAN_LAYER), "layer") == 0);
   CHECK(strcmp(b10PlanFieldText(B10_PLAN_SRC_BITS), "srcBits") == 0);
   CHECK(strcmp(b10PlanFieldText(B10_PLAN_SIZE), "size") == 0);
}

int main(void)
{
   test_made_row();
   test_board_rows();
   test_width_mod4();
   test_8bit_source();
   test_plane_pitch();
   test_decode_target();
   test_decode_target_nv12_unchanged();
   test_compact_extent();
   test_plan();

   printf("VideoB10State: pass=%d fail=%d\n", g_pass, g_fail);
   return g_fail ? 1 : 0;
}
