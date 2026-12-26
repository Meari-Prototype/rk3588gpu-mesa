/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DcRecord_test.cpp --
 *    录制引擎的 PC 单测：记录格式与块分配、指针参数的深拷贝、句柄换算、pipe 对象的
 *    引用、重放的实参、绘制与清除、系统内存上传的源数据跨度、平铺映射与块上传，
 *    以及设备级 12 项的原因桩与接入延迟上下文表的范围。
 *
 *    "单测要使用真实输入"：
 *    - 表与成员类型取 WDK 头 d3d10umddi.h 的真结构（本构建的 D3DWDDM2_6DDI_DEVICEFUNCS
 *      176 项），成员号取生成的 DdiTable26.h 的次序；
 *    - 句柄类型与形参按 SDK 的 PFND3D10DDI_* / PFND3D11DDI_* 原型（渲染目标的数组与
 *      UAV 起点、顶点缓冲的步长与偏移、两个视口的六个字段）；
 *    - 数值取 SDK 的取值：UAV 初始计数 -1（0xFFFFFFFF，保持当前计数）、拓扑
 *      D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST、混合因子与采样掩码、DXGI 格式
 *      DXGI_FORMAT_R32_UINT、句柄类型 D3DWDDM2_6_DDI_INTERFACE_VERSION；
 *    - 系统内存上传的用例取 64x64 R8G8B8A8（块 4 字节、行距 256）与目的框
 *      (8,4)-(40,20)：源数据跨度 3968 字节；平铺块取 64 KiB；平铺区域取两块。
 *    - 运行时在填写上下文时的两个真实行为已在开发板核实：
 *      上下文从"录制中"开始，执行前的清空由运行时在立即上下文上逐项设置。录制引擎
 *      只负责录制，不依赖这些调用；本单测的输入以上面列出的 SDK 取值为主。
 *    设备、pipe 与立即上下文对象都用假的地址；引用只登记，不访问 gallium。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 登记（仅 x64 host，原因同那里的
 *    d3d10umd_* 单测）。本文件要 WDK 的 d3d10umddi.h，包含目录由那里的
 *    inc_winddk 给。
 * 文档：D11-OPT-THRD
 */

#include "DcRecord.h"

/* 视频格式的平面排法（源数据跨度）：本单测按驱动的同一公式核对 NV12 上传的
 * 跨度，因此直接取视频格式的纯头（它只依赖标准头）。 */
#include "../../../../rockchip/vcore/VideoFormat.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_record;
using d3d10umd_dc::DeferredContext;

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

/* ---- 假的上下文回调与假设备 ------------------------------------------------- */

static unsigned g_amortized;
static HRESULT g_last_error;
static unsigned g_errors;
static unsigned g_set_errors;
static unsigned g_logs;
static int g_ctx_token;

static void CALLBACK
FakeAmortized(D3D10DDI_HRTCORELAYER hLayer)
{
   (void)hLayer;
   ++g_amortized;
}

static void CALLBACK
FakeSetError(D3D10DDI_HRTCORELAYER hLayer, HRESULT hr)
{
   (void)hLayer;
   ++g_set_errors;
   ++g_errors;
   g_last_error = hr;
}

static D3D11DDI_CORELAYER_DEVICECALLBACKS g_callbacks;

/* 引用与日志的计数。 */
static unsigned g_res_holds;
static unsigned g_srv_holds;
static unsigned g_rtv_holds;
static unsigned g_dsv_holds;
static unsigned g_uav_holds;
static unsigned g_released;
static void *g_last_released;

/* ---- 上下文的私有区：对象加录制流 ------------------------------------------- */

static unsigned char g_context_bytes[DeferredContextBytes()];
static DeferredContext *g_ctx = (DeferredContext *)g_context_bytes;

static D3D10DDI_HDEVICE
ContextHandle(void)
{
   D3D10DDI_HDEVICE hDevice;

   hDevice.pDrvPrivate = g_ctx;
   return hDevice;
}

/* 恢复成刚建好的样子：登记表空、状态为录制中、录制流空。 */
static void
PrepareContext(void)
{
   memset(g_context_bytes, 0, sizeof g_context_bytes);
   g_ctx->hSelf.pDrvPrivate = g_context_bytes;
   g_ctx->hRTCoreLayer.handle = &g_ctx_token;
   g_ctx->um_callbacks = &g_callbacks;
   g_ctx->ddi_interface = D3DWDDM2_6_DDI_INTERFACE_VERSION;
   g_ctx->state = d3d10umd_thread::DC_STATE_RECORDING;
   StreamInit(StreamOf(g_ctx));
   g_amortized = 0;
   g_errors = 0;
   g_set_errors = 0;
   g_last_error = S_OK;
   g_logs = 0;
   g_res_holds = 0;
   g_srv_holds = 0;
   g_rtv_holds = 0;
   g_dsv_holds = 0;
   g_uav_holds = 0;
   g_released = 0;
   g_last_released = NULL;
}

/* ---- 假的策略：日志、分摊回调与引用 ----------------------------------------- */

static void
ReleaseResourceHold(void *object)
{
   ++g_released;
   g_last_released = object;
}

static void
ReleaseSrvHold(void *object)
{
   ++g_released;
   g_last_released = object;
}

static void
ReleaseRtvHold(void *object)
{
   ++g_released;
   g_last_released = object;
}

static void
ReleaseDsvHold(void *object)
{
   ++g_released;
   g_last_released = object;
}

static void
ReleaseUavHold(void *object)
{
   ++g_released;
   g_last_released = object;
}

static bool
HoldObject(DeferredContext *pCtx, void *object, void (*release)(void *))
{
   if (object == NULL)
      return true;
   return HoldAdd(StreamOf(pCtx), object, release) != HOLD_FAILED;
}

/* 单测的假资源：录制层的 SourceBytes 只取子资源的宽高深与格式的块大小，按立即
 * 上下文的资源对象指针查表。格式取真实值：R8G8B8A8 的块 4 字节、块宽 1（与
 * util_format_get_blocksize(R8G8B8A8_UNORM) 的值相同）。 */
#define TEST_RESOURCE_MAX 4

struct TestResource
{
   void *object;
   unsigned width;
   unsigned height;
   unsigned depth;
   unsigned block;
   unsigned block_width;
   /* 块高：压缩格式（BC1～BC7）为 4，行数按块行算（与驱动同用 BlockRowCount）；
    * 为 0 时按 1 算，未压缩格式的用例不必填。 */
   unsigned block_height;
   /* 延迟上下文上 Map 的几何：行距、层距与资源是否为动态。 */
   unsigned row_pitch;
   unsigned depth_pitch;
   bool dynamic;
   /* 视频格式资源（NV12、P010、YUY2、AYUV）：源数据跨度按 VideoFormat.h 的平面
    * 排法算，格式取 DXGI_FORMAT 的值。has_pipe 为假模拟资源没有 pipe 对象。 */
   bool video;
   unsigned dxgi_format;
   bool has_pipe;
};

static TestResource g_test_resources[TEST_RESOURCE_MAX];

/* 视频视图的假表：视图对象 → 它引用的表面资源。驱动里由
 * VideoDecoderOutputViewSurface / VideoProcessorViewSurface 取这个指针，单测按
 * 表项给出（表项由测试按视图的真实引用关系登记）。 */
#define TEST_VIDEO_VIEW_MAX 4

struct TestVideoView
{
   void *object;
   void *surface;
};

static TestVideoView g_test_video_views[TEST_VIDEO_VIEW_MAX];

/* 最近一次日志的原因串（拒绝原因由 Map 的判定给出，单测核对串里的关键词）。 */
static char g_last_log[256];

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
      (void)member;
      ++*log_count;
      ++g_logs;
      snprintf(g_last_log, sizeof g_last_log, "%s", reason != NULL ? reason : "?");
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
      ++g_res_holds;
      return HoldObject(pCtx, object, &ReleaseResourceHold);
   }

   static bool
   HoldShaderResourceView(DeferredContext *pCtx, const char *, void *object,
                          unsigned *)
   {
      ++g_srv_holds;
      return HoldObject(pCtx, object, &ReleaseSrvHold);
   }

   static bool
   HoldRenderTargetView(DeferredContext *pCtx, const char *, void *object,
                        unsigned *)
   {
      ++g_rtv_holds;
      return HoldObject(pCtx, object, &ReleaseRtvHold);
   }

   static bool
   HoldDepthStencilView(DeferredContext *pCtx, const char *, void *object,
                        unsigned *)
   {
      ++g_dsv_holds;
      return HoldObject(pCtx, object, &ReleaseDsvHold);
   }

   static bool
   HoldUnorderedAccessView(DeferredContext *pCtx, const char *, void *object,
                           unsigned *)
   {
      ++g_uav_holds;
      return HoldObject(pCtx, object, &ReleaseUavHold);
   }

   static unsigned long long
   SourceBytes(DeferredContext *pCtx, const char *member,
               D3D10DDI_HRESOURCE resource, UINT subresource,
               const D3D10_DDI_BOX *box, UINT row_pitch, UINT depth_pitch,
               unsigned *log_count)
   {
      const TestResource *test = NULL;
      unsigned width;
      unsigned height;
      unsigned depth;
      unsigned long long row_bytes;
      unsigned long long span;
      char why[192];

      (void)subresource;
      for (unsigned i = 0; i < TEST_RESOURCE_MAX; ++i) {
         if (g_test_resources[i].object == resource.pDrvPrivate)
            test = &g_test_resources[i];
      }
      if (test == NULL) {
         snprintf(why, sizeof why,
                  "member=%s resource=%p: not in the test resource table",
                  member != NULL ? member : "?", resource.pDrvPrivate);
         Log(pCtx, member, why, log_count);
         return 0;
      }
      /* 无 pipe 对象：驱动算不出跨度，写一行原因、按空载荷录。 */
      if (!test->has_pipe) {
         snprintf(why, sizeof why,
                  "member=%s resource=%p: the resource has no pipe object; the "
                  "source data span can not be sized and is recorded empty",
                  member != NULL ? member : "?", resource.pDrvPrivate);
         Log(pCtx, member, why, log_count);
         return 0;
      }

      /* 视频格式：按 vfmtInitialDataPlane 的平面排法（色度从 RowPitch × 框高起，
       * 行数按子采样比）算跨度，与立即路径 VideoResourceUpdateSubResourceUP 的
       * 读法相同。 */
      if (test->video) {
         const struct VfmtInfo *info = vfmtGetInfo(test->dxgi_format);
         struct VfmtCopyBox pixels;
         struct VfmtCopyBox planes[2];
         struct VfmtReject rej;
         struct VfmtInitPlane src_planes[2];
         unsigned long long video_span = 0;
         uint32_t num_planes;
         uint32_t p;

         if (info == NULL) {
            snprintf(why, sizeof why,
                     "member=%s format=%u: not a video format",
                     member != NULL ? member : "?", test->dxgi_format);
            Log(pCtx, member, why, log_count);
            return 0;
         }
         if (box != NULL) {
            pixels.x = (uint32_t)box->left;
            pixels.y = (uint32_t)box->top;
            pixels.w = (uint32_t)(box->right - box->left);
            pixels.h = (uint32_t)(box->bottom - box->top);
         } else {
            pixels.x = 0;
            pixels.y = 0;
            pixels.w = test->width;
            pixels.h = test->height;
         }
         num_planes = vfmtSplitCopyBox(info, &pixels, test->width, test->height,
                                       planes, &rej);
         if (rej.rejected) {
            snprintf(why, sizeof why,
                     "member=%s format=%u box=(%u,%u,%u,%u): odd or out-of-plane; "
                     "the upload reads no source data",
                     member != NULL ? member : "?", test->dxgi_format, pixels.x,
                     pixels.y, pixels.w, pixels.h);
            Log(pCtx, member, why, log_count);
            return 0;
         }
         for (p = 0; p < num_planes; ++p) {
            if (vfmtUploadPlane(info, &pixels, row_pitch, p, &src_planes[p]) !=
                VFMT_INIT_OK) {
               snprintf(why, sizeof why,
                        "member=%s format=%u plane=%u row_pitch=%u: the row pitch "
                        "is short for this plane; the upload reads no source data",
                        member != NULL ? member : "?", test->dxgi_format, p,
                        row_pitch);
               Log(pCtx, member, why, log_count);
               return 0;
            }
            const unsigned long long tail =
               src_planes[p].offset +
               (src_planes[p].rows > 0
                   ? (unsigned long long)(src_planes[p].rows - 1) * row_pitch +
                        src_planes[p].row_bytes
                   : 0ull);

            if (tail > video_span)
               video_span = tail;
         }
         if (video_span > 0xFFFFFFFFull) {
            snprintf(why, sizeof why,
                     "member=%s resource=%p span=%llu: the source data span "
                     "exceeds the 4 GiB record limit and is recorded empty",
                     member != NULL ? member : "?", resource.pDrvPrivate,
                     video_span);
            Log(pCtx, member, why, log_count);
            return 0;
         }
         return video_span;
      }

      if (box != NULL) {
         /* 空框与倒置框不读源数据（与驱动的 SourceBytes 相同）。 */
         if (box->right <= box->left || box->bottom <= box->top ||
             box->back <= box->front) {
            snprintf(why, sizeof why,
                     "member=%s resource=%p: the box is empty or inverted; no "
                     "source data is recorded",
                     member != NULL ? member : "?", resource.pDrvPrivate);
            Log(pCtx, member, why, log_count);
            return 0;
         }
         width = (unsigned)(box->right - box->left);
         height = (unsigned)(box->bottom - box->top);
         depth = (unsigned)(box->back - box->front);
      } else {
         width = test->width;
         height = test->height;
         depth = test->depth;
      }
      row_bytes = (unsigned long long)((width + test->block_width - 1) /
                                      test->block_width) * test->block;
      /* 行数按块行算，驱动与这里用同一个 BlockRowCount。 */
      const unsigned rows = BlockRowCount(height, test->block_height);
      span = (unsigned long long)(depth > 0 ? depth - 1 : 0) * depth_pitch +
             (unsigned long long)(rows > 0 ? rows - 1 : 0) * row_pitch +
             (rows > 0 ? row_bytes : 0u);
      if (span > 0xFFFFFFFFull) {
         snprintf(why, sizeof why,
                  "member=%s resource=%p span=%llu: the source data span exceeds "
                  "the 4 GiB record limit and is recorded empty",
                  member != NULL ? member : "?", resource.pDrvPrivate, span);
         Log(pCtx, member, why, log_count);
         return 0;
      }
      return span;
   }

   /* 视频视图引用的表面资源：按视图对象查假表，给表面加一份引用（与驱动一样经
    * 视图的类型取表面）。表里没有或表面为空时写原因、不加引用。 */
   static bool
   HoldVideoView(DeferredContext *pCtx, const char *member, unsigned view_type,
                 void *object, unsigned *log_count)
   {
      void *surface = NULL;
      char why[192];

      for (unsigned i = 0; i < TEST_VIDEO_VIEW_MAX; ++i) {
         if (g_test_video_views[i].object == object &&
             g_test_video_views[i].surface != NULL)
            surface = g_test_video_views[i].surface;
      }
      if (surface == NULL) {
         snprintf(why, sizeof why,
                  "member=%s view=%p type=%u: the view has no live surface; no "
                  "reference is recorded", member != NULL ? member : "?", object,
                  view_type);
         Log(pCtx, member, why, log_count);
         return false;
      }
      ++g_res_holds;
      return HoldObject(pCtx, surface, &ReleaseResourceHold);
   }

   /* 一次映射的几何：按立即上下文的资源对象查假资源表，给出该资源的行距、层距、
    * 行内有效字节数、行数与层数，以及是否为动态。 */
   static MapInfoAnswer
   MapInfo(DeferredContext *pCtx, const char *member, D3D10DDI_HRESOURCE resource,
           UINT subresource, unsigned *log_count)
   {
      MapInfoAnswer answer = { false, { 0u, 0u, 0u, 0u, 0u, false },
                               "not in the test resource table" };
      const TestResource *test = NULL;
      char why[160];

      (void)subresource;
      for (unsigned i = 0; i < TEST_RESOURCE_MAX; ++i) {
         if (g_test_resources[i].object == resource.pDrvPrivate)
            test = &g_test_resources[i];
      }
      if (test == NULL) {
         snprintf(why, sizeof why,
                  "member=%s resource=%p: not in the test resource table",
                  member != NULL ? member : "?", resource.pDrvPrivate);
         Log(pCtx, member, why, log_count);
         return answer;
      }
      answer.geometry.row_pitch = test->row_pitch;
      answer.geometry.depth_pitch = test->depth_pitch;
      answer.geometry.row_bytes =
         (unsigned)((test->width + test->block_width - 1) / test->block_width) *
         test->block;
      /* 行数按块行算（驱动的 DcMap.cpp 用同一个 BlockRowCount）。 */
      answer.geometry.height = BlockRowCount(test->height, test->block_height);
      answer.geometry.depth = test->depth;
      answer.geometry.dynamic = test->dynamic;
      answer.ok = true;
      return answer;
   }
};

