/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavBindPolicy_test.cpp --
 *    rk3588gpu-win D11-UAV-BIND：可读写资源绑定判定的 PC 单测。
 *    九组判据：
 *      1. 槽范围：11_0 的 8 个槽与 11_1 的 64 个槽各核一遍，含 0 个视图、
 *         起始槽越界、个数越过上限、正好用满最后一个槽；起点与个数取 0、7、
 *         8、63、64、65。
 *      2. 初始计数：没有数组、0xFFFFFFFF（保持）、0、1、3 与大值。输入取探针
 *         fl11probe -uav 的实际值（uav_initial_count 用 3 与 0xFFFFFFFF）。
 *      3. 槽数与哨兵的值：与 D3D11 的常量同值 [SDK: um/d3d11.h 的 D3D11_PS_CS_UAV_REGISTER_COUNT 与 D3D11_1_UAV_SLOT_COUNT；
 *         um/d3d10umddi.h 的 D3D11DDIARG_CREATEUNORDEREDACCESSVIEW]。
 *      4. 槽数按管线等级取：等级 0～8 与表外的 9 逐个核（11_0 为 8、11_1 为
 *         64、本驱动不报的 12_0/12_1 按 64、10_x 与 9_x 保持 8）。
 *      5. 输出合并侧的个数上限：RTV 个数 + UAV 个数在 8 与 64 两个上限上的
 *         边界，含 0xFFFFFFFF 的 64 位相加。
 *      6. 计数槽的 32 个着色器缓冲槽：一段 64 个图像槽里只有前 32 个能带计数，
 *         起始槽 31、32 的分界。
 *      7. 计数器映射表：按程序次序紧排的槽号与 u# 无关，表为空与表外的槽号
 *         一个都不绑；输入取自翻译单测的实际结果（u0、u7/u2、u63、32 个）。
 *      8. 输出合并侧的阶段：等级 0～8 与表外的 9 逐个核要绑的阶段与每阶段的
 *         槽数（11_1 与 12_x 是顶点、外壳、域、几何、像素，其余只有像素）。
 *      9. 输出合并侧的更新范围：本批与 UAVRangeStart / UAVRangeSize 的并集、
 *         本批之外的槽绑空；NumUAVs 为 0 时只解绑范围。运行时实际送的范围值
 *         还没在开发板上打印过，按 SDK 头的 _In_range_ 边界传入 0、7、8、63、64
 *         与 0xFFFFFFFF [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATEUNORDEREDACCESSVIEW 的 UAVRangeStart 与 UAVRangeSize]。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_bind；只
 *    #include 前端目录里的 UavBindPolicy.h，不链别的库。
 * 文档：D11-UAV-BIND
 */

#include "UavBindPolicy.h"

