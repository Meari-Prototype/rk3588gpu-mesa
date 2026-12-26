/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * QueryPolicy.h --
 *    d3d10umd 查询类型的纯翻译：D3D10DDI_QUERY → gallium 查询类型与流号
 *   （pipe_context::create_query 的 index），以及取结果时各类型结果结构的
 *    字节数（ResultBytes）。Query.cpp 调用；PC 单测
 *    QueryPolicy_test.cpp 逐值传入（src/gallium/frontends/d3d10umd/hosttest/meson.build 的
 *    d3d10umd_query）。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态；两侧取值都写死
 *    并注明出处，Query.cpp 用 static_assert 与真头对齐（做法同
 *    D3D9Query.h）。
 *
 *    按流的两个枚举段是 11.0 的新增取值（D3D11DDI_MINOR_HEADER_VERSION >= 1
 *    才进枚举，[SDK: um/d3d10umddi.h 的 D3D10DDI_QUERY]）：四个流各自的统计与溢出
 *    谓词，流号 = 段基址的偏移。段外没有"流 4"：段内偏移 ≥ 4 不认，落进
 *    段里的值要么是另一段的合法枚举、要么在枚举空间之外。溢出谓词的非流号
 *    取值（D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE）的 DDI 语义是"任一流
 *    输出溢出"（[网页: https://github.com/MicrosoftDocs/windows-driver-docs-ddi
 *    ne-d3d10umddi-d3d10ddi_query.md]：任一流输出溢出时返回 TRUE；
 *    D3D 的截断是一处满全部停），翻成 gallium 的 SO_OVERFLOW_ANY_PREDICATE；
 *    10.x 只有流 0，行为不变。非流号的统计取值（STREAMOUTPUTSTATS）gallium
 *    没有跨流聚合的查询类型，仍按流 0 取数（10.x 不变；11.x 的聚合查询在
 *    多流上拿到的是流 0 的数，限制记在 design.md）。
 *
 *    返回 false = 不认识的查询类型。拒绝的日志行（对象、字段、取值）与
 *    错误码（CreateQuery 经 pfnSetErrorCb 只能报 E_OUTOFMEMORY 一类，同
 *    建着色器入口）由调用方给出。
 * 文档：D3D-PIPE-QRY
 */

#ifndef D3D10UMD_QUERY_POLICY_H
#define D3D10UMD_QUERY_POLICY_H

namespace d3d10umd_query {

enum Constants : unsigned {
   /* D3D10DDI_QUERY 的固定段 [SDK: um/d3d10umddi.h] */
   QUERY_EVENT = 0,
   QUERY_OCCLUSION = 1,
   QUERY_TIMESTAMP = 2,
   QUERY_TIMESTAMPDISJOINT = 3,
   QUERY_PIPELINESTATS = 4,
   QUERY_OCCLUSIONPREDICATE = 5,
   QUERY_STREAMOUTPUTSTATS = 6,
   QUERY_STREAMOVERFLOWPREDICATE = 7,
   /* 11.0 的新增取值：D3D11DDI_QUERY_PIPELINESTATS（枚举值 8，与 10.x 的
    * PIPELINESTATS 同一个枚举、不同的结果结构）与按流的两段 */
   QUERY_PIPELINESTATS_11 = 8,
   QUERY_STREAMOUTPUTSTATS_STREAM0 = 9,
   QUERY_STREAMOVERFLOWPREDICATE_STREAM0 = 13,
   /* 设备相关计数器的起点 [SDK: um/d3d10umddi.h 的 D3D10DDI_QUERY]；本前端 CheckCounter
    * 恒回不支持，运行时不会把它送进 CreateQuery，翻译按不认识处理 */
   QUERY_COUNTER_BASE = 0x1000u,

   /* gallium 查询类型 [参考: src/gallium/include/pipe/p_defines.h 的
    * enum pipe_query_type]，按流的统计与谓词的流号走 create_query 的
    * index（softpipe 的 so_stats[sq->index]、d3d12 的 SO_STATISTICS_STREAM0
    * + index 是同一约定） */
   PIPE_QUERY_OCCLUSION_COUNTER = 0,
   PIPE_QUERY_OCCLUSION_PREDICATE = 1,
   PIPE_QUERY_TIMESTAMP = 3,
   PIPE_QUERY_TIMESTAMP_DISJOINT = 4,
   PIPE_QUERY_SO_STATISTICS = 8,
   PIPE_QUERY_SO_OVERFLOW_PREDICATE = 9,
   PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE = 10,
   PIPE_QUERY_GPU_FINISHED = 11,
   PIPE_QUERY_PIPELINE_STATISTICS = 12,
   /* 哨兵：翻译不认识时不出这个值，调用方据此拒绝 */
   PIPE_QUERY_TYPES = 14,