/* ---- 假的立即上下文原实现：把收到的实参记下来 ------------------------------ */

/* 一条捕获的调用。call 是调用种类；u 是整参数；f 是浮点参数；h 是句柄里的对象
 * 指针与数组元素。清零之后再填，比较时整条比较即可。 */
struct Capture
{
   unsigned call;
   UINT u[24];
   FLOAT f[20];
   void *h[10];
};

enum CaptureCall {
   CALL_PS_SET_SHADER_RESOURCES = 0,
   CALL_SET_RENDER_TARGETS,
   CALL_IA_SET_VERTEX_BUFFERS,
   CALL_SET_VIEWPORTS,
   CALL_PS_SET_SHADER,
   CALL_PS_SET_SAMPLERS,
   CALL_DRAW,
   CALL_DRAW_INDEXED_INSTANCED,
   CALL_CLEAR_VIEW,
   CALL_CLEAR_RENDER_TARGET_VIEW,
   CALL_CLEAR_DEPTH_STENCIL_VIEW,
   CALL_CLEAR_UAV_UINT,
   CALL_CLEAR_UAV_FLOAT,
   CALL_SET_MARKER_MODE,
   CALL_IA_SET_TOPOLOGY,
   CALL_DISCARD,
   CALL_COPY_TILES,
   CALL_COPY_TILE_MAPPINGS,
   CALL_RESIZE_TILE_POOL,
};

#define CAPTURE_MAX 4096

static Capture g_capture[CAPTURE_MAX];
static unsigned g_capture_count;

static Capture *
AddCapture(unsigned call)
{
   Capture *entry;

   if (g_capture_count >= CAPTURE_MAX)
      return NULL;
   entry = &g_capture[g_capture_count];
   memset(entry, 0, sizeof *entry);
   entry->call = call;
   ++g_capture_count;
   return entry;
}

static void APIENTRY
FakePsSetShaderResources(D3D10DDI_HDEVICE hDevice, UINT start_slot,
                         UINT count,
                         const D3D10DDI_HSHADERRESOURCEVIEW *views)
{
   Capture *entry = AddCapture(CALL_PS_SET_SHADER_RESOURCES);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = start_slot;
   entry->u[1] = count;
   for (unsigned i = 0; i < count && i < 6; ++i)
      entry->h[i] = views != NULL ? views[i].pDrvPrivate : NULL;
}

static void APIENTRY
FakeSetRenderTargets(D3D10DDI_HDEVICE hDevice,
                     const D3D10DDI_HRENDERTARGETVIEW *rtvs, UINT num_rtv,
                     UINT clear_slots, D3D10DDI_HDEPTHSTENCILVIEW dsv,
                     const D3D11DDI_HUNORDEREDACCESSVIEW *uavs,
                     const UINT *uav_counts, UINT uav_start, UINT num_uav,
                     UINT uav_range_start, UINT uav_range_size)
{
   Capture *entry = AddCapture(CALL_SET_RENDER_TARGETS);
   unsigned n;

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = num_rtv;
   entry->u[1] = clear_slots;
   entry->u[2] = uav_start;
   entry->u[3] = num_uav;
   entry->u[4] = uav_range_start;
   entry->u[5] = uav_range_size;
   n = uavs != NULL ? num_uav : 0u;
   entry->u[6] = uav_counts != NULL ? (UINT)uav_counts[0] : 0xFFFFFFFFu;
   for (unsigned i = 0; i < num_rtv && i < 2; ++i)
      entry->h[i] = rtvs != NULL ? rtvs[i].pDrvPrivate : NULL;
   entry->h[2] = dsv.pDrvPrivate;
   for (unsigned i = 0; i < n && i < 4; ++i)
      entry->h[3 + i] = uavs[i].pDrvPrivate;
}

static void APIENTRY
FakeIaSetVertexBuffers(D3D10DDI_HDEVICE hDevice, UINT start_slot, UINT count,
                       const D3D10DDI_HRESOURCE *buffers,
                       const UINT *strides, const UINT *offsets)
{
   Capture *entry = AddCapture(CALL_IA_SET_VERTEX_BUFFERS);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = start_slot;
   entry->u[1] = count;
   for (unsigned i = 0; i < count && i < 2; ++i) {
      entry->h[i] = buffers != NULL ? buffers[i].pDrvPrivate : NULL;
      entry->u[2 + i] = strides != NULL ? strides[i] : 0u;
      entry->u[4 + i] = offsets != NULL ? offsets[i] : 0u;
   }
}

static void APIENTRY
FakeSetViewports(D3D10DDI_HDEVICE hDevice, UINT count, UINT clear_count,
                 const D3D10_DDI_VIEWPORT *viewports)
{
   Capture *entry = AddCapture(CALL_SET_VIEWPORTS);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = count;
   entry->u[1] = clear_count;
   for (unsigned i = 0; i < count && i < 2; ++i) {
      entry->f[i * 6 + 0] = viewports[i].TopLeftX;
      entry->f[i * 6 + 1] = viewports[i].TopLeftY;
      entry->f[i * 6 + 2] = viewports[i].Width;
      entry->f[i * 6 + 3] = viewports[i].Height;
      entry->f[i * 6 + 4] = viewports[i].MinDepth;
      entry->f[i * 6 + 5] = viewports[i].MaxDepth;
   }
}

static void APIENTRY
FakePsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER shader)
{
   Capture *entry = AddCapture(CALL_PS_SET_SHADER);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->h[0] = shader.pDrvPrivate;
}

static void APIENTRY
FakePsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT start_slot, UINT count,
                  const D3D10DDI_HSAMPLER *samplers)
{
   Capture *entry = AddCapture(CALL_PS_SET_SAMPLERS);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = start_slot;
   entry->u[1] = count;
   for (unsigned i = 0; i < count && i < 6; ++i)
      entry->h[i] = samplers != NULL ? samplers[i].pDrvPrivate : NULL;
}

static void APIENTRY
FakeDraw(D3D10DDI_HDEVICE hDevice, UINT vertex_count, UINT start_vertex)
{
   Capture *entry = AddCapture(CALL_DRAW);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = vertex_count;
   entry->u[1] = start_vertex;
}

static void APIENTRY
FakeDrawIndexedInstanced(D3D10DDI_HDEVICE hDevice, UINT index_count,
                         UINT instance_count, UINT start_index, INT base_vertex,
                         UINT start_instance)
{
   Capture *entry = AddCapture(CALL_DRAW_INDEXED_INSTANCED);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = index_count;
   entry->u[1] = instance_count;
   entry->u[2] = start_index;
   entry->u[3] = (UINT)base_vertex;
   entry->u[4] = start_instance;
}

static void APIENTRY
FakeClearRenderTargetView(D3D10DDI_HDEVICE hDevice,
                          D3D10DDI_HRENDERTARGETVIEW rtv, FLOAT *color)
{
   Capture *entry = AddCapture(CALL_CLEAR_RENDER_TARGET_VIEW);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->h[0] = rtv.pDrvPrivate;
   for (unsigned i = 0; i < 4; ++i)
      entry->f[i] = color != NULL ? color[i] : 0.0f;
}

static void APIENTRY
FakeClearView(D3D10DDI_HDEVICE hDevice, D3D11DDI_HANDLETYPE view_type,
              VOID *view, const FLOAT *color, const D3D10_DDI_RECT *rects,
              UINT num_rects)
{
   Capture *entry = AddCapture(CALL_CLEAR_VIEW);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = (UINT)view_type;
   entry->u[1] = num_rects;
   entry->h[0] = view;
   for (unsigned i = 0; i < 4; ++i)
      entry->f[i] = color != NULL ? color[i] : 0.0f;
   for (unsigned i = 0; i < num_rects && i < 3; ++i) {
      entry->u[2 + i * 4 + 0] = (UINT)rects[i].left;
      entry->u[2 + i * 4 + 1] = (UINT)rects[i].top;
      entry->u[2 + i * 4 + 2] = (UINT)rects[i].right;
      entry->u[2 + i * 4 + 3] = (UINT)rects[i].bottom;
   }
}

/* 系统内存上传的实参。source 指向录制流里的源数据拷贝，测试在重放之后按它读回
 * 内容（重放时录制的块链仍然有效）。 */
struct UpdateSubresourceCapture
{
   void *dst;
   UINT subresource;
   BOOL has_box;
   LONG box[6];
   UINT row_pitch;
   UINT depth_pitch;
   UINT copy_flags;
   const void *source;
};

static UpdateSubresourceCapture g_up;
static unsigned g_up_calls;

static void APIENTRY
FakeUpdateSubresourceUP(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE dst,
                        UINT subresource, const D3D10_DDI_BOX *box,
                        const VOID *source, UINT row_pitch, UINT depth_pitch,
                        UINT copy_flags)
{
   (void)hDevice;
   memset(&g_up, 0, sizeof g_up);
   g_up.dst = dst.pDrvPrivate;
   g_up.subresource = subresource;
   g_up.has_box = box != NULL ? TRUE : FALSE;
   if (box != NULL) {
      g_up.box[0] = box->left;
      g_up.box[1] = box->top;
      g_up.box[2] = box->front;
      g_up.box[3] = box->right;
      g_up.box[4] = box->bottom;
      g_up.box[5] = box->back;
   }
   g_up.row_pitch = row_pitch;
   g_up.depth_pitch = depth_pitch;
   g_up.copy_flags = copy_flags;
   g_up.source = source;
   ++g_up_calls;
}

/* 平铺映射更新的实参：两块区域与两个范围。 */
struct TileMappingCapture
{
   void *tiled;
   void *pool;
   UINT num_regions;
   UINT num_ranges;
   UINT flags;
   D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE coords[2];
   D3DWDDM1_3DDI_TILE_REGION_SIZE sizes[2];
   UINT range_flags[2];
   UINT pool_offsets[2];
   UINT range_tile_counts[2];
};

static TileMappingCapture g_tilemap;
static unsigned g_tilemap_calls;

static void APIENTRY
FakeUpdateTileMappings(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE tiled, UINT num_regions,
   const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *coords,
   const D3DWDDM1_3DDI_TILE_REGION_SIZE *sizes, D3D10DDI_HRESOURCE pool,
   UINT num_ranges, const UINT *range_flags, const UINT *pool_offsets,
   const UINT *range_tile_counts, UINT flags)
{
   (void)hDevice;
   memset(&g_tilemap, 0, sizeof g_tilemap);
   g_tilemap.tiled = tiled.pDrvPrivate;
   g_tilemap.pool = pool.pDrvPrivate;
   g_tilemap.num_regions = num_regions;
   g_tilemap.num_ranges = num_ranges;
   g_tilemap.flags = flags;
   for (unsigned i = 0; i < num_regions && i < 2; ++i) {
      g_tilemap.coords[i] = coords[i];
      g_tilemap.sizes[i] = sizes[i];
   }
   for (unsigned i = 0; i < num_ranges && i < 2; ++i) {
      g_tilemap.range_flags[i] = range_flags[i];
      g_tilemap.pool_offsets[i] = pool_offsets[i];
      g_tilemap.range_tile_counts[i] = range_tile_counts[i];
   }
   ++g_tilemap_calls;
}

/* 块上传的实参：源数据指针与块数。源数据同样是录制流里的拷贝。 */
static const void *g_update_tiles_source;
static UINT g_update_tiles_num_tiles;
static unsigned g_update_tiles_calls;

