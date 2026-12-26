/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * CommandList_test.cpp --
 *    命令列表对象、执行、嵌套与回收的 PC 单测：立即上下文上执行的调用序列（清空 →
 *    录制流 → 清空）、延迟上下文上执行子列表的展开次序与共享体的引用、轻量销毁保留
 *    块链与回收重建、销毁后 pipe 引用复原、放弃之后回到录制中并能重新录制与交出
 *    （含开发板实测的放弃后解绑序列）、录制中销毁上下文放掉录制流、内存不足的
 *    报码路径、共享体引用计数的保留判定与两个线程同时放引用（一万次，结局只允许
 *    两种且和等于次数），以及清空状态的 UAV 槽数随功能等级（11_0 清 8 槽、11_1
 *    清 64 槽）。
 *
 *    "单测要使用真实输入"：
 *    - 表与成员类型取 WDK 头 d3d10umddi.h 的真结构（D3DWDDM2_6DDI_DEVICEFUNCS，
 *      接口取 D3DWDDM2_6_DDI_INTERFACE_VERSION）；
 *    - 入口签名按 SDK 的 PFND3D11DDI_CREATECOMMANDLIST / …_COMMANDLISTEXECUTE /
 *      …_DESTROYCOMMANDLIST / …_RECYCLECOMMANDLIST 原型，参数结构取
 *      D3D11DDIARG_CREATECOMMANDLIST（只有 hDeferredContext 一项）；
 *    - 清空状态的槽数取 D3D11 的上限（D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT
 *      128、采样器 16、常量缓冲 14、顶点缓冲 32、流输出 4、视口 16）；UAV 槽数随
 *      功能等级，功能等级取 WDK 头的 3D 管线等级枚举（11_0 为 2、11_1 为 3），经
 *      UavBindPolicy.h 的 SlotsForPipelineLevel 得 8 与 64（第七组）；
 *    - 立即上下文执行前后的清空取开发板实测的次序（
 *      运行时在 ExecuteCommandList 前后自己在立即上下文上逐项设空，FALSE 停空、
 *      TRUE 设回）；本单测核对驱动的等价操作在录制流前后各运行一遍且两遍相同。
 *    设备与 pipe 对象都用假的地址；引用只计数，不访问 gallium。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 登记（仅 x64 host，原因同那里的
 *    d3d10umd_* 单测）。本文件要 WDK 的 d3d10umddi.h，包含目录由那里的 inc_winddk 给。
 * 文档：D11-OPT-THRD
 */

#include "CommandList.h"
#include "UavBindPolicy.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_record;
using d3d10umd_cl::CommandList;
using d3d10umd_cl::ListBody;
using d3d10umd_dc::DeferredContext;

static int g_failures;
static unsigned g_checks;

#define CHECK(cond)                                                            \
   do {                                                                        \
      ++g_checks;                                                              \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                        \
      }                                                                        \
   } while (0)

/* ---- 假回调、假 Access 与日志 ------------------------------------------------- */

static unsigned g_errors;
static unsigned g_last_errors;
static HRESULT g_last_error;
static unsigned g_amortized;
static unsigned g_logs;
static char g_last_log[256];
static char g_log_text[1024];
static int g_ctx_token;

/* 一条调用记录：入口名与用于区分录制与清空的取值。清空一类的取值为 0。 */
struct LogEntry
{
   const char *name;
   unsigned detail;
};

#define LOG_MAX 8192

static LogEntry g_log[LOG_MAX];
static unsigned g_log_count;

static void
LogCall(const char *name, unsigned detail)
{
   if (g_log_count < LOG_MAX) {
      g_log[g_log_count].name = name;
      g_log[g_log_count].detail = detail;
      ++g_log_count;
   }
}

static void CALLBACK
FakeSetError(D3D10DDI_HRTCORELAYER hLayer, HRESULT hr)
{
   (void)hLayer;
   ++g_errors;
   ++g_last_errors;
   g_last_error = hr;
}

static void CALLBACK
FakeAmortized(D3D10DDI_HRTCORELAYER hLayer)
{
   (void)hLayer;
   ++g_amortized;
}

static D3D11DDI_CORELAYER_DEVICECALLBACKS g_callbacks;

/* pipe 对象的引用计数（假）：登记一项加一，释放函数减一。 */
static int g_refs;
static unsigned g_released;

static void
ReleaseRef(void *object)
{
   (void)object;
   --g_refs;
   ++g_released;
}

static bool
HoldObject(DeferredContext *pCtx, void *object)
{
   if (object == NULL)
      return true;
   if (HoldAdd(StreamOf(pCtx), object, &ReleaseRef) == HOLD_ADDED)
      ++g_refs;
   return true;
}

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
      ++g_logs;
      snprintf(g_last_log, sizeof g_last_log, "%s %s",
               member != NULL ? member : "?", reason != NULL ? reason : "?");
      /* 保留全部原因行的文本（最后一次之后的行会覆盖 g_last_log，核对关键词用它）。 */
      if (g_log_text[0] != '\0')
         strncat(g_log_text, " | ", sizeof g_log_text - strlen(g_log_text) - 1);
      strncat(g_log_text, reason != NULL ? reason : "?",
              sizeof g_log_text - strlen(g_log_text) - 1);
   }

   static void
   ReportError(DeferredContext *pCtx, HRESULT hr)
   {
      d3d10umd_dc::ReportContextError(pCtx, hr);
      ++g_errors;
      g_last_error = hr;
   }

   static void
   Amortized(DeferredContext *pCtx)
   {
      (void)pCtx;
      ++g_amortized;
   }

   static bool
   HoldResource(DeferredContext *pCtx, const char *, void *object, unsigned *)
   {
      return HoldObject(pCtx, object);
   }

   static bool
   HoldShaderResourceView(DeferredContext *pCtx, const char *, void *object,
                          unsigned *)
   {
      return HoldObject(pCtx, object);
   }

   static bool
   HoldRenderTargetView(DeferredContext *pCtx, const char *, void *object,
                        unsigned *)
   {
      return HoldObject(pCtx, object);
   }

   static bool
   HoldDepthStencilView(DeferredContext *pCtx, const char *, void *object,
                        unsigned *)
   {
      return HoldObject(pCtx, object);
   }

   static bool
   HoldUnorderedAccessView(DeferredContext *pCtx, const char *, void *object,
                           unsigned *)
   {
      return HoldObject(pCtx, object);
   }

   static bool
   HoldVideoView(DeferredContext *pCtx, const char *, unsigned, void *object,
                 unsigned *)
   {
      return HoldObject(pCtx, object);
   }

   /* 本单测不录制系统内存上传与 Map：跨度与几何给失败值（调用点会写原因）。 */
   static unsigned long long
   SourceBytes(DeferredContext *pCtx, const char *member,
               D3D10DDI_HRESOURCE resource, UINT subresource,
               const D3D10_DDI_BOX *box, UINT row_pitch, UINT depth_pitch,
               unsigned *log_count)
   {
      (void)pCtx;
      (void)resource;
      (void)subresource;
      (void)box;
      (void)row_pitch;
      (void)depth_pitch;
      Log(pCtx, member, "the test does not record update commands", log_count);
      return 0;
   }

   static MapInfoAnswer
   MapInfo(DeferredContext *pCtx, const char *member, D3D10DDI_HRESOURCE resource,
           UINT subresource, unsigned *log_count)
   {
      MapInfoAnswer answer = { false, MapGeometry(), "the test has no map geometry" };

      (void)resource;
      (void)subresource;
      Log(pCtx, member, answer.reason, log_count);
      return answer;
   }
};

