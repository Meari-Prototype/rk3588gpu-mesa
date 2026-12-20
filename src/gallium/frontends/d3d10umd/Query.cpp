/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * Query.cpp --
 *    Functions that manipulate query resources.
 */


#include "Query.h"
#include "QueryPolicy.h"
#include "State.h"

#include "Debug.h"

/* 纯翻译头（QueryPolicy.h）的写死取值与真头对齐。
 * D3D10DDI_QUERY 的固定段 [SDK: um/d3d10umddi.h] 与 11.0 新增段
 * [SDK: um/d3d10umddi.h]（按流的枚举在 D3D11DDI_MINOR_HEADER_
 * VERSION >= 1 才进头，本驱动建 11.x 设备表，取值恒在）。 */
static_assert(d3d10umd_query::QUERY_EVENT == (unsigned)D3D10DDI_QUERY_EVENT &&
              d3d10umd_query::QUERY_OCCLUSION == (unsigned)D3D10DDI_QUERY_OCCLUSION &&
              d3d10umd_query::QUERY_TIMESTAMP == (unsigned)D3D10DDI_QUERY_TIMESTAMP &&
              d3d10umd_query::QUERY_TIMESTAMPDISJOINT ==
                 (unsigned)D3D10DDI_QUERY_TIMESTAMPDISJOINT &&
              d3d10umd_query::QUERY_PIPELINESTATS ==
                 (unsigned)D3D10DDI_QUERY_PIPELINESTATS &&
              d3d10umd_query::QUERY_OCCLUSIONPREDICATE ==
                 (unsigned)D3D10DDI_QUERY_OCCLUSIONPREDICATE &&
              d3d10umd_query::QUERY_STREAMOUTPUTSTATS ==
                 (unsigned)D3D10DDI_QUERY_STREAMOUTPUTSTATS &&
              d3d10umd_query::QUERY_STREAMOVERFLOWPREDICATE ==
                 (unsigned)D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE,
              "query type drift");
static_assert(d3d10umd_query::QUERY_PIPELINESTATS_11 ==
                 (unsigned)D3D11DDI_QUERY_PIPELINESTATS &&
              d3d10umd_query::QUERY_STREAMOUTPUTSTATS_STREAM0 ==
                 (unsigned)D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM0 &&
              d3d10umd_query::QUERY_STREAMOUTPUTSTATS_STREAM0 + 3 ==
                 (unsigned)D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM3 &&
              d3d10umd_query::QUERY_STREAMOVERFLOWPREDICATE_STREAM0 ==
                 (unsigned)D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM0 &&
              d3d10umd_query::QUERY_STREAMOVERFLOWPREDICATE_STREAM0 + 3 ==
                 (unsigned)D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM3,
              "11.0 query type drift");
static_assert(d3d10umd_query::QUERY_COUNTER_BASE == (unsigned)D3D10DDI_COUNTER_GPU_IDLE,
              "counter base drift");
/* gallium 查询类型（p_defines.h 的枚举值）。 */
static_assert(d3d10umd_query::PIPE_QUERY_OCCLUSION_COUNTER ==
                 (unsigned)PIPE_QUERY_OCCLUSION_COUNTER &&
              d3d10umd_query::PIPE_QUERY_OCCLUSION_PREDICATE ==
                 (unsigned)PIPE_QUERY_OCCLUSION_PREDICATE &&
              d3d10umd_query::PIPE_QUERY_TIMESTAMP == (unsigned)PIPE_QUERY_TIMESTAMP &&
              d3d10umd_query::PIPE_QUERY_TIMESTAMP_DISJOINT ==
                 (unsigned)PIPE_QUERY_TIMESTAMP_DISJOINT &&
              d3d10umd_query::PIPE_QUERY_SO_STATISTICS ==
                 (unsigned)PIPE_QUERY_SO_STATISTICS &&
              d3d10umd_query::PIPE_QUERY_SO_OVERFLOW_PREDICATE ==
                 (unsigned)PIPE_QUERY_SO_OVERFLOW_PREDICATE &&
              d3d10umd_query::PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE ==
                 (unsigned)PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE &&
              d3d10umd_query::PIPE_QUERY_GPU_FINISHED ==
                 (unsigned)PIPE_QUERY_GPU_FINISHED &&
              d3d10umd_query::PIPE_QUERY_PIPELINE_STATISTICS ==
                 (unsigned)PIPE_QUERY_PIPELINE_STATISTICS &&
              d3d10umd_query::PIPE_QUERY_TYPES == (unsigned)PIPE_QUERY_TYPES,
              "pipe query drift");
