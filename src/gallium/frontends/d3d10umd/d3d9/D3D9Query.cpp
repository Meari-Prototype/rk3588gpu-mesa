/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Meari
 */
/*
 * D3D9Query.cpp --
 *    D3D9 查询 DDI 的四个入口。机制照 D3D10/11 前端的查询模块（d3d10umd/Query.cpp，
 *    只读参照）：
 *      EVENT     IssueQuery(End) 时 flush（PIPE_FLUSH_ASYNC）拿 fence；
 *                GetQueryData 用 0 超时轮询 fence，按完成与否返回 S_OK/S_FALSE，
 *                不阻塞。
 *      OCCLUSION PIPE_QUERY_OCCLUSION_COUNTER 的硬件计数，Begin/End 围出
 *                统计段。
 *      TIMESTAMP 时间戳：End 后读 GPU 计数（panfrost 换算成纳秒）。
 *      TIMESTAMPDISJOINT / TIMESTAMPFREQ
 *                复用 PIPE_QUERY_TIMESTAMP_DISJOINT：前者回不连续位
 *                （panfrost 无跳变检测来源，恒假），后者回每秒 10 亿：
 *                TIMESTAMP 的结果按 gallium 的规定是纳秒，频率按同一单位回
 *                （D3D9Query.h 的 TIMESTAMP_TICKS_PER_SECOND）。
 *    类型翻译与结果布局的判定在纯判定头 D3D9Query.h（单测逐值核对）；其余
 *    SDK 类型返回 E_NOTIMPL，原因按 
 *    次（D3D9WarnOncef）。
 *
 *    D3D9 的 DDI 取结果不带 flush 标志（D3DDDIARG_GETQUERYDATA 只有句柄与
 *    指针）：API 层的 D3DGETDATA_FLUSH 由运行时处理（先冲命令缓冲再进来），
 *    驱动侧只轮询不提交。
 * 文档：D9-RES-QRY
 */
#include "D3D9Private.h"

#include <stddef.h>

/* 纯判定头的取值与真头对齐：D3DDI 查询类型 [SDK: um/d3dumddi.h 的 D3DDDIQUERYTYPE]；
 * issue 标志是位域成员，取值没法进常量表达式，对照 SDK 注释人工核
 * （BEGIN=bit0=0x1、END=bit1=0x2，D3D9Query.h 已写死）。 */
static_assert(d3d10umd_d9query::QUERY_VCACHE == D3DDDIQUERYTYPE_VCACHE,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_RESOURCEMANAGER ==
                 D3DDDIQUERYTYPE_RESOURCEMANAGER,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_VERTEXSTATS == D3DDDIQUERYTYPE_VERTEXSTATS,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_DDISTATS == D3DDDIQUERYTYPE_DDISTATS,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_EVENT == D3DDDIQUERYTYPE_EVENT,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_OCCLUSION == D3DDDIQUERYTYPE_OCCLUSION,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_TIMESTAMP == D3DDDIQUERYTYPE_TIMESTAMP,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_TIMESTAMPDISJOINT ==
                 D3DDDIQUERYTYPE_TIMESTAMPDISJOINT,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_TIMESTAMPFREQ ==
                 D3DDDIQUERYTYPE_TIMESTAMPFREQ,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_PIPELINETIMINGS ==
                 D3DDDIQUERYTYPE_PIPELINETIMINGS,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_INTERFACETIMINGS ==
                 D3DDDIQUERYTYPE_INTERFACETIMINGS,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_VERTEXTIMINGS ==
                 D3DDDIQUERYTYPE_VERTEXTIMINGS,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_PIXELTIMINGS == D3DDDIQUERYTYPE_PIXELTIMINGS,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_BANDWIDTHTIMINGS ==
                 D3DDDIQUERYTYPE_BANDWIDTHTIMINGS,
              "query type drift");
static_assert(d3d10umd_d9query::QUERY_CACHEUTILIZATION ==
                 D3DDDIQUERYTYPE_CACHEUTILIZATION,
              "query type drift");
/* PIPE_QUERY_* 在 gallium 头里是枚举值，直接对齐（D3D9Query.h 的写死值）。 */
static_assert(d3d10umd_d9query::PIPE_QUERY_OCCLUSION_COUNTER ==
                 (unsigned)PIPE_QUERY_OCCLUSION_COUNTER,
              "pipe query drift");
static_assert(d3d10umd_d9query::PIPE_QUERY_TIMESTAMP == (unsigned)PIPE_QUERY_TIMESTAMP,
              "pipe query drift");
static_assert(d3d10umd_d9query::PIPE_QUERY_TIMESTAMP_DISJOINT ==
                 (unsigned)PIPE_QUERY_TIMESTAMP_DISJOINT,
              "pipe query drift");