/* ---- 假的立即上下文表 ------------------------------------------------------- */

/* 清空状态调到的一组成员与录制流里的两条命令各记一项；SetRenderTargets 记渲染目标
 * 个数、Draw 记顶点个数，用来在日志里分出"清空"与"录制流"两段。 */

#define FAKE_SHADER(Name)                                                      \
   static void APIENTRY Fake##Name(D3D10DDI_HDEVICE hDevice,                   \
                                   D3D10DDI_HSHADER hShader)                    \
   {                                                                           \
      (void)hDevice;                                                           \
      (void)hShader;                                                           \
      LogCall(#Name, 0);                                                       \
   }

#define FAKE_SRV(Name)                                                         \
   static void APIENTRY Fake##Name(D3D10DDI_HDEVICE hDevice, UINT start,       \
                                   UINT count,                                 \
                                   const D3D10DDI_HSHADERRESOURCEVIEW *views)  \
   {                                                                           \
      (void)hDevice;                                                           \
      (void)start;                                                             \
      (void)count;                                                             \
      (void)views;                                                             \
      LogCall(#Name, 0);                                                       \
   }

#define FAKE_SAMPLER(Name)                                                     \
   static void APIENTRY Fake##Name(D3D10DDI_HDEVICE hDevice, UINT start,       \
                                   UINT count,                                 \
                                   const D3D10DDI_HSAMPLER *samplers)         \
   {                                                                           \
      (void)hDevice;                                                           \
      (void)start;                                                             \
      (void)count;                                                             \
      (void)samplers;                                                          \
      LogCall(#Name, 0);                                                       \
   }

#define FAKE_CB(Name)                                                          \
   static void APIENTRY Fake##Name(D3D10DDI_HDEVICE hDevice, UINT start,       \
                                   UINT count,                                 \
                                   const D3D10DDI_HRESOURCE *buffers,          \
                                   const UINT *first, const UINT *numbers)     \
   {                                                                           \
      (void)hDevice;                                                           \
      (void)start;                                                             \
      (void)count;                                                             \
      (void)buffers;                                                           \
      (void)first;                                                             \
      (void)numbers;                                                           \
      LogCall(#Name, 0);                                                       \
   }

FAKE_SHADER(VsSetShader)
FAKE_SHADER(PsSetShader)
FAKE_SHADER(GsSetShader)
FAKE_SHADER(HsSetShader)
FAKE_SHADER(DsSetShader)
FAKE_SHADER(CsSetShader)

FAKE_SRV(VsSetShaderResources)
FAKE_SRV(PsSetShaderResources)
FAKE_SRV(GsSetShaderResources)
FAKE_SRV(HsSetShaderResources)
FAKE_SRV(DsSetShaderResources)
FAKE_SRV(CsSetShaderResources)

FAKE_SAMPLER(VsSetSamplers)
FAKE_SAMPLER(PsSetSamplers)
FAKE_SAMPLER(GsSetSamplers)
FAKE_SAMPLER(HsSetSamplers)
FAKE_SAMPLER(DsSetSamplers)
FAKE_SAMPLER(CsSetSamplers)

FAKE_CB(VsSetConstantBuffers)
FAKE_CB(PsSetConstantBuffers)
FAKE_CB(GsSetConstantBuffers)
FAKE_CB(HsSetConstantBuffers)
FAKE_CB(DsSetConstantBuffers)
FAKE_CB(CsSetConstantBuffers)

#undef FAKE_SHADER
#undef FAKE_SRV
#undef FAKE_SAMPLER
#undef FAKE_CB

static void APIENTRY
FakeIaSetInputLayout(D3D10DDI_HDEVICE hDevice, D3D10DDI_HELEMENTLAYOUT hLayout)
{
   (void)hDevice;
   (void)hLayout;
   LogCall("IaSetInputLayout", 0);
}

static void APIENTRY
FakeIaSetVertexBuffers(D3D10DDI_HDEVICE hDevice, UINT start, UINT count,
                       const D3D10DDI_HRESOURCE *buffers, const UINT *strides,
                       const UINT *offsets)
{
   (void)hDevice;
   (void)start;
   (void)count;
   (void)buffers;
   (void)strides;
   (void)offsets;
   LogCall("IaSetVertexBuffers", 0);
}

static void APIENTRY
FakeIaSetIndexBuffer(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hBuffer,
                     DXGI_FORMAT format, UINT offset)
{
   (void)hDevice;
   (void)hBuffer;
   (void)format;
   (void)offset;
   LogCall("IaSetIndexBuffer", 0);
}

static void APIENTRY
FakeIaSetTopology(D3D10DDI_HDEVICE hDevice,
                  D3D10_DDI_PRIMITIVE_TOPOLOGY topology)
{
   (void)hDevice;
   (void)topology;
   LogCall("IaSetTopology", 0);
}

static void APIENTRY
FakeSoSetTargets(D3D10DDI_HDEVICE hDevice, UINT count, UINT clear,
                 const D3D10DDI_HRESOURCE *buffers, const UINT *offsets)
{
   (void)hDevice;
   (void)count;
   (void)clear;
   (void)buffers;
   (void)offsets;
   LogCall("SoSetTargets", 0);
}

/* 两个 UAV 绑定入口收到的槽位范围，逐次记下（不进 detail，清空一类的 detail 仍为
 * 0）：输出合并一侧记 UAV 范围的起点与个数，计算一侧记起点与个数，并数传入数组的
 * 前 count 项里非空句柄的个数（清空时应为 0）。第七组据此核对清多少槽。 */
#define UAV_CALL_MAX 16

static unsigned g_om_uav_starts[UAV_CALL_MAX];
static unsigned g_om_uav_ranges[UAV_CALL_MAX];
static unsigned g_om_uav_calls;
static unsigned g_cs_uav_starts[UAV_CALL_MAX];
static unsigned g_cs_uav_counts[UAV_CALL_MAX];
static unsigned g_cs_uav_calls;
static unsigned g_cs_uav_nonnull;

static void APIENTRY
FakeSetRenderTargets(D3D10DDI_HDEVICE hDevice,
                     const D3D10DDI_HRENDERTARGETVIEW *rtvs, UINT num_rtvs,
                     UINT clear_slots, D3D10DDI_HDEPTHSTENCILVIEW dsv,
                     const D3D11DDI_HUNORDEREDACCESSVIEW *uavs,
                     const UINT *initial_counts, UINT uav_start,
                     UINT num_uavs, UINT range_start, UINT range_size)
{
   (void)hDevice;
   (void)rtvs;
   (void)clear_slots;
   (void)dsv;
   (void)uavs;
   (void)initial_counts;
   (void)uav_start;
   (void)num_uavs;
   if (g_om_uav_calls < UAV_CALL_MAX) {
      g_om_uav_starts[g_om_uav_calls] = range_start;
      g_om_uav_ranges[g_om_uav_calls] = range_size;
   }
   ++g_om_uav_calls;
   LogCall("SetRenderTargets", num_rtvs);
}

static void APIENTRY
FakeSetBlendState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HBLENDSTATE hState,
                  const FLOAT factor[4], UINT sample_mask)
{
   (void)hDevice;
   (void)hState;
   (void)factor;
   (void)sample_mask;
   LogCall("SetBlendState", 0);
}