static void APIENTRY
FakeUpdateTiles(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE tiled,
                const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *coord,
                const D3DWDDM1_3DDI_TILE_REGION_SIZE *size,
                const VOID *source, UINT flags)
{
   (void)hDevice;
   (void)tiled;
   (void)coord;
   (void)flags;
   g_update_tiles_source = source;
   g_update_tiles_num_tiles = size != NULL ? size->NumTiles : 0u;
   ++g_update_tiles_calls;
}

/* 平铺资源屏障的实参：两个类型与两个句柄。 */
static UINT g_barrier_before_type;
static UINT g_barrier_after_type;
static void *g_barrier_before;
static void *g_barrier_after;
static unsigned g_barrier_calls;

static void APIENTRY
FakeTiledResourceBarrier(D3D10DDI_HDEVICE hDevice,
                         D3D11DDI_HANDLETYPE before_type, VOID *before,
                         D3D11DDI_HANDLETYPE after_type, VOID *after)
{
   (void)hDevice;
   g_barrier_before_type = (UINT)before_type;
   g_barrier_before = before;
   g_barrier_after_type = (UINT)after_type;
   g_barrier_after = after;
   ++g_barrier_calls;
}

/* 假的立即上下文 Map/Unmap：记下次数、映射类型、资源与子资源，给出固定的一块存储；
 * Unmap 时记下那一刻映射区开头的 4 字节，核对写回的次序（不在这里清零，否则看不出
 * 两条写回是先后的哪一条）。 */
static unsigned g_map_calls;
static unsigned g_unmap_calls;
static D3D10_DDI_MAP g_map_types[8];
static unsigned g_map_snapshot[8];
static void *g_map_resource;
static UINT g_map_subresource;
alignas(16) static unsigned char g_map_store[512];
static UINT g_map_store_row_pitch;

static void APIENTRY
FakeResourceMap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                UINT SubResource, D3D10_DDI_MAP DDIMap, UINT Flags,
                D3D10DDI_MAPPED_SUBRESOURCE *pMappedSubResource)
{
   (void)hDevice;
   (void)Flags;
   if (g_map_calls < 8u)
      g_map_types[g_map_calls] = DDIMap;
   ++g_map_calls;
   g_map_resource = hResource.pDrvPrivate;
   g_map_subresource = SubResource;
   pMappedSubResource->pData = g_map_store;
   pMappedSubResource->RowPitch = g_map_store_row_pitch;
   pMappedSubResource->DepthPitch = g_map_store_row_pitch;
}

static void APIENTRY
FakeResourceUnmap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                  UINT SubResource)
{
   (void)hDevice;
   (void)hResource;
   (void)SubResource;
   if (g_unmap_calls < 8u)
      g_map_snapshot[g_unmap_calls] = *(unsigned *)g_map_store;
   ++g_unmap_calls;
}

/* 立即上下文的原实现表（重放用它，直接调用也用它）。 */
static D3DWDDM2_6DDI_DEVICEFUNCS g_immediate;

/* 其余入口的实参：SetMarkerMode、ClearDepthStencilView、两个 ClearUnorderedAccessView、
 * Discard、CopyTiles、CopyTileMappings 与 ResizeTilePool。 */
struct ExtraCapture
{
   D3D10DDI_HDEPTHSTENCILVIEW dsv;
   UINT dsv_flags;
   FLOAT depth;
   UINT8 stencil;
   D3D11DDI_HUNORDEREDACCESSVIEW uav;
   UINT uav_ints[4];
   FLOAT uav_floats[4];
   D3DWDDM1_3DDI_MARKER_TYPE marker_type;
   UINT marker_flags;
   D3D10_DDI_PRIMITIVE_TOPOLOGY topology;
   D3D10DDI_HRESOURCE tiled;
   D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE coord;
   D3DWDDM1_3DDI_TILE_REGION_SIZE size;
   D3D10DDI_HRESOURCE buffer;
   UINT64 buffer_start;
   D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE src_coord;
   D3D10DDI_HRESOURCE dst;
   D3D10DDI_HRESOURCE src;
   UINT copy_flags;
   D3D10DDI_HRESOURCE pool;
   UINT64 new_size;
};

static ExtraCapture g_extra;
static unsigned g_extra_calls;

static void APIENTRY
FakeClearDepthStencilView(D3D10DDI_HDEVICE hDevice,
                          D3D10DDI_HDEPTHSTENCILVIEW dsv, UINT flags,
                          FLOAT depth, UINT8 stencil)
{
   (void)hDevice;
   g_extra.dsv = dsv;
   g_extra.dsv_flags = flags;
   g_extra.depth = depth;
   g_extra.stencil = stencil;
   ++g_extra_calls;
}

static void APIENTRY
FakeClearUnorderedAccessViewUint(D3D10DDI_HDEVICE hDevice,
                                 D3D11DDI_HUNORDEREDACCESSVIEW uav,
                                 const UINT *values)
{
   (void)hDevice;
   g_extra.uav = uav;
   for (unsigned i = 0; i < 4; ++i)
      g_extra.uav_ints[i] = values != NULL ? values[i] : 0u;
   ++g_extra_calls;
}

static void APIENTRY
FakeClearUnorderedAccessViewFloat(D3D10DDI_HDEVICE hDevice,
                                  D3D11DDI_HUNORDEREDACCESSVIEW uav,
                                  const FLOAT *values)
{
   (void)hDevice;
   g_extra.uav = uav;
   for (unsigned i = 0; i < 4; ++i)
      g_extra.uav_floats[i] = values != NULL ? values[i] : 0.0f;
   ++g_extra_calls;
}

static void APIENTRY
FakeSetMarkerMode(D3D10DDI_HDEVICE hDevice,
                  D3DWDDM1_3DDI_MARKER_TYPE marker_type, UINT flags)
{
   (void)hDevice;
   g_extra.marker_type = marker_type;
   g_extra.marker_flags = flags;
   ++g_extra_calls;
}

static void APIENTRY
FakeIaSetTopology(D3D10DDI_HDEVICE hDevice,
                  D3D10_DDI_PRIMITIVE_TOPOLOGY topology)
{
   (void)hDevice;
   g_extra.topology = topology;
   ++g_extra_calls;
}

static void APIENTRY
FakeDiscard(D3D10DDI_HDEVICE hDevice, D3D11DDI_HANDLETYPE handle_type,
            VOID *object, const D3D10_DDI_RECT *rects, UINT num_rects)
{
   Capture *entry = AddCapture(CALL_DISCARD);

   (void)hDevice;
   if (entry == NULL)
      return;
   entry->u[0] = (UINT)handle_type;
   entry->u[1] = num_rects;
   entry->h[0] = object;
   for (unsigned i = 0; i < num_rects && i < 1; ++i) {
      entry->u[2] = (UINT)rects[i].left;
      entry->u[3] = (UINT)rects[i].top;
      entry->u[4] = (UINT)rects[i].right;
      entry->u[5] = (UINT)rects[i].bottom;
   }
}

static void APIENTRY
FakeCopyTiles(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE tiled,
              const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *coord,
              const D3DWDDM1_3DDI_TILE_REGION_SIZE *size, D3D10DDI_HRESOURCE buffer,
              UINT64 buffer_start, UINT flags)
{
   (void)hDevice;
   g_extra.tiled = tiled;
   if (coord != NULL)
      g_extra.coord = *coord;
   if (size != NULL)
      g_extra.size = *size;
   g_extra.buffer = buffer;
   g_extra.buffer_start = buffer_start;
   g_extra.copy_flags = flags;
   ++g_extra_calls;
}

static void APIENTRY
FakeCopyTileMappings(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE dst,
                     const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *dst_coord,
                     D3D10DDI_HRESOURCE src,
                     const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *src_coord,
                     const D3DWDDM1_3DDI_TILE_REGION_SIZE *size, UINT flags)
{
   (void)hDevice;
   g_extra.dst = dst;
   g_extra.src = src;
   if (dst_coord != NULL)
      g_extra.coord = *dst_coord;
   if (src_coord != NULL)
      g_extra.src_coord = *src_coord;
   if (size != NULL)
      g_extra.size = *size;
   g_extra.copy_flags = flags;
   ++g_extra_calls;
}

static void APIENTRY
FakeResizeTilePool(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE pool,
                   UINT64 new_size)
{
   (void)hDevice;
   g_extra.pool = pool;
   g_extra.new_size = new_size;
   ++g_extra_calls;
}

static void
InstallImmediate(void)
{
   memset(&g_immediate, 0, sizeof g_immediate);
   g_immediate.pfnPsSetShaderResources = &FakePsSetShaderResources;
   g_immediate.pfnSetRenderTargets = &FakeSetRenderTargets;
   g_immediate.pfnIaSetVertexBuffers = &FakeIaSetVertexBuffers;
   g_immediate.pfnSetViewports = &FakeSetViewports;
   g_immediate.pfnPsSetShader = &FakePsSetShader;
   g_immediate.pfnPsSetSamplers = &FakePsSetSamplers;
   g_immediate.pfnDraw = &FakeDraw;
   g_immediate.pfnDrawIndexedInstanced = &FakeDrawIndexedInstanced;
   g_immediate.pfnClearRenderTargetView = &FakeClearRenderTargetView;
   g_immediate.pfnClearView = &FakeClearView;
   g_immediate.pfnResourceUpdateSubresourceUP = &FakeUpdateSubresourceUP;
   g_immediate.pfnDefaultConstantBufferUpdateSubresourceUP = &FakeUpdateSubresourceUP;
   g_immediate.pfnUpdateTileMappings = &FakeUpdateTileMappings;
   g_immediate.pfnUpdateTiles = &FakeUpdateTiles;
   g_immediate.pfnTiledResourceBarrier = &FakeTiledResourceBarrier;
   g_immediate.pfnResourceMap = &FakeResourceMap;
   g_immediate.pfnResourceUnmap = &FakeResourceUnmap;
   g_immediate.pfnClearDepthStencilView = &FakeClearDepthStencilView;
   g_immediate.pfnClearUnorderedAccessViewUint =
      &FakeClearUnorderedAccessViewUint;
   g_immediate.pfnClearUnorderedAccessViewFloat =
      &FakeClearUnorderedAccessViewFloat;
   g_immediate.pfnSetMarkerMode = &FakeSetMarkerMode;
   g_immediate.pfnIaSetTopology = &FakeIaSetTopology;
   g_immediate.pfnDiscard = &FakeDiscard;
   g_immediate.pfnCopyTiles = &FakeCopyTiles;
   g_immediate.pfnCopyTileMappings = &FakeCopyTileMappings;
   g_immediate.pfnResizeTilePool = &FakeResizeTilePool;
}

/* ---- 本地句柄：句柄区里只放立即上下文对象的指针 ----------------------------- */

#define REGION_MAX 16
alignas(void *) static unsigned char g_regions[REGION_MAX][sizeof(void *)];
static unsigned g_region_count;

template <class H>
static H
LocalHandle(void *object)
{
   H handle;
   unsigned char *region;

   if (g_region_count >= REGION_MAX)
      g_region_count = 0;
   region = g_regions[g_region_count++];
   memset(region, 0, sizeof g_regions[0]);
   ((void **)region)[0] = object;
   handle.pDrvPrivate = region;
   return handle;
}

/* ---- 延迟上下文的表：先按分类填，再接入录制入口 ----------------------------- */

static D3DWDDM2_6DDI_DEVICEFUNCS g_dc_table;

static void
InstallRecordTable(void)
{
   d3d10umd_dc::FillContextTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table,
                                                                        g_ctx);
   FillRecordTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table);
   FillMapTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table);
}

/* ---- 一、重放的实参与立即上下文直接调用逐字段相同 --------------------------- */

static int g_object[16];

static void
RunDirect(UINT start_slot, UINT count, const D3D10DDI_HSHADERRESOURCEVIEW *views,
          D3D10DDI_HDEPTHSTENCILVIEW dsv, D3D10DDI_HSHADER shader)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();

   g_capture_count = 0;
   g_immediate.pfnPsSetShaderResources(hDevice, start_slot, count, views);
   {
      const D3D10DDI_HRENDERTARGETVIEW rtvs[2] = {
         D3D10DDI_HRENDERTARGETVIEW{ (void *)&g_object[0] },
         D3D10DDI_HRENDERTARGETVIEW{ (void *)&g_object[1] },
      };
      const D3D11DDI_HUNORDEREDACCESSVIEW uavs[1] = {
         D3D11DDI_HUNORDEREDACCESSVIEW{ (void *)&g_object[2] },
      };
      const UINT counts[1] = { 0xFFFFFFFFu };

      g_immediate.pfnSetRenderTargets(hDevice, rtvs, 2, 1, dsv, uavs, counts, 2,
                                      1, 4, 8);
   }
   {
      const D3D10DDI_HRESOURCE buffers[2] = {
         D3D10DDI_HRESOURCE{ (void *)&g_object[3] },
         D3D10DDI_HRESOURCE{ (void *)&g_object[4] },
      };
      const UINT strides[2] = { 16, 32 };
      const UINT offsets[2] = { 0, 4 };

      g_immediate.pfnIaSetVertexBuffers(hDevice, 0, 2, buffers, strides, offsets);
   }
   {
      D3D10_DDI_VIEWPORT viewports[2];

      memset(viewports, 0, sizeof viewports);
      viewports[0].TopLeftX = 1.5f;
      viewports[0].TopLeftY = 2.5f;
      viewports[0].Width = 640.0f;
      viewports[0].Height = 480.0f;
      viewports[0].MinDepth = 0.25f;
      viewports[0].MaxDepth = 0.75f;
      viewports[1].TopLeftX = 3.0f;
      viewports[1].TopLeftY = 4.0f;
      viewports[1].Width = 320.0f;
      viewports[1].Height = 200.0f;
      viewports[1].MinDepth = 0.0f;
      viewports[1].MaxDepth = 1.0f;
      g_immediate.pfnSetViewports(hDevice, 2, 1, viewports);
   }
   g_immediate.pfnPsSetShader(hDevice, shader);
}

