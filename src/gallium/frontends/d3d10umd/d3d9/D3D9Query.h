/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Query.h --
 *    D3D9 查询 DDI 的纯判定。查询类型怎么翻成
 *    gallium 查询、哪些类型要 D3DISSUE_BEGIN、运行时按哪种数据布局收结果，
 *    三个判定都收在这里（D3D9Query.cpp 调用，单测 D3D9Query_test.cpp）。
 *    真查询的机制与 D3D10/11 前端同款（d3d10umd/Query.cpp）：
 *      EVENT          → PIPE_QUERY_GPU_FINISHED，End 时 flush 拿 fence，
 *                       取结果用 0 超时轮询 fence（不阻塞）；
 *      OCCLUSION      → PIPE_QUERY_OCCLUSION_COUNTER（硬件遮挡计数）；
 *      TIMESTAMP      → PIPE_QUERY_TIMESTAMP（GPU 时间戳）；
 *      TIMESTAMPDISJOINT → PIPE_QUERY_TIMESTAMP_DISJOINT（panfrost 恒报
 *                       不连续为假，无跳变检测来源）；
 *      TIMESTAMPFREQ  → 复用 PIPE_QUERY_TIMESTAMP_DISJOINT 判完成，频率按
 *                       TIMESTAMP 的单位（纳秒）恒回每秒 10 亿（见
 *                       TIMESTAMP_TICKS_PER_SECOND）。
 *    其余类型（VCACHE、RESOURCEMANAGER、VERTEXSTATS、DDISTATS、六种计时、
 *    设备相关计数器）返回 E_NOTIMPL 并记一次原因。
 *
 *    这里只收不依赖 windows.h / WDK 头 / gallium 的判定；两侧取值都写死并
 *    注明出处，D3D9Query.cpp 用 static_assert 与真头对齐（做法同
 *    D3D9StateConvert.h）。单测按 SDK 枚举逐值输入，另输入枚举外的取值；开发板
 *    上未收到过查询入口调用，实收值未验证。
 * 文档：D9-RES-QRY
 */

#ifndef D3D10UMD_D3D9_QUERY_H
#define D3D10UMD_D3D9_QUERY_H

#include <stdint.h>