#include <stdio.h>
#include <string.h>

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
   using namespace d3d10umd_uavbind;

   /* 1. 槽范围。NumViews = 0 是"这一段没变"，不绑也不记原因。 */
   {
      SlotRange r = ResolveSlotRange(0u, 0u, UAV_SLOTS_11_0);
      CHECK(r.count == 0u && !r.clamped && !r.rejected);

      /* 探针的常规用法：cs_unbind_all 一次解 8 个槽。 */
      r = ResolveSlotRange(0u, 8u, UAV_SLOTS_11_0);
      CHECK(r.start == 0u && r.count == 8u && !r.clamped && !r.rejected);

      /* 起始槽 7 绑 1 个：正好是最后一个槽。 */
      r = ResolveSlotRange(7u, 1u, UAV_SLOTS_11_0);
      CHECK(r.count == 1u && !r.clamped && !r.rejected);

      /* 起始槽 7 绑 2 个：钳到 1 个，标记钳位。 */
      r = ResolveSlotRange(7u, 2u, UAV_SLOTS_11_0);
      CHECK(r.count == 1u && r.clamped && !r.rejected);

      /* 起始槽 8：11_0 没有这个槽，整个拒绝。 */
      r = ResolveSlotRange(8u, 1u, UAV_SLOTS_11_0);
      CHECK(r.count == 0u && r.rejected);

      /* 起始槽 0 绑 9 个：钳到 8 个。 */
      r = ResolveSlotRange(0u, 9u, UAV_SLOTS_11_0);
      CHECK(r.count == 8u && r.clamped && !r.rejected);

      /* 个数 7 与 63：都在槽数以内，一个都不钳。 */
      r = ResolveSlotRange(0u, 7u, UAV_SLOTS_11_0);
      CHECK(r.count == 7u && !r.clamped && !r.rejected);
      r = ResolveSlotRange(0u, 63u, UAV_SLOTS_11_1);
      CHECK(r.count == 63u && !r.clamped && !r.rejected);

      /* 11_1 的 64 个槽：同一个算法，64 与 65 的分界。 */
      r = ResolveSlotRange(0u, 64u, UAV_SLOTS_11_1);
      CHECK(r.count == 64u && !r.clamped);
      r = ResolveSlotRange(0u, 65u, UAV_SLOTS_11_1);
      CHECK(r.count == 64u && r.clamped);
      r = ResolveSlotRange(64u, 1u, UAV_SLOTS_11_1);
      CHECK(r.count == 0u && r.rejected);
      r = ResolveSlotRange(65u, 1u, UAV_SLOTS_11_1);
      CHECK(r.count == 0u && r.rejected);

      /* 最后一个槽：起始槽 63 绑 1 个正好，绑 2 个钳到 1 个。 */
      r = ResolveSlotRange(63u, 1u, UAV_SLOTS_11_1);
      CHECK(r.count == 1u && !r.clamped && !r.rejected);
      r = ResolveSlotRange(63u, 2u, UAV_SLOTS_11_1);
      CHECK(r.count == 1u && r.clamped && !r.rejected);

      /* 起始槽越界优先于钳位：两者同时成立时按拒绝处理。 */
      r = ResolveSlotRange(100u, 8u, UAV_SLOTS_11_0);
      CHECK(r.rejected && r.count == 0u);
   }

   /* 2. 初始计数。0xFFFFFFFF 保持，其余值都写；没有数组时不写。 */
   {
      static const unsigned counts[4] = {
         3u,                       /* 探针 uav_initial_count 的初值 */
         (unsigned)INITIAL_COUNT_KEEP,
         0u,                       /* 探针第二次追加前的复位 */
         0x7FFFFFFFu,
      };

      CHECK(!WritesInitialCount(NULL, 0u));
      CHECK(!WritesInitialCount(NULL, 3u));
      CHECK(WritesInitialCount(counts, 0u));
      CHECK(!WritesInitialCount(counts, 1u));
      CHECK(WritesInitialCount(counts, 2u));
      CHECK(WritesInitialCount(counts, 3u));
   }

   /* 3. 常量值。11_0 的 UAV 槽数与 D3D11 的 8 一致，11_1 为 64；计数槽与
       gallium 的 32 个着色器缓冲槽一致；-1 是无符号的 0xFFFFFFFF。 */
   CHECK((unsigned)UAV_SLOTS_11_0 == 8u);
   CHECK((unsigned)UAV_SLOTS_11_1 == 64u);
   CHECK((unsigned)UAV_COUNTER_SLOTS == 32u);
   CHECK((unsigned)INITIAL_COUNT_KEEP == 0xFFFFFFFFu);
   /* 映射表与翻译侧的 UAV_COUNTER_MAP_SIZE、UAV_COUNTER_SLOT_NONE 同值。 */
   CHECK((unsigned)UAV_COUNTER_MAP_ENTRIES == 64u);
   CHECK((unsigned)UAV_COUNTER_NO_SLOT == 0xFFu);

   /* 4. 槽数按管线等级取。0～8 是枚举的全部取值，9 是表外值：10_0 / 10_1 与
      9_1～9_3 没有可读写资源（绑定入口走不到），仍回 8；11_0 回 8；11_1 与
 本驱动不报的 12_0 / 12_1 回 64；表外值回 8。输入取公共自测与探针的实测
 等级：缺省设备的 10_1、开关下的 11_0。 */
   {
      static const unsigned expected[10] = {
         8u, 8u, 8u, 64u, 8u, 8u, 8u, 64u, 64u, 8u,
      };
      for (unsigned level = 0u; level < 10u; level++)
         CHECK(SlotsForPipelineLevel(level) == expected[level]);
   }

   /* 5. 输出合并侧的个数上限：RTV 个数 + UAV 个数。11_0 的 8 与 11_1 的 64
 各核边界；0xFFFFFFFF 按 64 位相加，不回绕成小值。 */
   {
      CHECK(OutputMergerResourcesFit(0u, 0u, UAV_SLOTS_11_0));
      CHECK(OutputMergerResourcesFit(0u, 8u, UAV_SLOTS_11_0));
      CHECK(OutputMergerResourcesFit(8u, 0u, UAV_SLOTS_11_0));
      CHECK(OutputMergerResourcesFit(1u, 7u, UAV_SLOTS_11_0));
      CHECK(!OutputMergerResourcesFit(1u, 8u, UAV_SLOTS_11_0));
      CHECK(!OutputMergerResourcesFit(0u, 9u, UAV_SLOTS_11_0));
      CHECK(!OutputMergerResourcesFit(8u, 1u, UAV_SLOTS_11_0));

      CHECK(OutputMergerResourcesFit(0u, 64u, UAV_SLOTS_11_1));
      CHECK(OutputMergerResourcesFit(8u, 56u, UAV_SLOTS_11_1));
      CHECK(!OutputMergerResourcesFit(8u, 57u, UAV_SLOTS_11_1));
      CHECK(OutputMergerResourcesFit(1u, 63u, UAV_SLOTS_11_1));
      CHECK(!OutputMergerResourcesFit(1u, 64u, UAV_SLOTS_11_1));
      CHECK(!OutputMergerResourcesFit(0u, 65u, UAV_SLOTS_11_1));

      CHECK(!OutputMergerResourcesFit(0xFFFFFFFFu, 1u, UAV_SLOTS_11_0));
      CHECK(!OutputMergerResourcesFit(0xFFFFFFFFu, 1u, UAV_SLOTS_11_1));
   }

   /* 6. 计数槽只有 32 个着色器缓冲槽：64 个图像槽的一段里，前 32 个能带计数，
 起始槽 31、32 是分界。 */
   {
      SlotRange r = ResolveSlotRange(0u, 64u, UAV_COUNTER_SLOTS);
      CHECK(r.count == 32u && r.clamped && !r.rejected);

      r = ResolveSlotRange(31u, 2u, UAV_COUNTER_SLOTS);
      CHECK(r.count == 1u && r.clamped && !r.rejected);

      r = ResolveSlotRange(31u, 1u, UAV_COUNTER_SLOTS);
      CHECK(r.count == 1u && !r.clamped && !r.rejected);

      r = ResolveSlotRange(32u, 1u, UAV_COUNTER_SLOTS);
      CHECK(r.count == 0u && r.rejected && !r.clamped);

      /* 图像槽 32～63 的一段：图像照绑，计数一个都绑不上。 */
      r = ResolveSlotRange(32u, 32u, UAV_COUNTER_SLOTS);
      CHECK(r.count == 0u && r.rejected);
   }

   /* 7. 计数器映射表。按程序次序紧排之后槽号与 u# 无关；要绑的着色器缓冲槽
 是 0 到最大已用槽。输入取自翻译单测的实际结果（ShaderSM5_test.c 的
      counters_order、counters_u63、counters_32）与探针 uav_append 的 u0。 */
   {
      unsigned char map[UAV_COUNTER_MAP_ENTRIES];
      CounterSlotBinding b;

      /* 没有绑着色器（表为空）：一个槽都不绑，上一次绑过的由调用方绑空。 */
      b = CounterSlotsForMap(NULL);
      CHECK(b.count == 0u);

      /* 着色器没有计数器：整张表未用。 */
      memset(map, UAV_COUNTER_NO_SLOT, sizeof map);
      b = CounterSlotsForMap(map);
      CHECK(b.count == 0u);

      /* u0 一个追加计数器：取槽 0。 */
      map[0] = 0;
      b = CounterSlotsForMap(map);
      CHECK(b.count == 1u && b.uav[0] == 0);

      /* u7、u2 依次用：u7 取槽 0、u2 取槽 1，与 u# 的大小无关。 */
      memset(map, UAV_COUNTER_NO_SLOT, sizeof map);
      map[7] = 0;
      map[2] = 1;
      b = CounterSlotsForMap(map);
      CHECK(b.count == 2u);
      CHECK(b.uav[0] == 7 && b.uav[1] == 2);

      /* u63（11_1 的最后一个 u#）取槽 0。 */
      memset(map, UAV_COUNTER_NO_SLOT, sizeof map);
      map[63] = 0;
      b = CounterSlotsForMap(map);
      CHECK(b.count == 1u && b.uav[0] == 63);

      /* 32 个计数器占满槽 0～31。 */
      memset(map, UAV_COUNTER_NO_SLOT, sizeof map);
      for (unsigned u = 0; u < UAV_COUNTER_SLOTS; u++)
         map[u] = (unsigned char)u;
      b = CounterSlotsForMap(map);
      CHECK(b.count == UAV_COUNTER_SLOTS);
      for (unsigned u = 0; u < UAV_COUNTER_SLOTS; u++)
         CHECK(b.uav[u] == (int)u);

      /* 表里的槽号超出 32 个：翻译不会产出，防御性地忽略，不绑越界的槽。 */
      memset(map, UAV_COUNTER_NO_SLOT, sizeof map);
      map[0] = (unsigned char)UAV_COUNTER_SLOTS;
      b = CounterSlotsForMap(map);
      CHECK(b.count == 0u);

      /* 最大已用槽是 2：槽 0、1 没有对应的 u#，绑空。 */
      memset(map, UAV_COUNTER_NO_SLOT, sizeof map);
      map[5] = 2;
      b = CounterSlotsForMap(map);
      CHECK(b.count == 3u);
      CHECK(b.uav[0] == UAV_COUNTER_NO_UAV);
      CHECK(b.uav[1] == UAV_COUNTER_NO_UAV);
      CHECK(b.uav[2] == 5);
   }

   /* 8. 输出合并侧的阶段。等级 0～8 是枚举的全部取值，9 是表外值：
      11_1（3）与 12_0 / 12_1（7、8）绑顶点、几何、像素、外壳与域五个阶段，
 每阶段 64 个槽；10_0 / 10_1（0、1）、11_0（2）、9_1～9_3（4～6）与表外值
 只绑像素阶段，每阶段 8 个槽（10_x 与 9_x 没有可读写资源，绑定入口走不到）。 */
   {
      for (unsigned level = 0u; level < 10u; level++) {
         const OmUavStages st = OutputMergerUavStages(level);
         const bool five = level == 3u || level == 7u || level == 8u;

         CHECK(st.count == (five ? 5u : 1u));
         CHECK(st.slot_count == SlotsForPipelineLevel(level));

         if (five) {
            CHECK(st.stages[0] == OM_UAV_STAGE_VERTEX);
            CHECK(st.stages[1] == OM_UAV_STAGE_GEOMETRY);
            CHECK(st.stages[2] == OM_UAV_STAGE_FRAGMENT);
            CHECK(st.stages[3] == OM_UAV_STAGE_TESS_CTRL);
            CHECK(st.stages[4] == OM_UAV_STAGE_TESS_EVAL);
            CHECK(st.slot_count == (unsigned)UAV_SLOTS_11_1);
         } else {
            CHECK(st.stages[0] == OM_UAV_STAGE_FRAGMENT);
            CHECK(st.slot_count == (unsigned)UAV_SLOTS_11_0);
         }
      }

      /* 探针与公共自测实际建过的两档：开关下的 11_1 设备绑五个阶段，
 缺省的 10_1 设备与 11_0 设备只绑像素。 */
      OmUavStages st = OutputMergerUavStages(3u);
      CHECK(st.count == 5u && st.slot_count == 64u);
      st = OutputMergerUavStages(2u);
      CHECK(st.count == 1u && st.stages[0] == OM_UAV_STAGE_FRAGMENT &&
            st.slot_count == 8u);
      st = OutputMergerUavStages(1u);
      CHECK(st.count == 1u && st.stages[0] == OM_UAV_STAGE_FRAGMENT &&
            st.slot_count == 8u);
   }

   /* 9. 输出合并侧的更新范围。 */
   {
      /* 两段都为空：不调驱动 */
      SlotRange r = OmUavUpdateRange(0u, 0u, 0u, 0u, UAV_SLOTS_11_0);
      CHECK(r.count == 0u && !r.rejected && !r.clamped);

      /* 开发板判据的场景：1 个 RTV 之后绑 3 个 UAV（槽 1～3），再绑 1 个（槽 1），
       * 运行时给的更新范围覆盖上一次的 1～3。重绑 1～3，2、3 不在本批，绑空。 */
      r = OmUavUpdateRange(1u, 3u, 1u, 3u, UAV_SLOTS_11_0);
      CHECK(r.start == 1u && r.count == 3u);
      r = OmUavUpdateRange(1u, 1u, 1u, 3u, UAV_SLOTS_11_0);
      CHECK(r.start == 1u && r.count == 3u && !r.clamped && !r.rejected);
      CHECK(OmUavBatchIndex(1u, 1u, 1u) == 0);
      CHECK(OmUavBatchIndex(2u, 1u, 1u) == -1);
      CHECK(OmUavBatchIndex(3u, 1u, 1u) == -1);

      /* 运行时只给本批、范围为空（"保持"段外）：只绑本批 */
      r = OmUavUpdateRange(2u, 2u, 0u, 0u, UAV_SLOTS_11_0);
      CHECK(r.start == 2u && r.count == 2u);

      /* NumUAVs 为 0：只按范围解绑 */
      r = OmUavUpdateRange(0u, 0u, 1u, 3u, UAV_SLOTS_11_0);
      CHECK(r.start == 1u && r.count == 3u);
      for (unsigned s = 1u; s <= 3u; s++)
         CHECK(OmUavBatchIndex(s, 0u, 0u) == -1);

      /* 范围在本批之前或之后：取并集 */
      r = OmUavUpdateRange(4u, 1u, 0u, 2u, UAV_SLOTS_11_0);
      CHECK(r.start == 0u && r.count == 5u);
      CHECK(OmUavBatchIndex(4u, 4u, 1u) == 0);
      CHECK(OmUavBatchIndex(0u, 4u, 1u) == -1);
      r = OmUavUpdateRange(0u, 1u, 6u, 2u, UAV_SLOTS_11_0);
      CHECK(r.start == 0u && r.count == 8u && !r.clamped);

      /* 边界：11_0 的 8 槽与 11_1 的 64 槽正好用满、越过一个、起点越界 */
      r = OmUavUpdateRange(7u, 1u, 0u, 8u, UAV_SLOTS_11_0);
      CHECK(r.start == 0u && r.count == 8u && !r.clamped);
      r = OmUavUpdateRange(7u, 1u, 0u, 9u, UAV_SLOTS_11_0);
      CHECK(r.count == 8u && r.clamped);
      r = OmUavUpdateRange(0u, 0u, 8u, 1u, UAV_SLOTS_11_0);
      CHECK(r.rejected && r.count == 0u);
      r = OmUavUpdateRange(63u, 1u, 0u, 64u, UAV_SLOTS_11_1);
      CHECK(r.start == 0u && r.count == 64u && !r.clamped);
      r = OmUavUpdateRange(64u, 1u, 64u, 1u, UAV_SLOTS_11_1);
      CHECK(r.rejected);

      /* 0xFFFFFFFF：64 位相加不回绕 */
      r = OmUavUpdateRange(0xffffffffu, 0xffffffffu, 0u, 0u, UAV_SLOTS_11_1);
      CHECK(r.rejected && r.count == 0u);
      r = OmUavUpdateRange(0u, 0u, 1u, 0xffffffffu, UAV_SLOTS_11_1);
      CHECK(r.start == 1u && r.count == 63u && r.clamped);
      CHECK(OmUavBatchIndex(0xffffffffu, 0xfffffffeu, 0xffffffffu) == 1);
      CHECK(OmUavBatchIndex(0u, 1u, 0xffffffffu) == -1);
   }

   if (g_failures) {
      fprintf(stderr, "UavBindPolicy_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("UavBindPolicy_test: all passed\n");
   return 0;
}
