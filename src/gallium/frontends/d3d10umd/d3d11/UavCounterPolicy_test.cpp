/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavCounterPolicy_test.cpp --
 *    rk3588gpu-win D11-UAV-CNT：计数拷贝范围判定的 PC 单测。
 *    四组判据：
 *      1. 对齐：0、4、8 与 3 的倍数分界；偏移 1、2、3、5 与 0xFFFFFFFF。
 *      2. 范围：恰好放下（offset + 4 == dst_bytes）、差 1 字节、空缓冲、
 *         偏移等于缓冲大小、偏移接近 0xFFFFFFFF 时的回绕。
 *      3. 判定次序：既不对齐又越界时回对齐。
 *      4. 真实输入：探针 fl11probe -uav 的两次计数拷贝。uav_append 的目的
 *         缓冲是 4 个 32 位字（16 字节），拷到偏移 0 与 4；uav_initial_count
 *         的目的缓冲是 2 个字（8 字节），同样拷到偏移 0 与 4
 *         （rk3588gpu-win/mesa/tests/fl11probe/fl11probe.c 的 work_uav_append、
 *         work_uav_initial_count）。偏移按 SDK 头 [SDK: um/d3d10umddi.h 的 pfnCopyStructureCount]。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_counter；只
 *    #include 前端目录里的 UavCounterPolicy.h，不链别的库。
 * 文档：D11-UAV-CNT
 */

#include "UavCounterPolicy.h"

#include <stdio.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

int
main(void)
{
   using namespace d3d10umd_uavcount;

   /* 1. 对齐。4 的倍数是合法的起点，其余拒绝。 */
   {
      CHECK(CheckCopyRange(64u, 0u) == COPY_OK);
      CHECK(CheckCopyRange(64u, 4u) == COPY_OK);
      CHECK(CheckCopyRange(64u, 8u) == COPY_OK);

      CHECK(CheckCopyRange(64u, 1u) == COPY_REJECT_ALIGN);
      CHECK(CheckCopyRange(64u, 2u) == COPY_REJECT_ALIGN);
      CHECK(CheckCopyRange(64u, 3u) == COPY_REJECT_ALIGN);
      CHECK(CheckCopyRange(64u, 5u) == COPY_REJECT_ALIGN);
      CHECK(CheckCopyRange(64u, 6u) == COPY_REJECT_ALIGN);
      CHECK(CheckCopyRange(64u, 7u) == COPY_REJECT_ALIGN);

      /* -1（0xFFFFFFFF）的低两位是 3，先按对齐拒绝。 */
      CHECK(CheckCopyRange(64u, 0xFFFFFFFFu) == COPY_REJECT_ALIGN);
   }

   /* 2. 范围。目的缓冲要能放下完整的 4 字节。 */
   {
      /* 目的缓冲 64 字节：最后一个合法的 4 字节是偏移 60。 */
      CHECK(CheckCopyRange(64u, 60u) == COPY_OK);
      CHECK(CheckCopyRange(64u, 64u) == COPY_REJECT_RANGE);   /* 差 4 字节 */
      CHECK(CheckCopyRange(64u, 68u) == COPY_REJECT_RANGE);

      /* 目的缓冲 8 字节（探针 uav_initial_count 的两个字）。 */
      CHECK(CheckCopyRange(8u, 0u) == COPY_OK);
      CHECK(CheckCopyRange(8u, 4u) == COPY_OK);
      CHECK(CheckCopyRange(8u, 8u) == COPY_REJECT_RANGE);

      /* 只有 3 字节的缓冲放不下一个计数；空缓冲也一样。 */
      CHECK(CheckCopyRange(3u, 0u) == COPY_REJECT_RANGE);
      CHECK(CheckCopyRange(0u, 0u) == COPY_REJECT_RANGE);

      /* 大值：0xFFFFFFFC + 4 会回绕成 0，减法判定仍回越界；
         0xFFFFFFF8 起还有 4 字节，合法。 */
      CHECK(CheckCopyRange(0xFFFFFFFFu, 0xFFFFFFFCu) == COPY_REJECT_RANGE);
      CHECK(CheckCopyRange(0xFFFFFFFFu, 0xFFFFFFF8u) == COPY_OK);
   }

   /* 3. 判定次序：越界且不对齐时回对齐。 */
   {
      CHECK(CheckCopyRange(8u, 9u) == COPY_REJECT_ALIGN);
      CHECK(CheckCopyRange(8u, 0xFFFFFFFDu) == COPY_REJECT_ALIGN);
   }

   /* 4. 真实输入：探针的两次计数拷贝，偏移与目的缓冲大小照原样。 */
   {
      /* uav_append：4 个 32 位字（16 字节）的目的缓冲，追加计数与消耗计数各一次。 */
      CHECK(CheckCopyRange(16u, 0u) == COPY_OK);
      CHECK(CheckCopyRange(16u, 4u) == COPY_OK);

      /* uav_initial_count：2 个字的目的缓冲，初始计数与保持后各一次。 */
      CHECK(CheckCopyRange(2u * 4u, 0u) == COPY_OK);
      CHECK(CheckCopyRange(2u * 4u, 4u) == COPY_OK);
   }

   /* 5. 逐一对核：目的 0～80 字节、偏移 0～80，每 1 字节都核一遍。 */
   {
      for (unsigned dst = 0u; dst <= 80u; dst++) {
         for (unsigned off = 0u; off <= 80u; off++) {
            const bool aligned = (off & 3u) == 0u;
            const bool fits = off + (unsigned)COUNTER_BYTES <= dst;
            const CopyVerdict want =
               !aligned ? COPY_REJECT_ALIGN
                        : (fits ? COPY_OK : COPY_REJECT_RANGE);
            if (CheckCopyRange(dst, off) != want) {
               fprintf(stderr, "FAIL %s:%d: dst=%u off=%u\n", __FILE__,
                       __LINE__, dst, off);
               g_failures++;
            }
         }
      }
   }

   /* 6. 常量：一个 32 位计数、4 字节对齐；源侧范围固定为偏移 0、4 字节。 */
   {
      const CounterRange src = CounterSourceRange();

      CHECK((unsigned)COUNTER_BYTES == 4u);
      CHECK((unsigned)COUNTER_ALIGNMENT == 4u);
      CHECK(src.offset == 0u);
      CHECK(src.size == 4u);
   }

   if (g_failures) {
      fprintf(stderr, "UavCounterPolicy_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("UavCounterPolicy_test: all passed\n");
   return 0;
}
