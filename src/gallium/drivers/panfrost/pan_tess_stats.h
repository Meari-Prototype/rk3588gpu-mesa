/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 管线统计查询的 GPU 计数：计数缓冲的布局、输入装配统计内核写哪几格、查询结果的
 * 换算（纯逻辑，驱动与主机单测共用一份）。文件名沿用细分链最早接入时的名字，内容
 * 覆盖全部十一个字段里除 PSInvocations 与 CSInvocations 之外的九个。
 *
 * Mali 没有输入装配、顶点、外壳、几何与裁剪各阶段的调用计数器，这些计数全部由
 * GPU 上的内核在一个只增不清的 32 位计数缓冲（struct panfrost_gs_stats，每上下文
 * 一个）里累加，查询的 Begin / End 由命令流把整个缓冲拷进查询的结果缓冲，CPU 不读
 * 计数。写者照 asahi 与 PanVK 的分工
 * [参考: src/gallium/drivers/asahi/agx_state.c 的 agx_ia_update 与 agx_draw_vbo 中
 * "Increment IA statistics before lowering tessellation" 一段；
 * src/panfrost/vulkan/csf/panvk_vX_cmd_draw.c 的 update_ia_stats_query]：
 *  - 输入装配统计内核（libpan statistics.cl 的 panlib_increment_ia 与带图元重启的
 *    panlib_increment_ia_restart，公式是 poly 的 poly_increment_ia）：每笔绘制在
 *    GPU 上读这一笔的数量（直接绘制由 CPU 写进批内存池，间接绘制就是应用的参数
 *    缓冲），累加 IAVertices、IAPrimitives、VSInvocations；数量在 GPU 上，间接
 *    绘制因此也不必在 CPU 上读参数；
 *  - poly 的 pre-GS（geometry.cl 的 poly_pre_gs）：经几何链的绘制的 GSInvocations、
 *    GSPrimitives 与两格 C；
 *  - 细分器：DSInvocations（一次域着色器调用对应一个域点）；
 *  - 细分前缀和：后面没有几何着色器的补丁绘制的两格 C。
 * 两格 C 每笔绘制只由一个写者写：顶点着色器的输出直接进光栅化器时由输入装配统计
 * 内核写（那些图元整份进光栅化器），经几何链或细分链时由链上的内核写，见
 * pan_ia_stats_addrs。
 *
 * 写成头文件的理由与 pan_tess_plan.h、pan_tess_chain.h 相同：电脑上没有能执行这些
 * 内核的设备，单测是本机唯一能核地址分配与换算的途径。
 */
// 文档：D11-TESS-DS

#ifndef PAN_TESS_STATS_H
#define PAN_TESS_STATS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 管线统计的 GPU 计数缓冲。32 位累加，只增不清，单次查询内的差值足够。
 *
 * 前四格的次序不能改：poly 的 pre-GS 按 sysval PAN_SYSVAL_POLY_STAT_QUERY 取地址，
 * 它的 id 是 PIPE_STAT_QUERY_* 本身，panfrost_upload_sysvals 按 4 × (id & 3) 字节
 * 取格：0 = GS_PRIMITIVES(4)、1 = C_INVOCATIONS(5)、2 = C_PRIMITIVES(6)、
 * 3 = GS_INVOCATIONS(3)。其余各格排在这四格之后，不参与那套换算：
 *  - ds_invocations：细分器每分配一个域点加一（poly_tess_params::statistic 指它）；
 *  - ia_vertices、ia_primitives、vs_invocations：输入装配统计内核写；
 *  - hs_invocations：补丁绘制的补丁总数（外壳每个补丁调用一次，与细分因子无关），
 *    同样由输入装配统计内核写（见 pan_ia_stats_addrs）。
 * 两格 C 由 pre-GS、细分前缀和与输入装配统计内核共用，每笔绘制只有其中一个写。 */
struct panfrost_gs_stats {
   uint32_t gs_primitives;
   uint32_t c_invocations;
   uint32_t c_primitives;
   uint32_t gs_invocations;
   uint32_t ds_invocations;
   uint32_t ia_vertices;
   uint32_t ia_primitives;
   uint32_t vs_invocations;
   uint32_t hs_invocations;
};

/* 一笔绘制的输入装配统计内核写的五个地址，与 panlib_increment_ia 的前五个参数
 * 一一对应。内核把 顶点数 × 实例数 加到前一组（ia_vertices、vs_invocations），把
 * 图元数 × 实例数 加到后一组（ia_primitives、prims_a、prims_b）；地址为 0 的一格
 * 跳过（poly_increment_counters）。 */