static_assert(d3d10umd_query::MAX_STREAMS == PIPE_MAX_VERTEX_STREAMS,
              "stream count drift");
/* 结果结构的字节数与 WDK 头的结构对齐（QueryGetData 按它核 DataSize）。 */
static_assert(d3d10umd_query::RESULT_BYTES_BOOL == sizeof(BOOL) &&
              d3d10umd_query::RESULT_BYTES_UINT64 == sizeof(UINT64) &&
              d3d10umd_query::RESULT_BYTES_TIMESTAMP_DISJOINT ==
                 sizeof(D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT) &&
              d3d10umd_query::RESULT_BYTES_PIPELINE_STATISTICS ==
                 sizeof(D3D10_DDI_QUERY_DATA_PIPELINE_STATISTICS) &&
              d3d10umd_query::RESULT_BYTES_SO_STATISTICS ==
                 sizeof(D3D10_DDI_QUERY_DATA_SO_STATISTICS),
              "query result size drift");


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateQuerySize --
 *
 *    The CalcPrivateQuerySize function determines the size of the
 *    user-mode display driver's private region of memory (that is,
 *    the size of internal driver structures, not the size of the
 *    resource video memory) for a query.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateQuerySize(D3D10DDI_HDEVICE hDevice,                          // IN
                     __in const D3D10DDIARG_CREATEQUERY *pCreateQuery)  // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(Query);
}


/* 类型翻译收进纯逻辑头 QueryPolicy.h（单测逐值传入），
 * 这里只抄出参与判定的两个结果。返回 false = 不认识的查询类型。 */
