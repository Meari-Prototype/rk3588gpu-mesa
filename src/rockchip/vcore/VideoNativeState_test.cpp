/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoNativeState_test.cpp --
 *    原生布局拷贝纯逻辑（VideoNativeState.h）的逐值单测：线性字节下标、CPU
 *    参照取样、一次拷贝的两次绘制规划与源大小核对。meson test 名
 *    d3d10umd_video_native_state。
 *
 *    期望值按线性布局算式得出：Pitch 是宽向上取 16 对齐，ChromaOffset = Pitch ×
 *    对齐高（高按宏块 16 取整），FrameSize 上界是 ChromaOffset × 3/2 再按 4096
 *    向上取整。176 × 144 得 Pitch 176、ChromaOffset 25344、FrameSize 40960；
 *    1920 × 1080（对齐高 1088）得 ChromaOffset 2,088,960、FrameSize 3,133,440。
 *    取样下标按 Cb = ChromaOffset + y × Pitch + 2x、Cr = Cb + 1，四个参考点是
 *    0、25343、25344 与 38014（色度 +1 为 Cr）；48 × 48 与 1920 × 1088 按同一算式。
 *    假数据块每字节取自身下标的低 8 位（着色器单测用同一块，见
 *    VideoNativeNir_test.c），取样期望按块内容手算。
 * 文档：VID-D11V-LEGCY
 */
#include <stdio.h>
#include <string.h>

#include "VideoNativeState.h"

static int g_fail = 0;
static int g_pass = 0;
#define CHECK(expr) do { if (expr) g_pass++; else { g_fail++; \
   printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); } } while (0)

/* 假数据块：每字节取自身下标的低 8 位。40,960 字节是 176 × 144 的 FrameSize
 * （原生块的 4096 对齐上界），色度末字节的下标 38,015 在块内。 */
#define FAKE_PITCH         176u
#define FAKE_CHROMA_OFFSET 25344u
#define FAKE_FRAME_SIZE    40960u
#define FAKE_WIDTH         176u
#define FAKE_HEIGHT        144u

static uint8_t fake_block[FAKE_FRAME_SIZE];

static void
fill_fake_block(void)
{
   for (uint32_t i = 0; i < FAKE_FRAME_SIZE; i++)
      fake_block[i] = (uint8_t)(i & 0xFFu);
}

/* 下标算式与四个参考点的下标（亮度 (0,0)、(175,143)，色度 (0,0)、(87,71)；
 * 色度的 Cr 是 +1 字节）。 */
static void
test_byte_index(void)
{
   CHECK(nativeByteIndex(FAKE_PITCH, FAKE_CHROMA_OFFSET, 0, 0, 0) == 0u);
   CHECK(nativeByteIndex(FAKE_PITCH, FAKE_CHROMA_OFFSET, 0, 175, 143) == 25343u);
   CHECK(nativeByteIndex(FAKE_PITCH, FAKE_CHROMA_OFFSET, 1, 0, 0) == 25344u);
   CHECK(nativeByteIndex(FAKE_PITCH, FAKE_CHROMA_OFFSET, 1, 87, 71) == 38014u);

   /* 亮度末像素与色度末像素的 Cr：色度末像素的 Cr 是整块最大下标。 */
   CHECK(nativeByteIndex(FAKE_PITCH, FAKE_CHROMA_OFFSET, 1, 87, 71) + 1u ==
         38015u);
   CHECK(nativeByteIndex(FAKE_PITCH, FAKE_CHROMA_OFFSET, 0, 175, 143) <
         FAKE_CHROMA_OFFSET);

   /* 1920 × 1080（布局与 1920 × 1088 相同：宏块高 68 行）：最大下标
    * 2,088,960 + 539 × 1920 + 1,919 = 3,125,759，小于 FrameSize 3,133,440。 */
   CHECK(nativeByteIndex(1920u, 2088960u, 1, 959u, 539u) == 3125758u);
   CHECK(nativeByteIndex(1920u, 2088960u, 1, 959u, 539u) + 1u == 3125759u);
   CHECK(3125759u < 3133440u);
}