static void
RunRecorded(UINT start_slot, UINT count,
            const D3D10DDI_HSHADERRESOURCEVIEW *views,
            D3D10DDI_HDEPTHSTENCILVIEW dsv, const D3D10_DDI_VIEWPORT *viewports)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();

   g_dc_table.pfnPsSetShaderResources(hDevice, start_slot, count, views);
   {
      const D3D10DDI_HRENDERTARGETVIEW rtvs[2] = {
         LocalHandle<D3D10DDI_HRENDERTARGETVIEW>(&g_object[0]),
         LocalHandle<D3D10DDI_HRENDERTARGETVIEW>(&g_object[1]),
      };
      const D3D11DDI_HUNORDEREDACCESSVIEW uavs[1] = {
         LocalHandle<D3D11DDI_HUNORDEREDACCESSVIEW>(&g_object[2]),
      };
      const UINT counts[1] = { 0xFFFFFFFFu };

      g_dc_table.pfnSetRenderTargets(hDevice, rtvs, 2, 1, dsv, uavs, counts, 2, 1,
                                     4, 8);
   }
   {
      const D3D10DDI_HRESOURCE buffers[2] = {
         LocalHandle<D3D10DDI_HRESOURCE>(&g_object[3]),
         LocalHandle<D3D10DDI_HRESOURCE>(&g_object[4]),
      };
      const UINT strides[2] = { 16, 32 };
      const UINT offsets[2] = { 0, 4 };

      g_dc_table.pfnIaSetVertexBuffers(hDevice, 0, 2, buffers, strides, offsets);
   }
   g_dc_table.pfnSetViewports(hDevice, 2, 1, viewports);
   g_dc_table.pfnPsSetShader(hDevice,
                             LocalHandle<D3D10DDI_HSHADER>(&g_object[5]));
}

static void
test_replay_matches_direct(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HSHADERRESOURCEVIEW direct_views[3];
   D3D10DDI_HSHADERRESOURCEVIEW local_views[3];
   D3D10_DDI_VIEWPORT viewports[2];
   Capture direct[8];
   Capture replayed[8];
   bool ok = false;
   unsigned count;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;

   for (unsigned i = 0; i < 3; ++i) {
      direct_views[i].pDrvPrivate = i == 2 ? NULL : (void *)&g_object[8 + i];
      local_views[i] = i == 2 ? D3D10DDI_HSHADERRESOURCEVIEW{ NULL }
                              : LocalHandle<D3D10DDI_HSHADERRESOURCEVIEW>(
                                   &g_object[8 + i]);
   }

   memset(viewports, 0, sizeof viewports);
   viewports[0].TopLeftX = 1.5f;
   viewports[0].TopLeftY = 2.5f;
   viewports[0].Width = 640.0f;
   viewports[0].Height = 480.0f;
   viewports[0].MinDepth = 0.25f;
   viewports[0].MaxDepth = 0.75f;
   viewports[1].TopLeftX = 3.0f;
   viewports[1].TopLeftY = 4.0f;
   viewports[1].Width = 320.0f;
   viewports[1].Height = 200.0f;
   viewports[1].MinDepth = 0.0f;
   viewports[1].MaxDepth = 1.0f;

   /* 直接调用：立即上下文收立即上下文的句柄。 */
   RunDirect(2, 3, direct_views, D3D10DDI_HDEPTHSTENCILVIEW{ (void *)&g_object[10] },
             D3D10DDI_HSHADER{ (void *)&g_object[5] });
   count = g_capture_count;
   memcpy(direct, g_capture, sizeof(Capture) * count);

   /* 录制：延迟上下文收本地句柄；录完重放到同一张原实现表。 */
   g_capture_count = 0;
   RunRecorded(2, 3, local_views, LocalHandle<D3D10DDI_HDEPTHSTENCILVIEW>(&g_object[10]),
               viewports);
   CHECK(StreamOf(g_ctx)->records == 5u);
   CHECK(StreamOf(g_ctx)->failed == false);
   CHECK(g_errors == 0u);

   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 5u);
   CHECK(ok);
   memcpy(replayed, g_capture, sizeof(Capture) * g_capture_count);
   CHECK(g_capture_count == count);

   for (unsigned i = 0; i < count; ++i)
      CHECK(memcmp(&direct[i], &replayed[i], sizeof(Capture)) == 0);

   /* 引用：两个非空的着色器资源视图、两个渲染目标、一个深度模板、一个可读写
 视图、两个顶点缓冲各一份；着色器不加引用。 */
   CHECK(g_res_holds == 2u);
   CHECK(g_srv_holds == 2u);
   CHECK(g_rtv_holds == 2u);
   CHECK(g_dsv_holds == 1u);
   CHECK(g_uav_holds == 1u);
   CHECK(StreamOf(g_ctx)->holds_count == 8u);

   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 8u);
   CHECK(StreamOf(g_ctx)->holds_count == 0u);
}

/* ---- 二、记录格式与块分配 --------------------------------------------------- */

static void
test_record_format(void)
{
   D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HSAMPLER local_samplers[2];
   D3D10DDI_HRESOURCE local_buffer;
   RecordBlock *block;
   unsigned records = 0;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;

   local_samplers[0] = LocalHandle<D3D10DDI_HSAMPLER>(&g_object[0]);
   local_samplers[1] = LocalHandle<D3D10DDI_HSAMPLER>(&g_object[1]);
   g_dc_table.pfnPsSetSamplers(hDevice, 4, 2, local_samplers);

   local_buffer = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[2]);
   g_dc_table.pfnIaSetIndexBuffer(hDevice, local_buffer, DXGI_FORMAT_R32_UINT, 8);
   g_dc_table.pfnIaSetTopology(hDevice, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   g_dc_table.pfnSetTextFilterSize(hDevice, 7, 9);

   CHECK(StreamOf(g_ctx)->records == 4u);

   /* 每条记录的起点按 16 字节对齐、长度至少装得下头，成员号与次序对应。 */
   for (block = StreamOf(g_ctx)->first; block != NULL; block = block->next) {
      unsigned long long offset = 0;

      CHECK(block->used <= block->bytes);
      CHECK(((size_t)block->data % 16u) == 0u);
      while (offset + sizeof(RecordHead) <= block->used) {
         const RecordHead *head = (const RecordHead *)(block->data + offset);

         CHECK((offset % 16u) == 0u);
         CHECK(head->length >= sizeof(RecordHead));
         CHECK(offset + head->length <= block->used);
         if (records == 0)
            CHECK(head->member == (unsigned)d3d10umd_record::ID_pfnPsSetSamplers);
         if (records == 1)
            CHECK(head->member == (unsigned)d3d10umd_record::ID_pfnIaSetIndexBuffer);
         if (records == 2)
            CHECK(head->member ==
                  (unsigned)d3d10umd_record::ID_pfnIaSetTopology);
         if (records == 3)
            CHECK(head->member ==
                  (unsigned)d3d10umd_record::ID_pfnSetTextFilterSize);
         ++records;
         offset = AlignUp16(offset + head->length);
      }
   }
   CHECK(records == 4u);

   /* 句柄换算：索引缓冲的本地句柄区里的对象指针写进了参数区，采样器的两个本地
 句柄在数组区。 */
   {
      const RecordHead *head =
         (const RecordHead *)StreamOf(g_ctx)->first->data;
      const unsigned char *record = (const unsigned char *)head;
      struct SamplerArgs
      {
         UINT start_slot;
         UINT count;
         ArrayRef samplers;
      };
      const SamplerArgs *args =
         (const SamplerArgs *)(record + sizeof(RecordHead));
      const D3D10DDI_HSAMPLER *array =
         (const D3D10DDI_HSAMPLER *)(record + args->samplers.offset);

      CHECK(head->member == (unsigned)d3d10umd_record::ID_pfnPsSetSamplers);
      CHECK(args->start_slot == 4u);
      CHECK(args->count == 2u);
      CHECK(args->samplers.count == 2u);
      CHECK(args->samplers.offset < head->length);
      CHECK(array[0].pDrvPrivate == &g_object[0]);
      CHECK(array[1].pDrvPrivate == &g_object[1]);
   }

   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);      /* 采样器不持引用，索引缓冲持一份 */
}

/* ---- 三、引用去重：同一个对象绑两次只加一份 ------------------------------- */

static void
test_hold_dedup(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE same;
   const UINT strides[2] = { 16, 16 };
   const UINT offsets[2] = { 0, 0 };
   D3D10DDI_HRESOURCE buffers_array[2];

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;

   same = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);
   buffers_array[0] = same;
   buffers_array[1] = same;
   g_dc_table.pfnIaSetVertexBuffers(hDevice, 0, 2, buffers_array, strides,
                                    offsets);

   /* 两个槽用同一个本地资源句柄：换算两次，引用只登记一份。 */
   CHECK(g_res_holds == 2u);
   CHECK(StreamOf(g_ctx)->holds_count == 1u);

   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);
}

/* ---- 四、块边界：换块时调一次分摊回调 --------------------------------------- */

static void
test_block_boundary(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10_DDI_VIEWPORT viewport;
   RecordBlock *last;
   unsigned opens = 0;
   unsigned replayed;
   bool ok = false;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();

   memset(&viewport, 0, sizeof viewport);
   viewport.Width = 1.0f;
   viewport.Height = 1.0f;
   viewport.MaxDepth = 1.0f;

   g_capture_count = 0;
   last = NULL;
   for (unsigned i = 0; i < 3000; ++i) {
      viewport.TopLeftX = (FLOAT)i;

      g_dc_table.pfnSetViewports(hDevice, 1, 0, &viewport);

      if (StreamOf(g_ctx)->last != last) {
         last = StreamOf(g_ctx)->last;
         ++opens;
         /* 换块时只调一次分摊处理回调；第一块不调。 */
         CHECK(g_amortized == opens - 1u);
      }
   }

   CHECK(StreamOf(g_ctx)->records == 3000u);
   CHECK(StreamOf(g_ctx)->failed == false);
   CHECK(opens >= 2u);
   CHECK(g_amortized == opens - 1u);   /* 第一块不调，之后每换一块一次 */
   CHECK(g_dc_table.pfnSetViewports != NULL);

   replayed = ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok);
   CHECK(replayed == 3000u);
   CHECK(ok);
   CHECK(g_capture_count == 3000u);
   for (unsigned i = 0; i < 3000; ++i) {
      CHECK(g_capture[i].u[0] == 1u);
      CHECK(g_capture[i].u[1] == 0u);
      CHECK(g_capture[i].f[0] == (FLOAT)i);
      CHECK(g_capture[i].f[2] == 1.0f);
   }

   StreamClear(StreamOf(g_ctx));
}

/* ---- 五、空绑定：0 个渲染目标、0 个 UAV、0 个视口 --------------------------- */

static void
test_empty_bindings(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   bool ok = false;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();

   /* ClearState 一类路径上的空绑定：空数组按空指针录制与重放。 */
   g_capture_count = 0;
   g_dc_table.pfnSetRenderTargets(hDevice, NULL, 0, 0,
                                  D3D10DDI_HDEPTHSTENCILVIEW{ NULL }, NULL, NULL,
                                  0, 0, 0, 0);
   g_dc_table.pfnSetViewports(hDevice, 0, 0, NULL);
   CHECK(StreamOf(g_ctx)->records == 2u);
   CHECK(g_errors == 0u);

   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 2u);
   CHECK(ok);
   CHECK(g_capture_count == 2u);
   CHECK(g_capture[0].call == CALL_SET_RENDER_TARGETS);
   CHECK(g_capture[0].u[0] == 0u);
   CHECK(g_capture[0].u[3] == 0u);
   CHECK(g_capture[0].h[2] == NULL);
   CHECK(g_capture[1].call == CALL_SET_VIEWPORTS);
   CHECK(g_capture[1].u[0] == 0u);
   CHECK(g_capture[1].u[1] == 0u);

   StreamClear(StreamOf(g_ctx));
}

/* ---- 六、接入的范围与状态守卫 ----------------------------------------------- */

static void
test_install_scope(void)
{
   D3DWDDM2_6DDI_DEVICEFUNCS before;
   unsigned listed = 0;
   unsigned changed = 0;
   unsigned same = 0;

   PrepareContext();
   memset(&g_dc_table, 0, sizeof g_dc_table);
   d3d10umd_dc::FillContextTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table,
                                                                        g_ctx);
   memcpy(&before, &g_dc_table, sizeof before);
   FillRecordTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table);
   FillMapTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table);

#define D3D10UMD_REC_COUNT(Name) ++listed;
   D3D10UMD_RECORD_ENTRIES(D3D10UMD_REC_COUNT)
#undef D3D10UMD_REC_COUNT
   CHECK(listed == 80u);

#define D3D10UMD_REC_SCOPE(Name)                                               \
   {                                                                           \
      const void *was = (const void *)before.Name;                             \
      const void *now = (const void *)g_dc_table.Name;                         \
      if (was == now)                                                          \
         ++same;                                                               \
      else                                                                     \
         ++changed;                                                            \
   }
   D3D10UMD_RECORD_ENTRIES(D3D10UMD_REC_SCOPE)
#undef D3D10UMD_REC_SCOPE
   CHECK(changed == 80u);
   CHECK(same == 0u);

   /* 资源映射一类由 FillMapTable 单独接入：十个成员换成切片与写回的入口，两个
    * staging 成员在延迟上下文的表里是空槽。 */
   {
      unsigned map_listed = 0;
      unsigned map_changed = 0;

#define D3D10UMD_MAP_SCOPE(Name)                                               \
      ++map_listed;                                                            \
      if ((const void *)before.Name != (const void *)g_dc_table.Name)          \
         ++map_changed;
      D3D10UMD_MAP_ENTRIES(D3D10UMD_MAP_SCOPE)
      D3D10UMD_UNMAP_ENTRIES(D3D10UMD_MAP_SCOPE)
#undef D3D10UMD_MAP_SCOPE
      CHECK(map_listed == 10u);
      CHECK(map_changed == 10u);
      CHECK((g_dc_table.pfnResourceMap ==
             (PFND3D10DDI_RESOURCEMAP)&MapSlot<
                TestAccess, d3d10umd_dc::NameTag_pfnResourceMap>::Map));
      CHECK((g_dc_table.pfnDynamicConstantBufferUnmap ==
             (PFND3D10DDI_RESOURCEUNMAP)&MapSlot<
                TestAccess, d3d10umd_dc::NameTag_pfnDynamicConstantBufferUnmap>::
                Unmap));
      CHECK(g_dc_table.pfnStagingResourceMap == NULL);
      CHECK(g_dc_table.pfnStagingResourceUnmap == NULL);
   }
}

