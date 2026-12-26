/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavBindPolicy.h --
 *    rk3588gpu-win D11-UAV-BIND：计算侧可读写资源绑定的判定。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态。PC 单测直接
 *    #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_bind）。
 *
 *    六件事：
 *      1. 槽数：按运行时选中的 3D 管线等级取（Device::pipeline_level，
 *         枚举值见 UmdPolicy.h 的 Extract3DPipelineLevel），不按接口家族推——
 *         11.1 接口的设备在 11_0 档仍是 8 个槽。11_0 为 8
 *         [SDK: um/d3d11.h 的 D3D11_PS_CS_UAV_REGISTER_COUNT]，11_1 为 64 [SDK: um/d3d11.h 的 D3D11_1_UAV_SLOT_COUNT]。
 *      2. 槽范围：运行时保证 StartSlot 与 StartSlot + NumViews 落在范围内，
 *         前端仍按槽数钳位并记原因，避免越界的槽号进驱动的按槽状态。
 *      3. 初始计数：pUAVInitialCounts 为空、或该槽的值是 0xFFFFFFFF（-1）时
 *         保持当前计数，别的值写进隐藏计数缓冲 [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATEUNORDEREDACCESSVIEW 的 pUAVInitialCounts]。
 *      4. 计数器槽：按着色器的映射表把各 u# 的计数缓冲落到紧排的着色器缓冲槽，
 *         表里没有对应视图的槽绑空（CounterSlotsForMap）。
 *      5. 输出合并侧的阶段：11_1 起绑给顶点、外壳、域、几何与像素五个阶段，11_0
 *         与 10_x 只绑像素（OutputMergerUavStages）。
 *      6. 输出合并侧的更新范围：本批 [UAVStartSlot, +NumUAVs) 与运行时给的
 *         [UAVRangeStart, +UAVRangeSize) 的并集都要重绑，范围内、本批之外的槽
 *         解绑（OmUavUpdateRange、OmUavBatchIndex）。
 *
 *    计数缓冲按着色器的映射表绑（CounterSlotsForMap），槽号与 u# 无关：gallium
 *    公共头 pipe/p_state.h 的 PIPE_MAX_SHADER_BUFFERS 是 32，panfrost 的
 *    ssbo_mask 也是 32 位。图像槽可以到 64，计数槽最多 32 个。
 *
 *    位值与本头的常量对齐（单测不引 WDK 头；WDK 只在 SAL 注解里引用
 *    D3D11_1_UAV_SLOT_COUNT，驱动里没有这个宏可用）。
 * 文档：D11-UAV-BIND
 */

#ifndef D3D10UMD_UAV_BIND_POLICY_H
#define D3D10UMD_UAV_BIND_POLICY_H

#include <stdint.h>