static bool
TranslateQueryType(D3D10DDI_QUERY query, unsigned *pipe_type, unsigned *stream)
{
   d3d10umd_query::Translated t;
   if (!d3d10umd_query::Translate((unsigned)query, &t))
      return false;
   *pipe_type = t.pipe_type;
   *stream = t.stream;
   return true;
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateQuery --
 *
 *    The CreateQuery function creates driver-side resources for a
 *    query that the Microsoft Direct3D runtime subsequently issues
 *    for processing.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateQuery(D3D10DDI_HDEVICE hDevice,                          // IN
            __in const D3D10DDIARG_CREATEQUERY *pCreateQuery,  // IN
            D3D10DDI_HQUERY hQuery,                            // IN
            D3D10DDI_HRTQUERY hRTQuery)                        // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   Query *pQuery = CastQuery(hQuery);
   memset(pQuery, 0, sizeof *pQuery);

   pQuery->Type = pCreateQuery->Query;
   pQuery->Flags = pCreateQuery->MiscFlags;

   unsigned pipe_type, stream;
   if (!TranslateQueryType(pCreateQuery->Query, &pipe_type, &stream)) {
      /* 不认识的查询类型回错。对象（查询对象）、字段
       * （Query 类型）与取值进日志，限频（前 3 次全打，之后每 1024 次一行）。
       * 错误码只能报 E_OUTOFMEMORY 一类（learn CreateQuery 页：其余错误码
       * 运行时按致命处理，dwm 运行在本驱动上），做法同建着色器的拒绝。运行时
       * 把句柄当无效，之后不会再调 Begin/End/GetData/Destroy。 */
      static unsigned reject_cnt = 0;
      unsigned n = ++reject_cnt;
      if (n <= 3 || (n % 1024) == 0) {
         DebugPrintf("CreateQuery #%u: REJECT query type %u not recognized, "
                     "no query object created\n",
                     n, (unsigned)pCreateQuery->Query);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 按流的统计与溢出谓词带流号（gallium 约定：索引
    * 参数就是流号，softpipe / d3d12 同）。 */
   pQuery->pipe_type = pipe_type;
   pQuery->handle = pipe->create_query(pipe, pipe_type, stream);
   if (!pQuery->handle) {
      /* 驱动无法创建查询（内存不足，或不支持这一 gallium 类型）：回
       * E_OUTOFMEMORY，运行时把句柄当无效。不回错时应用拿到的查询永远
       * "已完成、结果为 0"，作谓词时一律执行。错误码的允许范围同上一支。 */
      static unsigned create_fail_cnt = 0;
      if (d3d10umd_log_slot(&create_fail_cnt)) {
         DebugPrintf("CreateQuery #%u: pipe->create_query failed - query type "
                     "%u, gallium type %u, stream %u -> SetError(E_OUTOFMEMORY)"
                     "\n", create_fail_cnt, (unsigned)pCreateQuery->Query,
                     pipe_type, stream);
      }
      SetError(hDevice, E_OUTOFMEMORY);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyQuery --
 *
 *    The DestroyQuery function releases resources for a query.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyQuery(D3D10DDI_HDEVICE hDevice, // IN
             D3D10DDI_HQUERY hQuery)   // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Query *pQuery = CastQuery(hQuery);

   if (pQuery->handle) {
      pipe->destroy_query(pipe, pQuery->handle);
   }
   /* EVENT 存下的 fence（软屏 softpipe 也有这对钩子） */
   if (pQuery->fence) {
      pipe->screen->fence_reference(pipe->screen, &pQuery->fence, NULL);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * QueryBegin --
 *
 *    The QueryBegin function marks the beginning of a sequence of
 *    graphics commands for a query and transitions the query to the
 *    "building" state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
QueryBegin(D3D10DDI_HDEVICE hDevice,   // IN
           D3D10DDI_HQUERY hQuery)     // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   Query *pQuery = CastQuery(hQuery);
   struct pipe_query *state = CastPipeQuery(hQuery);

   /* 管线统计的 CS 计数由前端累计（panfrost 不填这个
    * 字段），Begin 记下当前设备累计值的基线，End 时取差值。 */
   if (pQuery->pipe_type == PIPE_QUERY_PIPELINE_STATISTICS)
      pQuery->cs_invocations_base = pDevice->cs_invocations;

   if (state) {
      assert(pQuery->pipe_type < PIPE_QUERY_TYPES);
      pipe->begin_query(pipe, state);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * QueryEnd --
 *
 *    The QueryEnd function marks the end of a sequence of graphics
 *    commands for a query and transitions the query to the
 *    "issued" state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
QueryEnd(D3D10DDI_HDEVICE hDevice,  // IN
         D3D10DDI_HQUERY hQuery)    // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   Query *pQuery = CastQuery(hQuery);
   struct pipe_query *state = pQuery->handle;

   pQuery->SeqNo = ++pDevice->LastEmittedQuerySeqNo;
   pQuery->GetDataCount = 0;

   /* End 时把 CS 调用数定下来（差值），此后 GetData 只读
    * 这份快照；否则 GetData 之前又派发的作业会被算进来。 */
   if (pQuery->pipe_type == PIPE_QUERY_PIPELINE_STATISTICS)
      pQuery->cs_invocations =
         pDevice->cs_invocations - pQuery->cs_invocations_base;

   if (state) {
      pipe->end_query(pipe, state);
   }

   /* EVENT 靠 fence 判完成。panfrost 对
    * PIPE_QUERY_GPU_FINISHED 是空操作（pan_context.c 的 get_query_result
    * default 分支直接返回 true），不接 fence 的话 GetData 恒“已完成”。
    * PIPE_FLUSH_ASYNC：只拿 fence 不等 GPU（等待仍只在
    * fence_finish / texture_map 内部）。 */
   if (pQuery->Type == D3D10DDI_QUERY_EVENT && !pDevice->DeviceLost) {
      struct pipe_fence_handle *fence = NULL;
      pipe->flush(pipe, &fence, PIPE_FLUSH_ASYNC);
      pipe->screen->fence_reference(pipe->screen, &pQuery->fence, fence);
      pipe->screen->fence_reference(pipe->screen, &fence, NULL);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * QueryGetData --
 *
 *    The QueryGetData function polls for the state of a query operation.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
QueryGetData(D3D10DDI_HDEVICE hDevice,                      // IN
             D3D10DDI_HQUERY hQuery,                        // IN
             __out_bcount_full_opt (DataSize) void *pData,  // OUT
             UINT DataSize,                                 // IN
             UINT Flags)                                    // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   Query *pQuery = CastQuery(hQuery);
   struct pipe_query *state = pQuery->handle;

   /*
    * Never return data for recently emitted queries immediately, to make
    * wgfasync happy.
    */
   if (DataSize == 0 &&
       (pQuery->SeqNo - pDevice->LastFinishedQuerySeqNo) > 0 &&
       (pQuery->GetDataCount++) == 0) {
      SetError(hDevice, DXGI_DDI_ERR_WASSTILLDRAWING);
      return;
   }

   /* learn QueryGetData Remarks：缺省（不带
    * D3D10_DDI_GET_DATA_DO_NOT_FLUSH）应先提交驻留的部分命令缓冲；带
    * DONOTFLUSH 不许提交。两种情况都只轮询、不阻塞：提交由这里做，
    * get_query_result 传 false（驱动不提交、不等，没写完就答"仍在绘制"）。 */
   bool flush_first = !(Flags & D3D10_DDI_GET_DATA_DO_NOT_FLUSH);

   union pipe_query_result result;

   memset(&result, 0, sizeof result);

   bool ret;

   if (pQuery->Type == D3D10DDI_QUERY_EVENT) {
      if (flush_first && !pDevice->DeviceLost) {
         pipe->flush(pipe, NULL, 0);
      }
      ret = !pQuery->fence ||
            pipe->screen->fence_finish(pipe->screen, pipe,
                                       pQuery->fence, 0);
      result.b = true;   /* EVENT 的数据就是完成位 */
   } else if (state) {
      /* 不带 DONOTFLUSH 时先提交驻留的命令缓冲（不主动 flush 时 panfrost 的
       * 取结果只查已交的写者，结果永远"仍在绘制"）；带 DONOTFLUSH 不提交。
       * 两种情况都只轮询：get_query_result 的 wait=false 不提交、不阻塞。 */
      if (flush_first && !pDevice->DeviceLost)
         pipe->flush(pipe, NULL, 0);
      ret = pipe->get_query_result(pipe, state, false, &result);
   } else {
      LOG_UNSUPPORTED(true);
      ret = true;
   }

   /* 检查点——fence_finish 里等成 -ENODEV（pan_fence.c 记进
    * reset_status）或 get_query_result 内部
    * flush_writer 的提交失败都能在这里被判到；判丢后按已完成口径返回，
    * 避免应用的轮询循环一直转。允许冲（无 DONOTFLUSH）且已
    * 完成时传 poll，再查最后提交点的 fence——非 EVENT 查询的 bo_wait 与
    * 已缓存 signaled 的 EVENT fence 都看不到 -ENODEV；未完成时不 poll，
    * 避免应用的 GetData 自旋每轮多 flush 一次。 */
   CheckDeviceLost(pDevice, "QueryGetData", flush_first && ret);
   if (pDevice->DeviceLost) {
      ret = true;
   }

   if (!ret) {
      SetError(hDevice, DXGI_DDI_ERR_WASSTILLDRAWING);
      return;
   }

   /* 只问状态与缓冲太小：pData 不为空、DataSize 却小于这一类型的结果结构时不写
    * pData（DataSize 为 0 表示只问是否完成 ），
    * 否则会写出调用方的缓冲。查询仍然按已完成处理。不为 0 的过小值写一行原因。 */
   const unsigned result_bytes = d3d10umd_query::ResultBytes((unsigned)pQuery->Type);
   if (pData && DataSize < result_bytes) {
      if (DataSize != 0) {
         static unsigned short_cnt = 0;
         if (d3d10umd_log_slot(&short_cnt)) {
            DebugPrintf("QueryGetData #%u: query=%p type=%u DataSize=%u is below "
                        "the %u-byte result; the result is not written\n",
                        short_cnt, (void *)pQuery, (unsigned)pQuery->Type,
                        DataSize, result_bytes);
         }
      }
   } else if (pData) {
      switch (pQuery->Type) {
      case D3D10DDI_QUERY_EVENT:
      case D3D10DDI_QUERY_OCCLUSIONPREDICATE:
      /* 溢出谓词按流取值也返回 BOOL（非流号的聚合谓词
       * 已在翻译层换成"任一流"的 ANY 谓词）。 */
      case D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE:
      case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM0:
      case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM1:
      case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM2:
      case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM3:
         *(BOOL *)pData = result.b;
         break;
      case D3D10DDI_QUERY_OCCLUSION:
      case D3D10DDI_QUERY_TIMESTAMP:
         *(UINT64 *)pData = result.u64;
         break;
      case D3D10DDI_QUERY_TIMESTAMPDISJOINT:
         {
            D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT *pResult =
              (D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT *)pData;
            pResult->Frequency = result.timestamp_disjoint.frequency;
            pResult->Disjoint = result.timestamp_disjoint.disjoint;
         }
         break;
      case D3D10DDI_QUERY_PIPELINESTATS:
      case D3D11DDI_QUERY_PIPELINESTATS:
         {
            /* panfrost 的 PIPE_QUERY_PIPELINE_STATISTICS 用 CPU 按绘制
             * 参数累计的 IA / VS、poly 的 pre-GS 在 GPU 上累加的 GS / C、遮挡计数通道的
             * 采样通过数（PS）填；细分绘制的 HS / DS 与补丁拓扑的 IA 图元另由细分链
             * 填（HS 是 CPU 累加的补丁总数，DS 是细分器在 GPU 上累加的域点数）。每个
             * 字段的来源与精度见主仓库 mesa/README.md 的"已知限制" */
            D3D10_DDI_QUERY_DATA_PIPELINE_STATISTICS *pResult =
              (D3D10_DDI_QUERY_DATA_PIPELINE_STATISTICS *)pData;
            pResult->IAVertices = result.pipeline_statistics.ia_vertices;
            pResult->IAPrimitives = result.pipeline_statistics.ia_primitives;
            pResult->VSInvocations = result.pipeline_statistics.vs_invocations;
            pResult->GSInvocations = result.pipeline_statistics.gs_invocations;
            pResult->GSPrimitives = result.pipeline_statistics.gs_primitives;
            pResult->CInvocations = result.pipeline_statistics.c_invocations;
            pResult->CPrimitives = result.pipeline_statistics.c_primitives;
            pResult->PSInvocations = result.pipeline_statistics.ps_invocations;
            /* 只有 11_0 的查询类型才写 HS / DS / CS 三项
             *（D3D11 结构 88 字节）。D3D10 接口的运行时送 D3D10DDI_QUERY_
             * PIPELINESTATS，结构 64 字节：一条也不写，前 8 项与起点逐位
             * 相同。DataSize 再核一次，防运行时给的缓冲比结构小。
             * CSInvocations 取自前端累计（End 时的快照）；HS / DS 取管线统计
             * 结果的两个字段，没有补丁绘制时为 0。 */
            if (pQuery->Type == D3D11DDI_QUERY_PIPELINESTATS &&
                DataSize >= sizeof(D3D11_DDI_QUERY_DATA_PIPELINE_STATISTICS)) {
               D3D11_DDI_QUERY_DATA_PIPELINE_STATISTICS *pResult11 =
                 (D3D11_DDI_QUERY_DATA_PIPELINE_STATISTICS *)pData;
               pResult11->HSInvocations = result.pipeline_statistics.hs_invocations;
               pResult11->DSInvocations = result.pipeline_statistics.ds_invocations;
               pResult11->CSInvocations = pQuery->cs_invocations;
            }
         }
         break;
      /* 统计的结果结构按流与非流号同为一个
       * D3D10_DDI_QUERY_DATA_SO_STATISTICS（两 UINT64；11.0 的按流取值
       * [SDK: um/d3d10umddi.h] 只换查询类型，不换布局），驱动侧
       * 按流取数在 panfrost 的读回里。 */
      case D3D10DDI_QUERY_STREAMOUTPUTSTATS:
      case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM0:
      case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM1:
      case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM2:
      case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM3:
         {
            D3D10_DDI_QUERY_DATA_SO_STATISTICS *pResult =
              (D3D10_DDI_QUERY_DATA_SO_STATISTICS *)pData;
            pResult->NumPrimitivesWritten = result.so_statistics.num_primitives_written;
            pResult->PrimitivesStorageNeeded = result.so_statistics.primitives_storage_needed;
         }
         break;
      default:
         assert(0);
         break;
      }
   }

   /*
    * Keep track of the last finished query, as wgfasync checks that queries
    * are completed in order.
    */
   if ((pQuery->SeqNo - pDevice->LastFinishedQuerySeqNo) > 0) {
      pDevice->LastFinishedQuerySeqNo = pQuery->SeqNo;
   }
   pQuery->GetDataCount = 0x80000000;
}


/*
 * ----------------------------------------------------------------------
 *
 * SetPredication --
 *
 *    The SetPredication function specifies whether rendering and
 *    resource-manipulation commands that follow are actually performed.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetPredication(D3D10DDI_HDEVICE hDevice,  // IN
               D3D10DDI_HQUERY hQuery,    // IN
               BOOL PredicateValue)       // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   Query *pQuery = CastQuery(hQuery);
   struct pipe_query *state = CastPipeQuery(hQuery);
   enum pipe_render_cond_flag wait;

   wait = (pQuery && pQuery->Flags & D3D10DDI_QUERY_MISCFLAG_PREDICATEHINT) ?
             PIPE_RENDER_COND_NO_WAIT : PIPE_RENDER_COND_WAIT;

   /* PredicateValue 直接当 gallium 的 condition。两边定义一致：
    * "查询的布尔结果等于它就不执行"（* docs/gallium/context.rst 的 Conditional Rendering），D3D 的 PredicateValue
    * = FALSE 就是"查询非 0 才画"，无需取反 */
   pipe->render_condition(pipe, state, PredicateValue, wait);

   pDevice->pPredicate = pQuery;
   pDevice->PredicateValue = PredicateValue;
}


/*
 * ----------------------------------------------------------------------
 *
 * CheckPredicate --
 *
 *    Check predicate value and whether to draw or not.
 *
 * ----------------------------------------------------------------------
 */

/* 谓词为假时跳过的操作，功能规范 20.2 节列全了（"a comprehensive list of
 * operations that honor predication"）：Draw*、Dispatch*、
 * ClearRenderTargetView、ClearDepthStencilView、ClearUnorderedAccessView、
 * CopySubresourceRegion、CopyResource、CopyStructureCount、
 * UpdateSubresourceUP、GenMips、ResolveSubresource；其余操作（状态设置、
 * Present、Map、建对象）不受谓词控制。
 * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:17834-17846]
 * 分两处拦：
 *   - 绘制与渲染目标、深度模板的清除走 gallium 的 render_condition：panfrost
 *     在 draw_vbo 与 clear 入口直接查；clear_render_target /
 *     clear_depth_stencil 只在 render_condition_enabled 为真时查，前端
 *     OutputMerger.cpp 的两个清除入口传 true。
 *   - 其余操作在各自入口调本函数：Resource.cpp 的 ResourceCopy、
 *     ResourceCopyRegion、ResourceResolveSubResource、
 *     ResourceUpdateSubResourceUP，Shader.cpp 的 GenMips，Compute.cpp 的
 *     Dispatch 与 DispatchIndirect，Uav.cpp 的两个 ClearUnorderedAccessView
 *     入口与 CopyStructureCount。 */

BOOL
CheckPredicate(Device *pDevice)
{
   Query *pQuery = pDevice->pPredicate;
   if (!pQuery) {
      return true;
   }

   /* 按流的溢出谓词也能进 SetPredication（D3D11 允许
    * 谓词查询的类型：遮挡与流输出溢出，含按流取值），取数与聚合谓词同路。 */
   assert(pQuery->Type == D3D10DDI_QUERY_OCCLUSIONPREDICATE ||
          pQuery->Type == D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE ||
          (pQuery->Type >= D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM0 &&
           pQuery->Type <= D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM3));

   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_query *query = pQuery->handle;
   /* 查询没建出来（资源分配失败）时没有谓词数据可用，仍然执行。
    * 缺查询只会安静地全画。 */
   if (!query) {
      static unsigned no_query_cnt;
      if (d3d10umd_log_slot(&no_query_cnt)) {
         DebugPrintf("CheckPredicate: predicate type %u has no pipe query, "
                     "call executed (#%u)\n",
                     (unsigned)pQuery->Type, no_query_cnt);
      }
      return true;
   }

   union pipe_query_result result;
   memset(&result, 0, sizeof result);

   bool ret;
   ret = pipe->get_query_result(pipe, query, true, &result);
   assert(ret == true);
   if (!ret) {
      return true;
   }

   /* D3D：查询数据等于 PredicateValue 就不执行（PredicateValue 为 FALSE 时，
    * 查询非 0 才画）。与 gallium render_condition 的 condition 同义 */
   if (!!result.b == !!pDevice->PredicateValue) {
      /* "谓词为假时哪些调用被跳过"靠这一行；谓词每帧可跳很多
       * 次，走采样口限频（前 3 次全打，之后详细开关每 60 次、缺省每 1024 次一行） */
      static unsigned log_cnt;
      if (d3d10umd_log_slot(&log_cnt)) {
         DebugPrintf("CheckPredicate: query data %d equals PredicateValue %d, "
                     "call skipped (predicate type %u #%u)\n",
                     result.b ? 1 : 0, pDevice->PredicateValue ? 1 : 0,
                     (unsigned)pQuery->Type, log_cnt);
      }
      return false;
   }

   return true;
}


/*
 * ----------------------------------------------------------------------
 *
 * CheckCounterInfo --
 *
 *    The CheckCounterInfo function determines global information that
 *    is related to manipulating counters.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CheckCounterInfo(D3D10DDI_HDEVICE hDevice,                  // IN
                 __out D3D10DDI_COUNTER_INFO *pCounterInfo) // OUT
{
   /* 入口日志限频（LOG_ENTRYPOINT 无条件打）。 */
   LOG_ENTRYPOINT_RATELIMITED();

   pCounterInfo->LastDeviceDependentCounter = (D3D10DDI_QUERY)0;
   pCounterInfo->NumSimultaneousCounters = 0;
   pCounterInfo->NumDetectableParallelUnits = 0;
}


/*
 * ----------------------------------------------------------------------
 *
 * CheckCounter --
 *
 *    The CheckCounter function retrieves information that
 *    describes a counter.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CheckCounter(
   D3D10DDI_HDEVICE hDevice,                                                                // IN
   D3D10DDI_QUERY Query,                                                                    // IN
   __out D3D10DDI_COUNTER_TYPE *pCounterType,                                               // OUT
   __out UINT *pActiveCounters,                                                             // OUT
   __out_ecount_part_z_opt (*pNameLength, *pNameLength) LPSTR pName,                        // OUT
   __inout_opt UINT *pNameLength,                                                           // OUT
   __out_ecount_part_z_opt (*pUnitsLength, *pUnitsLength) LPSTR pUnits,                     // OUT
   __inout_opt UINT *pUnitsLength,                                                          // OUT
   __out_ecount_part_z_opt (*pDescriptionLength, *pDescriptionLength) LPSTR pDescription,   // OUT
   __inout_opt UINT* pDescriptionLength)                                                    // OUT
{
   LOG_ENTRYPOINT();

   SetError(hDevice, DXGI_DDI_ERR_UNSUPPORTED);
}