/* ---- 八、绘制、清除与重放的实参 --------------------------------------------- */

static void
test_draw_and_clear(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRENDERTARGETVIEW local_rtv;
   D3D10_DDI_RECT rects[3];
   const FLOAT color[4] = { 1.0f, 0.5f, 0.25f, 1.0f };
   Capture direct[2];
   Capture replayed[3];
   unsigned count;
   bool ok = false;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;

   /* 直接调用的实参：Draw 两个数，DrawIndexedInstanced 五个数。 */
   g_capture_count = 0;
   g_immediate.pfnDraw(hDevice, 3, 7);
   g_immediate.pfnDrawIndexedInstanced(hDevice, 5, 9, 2, -3, 11);
   count = g_capture_count;
   CHECK(count == 2u);
   memcpy(direct, g_capture, sizeof(Capture) * count);

   /* 录制同样两条，再加一条带三个矩形的 ClearView（视图是本地句柄）。 */
   g_capture_count = 0;
   g_dc_table.pfnDraw(hDevice, 3, 7);
   g_dc_table.pfnDrawIndexedInstanced(hDevice, 5, 9, 2, -3, 11);

   local_rtv = LocalHandle<D3D10DDI_HRENDERTARGETVIEW>(&g_object[0]);
   memset(rects, 0, sizeof rects);
   rects[0].left = 0;
   rects[0].top = 0;
   rects[0].right = 32;
   rects[0].bottom = 16;
   rects[1].left = 8;
   rects[1].top = 4;
   rects[1].right = 40;
   rects[1].bottom = 20;
   rects[2].left = 1;
   rects[2].top = 2;
   rects[2].right = 3;
   rects[2].bottom = 4;
   g_dc_table.pfnClearView(hDevice, D3D10DDI_HT_RENDERTARGETVIEW,
                           local_rtv.pDrvPrivate, color, rects, 3);
   CHECK(StreamOf(g_ctx)->records == 3u);
   CHECK(g_errors == 0u);

   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 3u);
   CHECK(ok);
   memcpy(replayed, g_capture, sizeof(Capture) * g_capture_count);
   CHECK(g_capture_count == 3u);

   /* 绘制两条：重放的 Capture 与直接调用逐字段相同。 */
   for (unsigned i = 0; i < 2; ++i)
      CHECK(memcmp(&direct[i], &replayed[i], sizeof(Capture)) == 0);

   /* ClearView：句柄类型、三个矩形、四个通道值与换算后的视图。 */
   CHECK(replayed[2].call == CALL_CLEAR_VIEW);
   CHECK(replayed[2].u[0] == (UINT)D3D10DDI_HT_RENDERTARGETVIEW);
   CHECK(replayed[2].u[1] == 3u);
   CHECK(replayed[2].h[0] == &g_object[0]);
   for (unsigned i = 0; i < 4; ++i)
      CHECK(replayed[2].f[i] == color[i]);
   for (unsigned i = 0; i < 3; ++i) {
      CHECK(replayed[2].u[2 + i * 4 + 0] == (UINT)rects[i].left);
      CHECK(replayed[2].u[2 + i * 4 + 1] == (UINT)rects[i].top);
      CHECK(replayed[2].u[2 + i * 4 + 2] == (UINT)rects[i].right);
      CHECK(replayed[2].u[2 + i * 4 + 3] == (UINT)rects[i].bottom);
   }

   /* 渲染目标视图持一份引用。 */
   CHECK(g_rtv_holds == 1u);
   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);
}

/* ---- 九、系统内存上传按目的框算源数据跨度 ------------------------------------ */

/* 64x64 视频与图形格式的源缓冲：行距 256。NV12 整帧的色度从 64×256 = 16384 起、
 * 32 行，跨度 24384，所以按两倍亮度的大小分配。 */
static unsigned char g_up_source[64 * 256 * 2];

static void
test_update_subresource_up_box(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local;
   D3D10_DDI_BOX box;
   const RecordHead *head;
   const unsigned char *payload;
   bool ok = false;
   unsigned long long i;

   /* 与 Shape 的参数区同布局。 */
   struct UpArgs
   {
      D3D10DDI_HRESOURCE dst;
      UINT subresource;
      D3D10_DDI_BOX dst_box;
      BOOL has_dst_box;
      ArrayRef source;
      UINT row_pitch;
      UINT depth_pitch;
      UINT copy_flags;
   };

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   g_up_calls = 0;

   /* 资源与格式取真实值：64x64、R8G8B8A8（块 4 字节、块宽 1）。 */
   memset(g_test_resources, 0, sizeof g_test_resources);
   g_test_resources[0].object = &g_object[0];
   g_test_resources[0].width = 64;
   g_test_resources[0].height = 64;
   g_test_resources[0].depth = 1;
   g_test_resources[0].block = 4;
   g_test_resources[0].block_width = 1;
   g_test_resources[0].has_pipe = true;

   for (i = 0; i < sizeof g_up_source; ++i)
      g_up_source[i] = (unsigned char)((i * 37u + 11u) & 0xFFu);

   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);
   box.left = 8;
   box.top = 4;
   box.front = 0;
   box.right = 40;
   box.bottom = 20;
   box.back = 1;
   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, &box,
                                             g_up_source, 256, 64 * 256, 0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);

   head = (const RecordHead *)StreamOf(g_ctx)->first->data;
   CHECK(head->member == (unsigned)ID_pfnResourceUpdateSubresourceUP);
   {
      const UpArgs *args =
         (const UpArgs *)((const unsigned char *)head + sizeof(RecordHead));

      /* 框 (8,4)-(40,20)、行距 256、4 字节像素：跨度 (16-1)*256 + 32*4 = 3968，
 不是逐行只拷的 2048（最后一行连同框外的行尾一起保住）。 */
      CHECK(args->source.count == 3968u);
      CHECK(args->source.count != 2048u);
      CHECK(args->row_pitch == 256u);
      CHECK(args->depth_pitch == 16384u);
      CHECK(args->copy_flags == 0u);
      CHECK(args->has_dst_box == TRUE);
      CHECK(args->dst_box.left == 8 && args->dst_box.top == 4 &&
            args->dst_box.right == 40 && args->dst_box.bottom == 20);
      payload = (const unsigned char *)head + args->source.offset;
      CHECK(memcmp(payload, g_up_source, 3968u) == 0);
   }

   /* 重放：实参逐字段相同，源数据与录制时的拷贝逐字节相同。 */
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_up_calls == 1u);
   CHECK(g_up.dst == &g_object[0]);
   CHECK(g_up.subresource == 0u);
   CHECK(g_up.has_box == TRUE);
   CHECK(g_up.box[0] == 8 && g_up.box[1] == 4 && g_up.box[2] == 0);
   CHECK(g_up.box[3] == 40 && g_up.box[4] == 20 && g_up.box[5] == 1);
   CHECK(g_up.row_pitch == 256u);
   CHECK(g_up.depth_pitch == 16384u);
   CHECK(g_up.copy_flags == 0u);
   CHECK(g_up.source != NULL);
   CHECK(memcmp(g_up.source, g_up_source, 3968u) == 0);

   /* 资源持一份引用。 */
   CHECK(g_res_holds == 1u);
   StreamClear(StreamOf(g_ctx));
}

/* ---- 十、平铺映射的两组数组 --------------------------------------------------- */

static void
test_update_tile_mappings(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE tiled;
   D3D10DDI_HRESOURCE pool;
   D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE coords[2];
   D3DWDDM1_3DDI_TILE_REGION_SIZE sizes[2];
   const UINT range_flags[2] = { 0u, 1u };
   const UINT pool_offsets[2] = { 0u, 4u };
   const UINT range_tile_counts[2] = { 1u, 2u };
   bool ok = false;

   /* 与 Shape 的参数区同布局。 */
   struct TileMapArgs
   {
      D3D10DDI_HRESOURCE tiled;
      UINT num_regions;
      ArrayRef coords;
      ArrayRef sizes;
      D3D10DDI_HRESOURCE pool;
      UINT num_ranges;
      ArrayRef range_flags;
      ArrayRef pool_offsets;
      ArrayRef range_tile_counts;
      UINT flags;
   };

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   g_tilemap_calls = 0;

   memset(coords, 0, sizeof coords);
   coords[0].X = 0;
   coords[0].Subresource = 0;
   coords[1].X = 4;
   coords[1].Y = 2;
   coords[1].Subresource = 0;

   memset(sizes, 0, sizeof sizes);
   sizes[0].NumTiles = 1;
   sizes[0].bUseBox = FALSE;
   sizes[1].NumTiles = 2;
   sizes[1].bUseBox = TRUE;
   sizes[1].Width = 2;
   sizes[1].Height = 1;
   sizes[1].Depth = 1;

   tiled = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[1]);
   pool = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[2]);
   g_dc_table.pfnUpdateTileMappings(hDevice, tiled, 2, coords, sizes, pool, 2,
                                    range_flags, pool_offsets, range_tile_counts,
                                    0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);

   {
      const RecordHead *head = (const RecordHead *)StreamOf(g_ctx)->first->data;
      const TileMapArgs *args =
         (const TileMapArgs *)((const unsigned char *)head + sizeof(RecordHead));
      const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *out_coords =
         (const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *)((const unsigned char *)
                                                          head +
                                                          args->coords.offset);
      const D3DWDDM1_3DDI_TILE_REGION_SIZE *out_sizes =
         (const D3DWDDM1_3DDI_TILE_REGION_SIZE *)((const unsigned char *)head +
                                                  args->sizes.offset);
      const UINT *out_range_flags =
         (const UINT *)((const unsigned char *)head + args->range_flags.offset);
      const UINT *out_offsets =
         (const UINT *)((const unsigned char *)head + args->pool_offsets.offset);
      const UINT *out_counts =
         (const UINT *)((const unsigned char *)head +
                        args->range_tile_counts.offset);

      CHECK(head->member == (unsigned)ID_pfnUpdateTileMappings);
      CHECK(args->num_regions == 2u);
      CHECK(args->num_ranges == 2u);
      CHECK(args->flags == 0u);
      CHECK(args->coords.count == 2u);
      CHECK(args->sizes.count == 2u);
      CHECK(args->range_flags.count == 2u);
      CHECK(args->pool_offsets.count == 2u);
      CHECK(args->range_tile_counts.count == 2u);
      CHECK(args->tiled.pDrvPrivate == &g_object[1]);
      CHECK(args->pool.pDrvPrivate == &g_object[2]);
      CHECK(memcmp(out_coords, coords, sizeof coords) == 0);
      CHECK(memcmp(out_sizes, sizes, sizeof sizes) == 0);
      CHECK(memcmp(out_range_flags, range_flags, sizeof range_flags) == 0);
      CHECK(memcmp(out_offsets, pool_offsets, sizeof pool_offsets) == 0);
      CHECK(memcmp(out_counts, range_tile_counts, sizeof range_tile_counts) == 0);
   }

   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_tilemap_calls == 1u);
   CHECK(g_tilemap.tiled == &g_object[1]);
   CHECK(g_tilemap.pool == &g_object[2]);
   CHECK(g_tilemap.num_regions == 2u);
   CHECK(g_tilemap.num_ranges == 2u);
   CHECK(g_tilemap.flags == 0u);
   CHECK(memcmp(g_tilemap.coords, coords, sizeof coords) == 0);
   CHECK(memcmp(g_tilemap.sizes, sizes, sizeof sizes) == 0);
   CHECK(memcmp(g_tilemap.range_flags, range_flags, sizeof range_flags) == 0);
   CHECK(memcmp(g_tilemap.pool_offsets, pool_offsets, sizeof pool_offsets) == 0);
   CHECK(memcmp(g_tilemap.range_tile_counts, range_tile_counts,
                sizeof range_tile_counts) == 0);

   /* 平铺资源与平铺池各持一份引用。 */
   CHECK(g_res_holds == 2u);
   StreamClear(StreamOf(g_ctx));
}

/* ---- 十一、块上传的源数据按 64 KiB 的块算 ------------------------------------ */

static unsigned char g_tile_source[2 * 64 * 1024];

static void
test_update_tiles_source(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local;
   D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE coord;
   D3DWDDM1_3DDI_TILE_REGION_SIZE size;
   bool ok = false;
   unsigned long long i;

   /* 与 Shape 的参数区同布局。 */
   struct UpdateTilesArgs
   {
      D3D10DDI_HRESOURCE tiled;
      D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE coord;
      BOOL has_coord;
      D3DWDDM1_3DDI_TILE_REGION_SIZE size;
      BOOL has_size;
      ArrayRef source;
      UINT flags;
   };

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   g_update_tiles_calls = 0;

   /* 一块平铺数据 64 KiB，源数据按块紧密排列（取值与 TileLayout.h 的 TILE_BYTES
 相同）。 */
   CHECK(TILE_SOURCE_BYTES == 65536ull);
   for (i = 0; i < sizeof g_tile_source; ++i)
      g_tile_source[i] = (unsigned char)((i * 29u + 5u) & 0xFFu);

   memset(&coord, 0, sizeof coord);
   memset(&size, 0, sizeof size);
   size.NumTiles = 2;
   size.bUseBox = FALSE;

   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[3]);
   g_dc_table.pfnUpdateTiles(hDevice, local, &coord, &size, g_tile_source, 0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);

   {
      const RecordHead *head = (const RecordHead *)StreamOf(g_ctx)->first->data;
      const UpdateTilesArgs *args =
         (const UpdateTilesArgs *)((const unsigned char *)head +
                                   sizeof(RecordHead));
      const unsigned char *payload =
         (const unsigned char *)head + args->source.offset;

      CHECK(head->member == (unsigned)ID_pfnUpdateTiles);
      /* 两块各 64 KiB：载荷 131072 字节。 */
      CHECK(args->source.count == 2u * 65536u);
      CHECK(memcmp(payload, g_tile_source, 2u * 65536u) == 0);
   }

   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_update_tiles_calls == 1u);
   CHECK(g_update_tiles_num_tiles == 2u);
   CHECK(g_update_tiles_source != NULL);
   CHECK(memcmp(g_update_tiles_source, g_tile_source, 2u * 65536u) == 0);

   CHECK(g_res_holds == 1u);
   StreamClear(StreamOf(g_ctx));
}