static void APIENTRY
FakeSetDepthStencilState(D3D10DDI_HDEVICE hDevice,
                         D3D10DDI_HDEPTHSTENCILSTATE hState, UINT stencil_ref)
{
   (void)hDevice;
   (void)hState;
   (void)stencil_ref;
   LogCall("SetDepthStencilState", 0);
}

static void APIENTRY
FakeSetRasterizerState(D3D10DDI_HDEVICE hDevice,
                       D3D10DDI_HRASTERIZERSTATE hState)
{
   (void)hDevice;
   (void)hState;
   LogCall("SetRasterizerState", 0);
}

static void APIENTRY
FakeSetViewports(D3D10DDI_HDEVICE hDevice, UINT num_viewports,
                 UINT clear_viewports, const D3D10_DDI_VIEWPORT *viewports)
{
   (void)hDevice;
   (void)num_viewports;
   (void)clear_viewports;
   (void)viewports;
   LogCall("SetViewports", 0);
}

static void APIENTRY
FakeSetScissorRects(D3D10DDI_HDEVICE hDevice, UINT num_rects, UINT clear_rects,
                    const D3D10_DDI_RECT *rects)
{
   (void)hDevice;
   (void)num_rects;
   (void)clear_rects;
   (void)rects;
   LogCall("SetScissorRects", 0);
}

static void APIENTRY
FakeSetPredication(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery,
                   BOOL predicate_value)
{
   (void)hDevice;
   (void)hQuery;
   (void)predicate_value;
   LogCall("SetPredication", 0);
}

static void APIENTRY
FakeSetTextFilterSize(D3D10DDI_HDEVICE hDevice, UINT width, UINT height)
{
   (void)hDevice;
   (void)width;
   (void)height;
   LogCall("SetTextFilterSize", 0);
}

static void APIENTRY
FakeCsSetUnorderedAccessViews(D3D10DDI_HDEVICE hDevice, UINT start, UINT count,
                              const D3D11DDI_HUNORDEREDACCESSVIEW *uavs,
                              const UINT *initial_counts)
{
   (void)hDevice;
   (void)initial_counts;
   if (g_cs_uav_calls < UAV_CALL_MAX) {
      g_cs_uav_starts[g_cs_uav_calls] = start;
      g_cs_uav_counts[g_cs_uav_calls] = count;
   }
   ++g_cs_uav_calls;
   for (UINT i = 0; uavs != NULL && i < count; ++i) {
      if (uavs[i].pDrvPrivate != NULL)
         ++g_cs_uav_nonnull;
   }
   LogCall("CsSetUnorderedAccessViews", 0);
}

/* 录制流里的两条命令：SetRenderTargets 与 Draw 用参数区分（渲染目标个数、顶点
 * 个数），便于在日志里分出子列表与父列表。 */
static void APIENTRY
FakeDraw(D3D10DDI_HDEVICE hDevice, UINT vertex_count, UINT start_vertex)
{
   (void)hDevice;
   (void)start_vertex;
   LogCall("Draw", vertex_count);
}

static D3DWDDM2_6DDI_DEVICEFUNCS g_immediate;

static void
InstallImmediate(void)
{
   memset(&g_immediate, 0, sizeof g_immediate);
   g_immediate.pfnVsSetShader = &FakeVsSetShader;
   g_immediate.pfnPsSetShader = &FakePsSetShader;
   g_immediate.pfnGsSetShader = &FakeGsSetShader;
   g_immediate.pfnHsSetShader = &FakeHsSetShader;
   g_immediate.pfnDsSetShader = &FakeDsSetShader;
   g_immediate.pfnCsSetShader = &FakeCsSetShader;
   g_immediate.pfnVsSetShaderResources = &FakeVsSetShaderResources;
   g_immediate.pfnPsSetShaderResources = &FakePsSetShaderResources;
   g_immediate.pfnGsSetShaderResources = &FakeGsSetShaderResources;
   g_immediate.pfnHsSetShaderResources = &FakeHsSetShaderResources;
   g_immediate.pfnDsSetShaderResources = &FakeDsSetShaderResources;
   g_immediate.pfnCsSetShaderResources = &FakeCsSetShaderResources;
   g_immediate.pfnVsSetSamplers = &FakeVsSetSamplers;
   g_immediate.pfnPsSetSamplers = &FakePsSetSamplers;
   g_immediate.pfnGsSetSamplers = &FakeGsSetSamplers;
   g_immediate.pfnHsSetSamplers = &FakeHsSetSamplers;
   g_immediate.pfnDsSetSamplers = &FakeDsSetSamplers;
   g_immediate.pfnCsSetSamplers = &FakeCsSetSamplers;
   g_immediate.pfnVsSetConstantBuffers = &FakeVsSetConstantBuffers;
   g_immediate.pfnPsSetConstantBuffers = &FakePsSetConstantBuffers;
   g_immediate.pfnGsSetConstantBuffers = &FakeGsSetConstantBuffers;
   g_immediate.pfnHsSetConstantBuffers = &FakeHsSetConstantBuffers;
   g_immediate.pfnDsSetConstantBuffers = &FakeDsSetConstantBuffers;
   g_immediate.pfnCsSetConstantBuffers = &FakeCsSetConstantBuffers;
   g_immediate.pfnIaSetInputLayout = &FakeIaSetInputLayout;
   g_immediate.pfnIaSetVertexBuffers = &FakeIaSetVertexBuffers;
   g_immediate.pfnIaSetIndexBuffer = &FakeIaSetIndexBuffer;
   g_immediate.pfnIaSetTopology = &FakeIaSetTopology;
   g_immediate.pfnSoSetTargets = &FakeSoSetTargets;
   g_immediate.pfnSetRenderTargets = &FakeSetRenderTargets;
   g_immediate.pfnSetBlendState = &FakeSetBlendState;
   g_immediate.pfnSetDepthStencilState = &FakeSetDepthStencilState;
   g_immediate.pfnSetRasterizerState = &FakeSetRasterizerState;
   g_immediate.pfnSetViewports = &FakeSetViewports;
   g_immediate.pfnSetScissorRects = &FakeSetScissorRects;
   g_immediate.pfnSetPredication = &FakeSetPredication;
   g_immediate.pfnSetTextFilterSize = &FakeSetTextFilterSize;
   g_immediate.pfnCsSetUnorderedAccessViews = &FakeCsSetUnorderedAccessViews;
   g_immediate.pfnDraw = &FakeDraw;
}

