/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * GPU 计数器 → 纳秒的换算（pan_timebase.h）的单测（meson test，仅 host）。
 * pan_context.c 的 TIMESTAMP 结果用它换算，D3D 的应用按 时间戳差 / Frequency 得
 * 秒数，所以这里逐值核对三件事：
 *
 *  1. 比例：时基 24 MHz（开发板的 CNTFRQ_EL0，driver/device.c 的 CsfTimebasePick）
 *     与 1 GHz（D3D 侧报的频率，见 pan_context.c 的 get_query_result）下，计数折成
 *     的纳秒数对不对；余数按 floor 处理，整秒之后的小数部分不丢。
 *  2. 不溢出：计数器从开机算起，开发板上单次运行就能越过 2^64 / 1e9 个计数
 *     （24 MHz 下约 12 分钟）。先乘后除的写法在这一档上回绕，两次时间戳会读成
 *     倒退；先除后乘必须给出精确值。
 *  3. 频率为 0（KMD 没报时间基）时返回 0，不做除法。
 *
 * 开发板实测那次判定失败的行（D3D-PIPE-QRY/query：
 * freq=1000000000，两个时间戳 6558323580333 → 6558324827500）走的就是第 2 组：
 * 结果已经是纳秒，频率报每秒 10 亿个计数，差 1247167 折成 1.247 ms。
 * 文档：D3D-PIPE-QRY
 */

#include <stdint.h>
#include <stdio.h>

#include "pan_timebase.h"

static int g_failures;

#define CHECK_EQ_U64(got, want)                                                                                      \
   do {                                                                                                              \
      const uint64_t g_ = (uint64_t)(got), w_ = (uint64_t)(want);                                                    \
      if (g_ != w_) {                                                                                                \
         fprintf(stderr, "FAIL %s:%d: %s = %llu, want %llu\n", __FILE__, __LINE__, #got,                             \
                 (unsigned long long)g_, (unsigned long long)w_);                                                    \
         ++g_failures;                                                                                               \
      }                                                                                                              \
   } while (0)

/* 开发板 24 MHz 时基：整微秒、整毫秒、整秒与余数 */
static void
test_24mhz(void)
{
   const uint64_t f = UINT64_C(24000000);

   CHECK_EQ_U64(pan_timebase_to_ns(f, 0), 0);
   CHECK_EQ_U64(pan_timebase_to_ns(f, 24), UINT64_C(1000));                     /* 1 us */
   CHECK_EQ_U64(pan_timebase_to_ns(f, 24000), UINT64_C(1000000));               /* 1 ms */
   CHECK_EQ_U64(pan_timebase_to_ns(f, f), PAN_TIMEBASE_NSEC_PER_SEC);           /* 1 s */
   /* 余数：25 个计数 = 1 us 加 1 个计数（41.67 ns）向下取整 */
   CHECK_EQ_U64(pan_timebase_to_ns(f, 25), UINT64_C(1041));
   /* 整秒加半个余数：1 s 又 1e6 个计数（41.666666 ms） */
   CHECK_EQ_U64(pan_timebase_to_ns(f, UINT64_C(25000000)), UINT64_C(1041666666));
   /* 板上量级的一次读数（设备已跑 6558.32 s）：整秒与余数分开算，不丢整秒 */
   CHECK_EQ_U64(pan_timebase_to_ns(f, UINT64_C(157399765927)), UINT64_C(6558323580291));
}

/* D3D 侧报的频率是每秒 1e9 个计数：换算必须是恒等（TIMESTAMP 结果已经是纳秒） */
static void
test_1ghz_identity(void)
{
   const uint64_t f = PAN_TIMEBASE_NSEC_PER_SEC;

   CHECK_EQ_U64(pan_timebase_to_ns(f, 0), 0);
   CHECK_EQ_U64(pan_timebase_to_ns(f, 1), 1);
   CHECK_EQ_U64(pan_timebase_to_ns(f, UINT64_C(6558324827500)), UINT64_C(6558324827500));
   /* 板上那次：两次时间戳之差折成毫秒是 1.247（探针那一行报的数） */
   CHECK_EQ_U64(pan_timebase_to_ns(f, UINT64_C(6558324827500)) - pan_timebase_to_ns(f, UINT64_C(6558323580333)),
                UINT64_C(1247167));
}

/* 先除后乘：单次运行就能越过的计数器值上精确、不溢出 */
static void
test_no_overflow(void)
{
   /* 24 MHz 时基上跑 1 小时 = 8.64e10 个计数：先乘后除在这一档上越界（2^64 / 1e9 ≈ 1.8e10） */
   const uint64_t hour = UINT64_C(24000000) * UINT64_C(3600);
   CHECK_EQ_U64(hour > UINT64_MAX / PAN_TIMEBASE_NSEC_PER_SEC, 1);
   CHECK_EQ_U64(pan_timebase_to_ns(UINT64_C(24000000), hour), UINT64_C(3600000000000));
   /* 整小时再加半秒：整秒部分与余数分开算，余数不丢 */
   CHECK_EQ_U64(pan_timebase_to_ns(UINT64_C(24000000), hour + UINT64_C(12000000)), UINT64_C(3600500000000));

   /* 10 MHz 时基（KMD 没取到 CNTFRQ 时的量级）跑 2000 秒 = 2e10 个计数，同样越界 */
   const uint64_t ten_mhz = UINT64_C(10000000);
   const uint64_t counts = ten_mhz * UINT64_C(2000);
   CHECK_EQ_U64(counts > UINT64_MAX / PAN_TIMEBASE_NSEC_PER_SEC, 1);
   CHECK_EQ_U64(pan_timebase_to_ns(ten_mhz, counts), UINT64_C(2000000000000));
}

/* 频率为 0（KMD 没报时间基）时返回 0，不做除法 */
static void
test_zero_freq(void)
{
   CHECK_EQ_U64(pan_timebase_to_ns(0, 0), 0);
   CHECK_EQ_U64(pan_timebase_to_ns(0, UINT64_C(123456789)), 0);
}

int
main(void)
{
   test_24mhz();
   test_1ghz_identity();
   test_no_overflow();
   test_zero_freq();

   if (g_failures) {
      fprintf(stderr, "pan_timebase_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("pan_timebase_test: PASS\n");
   return 0;
}