/* ---- 十二、平铺资源屏障的两个句柄按类型换算 --------------------------------- */

static void
test_tiled_resource_barrier(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local_res;
   D3D10DDI_HSHADERRESOURCEVIEW local_srv;
   bool ok = false;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   g_barrier_calls = 0;

   local_res = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[4]);
   local_srv = LocalHandle<D3D10DDI_HSHADERRESOURCEVIEW>(&g_object[5]);
   g_dc_table.pfnTiledResourceBarrier(hDevice, D3D10DDI_HT_RESOURCE,
                                      local_res.pDrvPrivate,
                                      D3D10DDI_HT_SHADERRESOURCEVIEW,
                                      local_srv.pDrvPrivate);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);
   /* 资源与视图各持一份引用。 */
   CHECK(g_res_holds == 1u);
   CHECK(g_srv_holds == 1u);

   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_barrier_calls == 1u);
   CHECK(g_barrier_before_type == (UINT)D3D10DDI_HT_RESOURCE);
   CHECK(g_barrier_before == &g_object[4]);
   CHECK(g_barrier_after_type == (UINT)D3D10DDI_HT_SHADERRESOURCEVIEW);
   CHECK(g_barrier_after == &g_object[5]);

   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 2u);
}

/* ---- 十三、视频格式的源数据跨度按平面排法 ------------------------------------ */

static void
test_video_format_upload(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local;
   D3D10_DDI_BOX box;
   const RecordHead *head;
   bool ok = false;
   unsigned long long i;

   /* 与 Shape 的参数区同布局。 */
   struct UpArgs
   {
      D3D10DDI_HRESOURCE dst;
      UINT subresource;
      D3D10_DDI_BOX dst_box;
      BOOL has_dst_box;
      ArrayRef source;
      UINT row_pitch;
      UINT depth_pitch;
      UINT copy_flags;
   };

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   g_up_calls = 0;

   /* NV12、64x64、行距 256：平面构成取 vfmtGetInfo 的真实值（亮度 R8 每像素 1
    * 字节、色度 R8G8 每像素 2 字节且宽高各半）。 */
   memset(g_test_resources, 0, sizeof g_test_resources);
   g_test_resources[0].object = &g_object[0];
   g_test_resources[0].width = 64;
   g_test_resources[0].height = 64;
   g_test_resources[0].depth = 1;
   g_test_resources[0].video = true;
   g_test_resources[0].dxgi_format = DXGI_FORMAT_NV12;
   g_test_resources[0].has_pipe = true;

   for (i = 0; i < sizeof g_up_source; ++i)
      g_up_source[i] = (unsigned char)((i * 41u + 7u) & 0xFFu);

   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);
   box.left = 8;
   box.top = 4;
   box.front = 0;
   box.right = 40;
   box.bottom = 20;
   box.back = 1;

   /* 直接调用：立即上下文收立即上下文的资源句柄，实参作为重放比对的基准。 */
   g_immediate.pfnResourceUpdateSubresourceUP(
      hDevice, D3D10DDI_HRESOURCE{ &g_object[0] }, 0, &box, g_up_source, 256,
      64 * 256, 0);
   CHECK(g_up_calls == 1u);
   {
      UpdateSubresourceCapture direct = g_up;

      g_up_calls = 0;
      g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, &box,
                                                g_up_source, 256, 64 * 256, 0);
      CHECK(StreamOf(g_ctx)->records == 1u);
      CHECK(g_errors == 0u);
      CHECK(g_logs == 0u);

      head = (const RecordHead *)StreamOf(g_ctx)->first->data;
      CHECK(head->member == (unsigned)ID_pfnResourceUpdateSubresourceUP);
      {
         const UpArgs *args =
            (const UpArgs *)((const unsigned char *)head + sizeof(RecordHead));
         /* 亮度 16 行、每行 32 字节：0 + 15×256 + 32 = 3872。色度从 RowPitch ×
 框高 = 4096 起、8 行、每行 32 字节：4096 + 7×256 + 32 = 5920。跨度取
 较大者，只按亮度别名算会漏掉色度平面。 */
         const unsigned long long luma_tail = 15ull * 256u + 32u;
         const unsigned long long chroma_tail = 4096ull + 7ull * 256u + 32u;
         const unsigned char *payload;

         CHECK(luma_tail == 3872u);
         CHECK(chroma_tail == 5920u);
         CHECK(args->source.count == 5920u);
         CHECK(args->source.count > luma_tail);
         payload = (const unsigned char *)head + args->source.offset;
         CHECK(memcmp(payload, g_up_source, 5920u) == 0);
      }

      /* 重放：实参与直接调用逐字段相同（源指针不同，比较它指向的内容）。 */
      g_capture_count = 0;
      CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
      CHECK(ok);
      CHECK(g_up_calls == 1u);
      CHECK(g_up.dst == direct.dst);
      CHECK(g_up.subresource == direct.subresource);
      CHECK(g_up.has_box == direct.has_box);
      CHECK(memcmp(g_up.box, direct.box, sizeof direct.box) == 0);
      CHECK(g_up.row_pitch == direct.row_pitch);
      CHECK(g_up.depth_pitch == direct.depth_pitch);
      CHECK(g_up.copy_flags == direct.copy_flags);
      CHECK(g_up.source != NULL);
      CHECK(memcmp(g_up.source, direct.source, 5920u) == 0);
   }
   CHECK(g_res_holds == 1u);
   StreamClear(StreamOf(g_ctx));

   /* 整帧：亮度 64 行、每行 64 字节（63×256 + 64 = 16192）；色度从 RowPitch × 高度
    * = 64×256 = 16384 起、32 行、每行 64 字节（16384 + 31×256 + 64 = 24384）。跨度
    * 取较大者 24384，约是亮度部分的 1.5 倍。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);
   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, NULL,
                                             g_up_source, 256, 64 * 256, 0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);
   head = (const RecordHead *)StreamOf(g_ctx)->first->data;
   {
      const UpArgs *args =
         (const UpArgs *)((const unsigned char *)head + sizeof(RecordHead));

      CHECK(args->source.count == 24384u);
      CHECK(args->source.count == 16384ull + 31ull * 256u + 64u);
   }
   StreamClear(StreamOf(g_ctx));
}

/* ---- 十四、ClearView 与 Discard 的视频视图 ------------------------------------ */

/* 一个视频视图的清除或丢弃：直接调用与重放的实参逐字段相同，表面的资源引用加一，
 * 流清空后复原。 */
static void
CheckVideoViewEntry(unsigned view_type, void *object, void *surface, bool discard)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   const FLOAT color[4] = { 1.0f, 0.5f, 0.25f, 1.0f };
   D3D10_DDI_RECT rects[2];
   Capture direct[1];
   Capture replayed[1];
   D3D11_1DDI_HVIDEODECODEROUTPUTVIEW local;
   unsigned count;
   bool ok = false;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   memset(g_test_video_views, 0, sizeof g_test_video_views);
   g_test_video_views[0].object = object;
   g_test_video_views[0].surface = surface;

   memset(rects, 0, sizeof rects);
   rects[0].left = 0;
   rects[0].top = 0;
   rects[0].right = 32;
   rects[0].bottom = 16;
   rects[1].left = 8;
   rects[1].top = 4;
   rects[1].right = 40;
   rects[1].bottom = 20;

   /* 直接调用：立即上下文收视图对象指针。 */
   g_capture_count = 0;
   if (discard)
      g_immediate.pfnDiscard(hDevice, (D3D11DDI_HANDLETYPE)view_type, object,
                             rects, 2);
   else
      g_immediate.pfnClearView(hDevice, (D3D11DDI_HANDLETYPE)view_type, object,
                               color, rects, 2);
   count = g_capture_count;
   CHECK(count == 1u);
   memcpy(direct, g_capture, sizeof(Capture) * count);

   /* 录制：延迟上下文收本地句柄；视频视图的表面资源持一份引用。 */
   local = LocalHandle<D3D11_1DDI_HVIDEODECODEROUTPUTVIEW>(object);
   g_capture_count = 0;
   if (discard)
      g_dc_table.pfnDiscard(hDevice, (D3D11DDI_HANDLETYPE)view_type,
                            local.pDrvPrivate, rects, 2);
   else
      g_dc_table.pfnClearView(hDevice, (D3D11DDI_HANDLETYPE)view_type,
                              local.pDrvPrivate, color, rects, 2);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);
   CHECK(g_logs == 0u);
   CHECK(g_res_holds == 1u);

   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_capture_count == 1u);
   memcpy(replayed, g_capture, sizeof(Capture) * g_capture_count);
   CHECK(memcmp(direct, replayed, sizeof(Capture)) == 0);

   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);
}

static void
test_video_view_clear_discard(void)
{
   /* ClearView 用解码器输出视图，Discard 用视频处理器输入视图，ClearView 用视频
    * 处理器输出视图：三种类型都换算成对象并持表面引用。 */
   CheckVideoViewEntry((unsigned)D3D11_1DDI_HT_VIDEODECODEROUTPUTVIEW,
                       &g_object[6], &g_object[7], false);
   CheckVideoViewEntry((unsigned)D3D11_1DDI_HT_VIDEOPROCESSORINPUTVIEW,
                       &g_object[8], &g_object[9], true);
   CheckVideoViewEntry((unsigned)D3D11_1DDI_HT_VIDEOPROCESSOROUTPUTVIEW,
                       &g_object[10], &g_object[11], false);
}

/* ---- 十五、其余入口：标记模式、深度清除、可读写视图清除、默认常量缓冲上传、
 *          拓扑 UNDEFINED 与两档原因路径 ------------------------------------ */