/* ---- 上下文、命令列表句柄区与延迟上下文的表 -------------------------------- */

static int g_fake_device;

/* 上下文本地的 DDI 句柄区：首个指针是立即上下文对象（与驱动的本地句柄约定相同）。 */
#define LOCAL_REGION_MAX 4
static unsigned char g_local_regions[LOCAL_REGION_MAX][sizeof(void *)];

static unsigned g_local_next;

template <class H>
static H
LocalHandle(void *object)
{
   H handle;
   unsigned char *region;

   if (g_local_next >= LOCAL_REGION_MAX)
      g_local_next = 0;
   region = g_local_regions[g_local_next++];
   memset(region, 0, sizeof g_local_regions[0]);
   ((void **)region)[0] = object;
   handle.pDrvPrivate = region;
   return handle;
}

static unsigned char g_ctx_a_bytes[d3d10umd_record::DeferredContextBytes()];
static unsigned char g_ctx_b_bytes[d3d10umd_record::DeferredContextBytes()];
static DeferredContext *g_ctx_a = (DeferredContext *)g_ctx_a_bytes;
static DeferredContext *g_ctx_b = (DeferredContext *)g_ctx_b_bytes;

/* 命令列表的句柄区（运行时按 CalcPrivateCommandListSize 报的大小给）。 */
static CommandList g_list_a;
static CommandList g_list_b;
static CommandList g_list_unknown;
static CommandList g_list_reused;

static D3DWDDM2_6DDI_DEVICEFUNCS g_dc_table;

static D3D10DDI_HDEVICE
ContextHandle(DeferredContext *pCtx)
{
   D3D10DDI_HDEVICE hDevice;

   hDevice.pDrvPrivate = pCtx;
   return hDevice;
}

static D3D11DDI_HCOMMANDLIST
ListHandle(CommandList *list)
{
   D3D11DDI_HCOMMANDLIST hCommandList;

   hCommandList.pDrvPrivate = list;
   return hCommandList;
}

static void
PrepareContext(DeferredContext *pCtx, unsigned char *bytes)
{
   memset(bytes, 0, d3d10umd_record::DeferredContextBytes());
   pCtx->device = (Device *)&g_fake_device;
   pCtx->hSelf.pDrvPrivate = bytes;
   pCtx->hRTCoreLayer.handle = &g_ctx_token;
   pCtx->um_callbacks = &g_callbacks;
   pCtx->ddi_interface = D3DWDDM2_6_DDI_INTERFACE_VERSION;
   pCtx->state = d3d10umd_thread::DC_STATE_RECORDING;
   StreamInit(StreamOf(pCtx));
}

static void
InstallDeferredTable(DeferredContext *pCtx)
{
   d3d10umd_dc::FillContextTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(
      &g_dc_table, pCtx);
   FillRecordTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table);
   FillMapTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table);
   d3d10umd_cl::FillCommandListTable<TestAccess,
                                     D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table);
}

static void
ResetLog(void)
{
   g_log_count = 0;
   g_log_text[0] = '\0';
}

/* 在日志里找第一条名字匹配的项；没有回 -1。 */
static int
FindLog(const char *name)
{
   for (unsigned i = 0; i < g_log_count; ++i) {
      if (strcmp(g_log[i].name, name) == 0)
         return (int)i;
   }
   return -1;
}

/* 交出延迟上下文当前录制的命令列表。 */
static void
FinishList(DeferredContext *pCtx, CommandList *list)
{
   D3D11DDIARG_CREATECOMMANDLIST args;
   D3D11DDI_HRTCOMMANDLIST hRt;
   D3D10DDI_HDEVICE hDevice = ContextHandle(pCtx);
   D3D11DDI_HCOMMANDLIST hList = ListHandle(list);

   memset(&args, 0, sizeof args);
   args.hDeferredContext = hDevice;
   hRt.handle = &g_ctx_token;
   g_dc_table.pfnCreateCommandList(hDevice, &args, hList, hRt);
}

static void
RecordRenderTargets(DeferredContext *pCtx)
{
   D3D10DDI_HRENDERTARGETVIEW rtv =
      LocalHandle<D3D10DDI_HRENDERTARGETVIEW>(&g_fake_device);
   D3D10DDI_HDEPTHSTENCILVIEW no_dsv;

   memset(&no_dsv, 0, sizeof no_dsv);
   g_dc_table.pfnSetRenderTargets(ContextHandle(pCtx), &rtv, 1, 0, no_dsv,
                                  NULL, NULL, 0, 0, 0, 0);
}

/* 立即上下文上执行一条命令列表（与 CommandList.cpp 的分派走同一个入口函数）。
 * uav_slots 与 CommandList.cpp 的取法相同：按设备的 3D 管线等级经
 * SlotsForPipelineLevel 取。 */
static void
ExecuteImmediateSlots(CommandList *list, unsigned uav_slots)
{
   d3d10umd_cl::ExecuteList<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(
      &g_immediate, ContextHandle(g_ctx_a), ListHandle(list), uav_slots);
}

/* 其余各组按 11_1 设备执行（2.6 接口的设备通常建在 11_1 档）。 */
static void
ExecuteImmediate(CommandList *list)
{
   ExecuteImmediateSlots(
      list, d3d10umd_uavbind::SlotsForPipelineLevel(D3D11_1DDI_3DPIPELINELEVEL_11_1));
}

/* ---- 一、执行的调用序列：清空 → 录制流 → 清空 ------------------------------- */

static void
test_execute_sequence(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_a, 0, sizeof g_list_a);

   d3d10umd_cl::ListErase(&g_list_a);
   RecordRenderTargets(g_ctx_a);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   FinishList(g_ctx_a, &g_list_a);

   CHECK(g_ctx_a->state == d3d10umd_thread::DC_STATE_FINISHED);
   CHECK(g_list_a.body != NULL);
   CHECK(g_list_a.body->stream.records == 2u);
   CHECK(g_refs >= 0);

   ResetLog();
   ExecuteImmediate(&g_list_a);

   /* 日志的中间一段是录制流：唯一的 SetRenderTargets（detail 为渲染目标个数 1）
    * 与紧随其后的 Draw（detail 为顶点数 3）。 */
   int mid = -1;

   for (unsigned i = 0; i < g_log_count; ++i) {
      if (strcmp(g_log[i].name, "SetRenderTargets") == 0 && g_log[i].detail == 1u)
         mid = (int)i;
   }
   CHECK(mid >= 0);
   CHECK(mid >= 0 && mid + 1 < (int)g_log_count &&
         strcmp(g_log[mid + 1].name, "Draw") == 0 && g_log[mid + 1].detail == 3u);
   /* 前后两段是同样的清空：条数相同、逐项同名，且都不带 detail（清空一类）。 */
   if (mid >= 0) {
      unsigned head = (unsigned)mid;
      unsigned tail = g_log_count - (unsigned)mid - 2u;

      CHECK(head == tail);
      for (unsigned i = 0; i < head && (unsigned)mid + 2u + i < g_log_count; ++i) {
         CHECK(strcmp(g_log[i].name, g_log[(unsigned)mid + 2u + i].name) == 0);
         CHECK(g_log[i].detail == 0u && g_log[(unsigned)mid + 2u + i].detail == 0u);
      }
   }
   /* 中间两条之外的每一项都属于清空：没有第二处 detail 非零的 Draw/SetRenderTargets。 */
   for (unsigned i = 0; i < g_log_count; ++i) {
      if (g_log[i].detail == 0u)
         continue;
      CHECK((int)i == mid || (mid >= 0 && (int)i == mid + 1));
   }

   /* 销毁之后 pipe 引用回到录制之前。 */
   CHECK(g_refs == 1);
   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_a), ListHandle(&g_list_a));
   CHECK(g_refs == 0);
   CHECK(g_released >= 1u);
   CHECK(d3d10umd_cl::ListFind(&g_list_a, false) == NULL);
}

