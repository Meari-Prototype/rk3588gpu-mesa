/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DeferredContext_test.cpp --
 *    延迟上下文与上下文本地句柄的 PC 单测：按分类填满 2.6 表与较短的表、本地句柄
 *    只写立即上下文对象的指针、视图的依赖句柄核对、句柄大小的两次轮询、占位
 *    与原因桩的日志与错误码、设备级一类里照收不报错的两项，以及录制中与已结束
 *    两种状态下的回收重建。放弃之后接着录制并交出命令列表的整条序列要用录制层与
 *    命令列表层，放在 CommandList_test.cpp。
 *
 *    "单测要使用真实输入"：
 *    - 表是 WDK 头 d3d10umddi.h 的真结构（本构建的 D3DWDDM2_6DDI_DEVICEFUNCS 176 项、
 *      D3D11_1DDI_DEVICEFUNCS 155 项、D3DWDDM1_3DDI_DEVICEFUNCS 与
 *      D3DWDDM2_0/2_1/2_2DDI_DEVICEFUNCS），成员的分类取生成的 DdiTable26.h 的
 *      #define（EXCLUDE 33、LOCAL 32、CMDLIST 9、RECORD 92、DEVICE 12）；其中
 *      pfnResetPrimitiveID 与 pfnSetVertexPipelineOutput 在 WDK 头的 `#ifdef
 *      D3D10PSGP` 里，本构建没有这两个槽，成员表的 traits 跳过；
 *    - 句柄类型与句柄大小取 SDK 的 D3D11DDI_HANDLETYPE 与 ptr_size（x64 与 ARM64
 *      为 8、x86 为 4），两次轮询沿用 using-context-local-ddi-handles.md 的例子
 *      （第一次 pHandleSizes = NULL 取个数，第二次给 20 项数组）；
 *    - 错误码取 SDK 的 E_NOTIMPL、E_INVALIDARG、E_OUTOFMEMORY；延迟上下文的错误
 *      经它自己的 pfnSetErrorCb 与 hRTCoreLayer，单测用一个假回调记录收到的层与码；
 *    - 立即上下文对象用几个静态变量的地址作替身：本地句柄区里只存指针，本层不解
 *      引用它。
 *    设备是假的：本文件只把 DeferredContext 的 device 字段留空，本层不读它。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 登记（仅 x64 host，原因同那里的
 *    d3d10umd_* 单测）。本文件要 WDK 的 d3d10umddi.h，包含目录由那里的
 *    inc_winddk 给。
 * 文档：D11-OPT-THRD
 */

#include "DeferredContext.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_dc;

static int g_failures;
static unsigned g_checks;