struct pan_ia_stats_addrs {
   uint64_t ia_vertices;
   uint64_t vs_invocations;
   uint64_t ia_primitives;
   uint64_t prims_a;
   uint64_t prims_b;
};

/* 这一笔的图元从哪条路进光栅化器，决定内核的后两格写哪里 */
enum pan_ia_stats_path {
   /* 顶点着色器的输出直接进光栅化器（没有几何着色器、没有改路）：输入装配的图元
    * 就是进裁剪的图元，后两格写两格 C */
   PAN_IA_STATS_DIRECT,
   /* 经几何链（应用的几何着色器或改路的内部几何着色器）：两格 C 由 pre-GS 写，
    * 后两格不写，否则同一个图元算两遍 */
   PAN_IA_STATS_GS_CHAIN,
   /* 补丁绘制：图元数是补丁数（内核按 顶点数 ÷ 每补丁控制点数 算），两格 C 由细分
    * 前缀和或 pre-GS 写。补丁数 × 实例数正好是外壳调用数，后两格的第一格写
    * hs_invocations */
   PAN_IA_STATS_PATCHES,
};

/* 计数缓冲的 GPU 基址 base 上，一笔绘制的内核要写的五个地址 */
static inline struct pan_ia_stats_addrs
pan_ia_stats_addrs(uint64_t base, enum pan_ia_stats_path path)
{
   struct pan_ia_stats_addrs a = {
      .ia_vertices = base + offsetof(struct panfrost_gs_stats, ia_vertices),
      .vs_invocations = base + offsetof(struct panfrost_gs_stats, vs_invocations),
      .ia_primitives = base + offsetof(struct panfrost_gs_stats, ia_primitives),
      .prims_a = 0,
      .prims_b = 0,
   };

   switch (path) {
   case PAN_IA_STATS_DIRECT:
      a.prims_a = base + offsetof(struct panfrost_gs_stats, c_primitives);
      a.prims_b = base + offsetof(struct panfrost_gs_stats, c_invocations);
      break;
   case PAN_IA_STATS_GS_CHAIN:
      break;
   case PAN_IA_STATS_PATCHES:
      a.prims_a = base + offsetof(struct panfrost_gs_stats, hs_invocations);
      break;
   }

   return a;
}

/* 查询结果里由 GPU 计数给出的九个字段（pipe_query_data_pipeline_statistics 的对应
 * 项；PSInvocations 借遮挡计数通道，CSInvocations 计算侧没有计数器，均不在这里） */
struct pan_pipeline_stats_result {
   uint64_t ia_vertices;
   uint64_t ia_primitives;
   uint64_t vs_invocations;
   uint64_t gs_invocations;
   uint64_t gs_primitives;
   uint64_t c_invocations;
   uint64_t c_primitives;
   uint64_t hs_invocations;
   uint64_t ds_invocations;
};

/* 32 位计数的差：计数只增不清，跨查询会回绕，按无符号回绕相减 */
static inline uint64_t
pan_gs_stats_delta(uint32_t start, uint32_t end)
{
   return (uint32_t)(end - start);
}

/* 由开始与结束两份快照算查询结果：每个字段是两份之差 */
static inline void
pan_pipeline_stats_convert(const struct panfrost_gs_stats *start,
                           const struct panfrost_gs_stats *end,
                           struct pan_pipeline_stats_result *out)
{
   out->ia_vertices = pan_gs_stats_delta(start->ia_vertices, end->ia_vertices);
   out->ia_primitives =
      pan_gs_stats_delta(start->ia_primitives, end->ia_primitives);
   out->vs_invocations =
      pan_gs_stats_delta(start->vs_invocations, end->vs_invocations);
   out->gs_invocations =
      pan_gs_stats_delta(start->gs_invocations, end->gs_invocations);
   out->gs_primitives =
      pan_gs_stats_delta(start->gs_primitives, end->gs_primitives);
   out->c_invocations =
      pan_gs_stats_delta(start->c_invocations, end->c_invocations);
   out->c_primitives =
      pan_gs_stats_delta(start->c_primitives, end->c_primitives);
   out->hs_invocations =
      pan_gs_stats_delta(start->hs_invocations, end->hs_invocations);
   out->ds_invocations =
      pan_gs_stats_delta(start->ds_invocations, end->ds_invocations);
}

#endif /* PAN_TESS_STATS_H */