/* ---- 二、嵌套执行：展开次序与子列表共享体的引用 ----------------------------- */

static void
test_nested(void)
{
   /* a：一次 Draw（顶点数 3）。 */
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_a, 0, sizeof g_list_a);
   memset(&g_list_b, 0, sizeof g_list_b);
   d3d10umd_cl::ListErase(&g_list_a);
   d3d10umd_cl::ListErase(&g_list_b);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   FinishList(g_ctx_a, &g_list_a);
   CHECK(g_list_a.body != NULL);
   CHECK(g_list_a.body->refs == 1);

   /* b：先画一次（顶点数 5），再执行 a。 */
   PrepareContext(g_ctx_b, g_ctx_b_bytes);
   InstallDeferredTable(g_ctx_b);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_b), 5, 0);
   g_dc_table.pfnCommandListExecute(ContextHandle(g_ctx_b), ListHandle(&g_list_a));
   FinishList(g_ctx_b, &g_list_b);

   /* b 持住 a 的共享体：引用从 1 变成 2；b 的流里有一条执行子列表的记录。 */
   CHECK(g_list_a.body != NULL);
   CHECK(g_list_a.body->refs == 2);
   CHECK(g_list_b.body != NULL);
   CHECK(g_list_b.body->stream.records == 2u);

   /* 立即上下文上执行 b：b 的第一条（顶点数 5）在 a 的（顶点数 3）之前，且子列表
    * 的记录前后各有一次清空（同一组清空调用在 b 的前后另有两次，共四段）。 */
   ResetLog();
   ExecuteImmediate(&g_list_b);

   int draw_b = -1;
   int draw_a = -1;

   for (unsigned i = 0; i < g_log_count; ++i) {
      if (strcmp(g_log[i].name, "Draw") != 0)
         continue;
      if (g_log[i].detail == 5u)
         draw_b = (int)i;
      if (g_log[i].detail == 3u)
         draw_a = (int)i;
   }
   CHECK(draw_b >= 0);
   CHECK(draw_a >= 0);
   CHECK(draw_b >= 0 && draw_a > draw_b);

   /* 销毁 b：a 的引用复原（b 的共享体放掉它持的那一份）。 */
   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_b), ListHandle(&g_list_b));
   CHECK(g_list_a.body != NULL);
   CHECK(g_list_a.body->refs == 1);

   /* 再销毁 a：引用归零，共享体释放。 */
   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_a), ListHandle(&g_list_a));
   CHECK(d3d10umd_cl::ListFind(&g_list_a, false) == NULL);
}

/* ---- 三、轻量销毁保留块链、回收重建复用句柄区 ------------------------------- */

static void
test_recycle(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_reused, 0, sizeof g_list_reused);
   d3d10umd_cl::ListErase(&g_list_reused);

   RecordRenderTargets(g_ctx_a);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   FinishList(g_ctx_a, &g_list_reused);
   CHECK(g_list_reused.body != NULL);
   CHECK(g_refs == 1);
   RecordBlock *chain = g_list_reused.body->stream.first;

   CHECK(chain != NULL);

   /* 轻量销毁：块链保留、记录与引用都放掉、句柄不再可执行。 */
   g_dc_table.pfnRecycleDestroyCommandList(ContextHandle(g_ctx_a),
                                           ListHandle(&g_list_reused));
   CHECK(g_list_reused.recycled);
   CHECK(g_list_reused.body != NULL);
   CHECK(g_list_reused.body->stream.first == chain);
   CHECK(g_list_reused.body->stream.records == 0u);
   CHECK(g_list_reused.body->stream.holds_count == 0u);
   CHECK(g_refs == 0);
   CHECK(d3d10umd_cl::ListFind(&g_list_reused, true) == NULL);

   /* 回收重建：运行时的次序是先 RecycleCreateDeferredContext（上下文回到录制中），
    * 再录一条、再交出。句柄区仍是同一个地址。 */
   g_ctx_a->state = d3d10umd_thread::DC_STATE_RECORDING;
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);

   D3D11DDIARG_CREATECOMMANDLIST args;
   D3D11DDI_HRTCOMMANDLIST hRt;
   D3D11DDI_HCOMMANDLIST hList = ListHandle(&g_list_reused);
   void *region = &g_list_reused;

   memset(&args, 0, sizeof args);
   args.hDeferredContext = ContextHandle(g_ctx_a);
   hRt.handle = &g_ctx_token;
   CHECK(g_dc_table.pfnRecycleCreateCommandList(
            ContextHandle(g_ctx_a), &args, hList, hRt) == S_OK);
   CHECK(g_list_reused.recycled == false);
   CHECK(g_list_reused.body != NULL);
   CHECK(&g_list_reused == region);
   CHECK(d3d10umd_cl::ListFind(region, true) == &g_list_reused);
   CHECK(g_list_reused.body->stream.records == 1u);

   /* 复用后的列表可以执行：清空 → Draw → 清空。 */
   ResetLog();
   ExecuteImmediate(&g_list_reused);
   int draw = -1;
   for (unsigned i = 0; i < g_log_count; ++i)
      if (strcmp(g_log[i].name, "Draw") == 0 && g_log[i].detail == 3u)
         draw = (int)i;
   CHECK(draw >= 0);

   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_a), ListHandle(&g_list_reused));
   CHECK(d3d10umd_cl::ListFind(&g_list_reused, false) == NULL);
}

/* ---- 四、放弃：录制流清空、上下文回到录制中，之后正常录制与交出 ----------- */

/* 开发板实测：运行时建好延迟上下文后立即调一次 AbandonCommandList，随后在这个
 * 上下文上发 SetBlendState、SetDepthStencilState、SetRasterizerState、六个阶段的
 * SetSamplers 与 SetRenderTargets（解绑，句柄全空）。这里照这个次序发，句柄取空。 */