static_assert(d3d10umd_d9query::PIPE_QUERY_GPU_FINISHED ==
                 (unsigned)PIPE_QUERY_GPU_FINISHED,
              "pipe query drift");
static_assert(d3d10umd_d9query::PIPE_QUERY_TYPES == (unsigned)PIPE_QUERY_TYPES,
              "pipe query drift");
/* 运行时的结果布局按 D3D9 的 BOOL/DWORD/UINT 收（D3D9Query.h 的口径）。 */
static_assert(sizeof(BOOL) == 4 && sizeof(DWORD) == 4, "result layout drift");

static const char *
D3D9QueryTypeName(unsigned type)
{
   switch (type) {
   case d3d10umd_d9query::QUERY_VCACHE:
      return "VCACHE";
   case d3d10umd_d9query::QUERY_RESOURCEMANAGER:
      return "RESOURCEMANAGER";
   case d3d10umd_d9query::QUERY_VERTEXSTATS:
      return "VERTEXSTATS";
   case d3d10umd_d9query::QUERY_DDISTATS:
      return "DDISTATS";
   case d3d10umd_d9query::QUERY_EVENT:
      return "EVENT";
   case d3d10umd_d9query::QUERY_OCCLUSION:
      return "OCCLUSION";
   case d3d10umd_d9query::QUERY_TIMESTAMP:
      return "TIMESTAMP";
   case d3d10umd_d9query::QUERY_TIMESTAMPDISJOINT:
      return "TIMESTAMPDISJOINT";
   case d3d10umd_d9query::QUERY_TIMESTAMPFREQ:
      return "TIMESTAMPFREQ";
   case d3d10umd_d9query::QUERY_PIPELINETIMINGS:
      return "PIPELINETIMINGS";
   case d3d10umd_d9query::QUERY_INTERFACETIMINGS:
      return "INTERFACETIMINGS";
   case d3d10umd_d9query::QUERY_VERTEXTIMINGS:
      return "VERTEXTIMINGS";
   case d3d10umd_d9query::QUERY_PIXELTIMINGS:
      return "PIXELTIMINGS";
   case d3d10umd_d9query::QUERY_BANDWIDTHTIMINGS:
      return "BANDWIDTHTIMINGS";
   case d3d10umd_d9query::QUERY_CACHEUTILIZATION:
      return "CACHEUTILIZATION";
   default:
      return "UNKNOWN";
   }
}

/* D3D9CreateObject 的 payload 放在 D3D9Object::data（柔性数组）。data 起点跟
 * 在 8 字节成员 size 之后，指针成员不会落进非对齐地址；对齐关系在这里核。 */
static struct D3D9QueryData *
D3D9QueryDataCast(D3D9Object *query)
{
   static_assert(offsetof(D3D9Object, data) % alignof(void *) == 0,
                 "query payload misaligned");
   return (struct D3D9QueryData *)query->data;
}

/* 设备销毁前的最后几步（D3D9Lock.h 的 ExitTrace）。写法同 D3D9Resource.cpp 的
 * D3D9ExitStep：三个入口在本体外包一层，只记交回运行时的返回码，不改判定、
 * 不改已有的日志行。D3D9PresentCountFinal（D3D9DestroyDevice 调）把这一行写出来。
 * 程序呈现一帧就自行退出时，建、发、取查询是它那一段最后的几个入口。 */
static void
D3D9QueryExitStep(const char *entry, HRESULT hr)
{
   d3d10umd_d9lock::ExitTraceNote(&d3d10umd_d9lock::ExitTraceShared(), entry,
                                  (int32_t)hr);
}

/* 入口本体。外面包一层 D3D9CreateQuery 记最后几步。 */
static HRESULT APIENTRY
D3D9CreateQueryInner(HANDLE hDevice, D3DDDIARG_CREATEQUERY *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data)
      return E_INVALIDARG;

   /* 查询的建删、开始结束与取结果都进 pipe（取结果会交掉写查询缓冲的批次）。
    * d3d9.dll 的批处理操作码里只有 LH_BATCH_ISSUEQUERY，建删与取结果由应用
    * 线程直接调用 [推断]，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "CreateQuery");
   D3D9_STATE_GATE(device, "CreateQuery");
   unsigned pipe_type =
      d3d10umd_d9query::QueryTypeToPipe(data->QueryType);
   if (pipe_type == d3d10umd_d9query::PIPE_QUERY_TYPES) {
      /* 不支持的类型：写类型与取值，只记第一次。 */
      static volatile LONG logged;
      D3D9WarnOncef(&logged,
                    "CreateQuery unsupported query type owner=d3d9-device "
                    "type=%s value=%u -> E_NOTIMPL\n",
                    D3D9QueryTypeName(data->QueryType), data->QueryType);
      return E_NOTIMPL;
   }

   D3D9Object *query = D3D9CreateObject(D3D9_OBJECT_QUERY,
                                        sizeof(struct D3D9QueryData), NULL);
   if (!query) {
      D3D9Warnf("CreateQuery out of memory type=%s\n",
                D3D9QueryTypeName(data->QueryType));
      return E_OUTOFMEMORY;
   }
   query->query_type = data->QueryType;

   struct D3D9QueryData *qdata = D3D9QueryDataCast(query);
   /* EVENT 也建 gallium 查询：GPU_FINISHED 的 begin/end 在 panfrost 是空操
    * 作，完成判定走 fence；不建句柄的只有 payload 统一存取的好处，缺一个
    * 句柄反而让 GetQueryData 分叉。 */
   if (device->pipe) {
      qdata->handle =
         device->pipe->create_query(device->pipe, pipe_type, 0);
      if (!qdata->handle) {
         D3D9Warnf("CreateQuery pipe create failed type=%s\n",
                   D3D9QueryTypeName(data->QueryType));
         free(query);
         return E_OUTOFMEMORY;
      }
   }

   D3D9Tracef("CreateQuery type=%s handle=%p\n",
              D3D9QueryTypeName(data->QueryType), qdata->handle);
   data->hQuery = query;
   return S_OK;
}