/* CPU 参照取样：亮度回 1 字节，色度回 Cb（低 8 位）与 Cr（次 8 位）。 */
static void
test_sample(void)
{
   fill_fake_block();

   /* 亮度：字节内容就是下标的低 8 位。 */
   CHECK(nativeSample(fake_block, FAKE_PITCH, FAKE_CHROMA_OFFSET, 0, 0, 0) ==
         0x00u);
   CHECK(nativeSample(fake_block, FAKE_PITCH, FAKE_CHROMA_OFFSET, 0, 175, 143) ==
         0xFFu);   /* 25343 & 0xFF */
   CHECK(nativeSample(fake_block, FAKE_PITCH, FAKE_CHROMA_OFFSET, 0, 4, 2) ==
         0x64u);   /* 2 × 176 + 4 = 356 & 0xFF */

   /* 色度 (0,0)：Cb 在 25344（低 8 位 0x00）、Cr 在 25345（0x01）。
    * 色度 (87,71)：Cb 38,014（0x7E）、Cr 38,015（0x7F）。 */
   CHECK(nativeSample(fake_block, FAKE_PITCH, FAKE_CHROMA_OFFSET, 1, 0, 0) ==
         0x0100u);
   CHECK(nativeSample(fake_block, FAKE_PITCH, FAKE_CHROMA_OFFSET, 1, 87, 71) ==
         0x7F7Eu);

   /* Cb、Cr 的字节次序：手工改两字节后取样跟着变。 */
   fake_block[FAKE_CHROMA_OFFSET] = 0x11u;
   fake_block[FAKE_CHROMA_OFFSET + 1u] = 0x22u;
   CHECK(nativeSample(fake_block, FAKE_PITCH, FAKE_CHROMA_OFFSET, 1, 0, 0) ==
         0x2211u);
   fill_fake_block();
}