static void
RecordBoardUnbind(DeferredContext *pCtx)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle(pCtx);
   D3D10DDI_HBLENDSTATE no_blend;
   D3D10DDI_HDEPTHSTENCILSTATE no_depth;
   D3D10DDI_HRASTERIZERSTATE no_raster;
   D3D10DDI_HSAMPLER no_samplers[1];
   D3D10DDI_HDEPTHSTENCILVIEW no_dsv;
   const FLOAT blend_factor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

   memset(&no_blend, 0, sizeof no_blend);
   memset(&no_depth, 0, sizeof no_depth);
   memset(&no_raster, 0, sizeof no_raster);
   memset(no_samplers, 0, sizeof no_samplers);
   memset(&no_dsv, 0, sizeof no_dsv);

   g_dc_table.pfnSetBlendState(hDevice, no_blend, blend_factor, 0xffffffffu);
   g_dc_table.pfnSetDepthStencilState(hDevice, no_depth, 0);
   g_dc_table.pfnSetRasterizerState(hDevice, no_raster);
   g_dc_table.pfnVsSetSamplers(hDevice, 0, 1, no_samplers);
   g_dc_table.pfnHsSetSamplers(hDevice, 0, 1, no_samplers);
   g_dc_table.pfnDsSetSamplers(hDevice, 0, 1, no_samplers);
   g_dc_table.pfnGsSetSamplers(hDevice, 0, 1, no_samplers);
   g_dc_table.pfnPsSetSamplers(hDevice, 0, 1, no_samplers);
   g_dc_table.pfnCsSetSamplers(hDevice, 0, 1, no_samplers);
   g_dc_table.pfnSetRenderTargets(hDevice, NULL, 0, 0, no_dsv, NULL, NULL, 0, 0, 0,
                                  0);
}

/* 在日志里找名字与取值都匹配的项；没有回 -1。 */
static int
FindLogDetail(const char *name, unsigned detail)
{
   for (unsigned i = 0; i < g_log_count; ++i) {
      if (strcmp(g_log[i].name, name) == 0 && g_log[i].detail == detail)
         return (int)i;
   }
   return -1;
}

/* 建上下文 → 放弃 → 录制 → 交出：交出成功，列表可以执行。 */
static void
test_abandon_then_record(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_a, 0, sizeof g_list_a);
   d3d10umd_cl::ListErase(&g_list_a);
   g_errors = 0;
   const int refs_before = g_refs;

   g_dc_table.pfnAbandonCommandList(ContextHandle(g_ctx_a));
   CHECK(g_ctx_a->state == d3d10umd_thread::DC_STATE_RECORDING);
   CHECK(StreamOf(g_ctx_a)->records == 0u);
   CHECK(strstr(g_last_log, "recording continues") != NULL);

   /* 放弃之后的解绑与应用的绘制都录得进去。 */
   RecordBoardUnbind(g_ctx_a);
   CHECK(StreamOf(g_ctx_a)->records == 10u);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   CHECK(StreamOf(g_ctx_a)->records == 11u);

   FinishList(g_ctx_a, &g_list_a);
   CHECK(g_errors == 0u);
   CHECK(g_ctx_a->state == d3d10umd_thread::DC_STATE_FINISHED);
   CHECK(g_list_a.body != NULL);
   CHECK(g_list_a.body != NULL && g_list_a.body->stream.records == 11u);
   CHECK(d3d10umd_cl::ListFind(&g_list_a, false) == &g_list_a);

   ResetLog();
   ExecuteImmediate(&g_list_a);
   CHECK(FindLogDetail("Draw", 3u) >= 0);

   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_a), ListHandle(&g_list_a));
   CHECK(d3d10umd_cl::ListFind(&g_list_a, false) == NULL);
   CHECK(g_refs == refs_before);
}

/* 录一半 → 放弃 → 重新录 → 交出：列表里只有放弃之后录的内容，放弃前录到的
 * pipe 引用在放弃时放掉。 */
static void
test_abandon_midway(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_a, 0, sizeof g_list_a);
   d3d10umd_cl::ListErase(&g_list_a);
   g_errors = 0;
   const int refs_before = g_refs;

   RecordRenderTargets(g_ctx_a);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   CHECK(StreamOf(g_ctx_a)->records == 2u);
   CHECK(g_refs == refs_before + 1);

   g_dc_table.pfnAbandonCommandList(ContextHandle(g_ctx_a));
   CHECK(g_ctx_a->state == d3d10umd_thread::DC_STATE_RECORDING);
   CHECK(StreamOf(g_ctx_a)->first == NULL);
   CHECK(StreamOf(g_ctx_a)->records == 0u);
   CHECK(StreamOf(g_ctx_a)->holds_count == 0u);
   CHECK(g_refs == refs_before);

   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 5, 0);
   FinishList(g_ctx_a, &g_list_a);
   CHECK(g_errors == 0u);
   CHECK(g_ctx_a->state == d3d10umd_thread::DC_STATE_FINISHED);
   CHECK(g_list_a.body != NULL && g_list_a.body->stream.records == 1u);

   /* 执行：只有放弃之后的 Draw（顶点数 5）；放弃前的 Draw（3）与一个渲染目标的
    * SetRenderTargets（取值 1）都不在。 */
   ResetLog();
   ExecuteImmediate(&g_list_a);
   CHECK(FindLogDetail("Draw", 5u) >= 0);
   CHECK(FindLogDetail("Draw", 3u) < 0);
   CHECK(FindLogDetail("SetRenderTargets", 1u) < 0);

   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_a), ListHandle(&g_list_a));
   CHECK(g_refs == refs_before);
}

/* 已结束的上下文再放弃：回到录制中（流已交出，没有要丢的记录），之后能回收。 */
static void
test_abandon_after_finish(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_a, 0, sizeof g_list_a);
   d3d10umd_cl::ListErase(&g_list_a);

   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   FinishList(g_ctx_a, &g_list_a);
   CHECK(g_ctx_a->state == d3d10umd_thread::DC_STATE_FINISHED);

   g_dc_table.pfnAbandonCommandList(ContextHandle(g_ctx_a));
   CHECK(g_ctx_a->state == d3d10umd_thread::DC_STATE_RECORDING);
   CHECK(strstr(g_last_log, "0 recorded records dropped") != NULL);
   /* 交出的列表不受影响。 */
   CHECK(g_list_a.body != NULL && g_list_a.body->stream.records == 1u);

   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_a), ListHandle(&g_list_a));
}

/* 录制到一半时销毁上下文：录制流（块与 pipe 引用）一并放掉。 */
static void
test_destroy_while_recording(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   const int refs_before = g_refs;

   RecordRenderTargets(g_ctx_a);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   CHECK(g_refs == refs_before + 1);
   CHECK(StreamOf(g_ctx_a)->first != NULL);

   g_dc_table.pfnDestroyDevice(ContextHandle(g_ctx_a));
   CHECK(g_refs == refs_before);
   CHECK(StreamOf(g_ctx_a)->first == NULL);
   CHECK(StreamOf(g_ctx_a)->records == 0u);
   CHECK(g_ctx_a->device == NULL);
}

