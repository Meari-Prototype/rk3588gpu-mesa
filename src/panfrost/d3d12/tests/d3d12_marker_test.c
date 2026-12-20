/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ETW 标记的纯函数单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_marker.h，不建设备、不调后端：标记的状态记录、重试时刻的判定
 * 与历史缓冲头的 16 字节逐个输入边界取值（模块文档
 * integration/etw-markers/testing.md 的"电脑上的检查"）：
 *   1. 连续三个标记 0x0000000100000001～0x0000000100000003：下标 2、3、4，
 *      高位 1，低位 {1, 2, 3}，个数 3；
 *   2. 0x00000001FFFFFFFF 之后接 0x0000000200000000：第一个记下（高位 1、低位
 *      0xFFFFFFFF），第二个回"高位不同"，个数 1；
 *   3. 记满 1022 个之后第 1023 个回"已满"，个数 1022；
 *   4. 0（设想的边界值）记下，高位 0、低位 0；
 *   5. 重试：(1000, 0) 到，(1999, 2000) 未到，(2000, 2000) 到；
 *   6. 头：(1, 3) 的 16 字节是 01 00 00 00 05 00 00 00 00 00 00 00 00 00 00 00；
 *      (0xFFFFFFFF, 1022) 的 NumTimestamps 是 1024。
 */
// 文档：D12-INTG-ETW

#include "d3d12_marker.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 连续三个标记：下标从 2 起、高位取第一个、低位逐项存下。 */
static void
case_record_consecutive(void)
{
   struct d3d12_marker_state state;
   uint32_t index = 0;
   UINT64 markers[3] = {0x0000000100000001ull, 0x0000000100000002ull,
                        0x0000000100000003ull};
   unsigned i;

   memset(&state, 0, sizeof(state));
   for (i = 0; i < 3; i++) {
      CHECK(d3d12_marker_record(&state, markers[i], &index) ==
            D3D12_MARKER_RECORDED);
      CHECK(index == D3D12_MARKER_FIRST_MARKER_INDEX + i);
   }
   CHECK(state.count == 3);
   CHECK(state.high == 1u);
   CHECK(state.high_known);
   CHECK(state.low[0] == 1u);
   CHECK(state.low[1] == 2u);
   CHECK(state.low[2] == 3u);
}

/* 高位变化：第一个 0xFFFFFFFF 记下，第二个高位 2 只计数。 */
static void
case_record_high_changed(void)
{
   struct d3d12_marker_state state;
   uint32_t index = 0;

   memset(&state, 0, sizeof(state));
   CHECK(d3d12_marker_record(&state, 0x00000001FFFFFFFFull, &index) ==
         D3D12_MARKER_RECORDED);
   CHECK(index == 2u);
   CHECK(state.high == 1u);
   CHECK(state.count == 1);
   CHECK(state.low[0] == 0xFFFFFFFFul);
   CHECK(d3d12_marker_record(&state, 0x0000000200000000ull, &index) ==
         D3D12_MARKER_RECORD_HIGH_CHANGED);
   CHECK(state.count == 1);
}

/* 容量：记满 1022 个之后第 1023 个回"已满"，状态不改。 */
static void
case_record_full(void)
{
   struct d3d12_marker_state state;
   uint32_t index = 0;
   unsigned i;

   memset(&state, 0, sizeof(state));
   for (i = 0; i < D3D12_MARKER_CAPACITY; i++) {
      CHECK(d3d12_marker_record(&state, (UINT64)(i + 1), &index) ==
            D3D12_MARKER_RECORDED);
      /* 第一个标记本身是 0x0000000000000001，高位 0；之后的都在同一高位。 */
      CHECK(index == D3D12_MARKER_FIRST_MARKER_INDEX + i);
   }
   CHECK(state.count == D3D12_MARKER_CAPACITY);
   CHECK(d3d12_marker_record(&state, (UINT64)(D3D12_MARKER_CAPACITY + 1),
                             &index) == D3D12_MARKER_RECORD_FULL);
   CHECK(state.count == D3D12_MARKER_CAPACITY);
}

/* 0（设想的边界值）：记下，高位 0、低位 0。 */
static void
case_record_zero(void)
{
   struct d3d12_marker_state state;
   uint32_t index = 0;

   memset(&state, 0, sizeof(state));
   CHECK(d3d12_marker_record(&state, 0ull, &index) == D3D12_MARKER_RECORDED);
   CHECK(index == 2u);
   CHECK(state.count == 1);
   CHECK(state.high == 0u);
   CHECK(state.low[0] == 0u);
}

/* 重试时刻：到、未到、恰好到。 */
static void
case_retry_due(void)
{
   CHECK(d3d12_marker_retry_due(1000ull, 0ull));
   CHECK(!d3d12_marker_retry_due(1999ull, 2000ull));
   CHECK(d3d12_marker_retry_due(2000ull, 2000ull));
}

/* 历史缓冲头 16 字节：四个 32 位字段依次是 RenderCbSequence、2 + 标记数、0、0。 */
static void
case_header(void)
{
   static const unsigned char expected[16] = {
      0x01, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   unsigned char out[D3D12_MARKER_HEADER_BYTES];

   d3d12_marker_header(1u, 3u, out);
   CHECK(memcmp(out, expected, sizeof(expected)) == 0);

   d3d12_marker_header(0xFFFFFFFFu, D3D12_MARKER_CAPACITY, out);
   CHECK(out[0] == 0xFF && out[1] == 0xFF && out[2] == 0xFF && out[3] == 0xFF);
   /* NumTimestamps = 2 + 1022 = 1024 = 0x00000400 */
   CHECK(out[4] == 0x00 && out[5] == 0x04 && out[6] == 0x00 && out[7] == 0x00);
}

int
main(void)
{
   case_record_consecutive();
   case_record_high_changed();
   case_record_full();
   case_record_zero();
   case_retry_due();
   case_header();

   printf("d3d12_marker_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