   /* D3D 只有 4 条流（与 GsStreamPolicy.h 的 MAX_STREAMS、panfrost 计数
    * 缓冲的 PIPE_MAX_VERTEX_STREAMS 一致） */
   MAX_STREAMS = 4u,
};

struct Translated {
   unsigned pipe_type; /* gallium 查询类型 */
   unsigned stream;    /* 流号，create_query 的 index；非按流查询恒 0 */
};

/* 翻译一个 D3D10DDI_QUERY 取值。返回 false 时不写 *out。按流段的核对：
 * 段基址 + 段内偏移（偏移就是流号），偏移 ≥ MAX_STREAMS 不在本段——枚举
 * 空间里没有流 4 的取值，"流 4"位置的值（段基址 + 4）是另一段的流 0。 */
inline bool
Translate(unsigned query, Translated *out)
{
   unsigned pipe_type = PIPE_QUERY_TYPES;
   unsigned stream = 0;

   switch (query) {
   case QUERY_EVENT:
      pipe_type = PIPE_QUERY_GPU_FINISHED;
      break;
   case QUERY_OCCLUSION:
      pipe_type = PIPE_QUERY_OCCLUSION_COUNTER;
      break;
   case QUERY_TIMESTAMP:
      pipe_type = PIPE_QUERY_TIMESTAMP;
      break;
   case QUERY_TIMESTAMPDISJOINT:
      pipe_type = PIPE_QUERY_TIMESTAMP_DISJOINT;
      break;
   case QUERY_PIPELINESTATS:
   case QUERY_PIPELINESTATS_11:
      /* 两个取值共用一种 gallium 查询；结果结构多出的 HS/DS/CS 三项由
       * QueryGetData 按 11_0 的取值决定写不写（与改动前相同） */
      pipe_type = PIPE_QUERY_PIPELINE_STATISTICS;
      break;
   case QUERY_OCCLUSIONPREDICATE:
      pipe_type = PIPE_QUERY_OCCLUSION_PREDICATE;
      break;
   case QUERY_STREAMOUTPUTSTATS:
      pipe_type = PIPE_QUERY_SO_STATISTICS;
      break;
   case QUERY_STREAMOVERFLOWPREDICATE:
      /* 非流号的溢出谓词 = 任一流溢出，用 gallium 的 ANY 谓词 */
      pipe_type = PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE;
      break;
   default:
      /* 按流的两段：统计段基址 9、溢出谓词段基址 13，各 4 个连续取值。
       * 表按序试：偏移 0..3 的才认。段基址 + 4 的值（前一段的"流 4"位置）
       * 恰是后一段的流 0，由后一条表项收下——不会把流号算出 3 以上。 */
      static const struct {
         unsigned base;
         unsigned pipe_type;
      } per_stream[] = {
         {QUERY_STREAMOUTPUTSTATS_STREAM0, PIPE_QUERY_SO_STATISTICS},
         {QUERY_STREAMOVERFLOWPREDICATE_STREAM0, PIPE_QUERY_SO_OVERFLOW_PREDICATE},
      };
      for (unsigned i = 0; i < sizeof(per_stream) / sizeof(per_stream[0]); ++i) {
         const unsigned offset = query - per_stream[i].base;
         if (offset < MAX_STREAMS) {
            pipe_type = per_stream[i].pipe_type;
            stream = offset;
            break;
         }
      }
      if (pipe_type == PIPE_QUERY_TYPES)
         return false;
      break;
   }

   out->pipe_type = pipe_type;
   out->stream = stream;
   return true;
}

/* 结果结构的字节数（Query.cpp 用 static_assert 与 WDK 头的结构对齐）：BOOL 4、
 * UINT64 8、时间戳不连续与流输出统计各 16（D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT、
 * D3D10_DDI_QUERY_DATA_SO_STATISTICS）、管线统计 64（D3D10_DDI_QUERY_DATA_PIPELINE_
 * STATISTICS 的 8 个 UINT64）。11.0 的管线统计结构是 88 字节，比 10.x 多 HS、DS、CS
 * 三项；这里给前 64 字节，多出的三项由 QueryGetData 在 DataSize 够 88 时另写。 */
enum ResultSize : unsigned {
   RESULT_BYTES_BOOL = 4u,
   RESULT_BYTES_UINT64 = 8u,
   RESULT_BYTES_TIMESTAMP_DISJOINT = 16u,
   RESULT_BYTES_PIPELINE_STATISTICS = 64u,
   RESULT_BYTES_SO_STATISTICS = 16u,
};

/* QueryGetData 写结果时至少要写多少字节。运行时给的 pData 不为空、DataSize 却小于
 * 这个值时（DataSize 为 0 表示只问是否完成 [SDK: um/d3d10umddi.h 的
 * PFND3D10DDI_QUERYGETDATA 与 learn 的 QueryGetData 页：DataSize 为 0 时只表明状态]），
 * 驱动不写 pData，否则会写出调用方的缓冲。不认识的类型返回 0（建查询时已拒绝，
 * 走不到取结果）。 */
inline unsigned
ResultBytes(unsigned query)
{
   switch (query) {
   case QUERY_EVENT:
   case QUERY_OCCLUSIONPREDICATE:
   case QUERY_STREAMOVERFLOWPREDICATE:
      return RESULT_BYTES_BOOL;
   case QUERY_OCCLUSION:
   case QUERY_TIMESTAMP:
      return RESULT_BYTES_UINT64;
   case QUERY_TIMESTAMPDISJOINT:
      return RESULT_BYTES_TIMESTAMP_DISJOINT;
   case QUERY_PIPELINESTATS:
   case QUERY_PIPELINESTATS_11:
      return RESULT_BYTES_PIPELINE_STATISTICS;
   case QUERY_STREAMOUTPUTSTATS:
      return RESULT_BYTES_SO_STATISTICS;
   default:
      if (query - QUERY_STREAMOUTPUTSTATS_STREAM0 < MAX_STREAMS)
         return RESULT_BYTES_SO_STATISTICS;
      if (query - QUERY_STREAMOVERFLOWPREDICATE_STREAM0 < MAX_STREAMS)
         return RESULT_BYTES_BOOL;
      return 0u;
   }
}

} /* namespace d3d10umd_query */

#endif /* D3D10UMD_QUERY_POLICY_H */