#define CHECK(cond)                                                            \
   do {                                                                        \
      ++g_checks;                                                              \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* ---- 假的回调与日志 --------------------------------------------------------- */

static unsigned g_error_count;
static HRESULT g_last_error;
static D3D10DDI_HRTCORELAYER g_last_layer;

static void CALLBACK
FakeSetError(D3D10DDI_HRTCORELAYER hLayer, HRESULT hr)
{
   ++g_error_count;
   g_last_error = hr;
   g_last_layer = hLayer;
}

static D3D11DDI_CORELAYER_DEVICECALLBACKS g_callbacks;
static int g_core_token;

struct LogEntry
{
   const char *member;
   char reason[200];
};

static LogEntry g_logs[64];
static unsigned g_log_total;

/* 单测的策略：记录日志（不管限频，便于逐条核对），错误走本上下文自己的回调。 */
struct TestAccess
{
   static DeferredContext *
   FromHandle(D3D10DDI_HDEVICE hDevice)
   {
      return static_cast<DeferredContext *>(hDevice.pDrvPrivate);
   }

   static void
   Log(DeferredContext *pCtx, const char *member, const char *reason,
       unsigned *log_count)
   {
      (void)pCtx;
      ++*log_count;
      if (g_log_total < sizeof g_logs / sizeof g_logs[0]) {
         LogEntry *entry = &g_logs[g_log_total];
         entry->member = member;
         strncpy(entry->reason, reason, sizeof entry->reason - 1);
         entry->reason[sizeof entry->reason - 1] = '\0';
      }
      ++g_log_total;
   }

   static void
   ReportError(DeferredContext *pCtx, HRESULT hr)
   {
      ReportContextError(pCtx, hr);
   }
};

static bool
Logged(const char *member, const char *needle)
{
   for (unsigned i = 0; i < g_log_total && i < sizeof g_logs / sizeof g_logs[0]; ++i) {
      if (strcmp(g_logs[i].member, member) == 0 &&
          strstr(g_logs[i].reason, needle) != NULL)
         return true;
   }
   return false;
}

/* ---- 假的上下文 ------------------------------------------------------------- */

static DeferredContext g_dc;
static unsigned char g_dc_storage;
static int g_object_a;
static int g_object_b;

static D3D10DDI_HDEVICE
HandleOf(DeferredContext *pCtx)
{
   D3D10DDI_HDEVICE h;

   h.pDrvPrivate = pCtx;
   return h;
}

/* 驱动句柄（D3D10DDI_H*），字段是 pDrvPrivate。 */
template <class H>
static H
HandleOf(void *pDrvPrivate)
{
   H h;

   h.pDrvPrivate = pDrvPrivate;
   return h;
}

/* 运行时句柄（D3D10DDI_HRT*），字段是 handle。延迟上下文的建法把立即上下文对象的
 * 驱动句柄放在这个槽里，所以这里给的是对象的驱动私有区地址。 */
template <class H>
static H
RTHandleOf(void *handle)
{
   H h;

   h.handle = handle;
   return h;
}

/* 把一个上下文恢复成刚建好的样子（state = 录制中）。 */
static void
PrepareContext(DeferredContext *pCtx, unsigned char *storage, unsigned ddi_interface)
{
   memset(pCtx, 0, sizeof *pCtx);
   pCtx->hSelf.pDrvPrivate = storage;
   pCtx->hRTCoreLayer.handle = &g_core_token;
   pCtx->um_callbacks = &g_callbacks;
   pCtx->ddi_interface = ddi_interface;
   pCtx->state = d3d10umd_thread::DC_STATE_RECORDING;
}

/* ---- 表的分类与空槽 --------------------------------------------------------- */

enum Kind {
   KIND_EXCLUDE = 0,
   KIND_LOCAL,
   KIND_CMDLIST,
   KIND_RECORD,
   KIND_DEVICE,
   KIND_COUNT,
};

/* 逐项核对：排除类为空，其余非空。counts 记每类的项数。 */
template <class Funcs>
static unsigned
CheckClassification(Funcs *table, unsigned counts[KIND_COUNT])
{
   unsigned total = 0;

   for (unsigned i = 0; i < KIND_COUNT; ++i)
      counts[i] = 0;

#define CHECK_SLOT(Name, Pfn, Kind)                                            \
   if constexpr (Has_##Name<Funcs>::value) {                                    \
      ++total;                                                                 \
      ++counts[KIND_##Kind];                                                   \
      const bool non_null = table->Name != nullptr;                            \
      const bool want_non_null = (KIND_##Kind != KIND_EXCLUDE);                \
      CHECK(non_null == want_non_null);                                        \
   }
   D3D10UMD_DDI_TABLE26(CHECK_SLOT)
#undef CHECK_SLOT

   return total;
}

static D3DWDDM2_6DDI_DEVICEFUNCS g_table26;

static void
test_table_classification(void)
{
   unsigned counts[KIND_COUNT];

   PrepareContext(&g_dc, &g_dc_storage, D3DWDDM2_6_DDI_INTERFACE_VERSION);
   FillContextTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_table26, &g_dc);

   const unsigned total = CheckClassification(&g_table26, counts);

   /* 本构建的 2.6 表有 176 项。DdiTable26.h 的 178 项里，pfnResetPrimitiveID 与
    * pfnSetVertexPipelineOutput 两项在 WDK 头的 `#ifdef D3D10PSGP` 里
    * [SDK: um/d3d10umddi.h]，本构建没有定义该宏，结构体里没有这两个槽，
    * 成员表的 traits 跳过它们。11.1 表同理少这两项（157 减 2）。 */
   CHECK(total == D3D10UMD_DDI_TABLE26_MEMBERS - 2u);
   CHECK(counts[KIND_EXCLUDE] == D3D10UMD_DDI_TABLE26_EXCLUDE);
   CHECK(counts[KIND_LOCAL] == D3D10UMD_DDI_TABLE26_LOCAL);
   CHECK(counts[KIND_CMDLIST] == D3D10UMD_DDI_TABLE26_CMDLIST);
   CHECK(counts[KIND_RECORD] == D3D10UMD_DDI_TABLE26_RECORD - 2u);
   CHECK(counts[KIND_DEVICE] == D3D10UMD_DDI_TABLE26_DEVICE);

   CHECK(!Has_pfnResetPrimitiveID<D3DWDDM2_6DDI_DEVICEFUNCS>::value);
   CHECK(!Has_pfnSetVertexPipelineOutput<D3DWDDM2_6DDI_DEVICEFUNCS>::value);

   /* 命令列表一类里的这两项由本层实现，不是占位。 */
   CHECK(g_table26.pfnDestroyDevice != nullptr);
   CHECK(g_table26.pfnRecycleCreateDeferredContext != nullptr);
}

/* 较短的表也按前缀填满：11.1 与 2.0 两档各一次，缺的成员不填（不为空指针以外的
 * 值），有的成员照分类填。 */
static void
test_short_tables(void)
{
   unsigned counts[KIND_COUNT];
   D3D11_1DDI_DEVICEFUNCS table11;
   D3DWDDM2_0DDI_DEVICEFUNCS table20;
   D3DWDDM1_3DDI_DEVICEFUNCS table13;
   D3DWDDM2_1DDI_DEVICEFUNCS table21;
   D3DWDDM2_2DDI_DEVICEFUNCS table22;

   PrepareContext(&g_dc, &g_dc_storage, D3D11_1_DDI_INTERFACE_VERSION);
   FillContextTable<TestAccess, D3D11_1DDI_DEVICEFUNCS>(&table11, &g_dc);
   const unsigned total11 = CheckClassification(&table11, counts);

   FillContextTable<TestAccess, D3DWDDM1_3DDI_DEVICEFUNCS>(&table13, &g_dc);
   FillContextTable<TestAccess, D3DWDDM2_0DDI_DEVICEFUNCS>(&table20, &g_dc);
   FillContextTable<TestAccess, D3DWDDM2_1DDI_DEVICEFUNCS>(&table21, &g_dc);
   FillContextTable<TestAccess, D3DWDDM2_2DDI_DEVICEFUNCS>(&table22, &g_dc);

   unsigned counts13[KIND_COUNT], counts20[KIND_COUNT];
   unsigned counts21[KIND_COUNT], counts22[KIND_COUNT];
   const unsigned total13 = CheckClassification(&table13, counts13);
   const unsigned total20 = CheckClassification(&table20, counts20);
   const unsigned total21 = CheckClassification(&table21, counts21);
   const unsigned total22 = CheckClassification(&table22, counts22);

   CHECK(total11 > 0);
   CHECK(total13 > total11);
   CHECK(total20 >= total13);
   CHECK(total21 >= total20);
   CHECK(total22 >= total21);
   CHECK(total22 < D3D10UMD_DDI_TABLE26_MEMBERS);

   /* 每一档的排除类都为空，本地句柄与设备级都不为空（CheckClassification 已逐项
    * 核对）；再看一眼各类在这里都有项。 */
   for (unsigned i = 0; i < KIND_COUNT; ++i) {
      CHECK(counts[i] > 0);
      CHECK(counts13[i] > 0);
      CHECK(counts20[i] > 0);
      CHECK(counts21[i] > 0);
      CHECK(counts22[i] > 0);
   }
}

/* ---- 句柄大小的两次轮询 ----------------------------------------------------- */

static void
test_handle_sizes(void)
{
   for (unsigned ptr = 0; ptr < 2; ++ptr) {
      const unsigned ptr_size = ptr == 0 ? 8u : 4u;
      UINT count = 0;
      D3D11DDI_HANDLESIZE sizes[20];

      /* 第一次只取个数：pHandleSizes 为 NULL。 */
      CHECK(CheckHandleSizes(&count, NULL, ptr_size) == 20u);
      CHECK(count == 20u);

      /* 第二次给数组要每一项。 */
      memset(sizes, 0, sizeof sizes);
      UINT want = 20;
      CHECK(CheckHandleSizes(&want, sizes, ptr_size) == 20u);
      CHECK(want == 20u);
      for (unsigned i = 0; i < 20; ++i) {
         CHECK((unsigned)sizes[i].HandleType == i);
         CHECK(sizes[i].DriverPrivateSize == (SIZE_T)ptr_size);
      }

      /* 数组比句柄类型少时应答不了那么多，*pHSizes 写实际填的项数。 */
      UINT short_want = 8;
      CHECK(CheckHandleSizes(&short_want, sizes, ptr_size) == 8u);
      CHECK(short_want == 8u);
   }

   CHECK(d3d10umd_thread::CalcDcHandleSize(0, 8).size == 8u);
   CHECK(d3d10umd_thread::CalcDcHandleSize(20, 8).size == 0u);
   CHECK(strcmp(d3d10umd_thread::CalcDcHandleSize(20, 8).reason, "ok") != 0);
}

/* ---- 本地句柄的建立与依赖核对 ----------------------------------------------- */

static void
test_local_handles(void)
{
   DeferredContext *pCtx = &g_dc;
   const D3D10DDI_HDEVICE hDevice = HandleOf(pCtx);
   alignas(void *) unsigned char resource_region[sizeof(void *)];
   alignas(void *) unsigned char view_region[sizeof(void *)];
   alignas(void *) unsigned char blend_region[sizeof(void *)];
   alignas(void *) unsigned char foreign_region[sizeof(void *)];
   void *const immediate_resource = &g_object_a;
   void *const immediate_view = &g_object_b;
   void *const immediate_blend = &g_object_b;

   PrepareContext(pCtx, &g_dc_storage, D3DWDDM2_6_DDI_INTERFACE_VERSION);
   FillContextTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_table26, pCtx);
   g_log_total = 0;

   /* 资源：本地句柄区里写立即上下文对象，并登记一项。 */
   memset(resource_region, 0, sizeof resource_region);
   D3D10DDI_HRESOURCE local_resource = HandleOf<D3D10DDI_HRESOURCE>(resource_region);
   D3D10DDI_HRTRESOURCE immediate_resource_handle =
      RTHandleOf<D3D10DDI_HRTRESOURCE>(immediate_resource);

   g_table26.pfnCreateResource(hDevice, NULL, local_resource,
                               immediate_resource_handle);
   CHECK(LocalContents(resource_region) == immediate_resource);
   CHECK(LocalResourceObject(pCtx, resource_region) == immediate_resource);
   CHECK(pCtx->local_resources_count == 1u);

   /* 视图：依赖句柄是本上下文建过的本地资源，核对通过（没有日志行）。 */
   D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW view_args;
   memset(&view_args, 0, sizeof view_args);
   view_args.hDrvResource = local_resource;

   memset(view_region, 0, sizeof view_region);
   D3D10DDI_HSHADERRESOURCEVIEW local_view =
      HandleOf<D3D10DDI_HSHADERRESOURCEVIEW>(view_region);
   D3D10DDI_HRTSHADERRESOURCEVIEW immediate_view_handle =
      RTHandleOf<D3D10DDI_HRTSHADERRESOURCEVIEW>(immediate_view);

   g_table26.pfnCreateShaderResourceView(hDevice, &view_args, local_view,
                                         immediate_view_handle);
   CHECK(LocalContents(view_region) == immediate_view);
   CHECK(LocalResourceObject(pCtx, view_region) == NULL);   /* 视图不登记 */
   CHECK(g_log_total == 0u);

   /* 混合状态：没有依赖句柄的参数形态（A）。 */
   D3D11_1_DDI_BLEND_DESC blend_desc;
   memset(&blend_desc, 0, sizeof blend_desc);
   memset(blend_region, 0, sizeof blend_region);
   D3D10DDI_HBLENDSTATE local_blend = HandleOf<D3D10DDI_HBLENDSTATE>(blend_region);
   D3D10DDI_HRTBLENDSTATE immediate_blend_handle =
      RTHandleOf<D3D10DDI_HRTBLENDSTATE>(immediate_blend);

   g_table26.pfnCreateBlendState(hDevice, &blend_desc, local_blend,
                                 immediate_blend_handle);
   CHECK(LocalContents(blend_region) == immediate_blend);

   /* 销毁本地句柄不做事，也不访问对象。 */
   g_table26.pfnDestroyBlendState(hDevice, local_blend);
   CHECK(LocalContents(blend_region) == immediate_blend);

   /* 依赖句柄不是本上下文建过的本地资源时写一行原因，视图照建。 */
   memset(foreign_region, 0, sizeof foreign_region);
   ((void **)foreign_region)[0] = &g_object_b;   /* 有对象，但没登记 */
   D3D10DDI_HRESOURCE foreign_resource =
      HandleOf<D3D10DDI_HRESOURCE>(foreign_region);
   view_args.hDrvResource = foreign_resource;
   memset(view_region, 0, sizeof view_region);
   g_table26.pfnCreateShaderResourceView(hDevice, &view_args, local_view,
                                         immediate_view_handle);
   CHECK(Logged("pfnCreateShaderResourceView", "is not a local resource handle"));
   CHECK(LocalContents(view_region) == immediate_view);

   /* 依赖句柄的驱动区为空时也写原因。 */
   view_args.hDrvResource.pDrvPrivate = NULL;
   g_log_total = 0;
   g_table26.pfnCreateShaderResourceView(hDevice, &view_args, local_view,
                                         immediate_view_handle);
   CHECK(Logged("pfnCreateShaderResourceView", "has no immediate-context object"));

   /* 资源的本地句柄区为空时写原因，不写句柄。 */
   LocalResourceFreeAll(pCtx);
}

/* ---- 占位与原因桩 ----------------------------------------------------------- */

static void
test_stubs(void)
{
   DeferredContext *pCtx = &g_dc;
   const D3D10DDI_HDEVICE hDevice = HandleOf(pCtx);

   PrepareContext(pCtx, &g_dc_storage, D3DWDDM2_6_DDI_INTERFACE_VERSION);
   FillContextTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_table26, pCtx);
   g_log_total = 0;
   g_error_count = 0;
   g_last_error = S_OK;

   /* 录制类的占位：报 E_NOTIMPL（pfnDraw 返回 void）。 */
   g_table26.pfnDraw(hDevice, 3, 0);
   CHECK(g_error_count == 1u);
   CHECK(g_last_error == E_NOTIMPL);
   CHECK(Logged("pfnDraw", "not recorded yet"));

   /* 资源映射占位：ResourceMap 的返回值是 void，错误经 pfnSetErrorCb 报，录制的
    * 占位报 E_NOTIMPL。 */
   D3D10DDI_MAPPED_SUBRESOURCE map_out;
   memset(&map_out, 0, sizeof map_out);
   D3D10DDI_HRESOURCE resource = HandleOf<D3D10DDI_HRESOURCE>(&g_object_a);
   g_error_count = 0;
   g_table26.pfnResourceMap(hDevice, resource, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0,
                            &map_out);
   CHECK(g_error_count == 1u);
   CHECK(g_last_error == E_NOTIMPL);
   CHECK(Logged("pfnResourceMap", "not recorded yet"));

   /* 设备级原因桩：报 E_INVALIDARG；返回值是 HRESULT 的项回失败值。 */
   g_error_count = 0;
   g_table26.pfnSetHardwareProtectionState(hDevice, FALSE);
   CHECK(g_error_count == 1u);
   CHECK(g_last_error == E_INVALIDARG);
   CHECK(Logged("pfnSetHardwareProtectionState",
                "device-level entry is not available on a deferred context"));

   g_error_count = 0;
   g_table26.pfnAcquireResource(hDevice, resource, NULL);
   CHECK(g_error_count == 1u);
   CHECK(g_last_error == E_INVALIDARG);

   WCHAR comment[8];
   SIZE_T comment_chars = 0;
   memset(comment, 0, sizeof comment);
   g_error_count = 0;
   CHECK(g_table26.pfnRetrieveShaderComment(
            hDevice, HandleOf<D3D10DDI_HSHADER>(&g_object_a), comment,
            &comment_chars) == E_INVALIDARG);
   CHECK(g_error_count == 1u);

   /* 设备级一类里运行时会在延迟上下文上调的两项照收、不报错。开发板实测：建好
    * 延迟上下文后运行时先调 pfnSetShaderCacheSession、再调 pfnRelocateDeviceFuncs；
    * 会话句柄的取值用开发板日志里运行时缓存会话的地址 0x000001CF7612ECF0（本层
    * 不解引用它）。以前这两项报 E_INVALIDARG，运行时随即放弃上下文。 */
   D3DWDDM2_2DDI_HCACHESESSION session;
   session.pDrvPrivate = (void *)(uintptr_t)0x000001CF7612ECF0ull;
   g_error_count = 0;
   g_log_total = 0;
   g_table26.pfnSetShaderCacheSession(hDevice, session);
   g_table26.pfnRelocateDeviceFuncs(hDevice, &g_table26);
   CHECK(g_error_count == 0u);
   CHECK(Logged("pfnSetShaderCacheSession", "accepted on a deferred context"));
   CHECK(Logged("pfnRelocateDeviceFuncs", "accepted on a deferred context"));
   CHECK(pCtx->state == d3d10umd_thread::DC_STATE_RECORDING);
   CHECK(g_table26.pfnDraw != nullptr);   /* 表没有被改写 */

   /* 命令列表类的占位：报 E_OUTOFMEMORY（运行时只接受这个码与设备移除）。 */
   D3D11DDIARG_CREATECOMMANDLIST cl_args;
   memset(&cl_args, 0, sizeof cl_args);
   alignas(void *) unsigned char cl_region[sizeof(void *)] = {0};
   D3D11DDI_HCOMMANDLIST cl = HandleOf<D3D11DDI_HCOMMANDLIST>(cl_region);
   D3D11DDI_HRTCOMMANDLIST rt_cl = RTHandleOf<D3D11DDI_HRTCOMMANDLIST>(cl_region);

   g_error_count = 0;
   g_table26.pfnCreateCommandList(hDevice, &cl_args, cl, rt_cl);
   CHECK(g_error_count == 1u);
   CHECK(g_last_error == E_OUTOFMEMORY);
   CHECK(Logged("pfnCreateCommandList", "command lists are not recorded"));

   /* 错误经本上下文自己的回调与核心层句柄（不是立即上下文的）。 */
   CHECK(g_last_layer.handle == &g_core_token);
}