/* ---- 五、内存不足：创建经延迟上下文的回调报码、回收重建以返回值报 ----------- */

static void
test_out_of_memory(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_unknown, 0, sizeof g_list_unknown);
   d3d10umd_cl::ListErase(&g_list_unknown);

   D3D11DDIARG_CREATECOMMANDLIST args;
   D3D11DDI_HRTCOMMANDLIST hRt;
   D3D10DDI_HDEVICE hDevice = ContextHandle(g_ctx_a);
   D3D11DDI_HCOMMANDLIST hList = ListHandle(&g_list_unknown);

   memset(&args, 0, sizeof args);
   args.hDeferredContext = hDevice;
   hRt.handle = &g_ctx_token;

   /* 录制流出过失败：创建经延迟上下文自己的 pfnSetErrorCb 报 E_OUTOFMEMORY，
    * 句柄不登记。 */
   StreamOf(g_ctx_a)->failed = true;
   g_errors = 0;
   g_last_errors = 0;
   g_last_error = S_OK;
   g_dc_table.pfnCreateCommandList(hDevice, &args, hList, hRt);
   CHECK(g_last_errors >= 1u);
   CHECK(g_last_error == E_OUTOFMEMORY);
   CHECK(d3d10umd_cl::ListFind(&g_list_unknown, false) == NULL);
   CHECK(g_list_unknown.body == NULL);

   /* 回收重建同一情形以返回值报（不再经回调）。 */
   g_errors = 0;
   g_last_error = S_OK;
   CHECK(g_dc_table.pfnRecycleCreateCommandList(hDevice, &args, hList, hRt) ==
         E_OUTOFMEMORY);
   CHECK(g_last_error == S_OK);
   CHECK(d3d10umd_cl::ListFind(&g_list_unknown, false) == NULL);
}

/* ---- 六、不认识的句柄：按空列表执行并写原因 -------------------------------- */

static void
test_unknown_handle(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   memset(&g_list_unknown, 0, sizeof g_list_unknown);
   d3d10umd_cl::ListErase(&g_list_unknown);

   ResetLog();
   g_logs = 0;
   g_errors = 0;
   ExecuteImmediate(&g_list_unknown);

   /* 只有前后两次清空，日志里没有录制流的命令；原因行写出"not a command list"。 */
   CHECK(FindLog("Draw") < 0);
   CHECK(FindLog("SetRenderTargets") >= 0);
   CHECK(g_log_count > 0);
   CHECK(g_logs >= 1u);
   CHECK(strstr(g_last_log, "not a command list created on this immediate context")
         != NULL);

   /* 延迟上下文上执行不认识的句柄：录一条空记录，重放只做清空，不报错。 */
   PrepareContext(g_ctx_b, g_ctx_b_bytes);
   InstallDeferredTable(g_ctx_b);
   memset(&g_list_b, 0, sizeof g_list_b);
   d3d10umd_cl::ListErase(&g_list_b);
   ResetLog();

   g_dc_table.pfnDraw(ContextHandle(g_ctx_b), 7, 0);
   g_dc_table.pfnCommandListExecute(ContextHandle(g_ctx_b),
                                    ListHandle(&g_list_unknown));
   CHECK(strstr(g_log_text, "recorded as an empty list") != NULL);
   CHECK(g_errors == 0);
   FinishList(g_ctx_b, &g_list_b);
   CHECK(g_list_b.body != NULL);
   CHECK(g_list_b.body->stream.records == 2u);

   ResetLog();
   ExecuteImmediate(&g_list_b);
   CHECK(FindLog("Draw") >= 0);
}

/* ---- 七、清空状态的 UAV 槽数随功能等级 -------------------------------------- */

static void
ResetUavCalls(void)
{
   g_om_uav_calls = 0;
   g_cs_uav_calls = 0;
   g_cs_uav_nonnull = 0;
   memset(g_om_uav_starts, 0xFF, sizeof g_om_uav_starts);
   memset(g_om_uav_ranges, 0xFF, sizeof g_om_uav_ranges);
   memset(g_cs_uav_starts, 0xFF, sizeof g_cs_uav_starts);
   memset(g_cs_uav_counts, 0xFF, sizeof g_cs_uav_counts);
}

/* 核对一次执行里的每次清空：输出合并与计算两侧各清 calls 次，每次从 0 号槽起清
 * want 个槽，传入的全零数组前 want 项都是空句柄。 */
static void
CheckUavClears(unsigned calls, unsigned want)
{
   CHECK(g_om_uav_calls == calls);
   CHECK(g_cs_uav_calls == calls);
   for (unsigned i = 0; i < calls && i < UAV_CALL_MAX; ++i) {
      CHECK(g_om_uav_starts[i] == 0u);
      CHECK(g_om_uav_ranges[i] == want);
      CHECK(g_cs_uav_starts[i] == 0u);
      CHECK(g_cs_uav_counts[i] == want);
   }
   CHECK(g_cs_uav_nonnull == 0u);
}

/* 输入：功能等级取 WDK 头的 D3D11_1DDI_3DPIPELINELEVEL_11_1（3）与
 * D3D11DDI_3DPIPELINELEVEL_11_0（2），经 SlotsForPipelineLevel 得 64 与 8（D3D11_1_UAV_
 * SLOT_COUNT 与 D3D11_PS_CS_UAV_REGISTER_COUNT）。命令列表 b 先画一次再执行子列表 a，
 * 一次执行共四段清空（b 的前后两段、子列表记录的前后两段）。期望：11_1 设备上四段
 * 都按 64 槽清（8～63 号槽不残留执行前绑定的 UAV），11_0 设备上都按 8 槽清；调用方
 * 给出超过 64 的值时按 64 清，不读出全零数组之外。 */
static void
test_uav_slots_by_level(void)
{
   const unsigned slots_11_1 =
      d3d10umd_uavbind::SlotsForPipelineLevel(D3D11_1DDI_3DPIPELINELEVEL_11_1);
   const unsigned slots_11_0 =
      d3d10umd_uavbind::SlotsForPipelineLevel(D3D11DDI_3DPIPELINELEVEL_11_0);

   CHECK(slots_11_1 == 64u);
   CHECK(slots_11_0 == 8u);

   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_a, 0, sizeof g_list_a);
   memset(&g_list_b, 0, sizeof g_list_b);
   d3d10umd_cl::ListErase(&g_list_a);
   d3d10umd_cl::ListErase(&g_list_b);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   FinishList(g_ctx_a, &g_list_a);

   PrepareContext(g_ctx_b, g_ctx_b_bytes);
   InstallDeferredTable(g_ctx_b);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_b), 5, 0);
   g_dc_table.pfnCommandListExecute(ContextHandle(g_ctx_b), ListHandle(&g_list_a));
   FinishList(g_ctx_b, &g_list_b);
   CHECK(g_list_b.body != NULL);

   ResetLog();
   ResetUavCalls();
   ExecuteImmediateSlots(&g_list_b, slots_11_1);
   CHECK(FindLog("Draw") >= 0);
   CheckUavClears(4u, 64u);

   ResetLog();
   ResetUavCalls();
   ExecuteImmediateSlots(&g_list_b, slots_11_0);
   CheckUavClears(4u, 8u);

   ResetLog();
   ResetUavCalls();
   ExecuteImmediateSlots(&g_list_b, 100u);
   CheckUavClears(4u, 64u);

   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_b), ListHandle(&g_list_b));
   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_a), ListHandle(&g_list_a));
   CHECK(d3d10umd_cl::ListFind(&g_list_a, false) == NULL);
   CHECK(d3d10umd_cl::ListFind(&g_list_b, false) == NULL);
}