static void
test_more_entries(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   const UINT values_u[4] = { 1u, 2u, 3u, 4u };
   const FLOAT values_f[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   D3D10DDI_HDEPTHSTENCILVIEW local_dsv;
   D3D11DDI_HUNORDEREDACCESSVIEW local_uav;
   D3D10DDI_HRESOURCE local_res;
   const RecordHead *head;
   bool ok = false;
   unsigned base;

   /* SetMarkerMode（NONE）与拓扑 UNDEFINED。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   base = g_extra_calls;
   g_dc_table.pfnSetMarkerMode(hDevice, D3DWDDM1_3DDI_MARKER_TYPE_NONE, 0);
   g_dc_table.pfnIaSetTopology(hDevice, D3D10_DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
   CHECK(StreamOf(g_ctx)->records == 2u);
   CHECK(g_errors == 0u);
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 2u);
   CHECK(ok);
   CHECK(g_extra_calls == base + 2u);
   CHECK(g_extra.marker_type == D3DWDDM1_3DDI_MARKER_TYPE_NONE);
   CHECK(g_extra.marker_flags == 0u);
   CHECK(g_extra.topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
   StreamClear(StreamOf(g_ctx));

   /* 清除深度模板视图：标志、深度与模板值逐字段相同。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   base = g_extra_calls;
   local_dsv = LocalHandle<D3D10DDI_HDEPTHSTENCILVIEW>(&g_object[0]);
   g_dc_table.pfnClearDepthStencilView(hDevice, local_dsv, 3, 0.5f, 7);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);
   CHECK(g_dsv_holds == 1u);
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_extra_calls == base + 1u);
   CHECK(g_extra.dsv.pDrvPrivate == &g_object[0]);
   CHECK(g_extra.dsv_flags == 3u);
   CHECK(g_extra.depth == 0.5f);
   CHECK(g_extra.stencil == 7u);
   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);

   /* 两个 ClearUnorderedAccessView：整数值与浮点值。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   base = g_extra_calls;
   local_uav = LocalHandle<D3D11DDI_HUNORDEREDACCESSVIEW>(&g_object[1]);
   g_dc_table.pfnClearUnorderedAccessViewUint(hDevice, local_uav, values_u);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_uav_holds == 1u);
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_extra_calls == base + 1u);
   CHECK(g_extra.uav.pDrvPrivate == &g_object[1]);
   CHECK(memcmp(g_extra.uav_ints, values_u, sizeof values_u) == 0);
   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   base = g_extra_calls;
   local_uav = LocalHandle<D3D11DDI_HUNORDEREDACCESSVIEW>(&g_object[2]);
   g_dc_table.pfnClearUnorderedAccessViewFloat(hDevice, local_uav, values_f);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_uav_holds == 1u);
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_extra_calls == base + 1u);
   CHECK(g_extra.uav.pDrvPrivate == &g_object[2]);
   CHECK(memcmp(g_extra.uav_floats, values_f, sizeof values_f) == 0);
   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);

   /* 默认常量缓冲的系统内存上传：普通 64x64 R8G8B8A8、无框，跨度 63×256+256 =
    * 16384，走与 pfnResourceUpdateSubresourceUP 同一条录制与重放。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   g_up_calls = 0;
   memset(g_test_resources, 0, sizeof g_test_resources);
   g_test_resources[0].object = &g_object[3];
   g_test_resources[0].width = 64;
   g_test_resources[0].height = 64;
   g_test_resources[0].depth = 1;
   g_test_resources[0].block = 4;
   g_test_resources[0].block_width = 1;
   g_test_resources[0].has_pipe = true;
   local_res = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[3]);
   g_dc_table.pfnDefaultConstantBufferUpdateSubresourceUP(
      hDevice, local_res, 0, NULL, g_up_source, 256, 64 * 256, 0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);
   CHECK(g_logs == 0u);
   head = (const RecordHead *)StreamOf(g_ctx)->first->data;
   CHECK(head->member ==
         (unsigned)ID_pfnDefaultConstantBufferUpdateSubresourceUP);
   {
      struct UpArgs
      {
         D3D10DDI_HRESOURCE dst;
         UINT subresource;
         D3D10_DDI_BOX dst_box;
         BOOL has_dst_box;
         ArrayRef source;
         UINT row_pitch;
         UINT depth_pitch;
         UINT copy_flags;
      };
      const UpArgs *args =
         (const UpArgs *)((const unsigned char *)head + sizeof(RecordHead));

      CHECK(args->source.count == 16384u);
      CHECK(args->source.count == 63ull * 256u + 256u);
   }
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_up_calls == 1u);
   CHECK(g_up.dst == &g_object[3]);
   CHECK(g_up.source != NULL);
   CHECK(memcmp(g_up.source, g_up_source, 16384u) == 0);
   CHECK(g_res_holds == 1u);
   StreamClear(StreamOf(g_ctx));
}

/* ---- 十六、SourceBytes 的两档原因：无 pipe 对象与超过 4 GiB ----------------- */

static void
test_source_bytes_rejects(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local;
   D3D10_DDI_BOX box;
   const RecordHead *head;
   bool ok = false;

   struct UpArgs
   {
      D3D10DDI_HRESOURCE dst;
      UINT subresource;
      D3D10_DDI_BOX dst_box;
      BOOL has_dst_box;
      ArrayRef source;
      UINT row_pitch;
      UINT depth_pitch;
      UINT copy_flags;
   };

   /* 资源没有 pipe 对象：写一行原因，按空载荷录。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   memset(g_test_resources, 0, sizeof g_test_resources);
   g_test_resources[0].object = &g_object[0];
   g_test_resources[0].width = 64;
   g_test_resources[0].height = 64;
   g_test_resources[0].depth = 1;
   g_test_resources[0].block = 4;
   g_test_resources[0].block_width = 1;
   g_test_resources[0].has_pipe = false;

   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);
   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, NULL,
                                             g_up_source, 256, 64 * 256, 0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_logs == 1u);
   CHECK(strstr(g_last_log, "no pipe object") != NULL);
   head = (const RecordHead *)StreamOf(g_ctx)->first->data;
   {
      const UpArgs *args =
         (const UpArgs *)((const unsigned char *)head + sizeof(RecordHead));

      CHECK(args->source.count == 0u);
   }
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   StreamClear(StreamOf(g_ctx));

   /* 跨度超过 4 GiB：框高 3、行距 0x80000000 → 2×2 GiB + 128 > 0xFFFFFFFF。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   g_test_resources[0].has_pipe = true;
   box.left = 0;
   box.top = 0;
   box.front = 0;
   box.right = 32;
   box.bottom = 3;
   box.back = 1;
   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);
   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, &box,
                                             g_up_source, 0x80000000u, 64 * 256, 0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_logs == 1u);
   CHECK(strstr(g_last_log, "4 GiB") != NULL);
   head = (const RecordHead *)StreamOf(g_ctx)->first->data;
   {
      const UpArgs *args =
         (const UpArgs *)((const unsigned char *)head + sizeof(RecordHead));

      CHECK(args->source.count == 0u);
   }
   StreamClear(StreamOf(g_ctx));
}

/* ---- 十七、平铺拷贝：CopyTiles、CopyTileMappings 与 ResizeTilePool ------------- */

static void
test_tile_copy_entries(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local_tiled;
   D3D10DDI_HRESOURCE local_buffer;
   D3D10DDI_HRESOURCE local_dst;
   D3D10DDI_HRESOURCE local_src;
   D3D10DDI_HRESOURCE local_pool;
   D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE coord;
   D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE src_coord;
   D3DWDDM1_3DDI_TILE_REGION_SIZE size;
   bool ok = false;
   unsigned base;

   memset(&coord, 0, sizeof coord);
   coord.X = 1;
   coord.Y = 2;
   coord.Subresource = 0;
   memset(&src_coord, 0, sizeof src_coord);
   src_coord.X = 3;
   src_coord.Y = 4;
   memset(&size, 0, sizeof size);
   size.NumTiles = 4;
   size.bUseBox = FALSE;

   /* CopyTiles：平铺资源、区域、线性缓冲与起始偏移、标志逐字段相同。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   base = g_extra_calls;
   local_tiled = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);
   local_buffer = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[1]);
   g_dc_table.pfnCopyTiles(hDevice, local_tiled, &coord, &size, local_buffer,
                           0x1000, 2);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);
   CHECK(g_res_holds == 2u);
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_extra_calls == base + 1u);
   CHECK(g_extra.tiled.pDrvPrivate == &g_object[0]);
   CHECK(g_extra.buffer.pDrvPrivate == &g_object[1]);
   CHECK(g_extra.buffer_start == 0x1000u);
   CHECK(g_extra.copy_flags == 2u);
   CHECK(memcmp(&g_extra.coord, &coord, sizeof coord) == 0);
   CHECK(memcmp(&g_extra.size, &size, sizeof size) == 0);
   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 2u);

   /* CopyTileMappings：目标与源各带起始坐标，加区域大小与标志。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   base = g_extra_calls;
   local_dst = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[2]);
   local_src = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[3]);
   g_dc_table.pfnCopyTileMappings(hDevice, local_dst, &coord, local_src,
                                  &src_coord, &size, 0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);
   CHECK(g_res_holds == 2u);
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_extra_calls == base + 1u);
   CHECK(g_extra.dst.pDrvPrivate == &g_object[2]);
   CHECK(g_extra.src.pDrvPrivate == &g_object[3]);
   CHECK(g_extra.copy_flags == 0u);
   CHECK(memcmp(&g_extra.coord, &coord, sizeof coord) == 0);
   CHECK(memcmp(&g_extra.src_coord, &src_coord, sizeof src_coord) == 0);
   CHECK(memcmp(&g_extra.size, &size, sizeof size) == 0);
   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 2u);

   /* ResizeTilePool：池与新的字节数。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   base = g_extra_calls;
   local_pool = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[4]);
   g_dc_table.pfnResizeTilePool(hDevice, local_pool, 0x2000000ull);
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_errors == 0u);
   CHECK(g_res_holds == 1u);
   g_capture_count = 0;
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
   CHECK(ok);
   CHECK(g_extra_calls == base + 1u);
   CHECK(g_extra.pool.pDrvPrivate == &g_object[4]);
   CHECK(g_extra.new_size == 0x2000000ull);
   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);
}

/* ---- 十八、设备级的 12 项：10 项各拒绝一次，2 项照收 ------------------------ */

static void
test_device_stubs(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   unsigned base_logs;
   unsigned base_errors;
   UINT u1 = 0;
   UINT u2 = 0;
   D3DKMT_HANDLE allocation = 0;
   D3DWDDM2_0DDI_TEXTURE_LAYOUT layout = D3DWDDM2_0DDI_TL_UNDEFINED;
   D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT sub_layout;
   D3DWDDM2_6DDI_SCANOUT_FLAGS scanout;
   WCHAR comment[8] = { 0 };
   SIZE_T comment_len = 8;
   D3DWDDM2_2DDI_HCACHESESSION session = { NULL };
   D3D10_DDI_RECT sub_rect;
   HRESULT hr;

   PrepareContext();
   memset(&g_dc_table, 0, sizeof g_dc_table);
   d3d10umd_dc::FillContextTable<TestAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(&g_dc_table,
                                                                         g_ctx);
   base_logs = g_logs;
   base_errors = g_set_errors;

   memset(&sub_layout, 0, sizeof sub_layout);
   memset(&scanout, 0, sizeof scanout);
   memset(&sub_rect, 0, sizeof sub_rect);

   g_dc_table.pfnRelocateDeviceFuncs(hDevice, &g_immediate);
   g_dc_table.pfnGetMipPacking(hDevice, D3D10DDI_HRESOURCE{ NULL }, &u1, &u2);
   g_dc_table.pfnGetResourceLayout(hDevice, D3D10DDI_HRESOURCE{ NULL }, 0,
                                   &allocation, &layout, NULL, &sub_layout);
   hr = g_dc_table.pfnRetrieveShaderComment(
      hDevice, D3D10DDI_HSHADER{ NULL }, comment, &comment_len);
   CHECK(hr == E_INVALIDARG);
   g_dc_table.pfnAssignDebugBinary(hDevice, D3D10DDI_HSHADER{ NULL }, 0, NULL);
   g_dc_table.pfnSetHardwareProtection(hDevice, D3D10DDI_HRESOURCE{ NULL }, TRUE);
   g_dc_table.pfnSetHardwareProtectionState(hDevice, TRUE);
   g_dc_table.pfnAcquireResource(hDevice, D3D10DDI_HRESOURCE{ NULL }, NULL);
   g_dc_table.pfnReleaseResource(hDevice, D3D10DDI_HRESOURCE{ NULL }, NULL);
   g_dc_table.pfnSetShaderCacheSession(hDevice, session);
   g_dc_table.pfnQueryScanoutCaps(
      hDevice, D3D10DDI_HRESOURCE{ NULL }, 0,
      (D3DDDI_VIDEO_PRESENT_SOURCE_ID)0, 0, &scanout);
   g_dc_table.pfnPrepareScanoutTransformation(
      hDevice, D3D10DDI_HRESOURCE{ NULL }, 0,
      (D3DDDI_VIDEO_PRESENT_SOURCE_ID)0, 0, &sub_rect);

   /* 12 项各一次，日志各一条。pfnRelocateDeviceFuncs 与 pfnSetShaderCacheSession
    * 是运行时建好延迟上下文后就会调的两项（开发板实测），照收不报错
    * （DeferredContext.h 的 AcceptedOnDeferred）；其余 10 项假的 pfnSetErrorCb 各收到
    * 一次 E_INVALIDARG。 */
   CHECK(g_set_errors == base_errors + 10u);
   CHECK(g_logs == base_logs + 12u);
   CHECK(g_last_error == E_INVALIDARG);
}

static void
test_state_guard(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10_DDI_VIEWPORT viewport;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();

   memset(&viewport, 0, sizeof viewport);
   g_capture_count = 0;
   g_ctx->state = d3d10umd_thread::DC_STATE_FINISHED;
   g_dc_table.pfnSetViewports(hDevice, 1, 0, &viewport);
   CHECK(StreamOf(g_ctx)->records == 0u);
   CHECK(g_logs > 0u);

   /* 句柄区在、内容为空时录成空句柄并写一行原因。 */
   PrepareContext();
   InstallRecordTable();
   g_ctx->state = d3d10umd_thread::DC_STATE_RECORDING;
   g_capture_count = 0;
   {
      alignas(void *) unsigned char empty_region[sizeof(void *)];
      D3D10DDI_HSAMPLER empty;

      memset(empty_region, 0, sizeof empty_region);
      empty.pDrvPrivate = empty_region;
      g_dc_table.pfnPsSetSamplers(hDevice, 0, 1, &empty);
   }
   CHECK(StreamOf(g_ctx)->records == 1u);
   CHECK(g_logs > 0u);
   {
      bool ok = false;

      g_capture_count = 0;
      CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 1u);
      CHECK(ok);
      CHECK(g_capture_count == 1u);
      CHECK(g_capture[0].h[0] == NULL);
   }
   StreamClear(StreamOf(g_ctx));
}

/* ---- 十四、延迟上下文上的 Map：切片、写回与拒绝 --------------------------------- */

static void
ResetMapCapture(void)
{
   g_map_calls = 0;
   g_unmap_calls = 0;
   memset(g_map_types, 0, sizeof g_map_types);
   memset(g_map_snapshot, 0, sizeof g_map_snapshot);
   memset(g_map_store, 0, sizeof g_map_store);
   g_map_resource = NULL;
   g_map_subresource = 0;
}

/* 一个动态缓冲：行内有效字节数就是长度，行距与层距按立即上下文给出 256。 */
static void
SetMapBuffer(unsigned row_pitch, bool dynamic)
{
   memset(g_test_resources, 0, sizeof g_test_resources);
   g_test_resources[0].object = &g_object[0];
   g_test_resources[0].width = row_pitch;
   g_test_resources[0].height = 1;
   g_test_resources[0].depth = 1;
   g_test_resources[0].block = 1;
   g_test_resources[0].block_width = 1;
   g_test_resources[0].row_pitch = row_pitch;
   g_test_resources[0].depth_pitch = row_pitch;
   g_test_resources[0].dynamic = dynamic;
   g_map_store_row_pitch = row_pitch;
}

/* 功能规格的例子：命令列表里对同一个动态缓冲 WRITE_DISCARD 两次（值 1、
 * 2），执行后立即上下文看到最后一次写入的内容。重放到假的立即上下文，核对两次
 * Map 都是 WRITE_DISCARD、次序与内容为先 1 后 2。 */
static void
test_map_discard_example(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local;
   D3D10DDI_MAPPED_SUBRESOURCE mapped[2];
   const RecordHead *head;
   bool ok = false;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   ResetMapCapture();
   SetMapBuffer(256u, true);

   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);

   g_dc_table.pfnResourceMap(hDevice, local, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0,
                             &mapped[0]);
   CHECK(g_errors == 0u);
   CHECK(mapped[0].pData != NULL);
   /* 切片从录制流分配，起点 16 字节对齐。 */
   CHECK(((size_t)mapped[0].pData % 16u) == 0u);
   CHECK(mapped[0].RowPitch == 256u);
   CHECK(mapped[0].DepthPitch == 256u);
   *(unsigned *)mapped[0].pData = 1u;
   g_dc_table.pfnResourceUnmap(hDevice, local, 0);

   g_dc_table.pfnResourceMap(hDevice, local, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0,
                             &mapped[1]);
   CHECK(mapped[1].pData != NULL);
   /* 两次 WRITE_DISCARD 各一段新切片。 */
   CHECK(mapped[1].pData != mapped[0].pData);
   *(unsigned *)mapped[1].pData = 2u;
   g_dc_table.pfnResourceUnmap(hDevice, local, 0);

   /* 每段切片一条载体、每次 Unmap 一条写回：四条记录。资源只持一份引用。 */
   CHECK(StreamOf(g_ctx)->records == 4u);
   CHECK(StreamOf(g_ctx)->failed == false);
   CHECK(g_res_holds == 2u);
   CHECK(StreamOf(g_ctx)->holds_count == 1u);
   head = (const RecordHead *)StreamOf(g_ctx)->first->data;
   CHECK(head->member == MAP_SLICE_MEMBER);

   /* 重放：立即上下文收到两次 Map(WRITE_DISCARD)、两次 Unmap；两条写回的次序是
    * 值 1 再值 2，最后内容为 2。 */
   ResetMapCapture();
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 4u);
   CHECK(ok);
   CHECK(g_map_calls == 2u);
   CHECK(g_unmap_calls == 2u);
   CHECK(g_map_types[0] == D3D10_DDI_MAP_WRITE_DISCARD);
   CHECK(g_map_types[1] == D3D10_DDI_MAP_WRITE_DISCARD);
   CHECK(g_map_resource == &g_object[0]);
   CHECK(g_map_subresource == 0u);
   CHECK(g_map_snapshot[0] == 1u);
   CHECK(g_map_snapshot[1] == 2u);
   CHECK(*(unsigned *)g_map_store == 2u);

   StreamClear(StreamOf(g_ctx));
   CHECK(g_released == 1u);
}

/* NO_OVERWRITE：在 WRITE_DISCARD 之前拒绝（运行时保证每条命令列表里首次 Map 是
 * WRITE_DISCARD，这条拒绝挡住违反约定的调用）；之后复用同一切片，并且 Unmap 时的
 * 快照取当时的内容。 */
static void
test_map_no_overwrite(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local;
   D3D10DDI_MAPPED_SUBRESOURCE mapped[2];
   bool ok = false;

   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   ResetMapCapture();
   SetMapBuffer(256u, true);

   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);

   /* 先 NO_OVERWRITE：拒绝，报 E_INVALIDARG，原因串含 no-overwrite-before-discard，
    * 不录记录。 */
   memset(&mapped[0], 0, sizeof mapped[0]);
   g_dc_table.pfnResourceMap(hDevice, local, 0, D3D10_DDI_MAP_WRITE_NOOVERWRITE, 0,
                             &mapped[0]);
   CHECK(g_set_errors == 1u);
   CHECK(g_last_error == E_INVALIDARG);
   CHECK(strstr(g_last_log, "no-overwrite-before-discard") != NULL);
   CHECK(mapped[0].pData == NULL);
   CHECK(StreamOf(g_ctx)->records == 0u);

   /* WRITE_DISCARD 之后 NO_OVERWRITE：同一个切片。 */
   g_dc_table.pfnResourceMap(hDevice, local, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0,
                             &mapped[0]);
   CHECK(mapped[0].pData != NULL);
   *(unsigned *)mapped[0].pData = 1u;
   g_dc_table.pfnResourceUnmap(hDevice, local, 0);
   CHECK(StreamOf(g_ctx)->records == 2u);

   g_dc_table.pfnResourceMap(hDevice, local, 0, D3D10_DDI_MAP_WRITE_NOOVERWRITE, 0,
                             &mapped[1]);
   CHECK(mapped[1].pData == mapped[0].pData);
   CHECK(mapped[1].RowPitch == mapped[0].RowPitch);
   *(unsigned *)mapped[1].pData = 3u;
   g_dc_table.pfnResourceUnmap(hDevice, local, 0);
   CHECK(StreamOf(g_ctx)->records == 3u);

   /* 两条写回：第一条取 WRITE_DISCARD 之后的内容 1，第二条取 NO_OVERWRITE 之后的
    * 内容 3；重放后立即上下文的最后内容为 3。 */
   ResetMapCapture();
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 3u);
   CHECK(ok);
   CHECK(g_map_calls == 2u);
   CHECK(g_unmap_calls == 2u);
   CHECK(g_map_types[0] == D3D10_DDI_MAP_WRITE_DISCARD);
   CHECK(g_map_types[1] == D3D10_DDI_MAP_WRITE_DISCARD);
   CHECK(g_map_snapshot[0] == 1u);
   CHECK(g_map_snapshot[1] == 3u);
   CHECK(*(unsigned *)g_map_store == 3u);

   StreamClear(StreamOf(g_ctx));
}