namespace d3d10umd_d9query {

/* ------------------------------------------------------------------ */
/* D3DDI 查询类型 [SDK: um/d3dumddi.h 的 D3DDIQUERYTYPE]                    */
/* ------------------------------------------------------------------ */

static const unsigned QUERY_VCACHE = 4;
static const unsigned QUERY_RESOURCEMANAGER = 5;
static const unsigned QUERY_VERTEXSTATS = 6;
static const unsigned QUERY_DDISTATS = 7;
static const unsigned QUERY_EVENT = 8;
static const unsigned QUERY_OCCLUSION = 9;
static const unsigned QUERY_TIMESTAMP = 10;
static const unsigned QUERY_TIMESTAMPDISJOINT = 11;
static const unsigned QUERY_TIMESTAMPFREQ = 12;
static const unsigned QUERY_PIPELINETIMINGS = 13;
static const unsigned QUERY_INTERFACETIMINGS = 14;
static const unsigned QUERY_VERTEXTIMINGS = 15;
static const unsigned QUERY_PIXELTIMINGS = 16;
static const unsigned QUERY_BANDWIDTHTIMINGS = 17;
static const unsigned QUERY_CACHEUTILIZATION = 18;
/* 设备相关计数器的起点，WDDM1_3 起才进枚举；本前端按 Win7 档编译，运行时
 * 不会发，单测按枚举外取值输入。 */
static const unsigned QUERY_COUNTER_DEVICE_DEPENDENT = 0x40000000u;

/* D3DDDI_ISSUEQUERYFLAGS [SDK: um/d3dumddi.h 的 D3DDDI_ISSUEQUERYFLAGS] */
static const unsigned ISSUE_BEGIN = 0x1u;
static const unsigned ISSUE_END = 0x2u;

/* ------------------------------------------------------------------ */
/* gallium 查询类型（p_defines.h 的枚举值，同名不冲突，保留原名）        */
/* ------------------------------------------------------------------ */

static const unsigned PIPE_QUERY_GPU_FINISHED = 11;
static const unsigned PIPE_QUERY_OCCLUSION_COUNTER = 0;
static const unsigned PIPE_QUERY_TIMESTAMP = 3;
static const unsigned PIPE_QUERY_TIMESTAMP_DISJOINT = 4;
/* 哨兵：QueryTypeToPipe 对不支持的类型回它，调用方据此返回 E_NOTIMPL。 */
static const unsigned PIPE_QUERY_TYPES = 14;

/* ------------------------------------------------------------------ */
/* 判定函数                                                             */
/* ------------------------------------------------------------------ */

/* D3DDI 查询类型 → gallium 查询类型；不支持返回 PIPE_QUERY_TYPES。 */
inline unsigned
QueryTypeToPipe(unsigned type)
{
   switch (type) {
   case QUERY_EVENT:
      return PIPE_QUERY_GPU_FINISHED;
   case QUERY_OCCLUSION:
      return PIPE_QUERY_OCCLUSION_COUNTER;
   case QUERY_TIMESTAMP:
      return PIPE_QUERY_TIMESTAMP;
   case QUERY_TIMESTAMPDISJOINT:
      return PIPE_QUERY_TIMESTAMP_DISJOINT;
   case QUERY_TIMESTAMPFREQ:
      return PIPE_QUERY_TIMESTAMP_DISJOINT;
   default:
      return PIPE_QUERY_TYPES;
   }
}

/* 该类型是否接受 D3DISSUE_BEGIN [SDK: um/d3dumddi.h 的 D3DDIQUERYTYPE
 * 逐类型注释：
 * SDK 把 OCCLUSION、TIMESTAMPDISJOINT 与六种计时类型标 D3DISSUE_BEGIN；
 * 计时类型不在本前端支持集内，支持集里接受 BEGIN 的只有前两者]。枚举外
 * 的取值按不接受处理（CreateQuery 已拒绝，这里兜住）。 */
inline bool
QueryTypeIssueBegin(unsigned type)
{
   return type == QUERY_OCCLUSION || type == QUERY_TIMESTAMPDISJOINT;
}

/* 运行时按哪种数据布局收结果（字节数）。
 *   EVENT：BOOL [推断: MSDN D3DQUERYTYPE，本机 SDK 头只有 issue 标志注释；
 *     D3D10/11 前端同款写 BOOL]
 *   OCCLUSION：DWORD（过深度测试的像素数）
 *   TIMESTAMP / TIMESTAMPFREQ：UINT64
 *   TIMESTAMPDISJOINT：BOOL（不连续位；频率由 TIMESTAMPFREQ 单独问，D3D9
 *     不像 D3D10 把频率与不连续打包成一个结构）
 * 不支持的类型返回 0（CreateQuery 已拒绝，这里兜住）。数据布局没有 SDK 头
 * 注释可对，按上面口径写死；布局有错时查询探针（`-query`）在 WARP 上
 * 先暴露，开发板再核。 */
inline unsigned
QueryTypeResultBytes(unsigned type)
{
   switch (type) {
   case QUERY_EVENT:
      return sizeof(uint32_t);
   case QUERY_OCCLUSION:
      return sizeof(uint32_t);
   case QUERY_TIMESTAMP:
      return sizeof(uint64_t);
   case QUERY_TIMESTAMPDISJOINT:
      return sizeof(uint32_t);
   case QUERY_TIMESTAMPFREQ:
      return sizeof(uint64_t);
   default:
      return 0u;
   }
}

/* TIMESTAMP 的计数单位。本前端的 TIMESTAMP 结果直接取 gallium 的
 * PIPE_QUERY_TIMESTAMP，gallium 规定它已换算成纳秒 [参考: mesa
 * docs/gallium/context.rst 的 PIPE_QUERY_TIMESTAMP 一段]，所以与之配套的
 * TIMESTAMPFREQ 恒为每秒 10 亿个计数。不取 gallium 不连续查询的频率字段：
 * 那个字段的口径各驱动不一（有的报硬件计数器的频率），取它会让
 * TIMESTAMP / TIMESTAMPFREQ 算出的秒数差一个倍数。 */
static const uint64_t TIMESTAMP_TICKS_PER_SECOND = 1000000000ull;

/* GetQueryData 写出参用到的 gallium 结果字段。 */
struct QueryResultSource {
   uint64_t u64;        /* 遮挡计数，或纳秒时间戳 */
   bool disjoint;       /* PIPE_QUERY_TIMESTAMP_DISJOINT 的不连续位 */
};

/* 按 QueryTypeResultBytes 的布局把一次查询结果写进运行时给的出参，回写
 * 入的字节数。出参之外的字节不碰。不支持的类型写一个 0 的 DWORD（CreateQuery
 * 已拒绝，这里兜住）。出参未对齐时也能写（按字节拷）。 */
inline unsigned
WriteQueryResult(unsigned type, const QueryResultSource &src, void *out)
{
   unsigned char *dst = (unsigned char *)out;
   uint32_t v32 = 0;
   uint64_t v64 = 0;
   unsigned bytes = sizeof(uint32_t);

   switch (type) {
   case QUERY_EVENT:
      v32 = 1u;   /* 走到这里说明已完成 */
      break;
   case QUERY_OCCLUSION:
      /* D3D9 的遮挡结果是 DWORD；超过 32 位时截断（按 SDK 布局只能这样收）。 */
      v32 = (uint32_t)src.u64;
      break;
   case QUERY_TIMESTAMP:
      v64 = src.u64;
      bytes = sizeof(uint64_t);
      break;
   case QUERY_TIMESTAMPDISJOINT:
      v32 = src.disjoint ? 1u : 0u;
      break;
   case QUERY_TIMESTAMPFREQ:
      v64 = TIMESTAMP_TICKS_PER_SECOND;
      bytes = sizeof(uint64_t);
      break;
   default:
      break;
   }

   if (bytes == sizeof(uint64_t)) {
      for (unsigned i = 0; i < bytes; ++i)
         dst[i] = (unsigned char)(v64 >> (8u * i));
   } else {
      for (unsigned i = 0; i < bytes; ++i)
         dst[i] = (unsigned char)(v32 >> (8u * i));
   }
   return bytes;
}

} /* namespace d3d10umd_d9query */

#endif /* D3D10UMD_D3D9_QUERY_H */