HRESULT APIENTRY
D3D9CreateQuery(HANDLE hDevice, D3DDDIARG_CREATEQUERY *data)
{
   const HRESULT hr = D3D9CreateQueryInner(hDevice, data);

   D3D9QueryExitStep("CreateQuery", hr);
   return hr;
}

HRESULT APIENTRY
D3D9DestroyQuery(HANDLE hDevice, const HANDLE query)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Object *object = (D3D9Object *)query;
   D3D9Tracef("DestroyQuery query=%p\n", query);
   /* 同 D3D9CreateQuery。 */
   D3D9PipeLockGuard pipe_lock(device, "DestroyQuery");
   if (object && object->kind == D3D9_OBJECT_QUERY) {
      struct D3D9QueryData *qdata = D3D9QueryDataCast(object);
      if (device && device->pipe && qdata->handle)
         device->pipe->destroy_query(device->pipe, qdata->handle);
      if (device && device->screen && qdata->fence)
         device->screen->fence_reference(device->screen, &qdata->fence, NULL);
   }
   free(query);
   return S_OK;
}

/* 入口本体。外面包一层 D3D9IssueQuery 记最后几步。 */
static HRESULT APIENTRY
D3D9IssueQueryInner(HANDLE hDevice, const D3DDDIARG_ISSUEQUERY *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || !data->hQuery)
      return E_INVALIDARG;

   /* 同 D3D9CreateQuery。 */
   D3D9PipeLockGuard pipe_lock(device, "IssueQuery");
   D3D9_STATE_GATE(device, "IssueQuery");
   D3D9Object *query = (D3D9Object *)data->hQuery;
   if (query->kind != D3D9_OBJECT_QUERY)
      return E_INVALIDARG;
   struct D3D9QueryData *qdata = D3D9QueryDataCast(query);
   unsigned type = query->query_type;

   D3D9Tracef("IssueQuery type=%s flags=0x%08x\n",
              D3D9QueryTypeName(type), data->Flags.Value);

   /* Begin 只给按 SDK 标了 D3DISSUE_BEGIN 的类型（遮挡与时间戳间断）；
    * 运行时对其余类型发 Begin 属越界，收下不动。 */
   if ((data->Flags.Value & d3d10umd_d9query::ISSUE_BEGIN) &&
       d3d10umd_d9query::QueryTypeIssueBegin(type) && qdata->handle &&
       device->pipe)
      device->pipe->begin_query(device->pipe, qdata->handle);

   if (data->Flags.Value & d3d10umd_d9query::ISSUE_END) {
      if (qdata->handle && device->pipe)
         device->pipe->end_query(device->pipe, qdata->handle);
      /* EVENT 靠 fence 判完成：panfrost 对 GPU_FINISHED 是空操作，不接
       * fence 的话 GetData 恒"已完成"。PIPE_FLUSH_ASYNC 只拿 fence 不等
       * GPU（D3D10/11 前端 QueryEnd 同款）。 */
      if (type == d3d10umd_d9query::QUERY_EVENT && device->pipe &&
          device->pipe->flush) {
         struct pipe_fence_handle *fence = NULL;
         device->pipe->flush(device->pipe, &fence, PIPE_FLUSH_ASYNC);
         /* fence 的引用计数归屏管（fence_reference 是 screen 钩子）；屏总在
          * 设备上，判空只是兜住拆设备的竞争窗口。 */
         if (device->screen) {
            device->screen->fence_reference(device->screen,
                                            &qdata->fence, fence);
            device->screen->fence_reference(device->screen, &fence, NULL);
         }
      }
   }
   return S_OK;
}