/* ---- 八、共享体引用计数：保留判定与两个线程同时放引用 ----------------------- */

/* 轻量销毁的保留判定：refs 只剩本对象一份时保留块链，引用降到 0、块链与 pipe
 * 引用都不动。判定与清零在 DropBody 里一次完成，这里按 pfnRecycleDestroyCommandList
 * 的同一段核对，再经 FreeKeptBody 放掉保留的块链。 */
static void
test_keep_blocks(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_a, 0, sizeof g_list_a);
   d3d10umd_cl::ListErase(&g_list_a);

   RecordRenderTargets(g_ctx_a);
   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   FinishList(g_ctx_a, &g_list_a);
   CHECK(g_list_a.body != NULL);
   CHECK(g_list_a.body->refs == 1);
   CHECK(g_refs == 1);

   RecordBlock *chain = g_list_a.body->stream.first;

   CHECK(chain != NULL);

   g_dc_table.pfnRecycleDestroyCommandList(ContextHandle(g_ctx_a),
                                           ListHandle(&g_list_a));
   CHECK(g_list_a.recycled);
   CHECK(g_list_a.body->refs == 0);
   CHECK(g_list_a.body->stream.first == chain);
   CHECK(g_refs == 0);

   d3d10umd_cl::FreeKeptBody(&g_list_a);
   CHECK(g_list_a.body == NULL);
   d3d10umd_cl::ListErase(&g_list_a);
   CHECK(d3d10umd_cl::ListFind(&g_list_a, false) == NULL);
}

/* 共享体仍被父列表持有时（refs = 2）不保留块链：只去掉本对象那一份引用，共享体、
 * 块链与 pipe 引用留给父列表。父列表销毁时才放下它那一份，共享体在这里释放。 */
static void
test_keep_blocks_shared(void)
{
   PrepareContext(g_ctx_a, g_ctx_a_bytes);
   InstallDeferredTable(g_ctx_a);
   memset(&g_list_a, 0, sizeof g_list_a);
   memset(&g_list_b, 0, sizeof g_list_b);
   d3d10umd_cl::ListErase(&g_list_a);
   d3d10umd_cl::ListErase(&g_list_b);

   g_dc_table.pfnDraw(ContextHandle(g_ctx_a), 3, 0);
   FinishList(g_ctx_a, &g_list_a);
   CHECK(g_list_a.body != NULL);

   ListBody *body = g_list_a.body;

   /* b 执行 a：b 的录制流引用表持住 a 的共享体，refs 从 1 变 2。 */
   PrepareContext(g_ctx_b, g_ctx_b_bytes);
   InstallDeferredTable(g_ctx_b);
   g_dc_table.pfnCommandListExecute(ContextHandle(g_ctx_b), ListHandle(&g_list_a));
   CHECK(body->refs == 2);

   g_dc_table.pfnRecycleDestroyCommandList(ContextHandle(g_ctx_a),
                                           ListHandle(&g_list_a));
   CHECK(g_list_a.recycled == false);
   CHECK(g_list_a.body == NULL);
   CHECK(body->refs == 1);
   CHECK(body->stream.records == 1u);

   /* 销毁 b 放下父列表那一份引用：共享体与块链在这里释放。 */
   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_b), ListHandle(&g_list_b));
   g_dc_table.pfnDestroyCommandList(ContextHandle(g_ctx_a), ListHandle(&g_list_a));
   CHECK(d3d10umd_cl::ListFind(&g_list_a, false) == NULL);
   CHECK(d3d10umd_cl::ListFind(&g_list_b, false) == NULL);
}

static DWORD WINAPI
DropBodyRefThread(void *arg)
{
   d3d10umd_cl::BodyDropRef((ListBody *)arg);
   return 0;
}

/* 并发：本对象在一个线程上做保留判定（DropBody 的 keep_blocks 分支），父列表那一份
 * 引用在另一个线程上放下。起始 refs = 2，重复 10000 次，每次新建共享体。
 * 结局只允许两种：本对象保留块链（比较交换把引用从 1 降到 0，块链由本测随后放），
 * 或父方那一次减引用把共享体释放（本对象的共享体指针清空）。两种结局之和必须等于
 * 次数：少一次说明有一份引用没有归零（泄漏），多一次说明同一共享体被放了两回。 */
static void
test_body_ref_race(void)
{
   const unsigned times = 10000;
   unsigned kept = 0;
   unsigned released = 0;

   for (unsigned i = 0; i < times; ++i) {
      ListBody *body = d3d10umd_cl::BodyAlloc();

      CHECK(body != NULL);
      if (body == NULL)
         break;

      /* 第二份引用：等同父列表在录制流的引用表里持住子列表的共享体。 */
      d3d10umd_cl::BodyAddRef(body);
      CHECK(body->refs == 2);

      CommandList list;
      memset(&list, 0, sizeof list);
      list.body = body;

      HANDLE thread = CreateThread(NULL, 0, DropBodyRefThread, body, 0, NULL);

      CHECK(thread != NULL);
      if (thread == NULL) {
         /* 无法创建线程：两份引用都由本线程放下，本次不计入两种结局 */
         d3d10umd_cl::BodyDropRef(body);
         d3d10umd_cl::BodyDropRef(body);
         break;
      }

      d3d10umd_cl::DropBody(&list, true);
      WaitForSingleObject(thread, INFINITE);
      CloseHandle(thread);

      if (list.recycled) {
         ++kept;
         CHECK(list.body == body);
         CHECK(body->refs == 0);
         d3d10umd_cl::FreeKeptBody(&list);
      } else {
         ++released;
         CHECK(list.body == NULL);
      }
   }

   CHECK(kept + released == times);
}

int
main(void)
{
   g_callbacks.pfnSetErrorCb = &FakeSetError;
   g_callbacks.pfnPerformAmortizedProcessingCb = &FakeAmortized;
   InstallImmediate();
   ResetLog();
   g_refs = 0;

   test_execute_sequence();
   test_nested();
   test_recycle();
   test_abandon_then_record();
   test_abandon_midway();
   test_abandon_after_finish();
   test_destroy_while_recording();
   test_out_of_memory();
   test_unknown_handle();
   test_uav_slots_by_level();
   test_keep_blocks();
   test_keep_blocks_shared();
   test_body_ref_race();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_command_list_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_command_list_test: PASS (0 checks failed)\n");
   return 0;
}