/* 规划：目标尺寸、两次绘制与源大小核对。 */
static void
test_plan(void)
{
   struct NativeSourceLayout src;
   struct NativeLayerPlan plan;

   /* 176 × 144 的块配 176 × 144 的目标：亮度 176 × 144、色度 88 × 72，
    * 最大下标 38,015 < 40,960。 */
   src.pitch = FAKE_PITCH;
   src.chroma_offset = FAKE_CHROMA_OFFSET;
   src.frame_size = FAKE_FRAME_SIZE;
   CHECK(nativePlanLayer(FAKE_WIDTH, FAKE_HEIGHT, &src, &plan) ==
         NATIVE_PLAN_OK);
   CHECK(plan.draw[0].plane == 0u && plan.draw[0].dst_width == 176u &&
         plan.draw[0].dst_height == 144u &&
         plan.draw[0].samples_per_pixel == 1u);
   CHECK(plan.draw[1].plane == 1u && plan.draw[1].dst_width == 88u &&
         plan.draw[1].dst_height == 72u &&
         plan.draw[1].samples_per_pixel == 2u);
   CHECK(plan.max_byte_index == 38015u);
   CHECK(plan.pitch == 176u && plan.chroma_offset == 25344u &&
         plan.frame_size == 40960u);

   /* 目标 1920 × 1080、源布局 1920 × 1088（宏块高 68 行）：亮度 1920 × 1080、
    * 色度 960 × 540；最大下标 3,125,759 < 3,133,440，源大小足够。 */
   src.pitch = 1920u;
   src.chroma_offset = 2088960u;
   src.frame_size = 3133440u;
   CHECK(nativePlanLayer(1920u, 1080u, &src, &plan) == NATIVE_PLAN_OK);
   CHECK(plan.draw[0].dst_width == 1920u && plan.draw[0].dst_height == 1080u);
   CHECK(plan.draw[1].dst_width == 960u && plan.draw[1].dst_height == 540u);
   CHECK(plan.max_byte_index == 3125759u);

   /* 1920 × 1088 满块：最大下标恰比 FrameSize 小 1（末字节的 Cr）。 */
   CHECK(nativePlanLayer(1920u, 1088u, &src, &plan) == NATIVE_PLAN_OK);
   CHECK(plan.max_byte_index == 3133439u);

   /* 48 × 48（最小尺寸）：最大下标 2,304 + 23 × 48 + 47 = 3,455 < 4,096。 */
   src.pitch = 48u;
   src.chroma_offset = 2304u;
   src.frame_size = 4096u;
   CHECK(nativePlanLayer(48u, 48u, &src, &plan) == NATIVE_PLAN_OK);
   CHECK(plan.max_byte_index == 3455u);

   /* 源块比目标小（176 × 144 的块配 352 × 288 的目标）：拒绝；需要的大小
    * 25,344 + 143 × 176 + 351 = 50,863，源只有 40,960。 */
   src.pitch = FAKE_PITCH;
   src.chroma_offset = FAKE_CHROMA_OFFSET;
   src.frame_size = FAKE_FRAME_SIZE;
   CHECK(nativePlanLayer(352u, 288u, &src, &plan) == NATIVE_PLAN_SOURCE);
   CHECK(plan.max_byte_index == 50863u);
   CHECK(50863u >= FAKE_FRAME_SIZE);
   CHECK(strcmp(nativePlanFieldText(NATIVE_PLAN_SOURCE), "frameSize") == 0);

   /* 宽或高为 0 拒绝（图像尺寸只决定有效区域，奇数合法）；行距放不下一行
    * （源大小核对已过、宽大于行距）拒绝。 */
   CHECK(nativePlanLayer(0u, 144u, &src, &plan) == NATIVE_PLAN_SIZE);
   CHECK(nativePlanLayer(176u, 0u, &src, &plan) == NATIVE_PLAN_SIZE);
   src.pitch = 160u;
   CHECK(nativePlanLayer(176u, 144u, &src, &plan) == NATIVE_PLAN_PITCH);
   src.pitch = FAKE_PITCH;
   CHECK(nativePlanLayer(176u, 144u, &src, &plan) == NATIVE_PLAN_OK);

   /* 奇数尺寸收下：开发板实测 vp8-comprehensive-006 是 175 × 143 的帧（布局按
    * 宏块对齐的 176 × 144：Pitch 176、ChromaOffset 25344、FrameSize 40,960），
    * 亮度画 175 × 143、色度画 88 × 72（(宽+1)/2 × (高+1)/2），最大下标
    * 25,344 + 71 × 176 + 175 = 38,015 < 40,960。 */
   CHECK(nativePlanLayer(175u, 143u, &src, &plan) == NATIVE_PLAN_OK);
   CHECK(plan.draw[0].dst_width == 175u && plan.draw[0].dst_height == 143u);
   CHECK(plan.draw[1].dst_width == 88u && plan.draw[1].dst_height == 72u);
   CHECK(plan.max_byte_index == 38015u);
   /* 宽偶高奇、宽奇高偶同样收下，色度取整方向跟随各自维度。 */
   CHECK(nativePlanLayer(175u, 144u, &src, &plan) == NATIVE_PLAN_OK);
   CHECK(plan.draw[1].dst_width == 88u && plan.draw[1].dst_height == 72u);
   CHECK(nativePlanLayer(176u, 143u, &src, &plan) == NATIVE_PLAN_OK);
   CHECK(plan.draw[1].dst_width == 88u && plan.draw[1].dst_height == 72u);

   CHECK(strcmp(nativePlanFieldText(NATIVE_PLAN_SIZE), "size") == 0);
   CHECK(strcmp(nativePlanFieldText(NATIVE_PLAN_PITCH), "pitch") == 0);
   CHECK(strcmp(nativePlanFieldText(NATIVE_PLAN_OK), "none") == 0);
}

int main(void)
{
   test_byte_index();
   test_sample();
   test_plan();

   printf("VideoNativeState: pass=%d fail=%d\n", g_pass, g_fail);
   return g_fail ? 1 : 0;
}