/* 非动态资源与 READ、WRITE、READ_WRITE 各拒绝一例：报 E_INVALIDARG，原因串分别是
 * not-dynamic 与 map-type，不录记录。 */
static void
test_map_rejects(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local;
   D3D10DDI_MAPPED_SUBRESOURCE mapped;

   struct RejectCase
   {
      bool dynamic;
      D3D10_DDI_MAP map_type;
      const char *reason;
   };
   const RejectCase cases[] = {
      { false, D3D10_DDI_MAP_WRITE_DISCARD, "not-dynamic" },
      { true, D3D10_DDI_MAP_READ, "map-type" },
      { true, D3D10_DDI_MAP_WRITE, "map-type" },
      { true, D3D10_DDI_MAP_READWRITE, "map-type" },
   };

   for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      PrepareContext();
      InstallImmediate();
      InstallRecordTable();
      g_region_count = 0;
      ResetMapCapture();
      SetMapBuffer(256u, cases[i].dynamic);
      local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);

      memset(&mapped, 0, sizeof mapped);
      g_dc_table.pfnResourceMap(hDevice, local, 0, cases[i].map_type, 0, &mapped);
      CHECK(g_set_errors == 1u);
      CHECK(g_last_error == E_INVALIDARG);
      CHECK(strstr(g_last_log, cases[i].reason) != NULL);
      CHECK(mapped.pData == NULL);
      CHECK(StreamOf(g_ctx)->records == 0u);
      CHECK(StreamOf(g_ctx)->failed == false);
   }
}

/* ---- 十九、压缩格式的行数按块行算 --------------------------------------------- */

/* 块行数的取值，以及压缩格式在延迟上下文上的系统内存上传与 Map 写回。压缩格式取
 * D3D11 的块尺寸：BC1 每 4×4 块 8 字节、BC7 每 4×4 块 16 字节。尚未在开发板上运行过，
 * 行距取紧排值（块列数 × 块字节数）。改动前按像素高算行数：64×64 的 BC1 上传录
 * 8192 字节（多读应用源缓冲 6144 字节），16×16 的 BC1 写回写 16 行（写出 4 行块的
 * 映射区）。 */
static void
test_block_compressed_rows(void)
{
   const D3D10DDI_HDEVICE hDevice = ContextHandle();
   D3D10DDI_HRESOURCE local;
   D3D10_DDI_BOX box;
   D3D10DDI_MAPPED_SUBRESOURCE mapped;
   const RecordHead *head;
   bool ok = false;

   /* 与 test_update_subresource_up_box 的 UpArgs 同布局。 */
   struct UpArgs
   {
      D3D10DDI_HRESOURCE dst;
      UINT subresource;
      D3D10_DDI_BOX dst_box;
      BOOL has_dst_box;
      ArrayRef source;
      UINT row_pitch;
      UINT depth_pitch;
      UINT copy_flags;
   };

   /* 块行数：BC7 256×256 是 64 行块；516×516 的 BC7 第 1 级 258 行是 65 行块（最后
    * 2 行也占一行块）；高 2 与 1 的 mip 各占一行块；高 0 为 0；未压缩格式（块高 1）
    * 与块高 0 都按像素高。 */
   CHECK(BlockRowCount(256u, 4u) == 64u);
   CHECK(BlockRowCount(258u, 4u) == 65u);
   CHECK(BlockRowCount(2u, 4u) == 1u);
   CHECK(BlockRowCount(1u, 4u) == 1u);
   CHECK(BlockRowCount(0u, 4u) == 0u);
   CHECK(BlockRowCount(64u, 1u) == 64u);
   CHECK(BlockRowCount(64u, 0u) == 64u);
   CHECK(BlockRowCount(0xFFFFFFFFu, 4u) == 0x40000000u);

   /* 系统内存上传：64×64 的 BC1，行距 128（16 块 × 8 字节）。整个子资源 16 行块：
    * 跨度 15 × 128 + 128 = 2048。框 (4,4)-(12,12)：2 列块 2 行块，跨度
    * 128 + 16 = 144。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   g_up_calls = 0;
   memset(g_test_resources, 0, sizeof g_test_resources);
   g_test_resources[0].object = &g_object[0];
   g_test_resources[0].width = 64;
   g_test_resources[0].height = 64;
   g_test_resources[0].depth = 1;
   g_test_resources[0].block = 8;
   g_test_resources[0].block_width = 4;
   g_test_resources[0].block_height = 4;
   g_test_resources[0].has_pipe = true;
   for (unsigned i = 0; i < sizeof g_up_source; ++i)
      g_up_source[i] = (unsigned char)((i * 29u + 3u) & 0xFFu);
   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);

   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, NULL, g_up_source,
                                             128, 2048, 0);
   box.left = 4;
   box.top = 4;
   box.front = 0;
   box.right = 12;
   box.bottom = 12;
   box.back = 1;
   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, &box, g_up_source,
                                             128, 2048, 0);
   /* 空框（左右相等）与倒置框（上大于下）：不读源数据，载荷为空。 */
   box.right = 4;
   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, &box, g_up_source,
                                             128, 2048, 0);
   CHECK(strstr(g_last_log, "empty or inverted") != NULL);
   box.right = 12;
   box.top = 12;
   box.bottom = 4;
   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, &box, g_up_source,
                                             128, 2048, 0);
   CHECK(strstr(g_last_log, "empty or inverted") != NULL);
   CHECK(StreamOf(g_ctx)->records == 4u);
   CHECK(g_errors == 0u);
   {
      const unsigned expected[4] = { 2048u, 144u, 0u, 0u };
      const unsigned char *at = StreamOf(g_ctx)->first->data;

      for (unsigned i = 0; i < 4u; ++i) {
         const UpArgs *args;

         head = (const RecordHead *)at;
         CHECK(head->member == (unsigned)ID_pfnResourceUpdateSubresourceUP);
         args = (const UpArgs *)(at + sizeof(RecordHead));
         CHECK(args->source.count == expected[i]);
         if (expected[i] != 0u) {
            CHECK(memcmp((const unsigned char *)head + args->source.offset,
                         g_up_source, expected[i]) == 0);
         }
         at += AlignUp16(head->length);
      }
   }
   StreamClear(StreamOf(g_ctx));

   /* 6×6 的 BC1 子资源（mip 边缘不足一块）：2 列块 2 行块，行距 16，跨度 32。 */
   PrepareContext();
   InstallRecordTable();
   g_region_count = 0;
   g_test_resources[0].width = 6;
   g_test_resources[0].height = 6;
   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);
   g_dc_table.pfnResourceUpdateSubresourceUP(hDevice, local, 0, NULL, g_up_source,
                                             16, 32, 0);
   CHECK(StreamOf(g_ctx)->records == 1u);
   head = (const RecordHead *)StreamOf(g_ctx)->first->data;
   CHECK(((const UpArgs *)((const unsigned char *)head + sizeof(RecordHead)))
            ->source.count == 32u);
   StreamClear(StreamOf(g_ctx));

   /* Map 写回：16×16 的动态 BC1，行距 32（4 块 × 8 字节），4 行块。切片 128 字节；
    * 重放到立即上下文的映射区只写前 128 字节，其后的字节保持哨兵值。 */
   PrepareContext();
   InstallImmediate();
   InstallRecordTable();
   g_region_count = 0;
   ResetMapCapture();
   memset(g_test_resources, 0, sizeof g_test_resources);
   g_test_resources[0].object = &g_object[0];
   g_test_resources[0].width = 16;
   g_test_resources[0].height = 16;
   g_test_resources[0].depth = 1;
   g_test_resources[0].block = 8;
   g_test_resources[0].block_width = 4;
   g_test_resources[0].block_height = 4;
   g_test_resources[0].row_pitch = 32;
   g_test_resources[0].depth_pitch = 128;
   g_test_resources[0].dynamic = true;
   g_test_resources[0].has_pipe = true;
   g_map_store_row_pitch = 32;
   local = LocalHandle<D3D10DDI_HRESOURCE>(&g_object[0]);

   memset(&mapped, 0, sizeof mapped);
   g_dc_table.pfnResourceMap(hDevice, local, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0,
                             &mapped);
   CHECK(g_errors == 0u);
   CHECK(mapped.pData != NULL);
   CHECK(mapped.RowPitch == 32u);
   if (mapped.pData != NULL)
      memset(mapped.pData, 0xAB, 128);
   g_dc_table.pfnResourceUnmap(hDevice, local, 0);
   CHECK(StreamOf(g_ctx)->records == 2u);
   {
      const MapSlice *slice =
         MapSliceFind(StreamOf(g_ctx), &g_object[0], 0u);

      CHECK(slice != NULL);
      if (slice != NULL) {
         CHECK(slice->geometry.height == 4u);
         CHECK(slice->bytes == 128u);
      }
   }

   memset(g_map_store, 0x5A, sizeof g_map_store);
   CHECK(ReplayStream(*StreamOf(g_ctx), &g_immediate, hDevice, &ok) == 2u);
   CHECK(ok);
   CHECK(g_map_calls == 1u);
   CHECK(g_unmap_calls == 1u);
   for (unsigned i = 0; i < sizeof g_map_store; ++i)
      CHECK(g_map_store[i] == (i < 128u ? 0xABu : 0x5Au));
   StreamClear(StreamOf(g_ctx));
}

/* ---- 七、私有区与成员号 ------------------------------------------------------ */

static void
test_private_area(void)
{
   CHECK(DeferredContextBytes() >= sizeof(DeferredContext) + sizeof(RecordStream));
   CHECK(StreamOffset() >= sizeof(DeferredContext));
   CHECK((StreamOffset() % (size_t)alignof(RecordStream)) == 0u);
   CHECK(MEMBER_COUNT_ == 178u);
   for (unsigned i = 0; i < MEMBER_COUNT_; ++i)
      CHECK(RecordMemberName(i) != NULL);
   CHECK(strcmp(RecordMemberName(MEMBER_COUNT_), "?") == 0);
}

int
main(void)
{
   g_callbacks.pfnSetErrorCb = FakeSetError;
   g_callbacks.pfnPerformAmortizedProcessingCb = FakeAmortized;
   memset(g_regions, 0, sizeof g_regions);

   test_private_area();
   test_replay_matches_direct();
   test_record_format();
   test_hold_dedup();
   test_block_boundary();
   test_empty_bindings();
   test_install_scope();
   test_draw_and_clear();
   test_update_subresource_up_box();
   test_update_tile_mappings();
   test_update_tiles_source();
   test_tiled_resource_barrier();
   test_video_format_upload();
   test_video_view_clear_discard();
   test_more_entries();
   test_source_bytes_rejects();
   test_tile_copy_entries();
   test_device_stubs();
   test_state_guard();
   test_map_discard_example();
   test_map_no_overwrite();
   test_map_rejects();
   test_block_compressed_rows();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_dc_record_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_dc_record_test: PASS (0 checks failed)\n");
   return 0;
}