HRESULT APIENTRY
D3D9IssueQuery(HANDLE hDevice, const D3DDDIARG_ISSUEQUERY *data)
{
   const HRESULT hr = D3D9IssueQueryInner(hDevice, data);

   D3D9QueryExitStep("IssueQuery", hr);
   return hr;
}

/* 入口本体。外面包一层 D3D9GetQueryData 记最后几步（S_FALSE 也照记：它不是
 * 失败，但"停在等查询完成"这一步要能看出来）。 */
static HRESULT APIENTRY
D3D9GetQueryDataInner(HANDLE hDevice, const D3DDDIARG_GETQUERYDATA *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || !data->hQuery)
      return E_INVALIDARG;

   /* 同 D3D9CreateQuery。 */
   D3D9PipeLockGuard pipe_lock(device, "GetQueryData");
   D3D9_STATE_GATE(device, "GetQueryData");
   D3D9Object *query = (D3D9Object *)data->hQuery;
   if (query->kind != D3D9_OBJECT_QUERY)
      return E_INVALIDARG;
   struct D3D9QueryData *qdata = D3D9QueryDataCast(query);
   unsigned type = query->query_type;

   bool complete;
   union pipe_query_result result;
   memset(&result, 0, sizeof(result));

   if (type == d3d10umd_d9query::QUERY_EVENT) {
      /* 0 超时的 fence_finish 是查不是等；没发过 End（无 fence）按已完成，
       * 与 D3D10/11 前端一致。 */
      complete = !qdata->fence ||
                 (device->screen &&
                  device->screen->fence_finish(device->screen, device->pipe,
                                               qdata->fence, 0));
   } else if (qdata->handle && device->pipe) {
      /* D3D9 的取结果没有 DONOTFLUSH 标志：先提交驻留的命令缓冲（只提交、
       * 不等），再只轮询不阻塞；没写完返回 S_FALSE 由应用再轮询。 */
      if (device->pipe->flush)
         device->pipe->flush(device->pipe, NULL, 0);
      complete = device->pipe->get_query_result(device->pipe, qdata->handle,
                                                false, &result);
   } else {
      /* 句柄没建出来（建查询时 pipe 缺席或分配失败）：数据永远不来，按已
       * 完成返回 0，只记第一次原因，别让应用的自旋转不停。 */
      static volatile LONG logged;
      D3D9WarnOncef(&logged,
                    "GetQueryData without pipe query owner=d3d9-device "
                    "type=%s reason=query-object-not-created\n",
                    D3D9QueryTypeName(type));
      complete = true;
   }

   D3D9Tracef("GetQueryData type=%s complete=%d\n",
              D3D9QueryTypeName(type), (int)complete);
   if (!complete)
      return S_FALSE;

   if (data->pData) {
      /* 出参的布局与取值在纯判定头（D3D9Query.h 的 WriteQueryResult）。
       * gallium 结果是联合体，按类型取有效的那个字段。panfrost 没有跳变
       * 检测来源，TIMESTAMPDISJOINT 恒回假（D3D10/11 前端同款）。 */
      d3d10umd_d9query::QueryResultSource src = {};
      if (type == d3d10umd_d9query::QUERY_TIMESTAMPDISJOINT ||
          type == d3d10umd_d9query::QUERY_TIMESTAMPFREQ)
         src.disjoint = result.timestamp_disjoint.disjoint;
      else
         src.u64 = result.u64;
      const unsigned bytes =
         d3d10umd_d9query::WriteQueryResult(type, src, data->pData);

      /* 第一次返回 TIMESTAMPFREQ 时写一行：开发板据此确认是本驱动回的频率、
       * 写了几个字节，并对照 gallium 不连续查询自报的频率（单位口径不同
       * 时两个数不等，本前端按纳秒回）。 */
      if (type == d3d10umd_d9query::QUERY_TIMESTAMPFREQ) {
         static volatile LONG logged;
         if (InterlockedCompareExchange(&logged, 1, 0) == 0)
            DebugPrintf("d3d9ddi: GetQueryData TIMESTAMPFREQ owner=d3d9-device "
                        "freq=%llu bytes=%u unit=ns pipe_frequency=%llu "
                        "pipe_disjoint=%d\n",
                        (unsigned long long)
                           d3d10umd_d9query::TIMESTAMP_TICKS_PER_SECOND,
                        bytes,
                        (unsigned long long)result.timestamp_disjoint.frequency,
                        (int)result.timestamp_disjoint.disjoint);
      }
   }
   return S_OK;
}

HRESULT APIENTRY
D3D9GetQueryData(HANDLE hDevice, const D3DDDIARG_GETQUERYDATA *data)
{
   const HRESULT hr = D3D9GetQueryDataInner(hDevice, data);

   D3D9QueryExitStep("GetQueryData", hr);
   return hr;
}