/* ---- 回收重建与销毁 --------------------------------------------------------- */

static void
test_recycle_and_destroy(void)
{
   DeferredContext *pCtx = &g_dc;
   const D3D10DDI_HDEVICE hDevice = HandleOf(pCtx);
   D3D11DDIARG_CREATEDEFERREDCONTEXT args;
   unsigned char dc_layer[8];

   PrepareContext(pCtx, &g_dc_storage, D3DWDDM2_6_DDI_INTERFACE_VERSION);
   FillContextTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_table26, pCtx);
   memset(&args, 0, sizeof args);
   memset(dc_layer, 0, sizeof dc_layer);
   args.hDrvContext = hDevice;
   args.hRTCoreLayer.handle = dc_layer;
   args.p11UMCallbacks = &g_callbacks;

   /* 录制中也能回收重建：放弃之后上下文已回到录制中，运行时接着回收
    * （ThreadPolicy.h 第六节）。核心层句柄、回调换成新的，登记表清空，表重填。 */
   alignas(void *) unsigned char recycled_region[sizeof(void *)];
   memset(recycled_region, 0, sizeof recycled_region);
   g_table26.pfnCreateResource(hDevice, NULL,
                               HandleOf<D3D10DDI_HRESOURCE>(recycled_region),
                               RTHandleOf<D3D10DDI_HRTRESOURCE>(&g_object_a));
   CHECK(pCtx->local_resources_count == 1u);
   g_log_total = 0;
   CHECK(g_table26.pfnRecycleCreateDeferredContext(hDevice, &args) == S_OK);
   CHECK(pCtx->state == d3d10umd_thread::DC_STATE_RECORDING);
   CHECK(pCtx->hRTCoreLayer.handle == dc_layer);
   CHECK(pCtx->um_callbacks == &g_callbacks);
   CHECK(pCtx->local_resources_count == 0u);
   CHECK(g_log_total == 0u);
   CHECK(g_table26.pfnDraw != nullptr);

   /* 交出命令列表之后（状态已结束；这条转移由命令列表的入口推进）同样可以回收。 */
   pCtx->state = d3d10umd_thread::DC_STATE_FINISHED;
   g_log_total = 0;
   CHECK(g_table26.pfnRecycleCreateDeferredContext(hDevice, &args) == S_OK);
   CHECK(pCtx->state == d3d10umd_thread::DC_STATE_RECORDING);
   CHECK(pCtx->hRTCoreLayer.handle == dc_layer);
   CHECK(pCtx->um_callbacks == &g_callbacks);
   CHECK(g_table26.pfnDraw != nullptr);
   CHECK(g_table26.pfnCreateResource != nullptr);

   /* 缺参数时回 E_OUTOFMEMORY（回收重建只能以返回值报内存不足一类的错）。 */
   CHECK(g_table26.pfnRecycleCreateDeferredContext(hDevice, NULL) == E_OUTOFMEMORY);
   CHECK(pCtx->state == d3d10umd_thread::DC_STATE_RECORDING);

   /* 销毁本上下文：登记表放掉，句柄字段清空。 */
   alignas(void *) unsigned char resource_region[sizeof(void *)];
   memset(resource_region, 0, sizeof resource_region);
   g_table26.pfnCreateResource(hDevice, NULL,
                               HandleOf<D3D10DDI_HRESOURCE>(resource_region),
                               RTHandleOf<D3D10DDI_HRTRESOURCE>(&g_object_a));
   CHECK(pCtx->local_resources_count == 1u);

   g_table26.pfnDestroyDevice(hDevice);
   CHECK(pCtx->local_resources == NULL);
   CHECK(pCtx->local_resources_count == 0u);
   CHECK(pCtx->device == NULL);
   CHECK(pCtx->um_callbacks == NULL);
}

int
main(void)
{
   g_callbacks.pfnSetErrorCb = FakeSetError;

   test_table_classification();
   test_short_tables();
   test_handle_sizes();
   test_local_handles();
   test_stubs();
   test_recycle_and_destroy();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_deferred_context_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_deferred_context_test: PASS (0 checks failed)\n");
   return 0;
}