namespace d3d10umd_uavbind {

/* 每个阶段的 UAV 图像槽数。11_0 的 8 是 D3D11_PS_CS_UAV_REGISTER_COUNT
 * [SDK: um/d3d11.h 的 D3D11_PS_CS_UAV_REGISTER_COUNT]，11_1 的 64 是 D3D11_1_UAV_SLOT_COUNT
 * [SDK: um/d3d11.h 的 D3D11_1_UAV_SLOT_COUNT]。UAV_COUNTER_SLOTS 是计数缓冲接的着色器缓冲槽数：
 * gallium 的 PIPE_MAX_SHADER_BUFFERS 是 32（Uav.cpp 用 static_assert 对齐）。 */
enum SlotCount {
   UAV_SLOTS_11_0 = 8,
   UAV_SLOTS_11_1 = 64,
   UAV_COUNTER_SLOTS = 32,
};

/* 初始计数的哨兵：0xFFFFFFFF（D3D11 的 -1）表示保持当前计数。
 * [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATEUNORDEREDACCESSVIEW 的 pUAVInitialCounts] */
enum InitialCount {
   INITIAL_COUNT_KEEP = 0xFFFFFFFFu,
};

/* 槽数按运行时选中的 3D 管线等级取（Device::pipeline_level；枚举值与
 * UmdPolicy.h 的 Extract3DPipelineLevel 一致）：11_0（2）为 8，11_1（3）为 64。
 * 12_0/12_1（7、8）本驱动不报，按 D3D 的 64 槽填，将来接上时不用再改。10_x
 * （0、1）与 9_1～9_3（4～6）没有可读写资源，绑定入口走不到；仍返回 8，保持
 * 改动前 10_x 设备上的行为。9_x 的枚举值比 11_0 大，不能按数值大小判。 */
inline unsigned
SlotsForPipelineLevel(unsigned pipeline_level)
{
   switch (pipeline_level) {
   case 0u:   /* D3D11DDI_3DPIPELINELEVEL_10_0 */
   case 1u:   /* D3D11DDI_3DPIPELINELEVEL_10_1 */
   case 2u:   /* D3D11DDI_3DPIPELINELEVEL_11_0 */
   case 4u:   /* D3D11DDI_3DPIPELINELEVEL_9_1 */
   case 5u:   /* D3D11DDI_3DPIPELINELEVEL_9_2 */
   case 6u:   /* D3D11DDI_3DPIPELINELEVEL_9_3 */
      return (unsigned)UAV_SLOTS_11_0;
   case 3u:   /* D3D11_1DDI_3DPIPELINELEVEL_11_1 */
   case 7u:   /* D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0 */
   case 8u:   /* D3DWDDM2_0DDI_3DPIPELINELEVEL_12_1 */
      return (unsigned)UAV_SLOTS_11_1;
   default:
      return (unsigned)UAV_SLOTS_11_0;
   }
}

/* 输出合并侧的渲染目标与可读写资源共用同一批槽：11_0 是 8 个，11_1 是 64 个
 * （SlotCount 的两项，对应 D3D11_PS_CS_UAV_REGISTER_COUNT 与
 * D3D11_1_UAV_SLOT_COUNT）。个数相加按 64 位算，防御 0xFFFFFFFF 一类取值。
 * 不成立时这批 UAV 一个都不绑（入口是 void，回不了错）。 */
inline bool
OutputMergerResourcesFit(unsigned num_rtvs, unsigned num_uavs,
                         unsigned slot_count)
{
   return (uint64_t)num_rtvs + (uint64_t)num_uavs <= (uint64_t)slot_count;
}

/* 输出合并侧的 UAV 交给哪些着色器阶段，每个阶段几个槽。D3D11.1 起，运行时用
 * 同一个 OM 的 UAV 段（OMSetRenderTargetsAndUnorderedAccessViews 的
 * UAVStartSlot / NumUAVs）把同一批 u# 交给顶点、外壳、域、几何与像素五个阶段
 * [SDK: um/d3d11.h 的 ID3D11DeviceContext::OMSetRenderTargetsAndUnorderedAccessViews]；11_0 只有像素阶段读 u#。
 *
 * 槽数是每个阶段各自的槽数，按等级取（11_0 为 8、11_1 为 64），与
 * SlotsForPipelineLevel 同一张表：OM 的渲染目标与可读写资源共用这批槽，各阶段
 * 的 u# 范围因此与该设备的 SlotCount 一致。
 *
 * 枚举值只在本头与 Uav.cpp 之间用，不对应 gallium 的 mesa_shader_stage（纯逻辑
 * 头不引 gallium）。12_0/12_1 本驱动不报，按 11_1 的五阶段处理，将来接上时不用
 * 改。其余等级（10_x、9_x 与表外值）只绑像素阶段，与改动前相同。 */
enum OmUavStage {
   OM_UAV_STAGE_VERTEX = 0,
   OM_UAV_STAGE_GEOMETRY = 1,
   OM_UAV_STAGE_FRAGMENT = 2,
   OM_UAV_STAGE_TESS_CTRL = 3,
   OM_UAV_STAGE_TESS_EVAL = 4,
   OM_UAV_STAGE_COUNT = 5,
};

struct OmUavStages {
   unsigned count;                    /* 要绑的阶段数；stages 只填前 count 项 */
   OmUavStage stages[OM_UAV_STAGE_COUNT];
   unsigned slot_count;               /* 每个阶段的槽数 */
};

inline OmUavStages
OutputMergerUavStages(unsigned pipeline_level)
{
   OmUavStages out;

   out.slot_count = SlotsForPipelineLevel(pipeline_level);

   switch (pipeline_level) {
   case 3u:   /* D3D11_1DDI_3DPIPELINELEVEL_11_1 */
   case 7u:   /* D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0 */
   case 8u:   /* D3DWDDM2_0DDI_3DPIPELINELEVEL_12_1 */
      out.count = 5u;
      out.stages[0] = OM_UAV_STAGE_VERTEX;
      out.stages[1] = OM_UAV_STAGE_GEOMETRY;
      out.stages[2] = OM_UAV_STAGE_FRAGMENT;
      out.stages[3] = OM_UAV_STAGE_TESS_CTRL;
      out.stages[4] = OM_UAV_STAGE_TESS_EVAL;
      break;
   default:
      out.count = 1u;
      out.stages[0] = OM_UAV_STAGE_FRAGMENT;
      break;
   }
   return out;
}

struct SlotRange {
   unsigned start;    /* 第一个要绑的槽 */
   unsigned count;    /* 实际绑定的槽数；越界时已钳位 */
   bool clamped;      /* count 被钳过（NumViews 越过阶段上限） */
   bool rejected;     /* 起始槽就越界，一个都不绑 */
};

/* 按阶段的槽数折算要绑的范围。NumViews 为 0 时返回 count = 0，不绑也不记原因：
 * 运行时用 NumViews = 0 表达"这一段没变"。 */
inline SlotRange
ResolveSlotRange(unsigned start, unsigned num, unsigned slot_count)
{
   SlotRange range = { start, 0u, false, false };

   if (num == 0u)
      return range;

   if (start >= slot_count) {
      range.rejected = true;
      return range;
   }

   const unsigned available = slot_count - start;
   range.count = num < available ? num : available;
   range.clamped = num > available;
   return range;
}

/* 输出合并侧这一次要重绑的槽段。DDI 的 UAVRangeStart / UAVRangeSize 是"含绑空在内
 * 的全部更新槽" [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATEUNORDEREDACCESSVIEW 的 UAVRangeStart 与 UAVRangeSize]，功能规范的同一 DDI 写本批之外
 * 的槽"all others unbound"
 * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:3240-3256]：
 * 本批之外被解绑的槽只经这两个参数传达，NumUAVs 为 0 时也一样。所以重绑的段取
 * 本批与更新范围的并集，段内不在本批的槽绑空。两段都为空时 count = 0，不调驱动。
 * 段按槽数钳位：起点就越界时 rejected，末端越界时 clamped。相加按 64 位算。 */
inline SlotRange
OmUavUpdateRange(unsigned uav_start, unsigned num_uavs, unsigned range_start,
                 unsigned range_size, unsigned slot_count)
{
   SlotRange range = { 0u, 0u, false, false };
   uint64_t lo = UINT64_MAX, hi = 0;

   if (num_uavs != 0u) {
      lo = uav_start;
      hi = (uint64_t)uav_start + num_uavs;
   }
   if (range_size != 0u) {
      if (range_start < lo)
         lo = range_start;
      if ((uint64_t)range_start + range_size > hi)
         hi = (uint64_t)range_start + range_size;
   }
   if (hi == 0)
      return range;

   range.start = (unsigned)lo;
   if (lo >= slot_count) {
      range.rejected = true;
      return range;
   }
   if (hi > slot_count) {
      hi = slot_count;
      range.clamped = true;
   }
   range.count = (unsigned)(hi - lo);
   return range;
}

/* 更新段里的槽 slot 对应本批的第几个视图；不在本批时回 -1（该槽绑空）。 */
inline int
OmUavBatchIndex(unsigned slot, unsigned uav_start, unsigned num_uavs)
{
   if (slot < uav_start || (uint64_t)slot >= (uint64_t)uav_start + num_uavs)
      return -1;
   return (int)(slot - uav_start);
}

/* 计数器映射表的项数（u# 有 64 个）与"该 u# 没有计数器"的标记。值与
 * ShaderTGSI_uav.h 的 UAV_COUNTER_MAP_SIZE、UAV_COUNTER_SLOT_NONE 相同
 *（Uav.cpp 用 static_assert 核）；名字不同，避免两个头的宏在同一编译单元里
 * 重名。 */
enum CounterMap {
   UAV_COUNTER_MAP_ENTRIES = 64,
   UAV_COUNTER_NO_SLOT = 0xFF,
};

/* 一个着色器缓冲槽没有对应的 u#，绑空。 */
enum { UAV_COUNTER_NO_UAV = -1 };

/* 按着色器的计数器映射表折出"每个着色器缓冲槽绑哪个 u# 的计数缓冲"。
 * 映射表由翻译侧按程序次序紧排（计数器槽的紧排），因此要绑的槽是 0 到最大
 * 已用槽；表里的槽号超出 32 个（翻译不会产出，防御）时忽略。
 * map 为空（没有绑着色器，或着色器没建成）时一个都不绑。 */
struct CounterSlotBinding {
   unsigned count;                /* 要重绑的着色器缓冲槽个数；0 = 一个都不绑 */
   int uav[UAV_COUNTER_SLOTS];    /* 每槽对应的 u#；UAV_COUNTER_NO_UAV = 绑空 */
};

inline CounterSlotBinding
CounterSlotsForMap(const unsigned char *map)
{
   CounterSlotBinding binding;

   binding.count = 0u;
   for (unsigned slot = 0; slot < (unsigned)UAV_COUNTER_SLOTS; slot++)
      binding.uav[slot] = UAV_COUNTER_NO_UAV;

   if (!map)
      return binding;

   for (unsigned uav = 0; uav < (unsigned)UAV_COUNTER_MAP_ENTRIES; uav++) {
      const unsigned slot = map[uav];

      if (slot == (unsigned)UAV_COUNTER_NO_SLOT ||
          slot >= (unsigned)UAV_COUNTER_SLOTS)
         continue;
      binding.uav[slot] = (int)uav;
      if (slot + 1u > binding.count)
         binding.count = slot + 1u;
   }
   return binding;
}

/* 该槽要不要写初始计数：没有数组（调用方不关心）、或是 -1（保持）时不写。
 * 没配计数缓冲的视图不看这个值（Uav.cpp 只对带计数缓冲的视图调用）。 */
inline bool
WritesInitialCount(const unsigned *counts, unsigned index)
{
   return counts && counts[index] != (unsigned)INITIAL_COUNT_KEEP;
}

} /* namespace d3d10umd_uavbind */

#endif /* D3D10UMD_UAV_BIND_POLICY_H */
