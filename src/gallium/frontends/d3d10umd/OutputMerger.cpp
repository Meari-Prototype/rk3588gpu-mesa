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
 * OutputMerger.cpp --
 *    Functions that manipulate the output merger state.
 */


#include "OutputMerger.h"
#include "Rasterizer.h"   /* BindRasterizerState */
#include "Shader.h"       /* RasterCbUpdate */
#include "State.h"

#include "Debug.h"
#include "Format.h"
#include "UmdPolicy.h"   /* 无附件帧缓冲与软件屏的判定 */
#include "UavClearPolicy.h"

#include "util/u_framebuffer.h"
#include "util/format/u_format.h"

/* 只读 DSV 的两位与 UmdPolicy.h 的常量对齐 */
static_assert((unsigned)D3D11_DDI_CREATE_DSV_READ_ONLY_DEPTH ==
                 d3d10umd_policy::DSV_READ_ONLY_DEPTH,
              "read-only depth flag");
static_assert((unsigned)D3D11_DDI_CREATE_DSV_READ_ONLY_STENCIL ==
                 d3d10umd_policy::DSV_READ_ONLY_STENCIL,
              "read-only stencil flag");

/* 视图类型常量与头文件枚举逐值对齐。12 是无序访问视图，开发板实测 ClearView
 * 送的 viewType 就是 12。 */
static_assert((unsigned)D3D10DDI_HT_RESOURCE ==
                 d3d10umd_uavclear::CV_HT_RESOURCE, "HT_RESOURCE");
static_assert((unsigned)D3D10DDI_HT_SHADERRESOURCEVIEW ==
                 d3d10umd_uavclear::CV_HT_SHADERRESOURCEVIEW, "HT_SRV");
static_assert((unsigned)D3D10DDI_HT_RENDERTARGETVIEW ==
                 d3d10umd_uavclear::CV_HT_RENDERTARGETVIEW, "HT_RTV");
static_assert((unsigned)D3D10DDI_HT_DEPTHSTENCILVIEW ==
                 d3d10umd_uavclear::CV_HT_DEPTHSTENCILVIEW, "HT_DSV");
static_assert((unsigned)D3D10DDI_HT_SHADER ==
                 d3d10umd_uavclear::CV_HT_SHADER, "HT_SHADER");
static_assert((unsigned)D3D10DDI_HT_ELEMENTLAYOUT ==
                 d3d10umd_uavclear::CV_HT_ELEMENTLAYOUT, "HT_LAYOUT");
static_assert((unsigned)D3D10DDI_HT_BLENDSTATE ==
                 d3d10umd_uavclear::CV_HT_BLENDSTATE, "HT_BLEND");
static_assert((unsigned)D3D10DDI_HT_DEPTHSTENCILSTATE ==
                 d3d10umd_uavclear::CV_HT_DEPTHSTENCILSTATE, "HT_DS_STATE");
static_assert((unsigned)D3D10DDI_HT_RASTERIZERSTATE ==
                 d3d10umd_uavclear::CV_HT_RASTERIZERSTATE, "HT_RASTER");
static_assert((unsigned)D3D10DDI_HT_SAMPLERSTATE ==
                 d3d10umd_uavclear::CV_HT_SAMPLERSTATE, "HT_SAMPLER");
static_assert((unsigned)D3D10DDI_HT_QUERY ==
                 d3d10umd_uavclear::CV_HT_QUERY, "HT_QUERY");
static_assert((unsigned)D3D11DDI_HT_COMMANDLIST ==
                 d3d10umd_uavclear::CV_HT_COMMANDLIST, "HT_COMMANDLIST");
static_assert((unsigned)D3D11DDI_HT_UNORDEREDACCESSVIEW ==
                 d3d10umd_uavclear::CV_HT_UNORDEREDACCESSVIEW, "HT_UAV");
static_assert(d3d10umd_uavclear::CV_HT_UNORDEREDACCESSVIEW == 12u,
              "UAV viewType");
static_assert((unsigned)D3D11_1DDI_HT_DECODE ==
                 d3d10umd_uavclear::CV_HT_DECODE, "HT_DECODE");
static_assert((unsigned)D3D11_1DDI_HT_VIDEOPROCESSORENUM ==
                 d3d10umd_uavclear::CV_HT_VIDEOPROCESSORENUM, "HT_VP_ENUM");
static_assert((unsigned)D3D11_1DDI_HT_VIDEOPROCESSOR ==
                 d3d10umd_uavclear::CV_HT_VIDEOPROCESSOR, "HT_VP");
static_assert((unsigned)D3D11_1DDI_HT_VIDEODECODEROUTPUTVIEW ==
                 d3d10umd_uavclear::CV_HT_VIDEODECODEROUTPUTVIEW, "HT_VDOV");
static_assert((unsigned)D3D11_1DDI_HT_VIDEOPROCESSORINPUTVIEW ==
                 d3d10umd_uavclear::CV_HT_VIDEOPROCESSORINPUTVIEW, "HT_VPIV");
static_assert((unsigned)D3D11_1DDI_HT_VIDEOPROCESSOROUTPUTVIEW ==
                 d3d10umd_uavclear::CV_HT_VIDEOPROCESSOROUTPUTVIEW, "HT_VPOV");
static_assert((unsigned)D3DWDDM2_2DDI_HT_CACHESESSION ==
                 d3d10umd_uavclear::CV_HT_CACHESESSION, "HT_CACHESESSION");
static_assert(d3d10umd_uavclear::CV_HT_COUNT == 20u, "handle type count");


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateRenderTargetViewSize --
 *
 *    The CalcPrivateRenderTargetViewSize function determines the size
 *    of the user-mode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the size
 *    of the resource video memory) for a render target view.
 *
 * ----------------------------------------------------------------------
 */


SIZE_T APIENTRY
CalcPrivateRenderTargetViewSize(
   D3D10DDI_HDEVICE hDevice,                                               // IN
   __in const D3D10DDIARG_CREATERENDERTARGETVIEW *pCreateRenderTargetView) // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(RenderTargetView);
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateRenderTargetView --
 *
 *    The CreateRenderTargetView function creates a render target view.
 *
 * ----------------------------------------------------------------------
 */

/* 视频格式资源的平面视图分流（VideoResource.cpp 定义）。
 * 返回 0 非视频、1 视频视图成立、2 视频视图拒绝。RTV 走 CreateRenderTargetView
 * （11.0 / 11.1 表同槽、2.0 经 DeviceFuncsWddm.cpp 复制后调它），一处分流覆盖三版。 */
extern "C" int
VideoViewResolve(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDrvResource,
                 unsigned view_dxgi_format, unsigned resource_dimension,
                 int view_kind, struct pipe_resource **out_alias);
void APIENTRY
CreateRenderTargetView(
   D3D10DDI_HDEVICE hDevice,                                               // IN
   __in const D3D10DDIARG_CREATERENDERTARGETVIEW *pCreateRenderTargetView, // IN
   D3D10DDI_HRENDERTARGETVIEW hRenderTargetView,                           // IN
   D3D10DDI_HRTRENDERTARGETVIEW hRTRenderTargetView)                       // IN
{
   LOG_ENTRYPOINT();

   struct pipe_resource *resource = CastPipeResource(pCreateRenderTargetView->hDrvResource);
   RenderTargetView *pRTView = CastRenderTargetView(hRenderTargetView);

   pRTView->ref.owner = NULL;   /* 建成功才登记，早退时 Destroy 不摘 */

   /* 视频格式资源上的 RTV 分流。表里对应平面别名成立时，
    * 把 surface 建在该别名上；维度与层范围沿用下面通用 switch。非视频 vr=0 不动。
    * 回错口径同本函数缓冲分支：Create* 只交 E_OUTOFMEMORY，原因已由
    * VideoViewResolve 写一行。 */
   {
      struct pipe_resource *valias = NULL;
      const int vr = VideoViewResolve(hDevice,
                                      pCreateRenderTargetView->hDrvResource,
                                      (unsigned)pCreateRenderTargetView->Format,
                                      (unsigned)pCreateRenderTargetView->ResourceDimension,
                                      1 /* RTV */, &valias);
      if (vr == 2) {
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      if (vr == 1)
         resource = valias;
   }
   struct pipe_surface desc;

   memset(&desc, 0, sizeof desc);
   pipe_resource_reference(&desc.texture, resource);
   desc.format = FormatTranslate(pCreateRenderTargetView->Format, false);

   switch (pCreateRenderTargetView->ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
      LOG_UNSUPPORTED("Render target view into buffer!");
      /* Create* 经 pfnSetErrorCb 只许 E_OUTOFMEMORY /
       * D3DDDIERR_DEVICEREMOVED，别的值运行时判 critical、故意丢设备（同
       * Shader.cpp 的 ShaderCreateFailed）。回错后运行时
       * 认定句柄无效、不调 Destroy，上面拿的 texture 引用这里放掉；万一调到，
       * surface.texture 为空、ref.owner 为空，Destroy 两步都无害。 */
      pipe_resource_reference(&desc.texture, NULL);
      pRTView->surface.texture = NULL;
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   case D3D10DDIRESOURCE_TEXTURE1D:
      ASSERT(pCreateRenderTargetView->Tex1D.ArraySize != (UINT)-1);
      desc.level = pCreateRenderTargetView->Tex1D.MipSlice;
      desc.first_layer = pCreateRenderTargetView->Tex1D.FirstArraySlice;
      desc.last_layer = pCreateRenderTargetView->Tex1D.ArraySize - 1 +
                                 desc.first_layer;
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      ASSERT(pCreateRenderTargetView->Tex2D.ArraySize != (UINT)-1);
      desc.level = pCreateRenderTargetView->Tex2D.MipSlice;
      desc.first_layer = pCreateRenderTargetView->Tex2D.FirstArraySlice;
      desc.last_layer = pCreateRenderTargetView->Tex2D.ArraySize - 1 +
                                 desc.first_layer;
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      desc.level = pCreateRenderTargetView->Tex3D.MipSlice;
      desc.first_layer = pCreateRenderTargetView->Tex3D.FirstW;
      desc.last_layer = pCreateRenderTargetView->Tex3D.WSize - 1 +
                                 desc.first_layer;
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      ASSERT(pCreateRenderTargetView->TexCube.ArraySize != (UINT)-1);
      desc.level = pCreateRenderTargetView->TexCube.MipSlice;
      desc.first_layer = pCreateRenderTargetView->TexCube.FirstArraySlice;
      desc.last_layer = pCreateRenderTargetView->TexCube.ArraySize - 1 +
                                 desc.first_layer;
      break;
   default:
      ASSERT(0);
      return;
   }

   pRTView->surface = desc;
   ViewRefLink(&pRTView->ref, CastResource(pCreateRenderTargetView->hDrvResource),
               VIEW_RTV, pRTView);   /* Rotate 要找到引用某个槽的视图 */
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyRenderTargetView --
 *
 *    The DestroyRenderTargetView function destroys the specified
 *    render target view object. The render target view object can
 *    be destoyed only if it is not currently bound to a display device.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyRenderTargetView(D3D10DDI_HDEVICE hDevice,                       // IN
                        D3D10DDI_HRENDERTARGETVIEW hRenderTargetView)   // IN
{
   LOG_ENTRYPOINT();

   RenderTargetView *pRTView = CastRenderTargetView(hRenderTargetView);

   ViewRefUnlink(&pRTView->ref);
   pipe_resource_reference(&pRTView->surface.texture, NULL);
}


/*
 * ----------------------------------------------------------------------
 *
 * ClearRenderTargetView --
 *
 *    The ClearRenderTargetView function clears the specified
 *    render target view by setting it to a constant value.
 *
 * ----------------------------------------------------------------------
 */

/* D3D 的浮点清色 → gallium 的 pipe_color_union。10.x 的 ClearRenderTargetView
 * 与 11.1 的 ClearView11_1 共用这个换算。DX10 的清色总是浮点，gallium 按目标
 * 格式收整数或浮点；超界与 NaN 按 int/uint 范围夹住（真正的 clamp 在驱动后端做）。 */
static void
TranslateClearColor(enum pipe_format format,
                    const FLOAT pColorRGBA[4],
                    union pipe_color_union *clear_color)
{
   /*
    * DX10 always uses float clear color but gallium does not.
    * Conversion should just be ordinary conversion. Actual clamping will
    * be done later but need to make sure values exceeding int/uint range
    * are handled correctly.
    */
   if (util_format_is_pure_integer(format)) {
      if (util_format_is_pure_sint(format)) {
         unsigned i;
         /* If only MIN_INT/UINT32 in c++ code would work... */
         int min_int32 = 0x80000000;
         int max_int32 = 0x7fffffff;
         for (i = 0; i < 4; i++) {
            float value = pColorRGBA[i];
            /* This is an expanded clamp to handle NaN and integer conversion. */
            if (util_is_nan(value)) {
               clear_color->i[i] = 0;
            } else if (value <= (float)min_int32) {
               clear_color->i[i] = min_int32;
            } else if (value >= (float)max_int32) {
               clear_color->i[i] = max_int32;
            } else {
               clear_color->i[i] = value;
            }
         }
      }
      else {
         assert(util_format_is_pure_uint(format));
         unsigned i;
         unsigned max_uint32 = 0xffffffffU;
         for (i = 0; i < 4; i++) {
            float value = pColorRGBA[i];
            /* This is an expanded clamp to handle NaN and integer conversion. */
            if (!(value >= 0.0f)) {
               /* Handles NaN. */
               clear_color->ui[i] = 0;
            } else if (value >= (float)max_uint32) {
               clear_color->ui[i] = max_uint32;
            } else {
               clear_color->ui[i] = value;
            }
         }
      }
   }
   else {
      clear_color->f[0] = pColorRGBA[0];
      clear_color->f[1] = pColorRGBA[1];
      clear_color->f[2] = pColorRGBA[2];
      clear_color->f[3] = pColorRGBA[3];
   }
}

void APIENTRY
ClearRenderTargetView(D3D10DDI_HDEVICE hDevice,                      // IN
                      D3D10DDI_HRENDERTARGETVIEW hRenderTargetView,  // IN
                      FLOAT pColorRGBA[4])                           // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_surface *surface = CastPipeRenderTargetView(hRenderTargetView);
   union pipe_color_union clear_color;

   TranslateClearColor(surface->format, pColorRGBA, &clear_color);

   pipe->clear_render_target(pipe,
                             surface,
                             &clear_color,
                             0, 0,
                             pipe_surface_width(surface),
                             pipe_surface_height(surface),
                             true);
}


/* Uav.cpp：按矩形清 UAV。3D 纹理在那里写原因后返回。 */
void
UavClearViewRects(Device *pDevice, UnorderedAccessView *pUav,
                  const FLOAT Color[4], const D3D10_DDI_RECT *pRects,
                  UINT NumRects);

/* 拒绝记一行：对象是视图，字段是 viewType / hView / Color，取值写在行里。
 * 每个原因一个计数器，避免别的原因占满前 3 次之后把新原因压掉。 */
static void
ClearViewRejected(unsigned *counter, unsigned view_type, const void *h_view,
                  const void *color, const char *reason)
{
   if (!d3d10umd_log_slot(counter))
      return;
   DebugPrintf("ClearView11_1 #%u: REJECT viewType=%u hView=%p Color=%p: %s\n",
               *counter, view_type, h_view, color, reason);
}

static void
ClearViewRejectDepth(unsigned *counter, unsigned view_type, const void *h_view,
                     enum pipe_format format, const char *reason)
{
   if (!d3d10umd_log_slot(counter))
      return;
   DebugPrintf("ClearView11_1 #%u: REJECT viewType=%u hView=%p format=%s(%u): "
               "%s\n",
               *counter, view_type, h_view, util_format_name(format),
               (unsigned)format, reason);
}

/* 清视图的一个矩形。与 ClearRenderTargetView、ClearDepthStencilView 相同，一次
 * 调用交整个视图的层范围（first_layer..last_layer），层的处理在驱动：gallium 的
 * clear_render_target / clear_depth_stencil 按视图的层范围清，软件屏的
 * util_clear_render_target / util_clear_depth_stencil 逐层清（u_surface.c），
 * panfrost 在 blitter 不能一次画多层时逐层调 blitter（pan_resource.c）。
 * render_condition_enabled 传 true：谓词为假时由驱动跳过。 */
static void
ClearSurfaceRect(struct pipe_context *pipe, const struct pipe_surface *surface,
                 bool depth, const union pipe_color_union *color,
                 float depth_value, unsigned x, unsigned y, unsigned w,
                 unsigned h)
{
   if (w == 0 || h == 0)
      return;
   /* gallium 的两个清除入口收非 const 的表面，交一份副本 */
   struct pipe_surface view = *surface;
   if (depth)
      pipe->clear_depth_stencil(pipe, &view, PIPE_CLEAR_DEPTH,
                                (double)depth_value, 0, x, y, w, h, true);
   else
      pipe->clear_render_target(pipe, &view, color, x, y, w, h, true);
}

static void
ClearSurfaceRects(struct pipe_context *pipe, const struct pipe_surface *surface,
                  bool depth, const union pipe_color_union *color, float depth_value,
                  const D3D10_DDI_RECT *pRects, UINT NumRects)
{
   using namespace d3d10umd_uavclear;

   const unsigned width = pipe_surface_width(surface);
   const unsigned height = pipe_surface_height(surface);

   if (ClearViewClearsWhole(pRects, NumRects)) {
      ClearSurfaceRect(pipe, surface, depth, color, depth_value, 0, 0, width,
                       height);
      return;
   }

   for (UINT i = 0; i < NumRects; ++i) {
      ClearRectSpan span;
      if (!ClipClearPixelRect((int)pRects[i].left, (int)pRects[i].top,
                              (int)pRects[i].right, (int)pRects[i].bottom,
                              width, height, &span))
         continue;
      ClearSurfaceRect(pipe, surface, depth, color, depth_value, span.x,
                       span.y, span.width, span.height);
   }
}

/* 视频视图的逐平面清（VideoResource.cpp 定义）。三种视频视图（视频处理器输入
 * 视图、输出视图、解码器输出视图）按逻辑尺寸清，颜色分量按视频格式映射到各
 * 平面（D3D11.3 §5.2.3.3）。 */
extern "C" void
VideoViewClearViewRects(D3D10DDI_HDEVICE hDevice, unsigned view_type,
                        void *hView, const FLOAT Color[4],
                        const D3D10_DDI_RECT *pRects, UINT NumRects);

/* 11.1 的按矩形清视图（PFND3D11_1DDI_CLEARVIEW）。收渲染目标、无序访问视图、
 * 只含深度的深度模板视图与三种视频视图。整数 UAV 把浮点颜色向零取整并夹到
 * 通道范围，NaN 为 0；浮点与 UNORM 走浮点清除的换算。矩形越界的部分不清，
 * 空矩形与倒置矩形跳过，个数为 0 时清整张。数组的层范围一次交驱动清。3D 纹理与其余
 * 视图类型写原因后不做。视频视图在这里一处分流到逐平面清。入口是 void，
 * 拒绝只记日志。 */
void APIENTRY
ClearView11_1(D3D10DDI_HDEVICE hDevice,                 // IN
              D3D11DDI_HANDLETYPE viewType,             // IN
              void *hView,                              // IN
              const FLOAT Color[4],                     // IN
              __in_opt const D3D10_DDI_RECT *pRects,    // IN (optional)
              UINT NumRects)                            // IN
{
   using namespace d3d10umd_uavclear;

   enum {
      CV_LOG_TYPE = 0,
      CV_LOG_NO_VIEW,
      CV_LOG_NO_COLOR,
      CV_LOG_NO_SURFACE,
      CV_LOG_DEPTH,
      CV_LOG_NO_PIPE,
      CV_LOG_COUNT
   };
   static unsigned cnt[CV_LOG_COUNT];

   LOG_ENTRYPOINT();

   const unsigned view_value = (unsigned)viewType;
   const ClearViewKind kind = ClearViewKindFor(view_value);
   if (kind == CLEARVIEW_UNSUPPORTED) {
      ClearViewRejected(&cnt[CV_LOG_TYPE], view_value, hView, Color,
                        ClearViewKindReason(kind));
      return;
   }
   if (!hView) {
      ClearViewRejected(&cnt[CV_LOG_NO_VIEW], view_value, hView, Color,
                        "the view handle is NULL");
      return;
   }
   if (!Color) {
      ClearViewRejected(&cnt[CV_LOG_NO_COLOR], view_value, hView, Color,
                        "the color is NULL");
      return;
   }

   /* 视频视图：一处分流，逐平面清（按逻辑尺寸、不做颜色空间转换）。 */
   if (kind == CLEARVIEW_VIDEO) {
      VideoViewClearViewRects(hDevice, view_value, hView, Color, pRects,
                              NumRects);
      return;
   }

   if (kind == CLEARVIEW_UAV) {
      D3D11DDI_HUNORDEREDACCESSVIEW hUav;
      hUav.pDrvPrivate = hView;
      UavClearViewRects(CastDevice(hDevice), CastUnorderedAccessView(hUav),
                        Color, pRects, NumRects);
      return;
   }

   struct pipe_context *pipe = CastPipeContext(hDevice);
   if (!pipe) {
      ClearViewRejected(&cnt[CV_LOG_NO_PIPE], view_value, hView, Color,
                        "the device has no pipe context");
      return;
   }

   if (kind == CLEARVIEW_DSV) {
      if (!pipe->clear_depth_stencil) {
         ClearViewRejected(&cnt[CV_LOG_NO_PIPE], view_value, hView, Color,
                           "the device has no depth clear");
         return;
      }
      D3D10DDI_HDEPTHSTENCILVIEW hDsv;
      hDsv.pDrvPrivate = hView;
      struct pipe_surface *surface = CastPipeDepthStencilView(hDsv);
      if (!surface || !surface->texture) {
         ClearViewRejected(&cnt[CV_LOG_NO_SURFACE], view_value, hView, Color,
                           "the view handle is not a live depth-stencil view");
         return;
      }
      const DepthViewVerdict depth_kind = DepthViewClearVerdict(surface->format);
      if (depth_kind != DEPTH_VIEW_OK) {
         ClearViewRejectDepth(&cnt[CV_LOG_DEPTH], view_value, hView,
                              surface->format, DepthViewClearReason(depth_kind));
         return;
      }
      ClearSurfaceRects(pipe, surface, true, NULL,
                        ClearViewDepthValue(Color[0]), pRects, NumRects);
      return;
   }

   if (!pipe->clear_render_target) {
      ClearViewRejected(&cnt[CV_LOG_NO_PIPE], view_value, hView, Color,
                        "the device has no color clear");
      return;
   }
   D3D10DDI_HRENDERTARGETVIEW hRenderTargetView;
   hRenderTargetView.pDrvPrivate = hView;
   struct pipe_surface *surface = CastPipeRenderTargetView(hRenderTargetView);
   if (!surface || !surface->texture) {
      ClearViewRejected(&cnt[CV_LOG_NO_SURFACE], view_value, hView, Color,
                        "the view handle is not a live render-target view");
      return;
   }

   union pipe_color_union clear_color;
   TranslateClearColor(surface->format, Color, &clear_color);
   ClearSurfaceRects(pipe, surface, false, &clear_color, 0.0f, pRects, NumRects);
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateDepthStencilViewSize --
 *
 *    The CalcPrivateDepthStencilViewSize function determines the size
 *    of the user-mode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the size
 *    of the resource video memory) for a depth stencil view.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateDepthStencilViewSize(
   D3D10DDI_HDEVICE hDevice,                                               // IN
   __in const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *pCreateDepthStencilView) // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(DepthStencilView);
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateDepthStencilView --
 *
 *    The CreateDepthStencilView function creates a depth stencil view.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateDepthStencilView(
   D3D10DDI_HDEVICE hDevice,                                               // IN
   __in const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *pCreateDepthStencilView, // IN
   D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView,                           // IN
   D3D10DDI_HRTDEPTHSTENCILVIEW hRTDepthStencilView)                       // IN
{
   LOG_ENTRYPOINT();

   struct pipe_resource *resource = CastPipeResource(pCreateDepthStencilView->hDrvResource);
   DepthStencilView *pDSView = CastDepthStencilView(hDepthStencilView);

   pDSView->ref.owner = NULL;   /* 同 CreateRenderTargetView */
   pDSView->read_only = 0;      /* 11.x 的入口在转调之后记 Flags */

   struct pipe_surface desc;

   memset(&desc, 0, sizeof desc);
   pipe_resource_reference(&desc.texture, resource);
   desc.format = FormatTranslate(pCreateDepthStencilView->Format, true);

   switch (pCreateDepthStencilView->ResourceDimension) {
   case D3D10DDIRESOURCE_TEXTURE1D:
      ASSERT(pCreateDepthStencilView->Tex1D.ArraySize != (UINT)-1);
      desc.level = pCreateDepthStencilView->Tex1D.MipSlice;
      desc.first_layer = pCreateDepthStencilView->Tex1D.FirstArraySlice;
      desc.last_layer = pCreateDepthStencilView->Tex1D.ArraySize - 1 +
                                 desc.first_layer;
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      ASSERT(pCreateDepthStencilView->Tex2D.ArraySize != (UINT)-1);
      desc.level = pCreateDepthStencilView->Tex2D.MipSlice;
      desc.first_layer = pCreateDepthStencilView->Tex2D.FirstArraySlice;
      desc.last_layer = pCreateDepthStencilView->Tex2D.ArraySize - 1 +
                                 desc.first_layer;
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      ASSERT(pCreateDepthStencilView->TexCube.ArraySize != (UINT)-1);
      desc.level = pCreateDepthStencilView->TexCube.MipSlice;
      desc.first_layer = pCreateDepthStencilView->TexCube.FirstArraySlice;
      desc.last_layer = pCreateDepthStencilView->TexCube.ArraySize - 1 +
                                 desc.first_layer;
      break;
   default:
      ASSERT(0);
      return;
   }

   pDSView->surface = desc;
   ViewRefLink(&pDSView->ref, CastResource(pCreateDepthStencilView->hDrvResource),
               VIEW_DSV, pDSView);
}

/* 11.x 接口的 DSV 私有区大小（PFND3D11DDI_CALCPRIVATEDEPTHSTENCILVIEWSIZE，
 * d3d10umddi.h，11.1 表同槽同类型）。私有区还是同一个 DepthStencilView。 */
SIZE_T APIENTRY
CalcPrivateDepthStencilViewSize11(
   D3D10DDI_HDEVICE hDevice,                                                 // IN
   __in const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *pCreateDepthStencilView)   // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频），口径同 10.x 的 Calc */
   return sizeof(DepthStencilView);
}

/* 11.x 接口的建 DSV（PFND3D11DDI_CREATEDEPTHSTENCILVIEW，d3d10umddi.h）。
 * D3D11DDIARG_CREATEDEPTHSTENCILVIEW 与 10.x 的差别只有 ResourceDimension 后多了
 * 一个 Flags 字段：READ_ONLY_DEPTH(0x1) / READ_ONLY_STENCIL(0x2)
 *（D3D11_DDI_CREATEDEPTHSTENCILVIEW_FLAG [SDK: um/d3d10umddi.h]）。
 * 只读 DSV 是 11_0 起的必备功能：同一深度面可以同时作深度附件（只测不写）与
 * 着色器资源。标志记在视图上，绑定时 BindDepthStencilState 对只读的面关写
 *（UmdPolicy.h 的 DsaVariantFor）。Flags 里两位以外的位 DDI 没有定义，写一行后
 * 忽略。其余字段与 10.x 同型，转结构后走 CreateDepthStencilView。 */
void APIENTRY
CreateDepthStencilView11(
   D3D10DDI_HDEVICE hDevice,                                                 // IN
   __in const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *pCreateDepthStencilView,   // IN
   D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView,                             // IN
   D3D10DDI_HRTDEPTHSTENCILVIEW hRTDepthStencilView)                         // IN
{
   LOG_ENTRYPOINT();

   if (pCreateDepthStencilView->Flags & ~(UINT)D3D11_DDI_CREATE_DSV_FLAG_MASK) {
      static unsigned flag_log = 0;
      if (d3d10umd_log_slot(&flag_log)) {
         DebugPrintf("CreateDepthStencilView11 #%u: Flags=0x%x has bits outside "
                     "D3D11_DDI_CREATE_DSV_FLAG_MASK (0x%x), ignored (hView=%p)\n",
                     flag_log, pCreateDepthStencilView->Flags,
                     (unsigned)D3D11_DDI_CREATE_DSV_FLAG_MASK,
                     hDepthStencilView.pDrvPrivate);
      }
   }

   D3D10DDIARG_CREATEDEPTHSTENCILVIEW create10;
   memset(&create10, 0, sizeof create10);
   create10.hDrvResource = pCreateDepthStencilView->hDrvResource;
   create10.Format = pCreateDepthStencilView->Format;
   create10.ResourceDimension = pCreateDepthStencilView->ResourceDimension;

   switch (pCreateDepthStencilView->ResourceDimension) {
   case D3D10DDIRESOURCE_TEXTURE1D:
      create10.Tex1D = pCreateDepthStencilView->Tex1D;
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      create10.Tex2D = pCreateDepthStencilView->Tex2D;
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      create10.TexCube = pCreateDepthStencilView->TexCube;
      break;
   default:
      ASSERT(0);
      return;
   }

   CreateDepthStencilView(hDevice, &create10, hDepthStencilView,
                          hRTDepthStencilView);
   CastDepthStencilView(hDepthStencilView)->read_only =
      pCreateDepthStencilView->Flags & D3D11_DDI_CREATE_DSV_FLAG_MASK;
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyDepthStencilView --
 *
 *    The DestroyDepthStencilView function destroys the specified
 *    depth stencil view object. The depth stencil view object can
 *    be destoyed only if it is not currently bound to a display device.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyDepthStencilView(D3D10DDI_HDEVICE hDevice,                       // IN
                        D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView)   // IN
{
   LOG_ENTRYPOINT();

   DepthStencilView *pDSView = CastDepthStencilView(hDepthStencilView);

   ViewRefUnlink(&pDSView->ref);
   pipe_resource_reference(&pDSView->surface.texture, NULL);
}


/*
 * ----------------------------------------------------------------------
 *
 * ClearDepthStencilView --
 *
 *    The ClearDepthStencilView function clears the specified
 *    currently bound depth-stencil view.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ClearDepthStencilView(D3D10DDI_HDEVICE hDevice,                      // IN
                      D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView,  // IN
                      UINT Flags,                                    // IN
                      FLOAT Depth,                                   // IN
                      UINT8 Stencil)                                 // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_surface *surface = CastPipeDepthStencilView(hDepthStencilView);

   unsigned flags = 0;
   if (Flags & D3D10_DDI_CLEAR_DEPTH) {
      flags |= PIPE_CLEAR_DEPTH;
   }
   if (Flags & D3D10_DDI_CLEAR_STENCIL) {
      flags |= PIPE_CLEAR_STENCIL;
   }

   pipe->clear_depth_stencil(pipe,
                             surface,
                             flags,
                             Depth,
                             Stencil,
                             0, 0,
                             pipe_surface_width(surface),
                             pipe_surface_height(surface),
                             true);
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateBlendStateSize --
 *
 *    The CalcPrivateBlendStateSize function determines the size of
 *    the user-mode display driver's private region of memory (that
 *    is, the size of internal driver structures, not the size of
 *    the resource video memory) for a blend state.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateBlendStateSize(D3D10DDI_HDEVICE hDevice,                     // IN
                          __in const D3D10_DDI_BLEND_DESC *pBlendDesc)  // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(BlendState);
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateBlendStateSize1 --
 *
 *    The CalcPrivateBlendStateSize1 function determines the size of
 *    the user-mode display driver's private region of memory (that
 *    is, the size of internal driver structures, not the size of
 *    the resource video memory) for a blend state.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateBlendStateSize1(D3D10DDI_HDEVICE hDevice,                     // IN
                           __in const D3D10_1_DDI_BLEND_DESC *pBlendDesc)  // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(BlendState);
}


/*
 * ----------------------------------------------------------------------
 *
 * translateBlendOp --
 *
 *   Translate blend function from svga3d to gallium representation.
 *
 * ----------------------------------------------------------------------
 */
static uint
translateBlendOp(D3D10_DDI_BLEND_OP op)
{
   switch (op) {
   case D3D10_DDI_BLEND_OP_ADD:
      return PIPE_BLEND_ADD;
   case D3D10_DDI_BLEND_OP_SUBTRACT:
      return PIPE_BLEND_SUBTRACT;
   case D3D10_DDI_BLEND_OP_REV_SUBTRACT:
      return PIPE_BLEND_REVERSE_SUBTRACT;
   case D3D10_DDI_BLEND_OP_MIN:
      return PIPE_BLEND_MIN;
   case D3D10_DDI_BLEND_OP_MAX:
      return PIPE_BLEND_MAX;
   default:
      assert(0);
      return PIPE_BLEND_ADD;
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * translateBlend --
 *
 *   Translate blend factor from svga3d to gallium representation.
 *
 * ----------------------------------------------------------------------
 */
static uint
translateBlend(Device *pDevice,
               D3D10_DDI_BLEND blend)
{
   if (!pDevice->max_dual_source_render_targets) {
      switch (blend) {
      case D3D10_DDI_BLEND_SRC1_COLOR:
      case D3D10_DDI_BLEND_SRC1_ALPHA:
         LOG_UNSUPPORTED(true);
         return D3D10_DDI_BLEND_ZERO;
      case D3D10_DDI_BLEND_INV_SRC1_COLOR:
      case D3D10_DDI_BLEND_INV_SRC1_ALPHA:
         LOG_UNSUPPORTED(true);
         return D3D10_DDI_BLEND_ONE;
      default:
         break;
      }
   }

   switch (blend) {
   case D3D10_DDI_BLEND_ZERO:
      return PIPE_BLENDFACTOR_ZERO;
   case D3D10_DDI_BLEND_ONE:
      return PIPE_BLENDFACTOR_ONE;
   case D3D10_DDI_BLEND_SRC_COLOR:
      return PIPE_BLENDFACTOR_SRC_COLOR;
   case D3D10_DDI_BLEND_INV_SRC_COLOR:
      return PIPE_BLENDFACTOR_INV_SRC_COLOR;
   case D3D10_DDI_BLEND_SRC_ALPHA:
      return PIPE_BLENDFACTOR_SRC_ALPHA;
   case D3D10_DDI_BLEND_INV_SRC_ALPHA:
      return PIPE_BLENDFACTOR_INV_SRC_ALPHA;
   case D3D10_DDI_BLEND_DEST_ALPHA:
      return PIPE_BLENDFACTOR_DST_ALPHA;
   case D3D10_DDI_BLEND_INV_DEST_ALPHA:
      return PIPE_BLENDFACTOR_INV_DST_ALPHA;
   case D3D10_DDI_BLEND_DEST_COLOR:
      return PIPE_BLENDFACTOR_DST_COLOR;
   case D3D10_DDI_BLEND_INV_DEST_COLOR:
      return PIPE_BLENDFACTOR_INV_DST_COLOR;
   case D3D10_DDI_BLEND_SRC_ALPHASAT:
      return PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE;
   case D3D10_DDI_BLEND_BLEND_FACTOR:
      return PIPE_BLENDFACTOR_CONST_COLOR;
   case D3D10_DDI_BLEND_INVBLEND_FACTOR:
      return PIPE_BLENDFACTOR_INV_CONST_COLOR;
   case D3D10_DDI_BLEND_SRC1_COLOR:
      return PIPE_BLENDFACTOR_SRC1_COLOR;
   case D3D10_DDI_BLEND_INV_SRC1_COLOR:
      return PIPE_BLENDFACTOR_INV_SRC1_COLOR;
   case D3D10_DDI_BLEND_SRC1_ALPHA:
      return PIPE_BLENDFACTOR_SRC1_ALPHA;
   case D3D10_DDI_BLEND_INV_SRC1_ALPHA:
      return PIPE_BLENDFACTOR_INV_SRC1_ALPHA;
   default:
      assert(0);
      return PIPE_BLENDFACTOR_ONE;
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * BlendStateMaxRt --
 *
 *    pipe_blend_state::max_rt（"index of max rt"，
 *    p_state.h）。D3D 的混合态管全部 8 个 RT，建的时候不知道会绑几个，所以
 *    8 个都描述。上游这两个入口一直留 0（memset）：softpipe 不看这个字段，
 *    panfrost 只给前 max_rt + 1 个 RT 算混合信息（pan_cmdstream.c
 *    panfrost_create_blend_state 的 rt_count 循环），其余 info[] 是 CALLOC
 *    的 0、enabled = false，发射时按"不写"处理（panfrost_emit_blend）。
 *    结果是多 RT 绘制在开发板只写 RT0（probe fl101_indep_blend：rt1 读回
 *    清屏色 64,64,64,255）。10.0 / 10.1 两个入口都受影响。
 *    单 RT（dwm）不变：panfrost 读 info[] / load_dest_mask / enabled_mask
 *    的地方都按绑定的 RT 过滤（nr_cbufs、fb_rt_mask）。
 *
 * ----------------------------------------------------------------------
 */
static unsigned
BlendStateMaxRt(void)
{
   return MIN2(PIPE_MAX_COLOR_BUFS, D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT) - 1;
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateBlendState --
 *
 *    The CreateBlendState function creates a blend state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateBlendState(D3D10DDI_HDEVICE hDevice,                     // IN
                 __in const D3D10_DDI_BLEND_DESC *pBlendDesc,  // IN
                 D3D10DDI_HBLENDSTATE hBlendState,             // IN
                 D3D10DDI_HRTBLENDSTATE hRTBlendState)         // IN
{
   unsigned i;

   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   BlendState *pBlendState = CastBlendState(hBlendState);
   DeviceNoteObjectCreated(pDevice);   /* 见 DestroyDevice */

   struct pipe_blend_state state;
   memset(&state, 0, sizeof state);

   for (i = 0; i < MIN2(PIPE_MAX_COLOR_BUFS, D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT); ++i) {
      state.rt[i].blend_enable = pBlendDesc->BlendEnable[i];
      state.rt[i].colormask = pBlendDesc->RenderTargetWriteMask[i];

      if (pBlendDesc->BlendEnable[0] != pBlendDesc->BlendEnable[i] ||
          pBlendDesc->RenderTargetWriteMask[0] != pBlendDesc->RenderTargetWriteMask[i]) {
         state.independent_blend_enable = 1;
      }
   }

   state.rt[0].rgb_func = translateBlendOp(pBlendDesc->BlendOp);
   if (pBlendDesc->BlendOp == D3D10_DDI_BLEND_OP_MIN ||
       pBlendDesc->BlendOp == D3D10_DDI_BLEND_OP_MAX) {
      state.rt[0].rgb_src_factor = PIPE_BLENDFACTOR_ONE;
      state.rt[0].rgb_dst_factor = PIPE_BLENDFACTOR_ONE;
   } else {
      state.rt[0].rgb_src_factor = translateBlend(pDevice, pBlendDesc->SrcBlend);
      state.rt[0].rgb_dst_factor = translateBlend(pDevice, pBlendDesc->DestBlend);
   }

   state.rt[0].alpha_func = translateBlendOp(pBlendDesc->BlendOpAlpha);
   if (pBlendDesc->BlendOpAlpha == D3D10_DDI_BLEND_OP_MIN ||
       pBlendDesc->BlendOpAlpha == D3D10_DDI_BLEND_OP_MAX) {
      state.rt[0].alpha_src_factor = PIPE_BLENDFACTOR_ONE;
      state.rt[0].alpha_dst_factor = PIPE_BLENDFACTOR_ONE;
   } else {
      state.rt[0].alpha_src_factor = translateBlend(pDevice, pBlendDesc->SrcBlendAlpha);
      state.rt[0].alpha_dst_factor = translateBlend(pDevice, pBlendDesc->DestBlendAlpha);
   }

   /*
    * Propagate to all the other rendertargets
    */
   for (i = 1; i < MIN2(PIPE_MAX_COLOR_BUFS, D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT); ++i) {
      state.rt[i].rgb_func = state.rt[0].rgb_func;
      state.rt[i].rgb_src_factor = state.rt[0].rgb_src_factor;
      state.rt[i].rgb_dst_factor = state.rt[0].rgb_dst_factor;
      state.rt[i].alpha_func = state.rt[0].alpha_func;
      state.rt[i].alpha_src_factor = state.rt[0].alpha_src_factor;
      state.rt[i].alpha_dst_factor = state.rt[0].alpha_dst_factor;
   }

   state.alpha_to_coverage = pBlendDesc->AlphaToCoverageEnable;
   state.max_rt = BlendStateMaxRt();

   pBlendState->handle = pipe->create_blend_state(pipe, &state);
}


/* 共用主体的前置声明——CreateBlendState1 在它定义之前调用 */
static void
CreateBlendStateFrom10_1(Device *pDevice,
                         const D3D10_1_DDI_BLEND_DESC *pBlendDesc,
                         bool logicop_enable, uint logicop_func,
                         BlendState *pBlendState);

/*
 * ----------------------------------------------------------------------
 *
 * CreateBlendState1 --
 *
 *    The CreateBlendState1 function creates a blend state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateBlendState1(D3D10DDI_HDEVICE hDevice,                     // IN
                  __in const D3D10_1_DDI_BLEND_DESC *pBlendDesc,  // IN
                  D3D10DDI_HBLENDSTATE hBlendState,             // IN
                  D3D10DDI_HRTBLENDSTATE hRTBlendState)         // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   BlendState *pBlendState = CastBlendState(hBlendState);
   DeviceNoteObjectCreated(pDevice);   /* 见 DestroyDevice */

   /* 主体在共用函数 CreateBlendStateFrom10_1 里（11.1 的 CreateBlendState11_1 也要走它，
    * 逻辑运算位从那里传进来）；本入口不带逻辑运算。 */
   CreateBlendStateFrom10_1(pDevice, pBlendDesc, false, 0, pBlendState);
}

/* 10.1 与 11.1 两个建混合状态入口共用的主体。logicop_enable / logicop_func 是 11.1 才有的输入（能力应答里
 * OutputMergerLogicOp 报了支持），pipe_blend_state 的这两个
 * 字段在 gallium 是全管线一份，不是每个 RT 一份：11.1 入口从 RT 数组里取一个
 * 传进来；panfrost 的 blend CSO 认这两个字段（pan_blend_cso.c 的
 * panfrost_create_blend_state 原样抄、pan_cmdstream.c 发射时用）。 */
static void
CreateBlendStateFrom10_1(Device *pDevice,
                         const D3D10_1_DDI_BLEND_DESC *pBlendDesc,
                         bool logicop_enable, uint logicop_func,
                         BlendState *pBlendState)
{
   unsigned i;
   struct pipe_context *pipe = pDevice->pipe;

   struct pipe_blend_state state;
   memset(&state, 0, sizeof state);

   state.alpha_to_coverage = pBlendDesc->AlphaToCoverageEnable;
   state.independent_blend_enable = pBlendDesc->IndependentBlendEnable;
   state.logicop_enable = logicop_enable;
   state.logicop_func = logicop_func;

   for (i = 0; i < MIN2(PIPE_MAX_COLOR_BUFS, D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT); ++i) {
      state.rt[i].blend_enable = pBlendDesc->RenderTarget[i].BlendEnable;
      state.rt[i].colormask = pBlendDesc->RenderTarget[i].RenderTargetWriteMask;

      state.rt[i].rgb_func = translateBlendOp(pBlendDesc->RenderTarget[i].BlendOp);
      if (pBlendDesc->RenderTarget[i].BlendOp == D3D10_DDI_BLEND_OP_MIN ||
          pBlendDesc->RenderTarget[i].BlendOp == D3D10_DDI_BLEND_OP_MAX) {
         state.rt[i].rgb_src_factor = PIPE_BLENDFACTOR_ONE;
         state.rt[i].rgb_dst_factor = PIPE_BLENDFACTOR_ONE;
      } else {
         state.rt[i].rgb_src_factor = translateBlend(pDevice, pBlendDesc->RenderTarget[i].SrcBlend);
         state.rt[i].rgb_dst_factor = translateBlend(pDevice, pBlendDesc->RenderTarget[i].DestBlend);
      }

      state.rt[i].alpha_func = translateBlendOp(pBlendDesc->RenderTarget[i].BlendOpAlpha);
      if (pBlendDesc->RenderTarget[i].BlendOpAlpha == D3D10_DDI_BLEND_OP_MIN ||
          pBlendDesc->RenderTarget[i].BlendOpAlpha == D3D10_DDI_BLEND_OP_MAX) {
         state.rt[i].alpha_src_factor = PIPE_BLENDFACTOR_ONE;
         state.rt[i].alpha_dst_factor = PIPE_BLENDFACTOR_ONE;
      } else {
         state.rt[i].alpha_src_factor = translateBlend(pDevice, pBlendDesc->RenderTarget[i].SrcBlendAlpha);
         state.rt[i].alpha_dst_factor = translateBlend(pDevice, pBlendDesc->RenderTarget[i].DestBlendAlpha);
      }
   }
   state.max_rt = BlendStateMaxRt();

   pBlendState->handle = pipe->create_blend_state(pipe, &state);
}


/* D3D11_1_DDI_LOGIC_OP → PIPE_LOGICOP_*。移植自
 * ref/virtio-win-mesa 的 OutputMerger.cpp（translateLogicOp，MIT），16 个值
 * 一一对应。 */
static uint
translateLogicOp(D3D11_1_DDI_LOGIC_OP logic_op)
{
   switch (logic_op) {
   case D3D11_1_DDI_LOGIC_OP_CLEAR:
      return PIPE_LOGICOP_CLEAR;
   case D3D11_1_DDI_LOGIC_OP_SET:
      return PIPE_LOGICOP_SET;
   case D3D11_1_DDI_LOGIC_OP_COPY:
      return PIPE_LOGICOP_COPY;
   case D3D11_1_DDI_LOGIC_OP_COPY_INVERTED:
      return PIPE_LOGICOP_COPY_INVERTED;
   case D3D11_1_DDI_LOGIC_OP_NOOP:
      return PIPE_LOGICOP_NOOP;
   case D3D11_1_DDI_LOGIC_OP_INVERT:
      return PIPE_LOGICOP_INVERT;
   case D3D11_1_DDI_LOGIC_OP_AND:
      return PIPE_LOGICOP_AND;
   case D3D11_1_DDI_LOGIC_OP_NAND:
      return PIPE_LOGICOP_NAND;
   case D3D11_1_DDI_LOGIC_OP_OR:
      return PIPE_LOGICOP_OR;
   case D3D11_1_DDI_LOGIC_OP_NOR:
      return PIPE_LOGICOP_NOR;
   case D3D11_1_DDI_LOGIC_OP_XOR:
      return PIPE_LOGICOP_XOR;
   case D3D11_1_DDI_LOGIC_OP_EQUIV:
      return PIPE_LOGICOP_EQUIV;
   case D3D11_1_DDI_LOGIC_OP_AND_REVERSE:
      return PIPE_LOGICOP_AND_REVERSE;
   case D3D11_1_DDI_LOGIC_OP_AND_INVERTED:
      return PIPE_LOGICOP_AND_INVERTED;
   case D3D11_1_DDI_LOGIC_OP_OR_REVERSE:
      return PIPE_LOGICOP_OR_REVERSE;
   case D3D11_1_DDI_LOGIC_OP_OR_INVERTED:
      return PIPE_LOGICOP_OR_INVERTED;
   default:
      assert(0);
      return PIPE_LOGICOP_COPY;
   }
}


/* 11.x 接口的混合状态私有区大小
 *（PFND3D11_1DDI_CALCPRIVATEBLENDSTATESIZE，d3d10umddi.h）。 */
SIZE_T APIENTRY
CalcPrivateBlendStateSize11_1(D3D10DDI_HDEVICE hDevice,                       // IN
                              __in const D3D11_1_DDI_BLEND_DESC *pBlendDesc)  // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频），口径同 10.x 的两个 Calc */
   return sizeof(BlendState);
}


/* 11.x 接口的建混合状态（PFND3D11_1DDI_CREATEBLENDSTATE，
 * d3d10umddi.h）。D3D11_1_DDI_BLEND_DESC 与 10.1 的 D3D10_1_DDI_BLEND_DESC
 * 差别只在每个 RT 多了 LogicOpEnable / LogicOp 两个字段 [SDK: um/d3d10umddi.h 的 D3D11_1_DDI_BLEND_DESC]：逐 RT 抄成 10.1 的结构走共用主体，逻辑运算单独传（gallium 的
 * logicop 是全管线一份，取第一个开了 LogicOpEnable 的 RT 的值——运行时建
 * mixed state 时要求各 RT 的 LogicOp 一致，不用再核 [推断]）；同一 RT 上
 * LogicOpEnable 与 BlendEnable 互斥（头文件注明运行时不送两个都开的组合），
 * 开了逻辑运算就把 blend_enable 关掉再抄（virtio 同做法）。没有要拒绝的输入。 */
void APIENTRY
CreateBlendState11_1(D3D10DDI_HDEVICE hDevice,                       // IN
                     __in const D3D11_1_DDI_BLEND_DESC *pBlendDesc,  // IN
                     D3D10DDI_HBLENDSTATE hBlendState,               // IN
                     D3D10DDI_HRTBLENDSTATE hRTBlendState)           // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   BlendState *pBlendState = CastBlendState(hBlendState);
   DeviceNoteObjectCreated(pDevice);   /* 见 DestroyDevice */

   D3D10_1_DDI_BLEND_DESC desc10;
   memset(&desc10, 0, sizeof desc10);
   desc10.AlphaToCoverageEnable = pBlendDesc->AlphaToCoverageEnable;
   desc10.IndependentBlendEnable = pBlendDesc->IndependentBlendEnable;

   bool logicop_enable = false;
   uint logicop_func = 0;   /* PIPE_LOGICOP_CLEAR */
   for (unsigned i = 0; i < D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
      const D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *rt = &pBlendDesc->RenderTarget[i];

      if (rt->LogicOpEnable && !logicop_enable) {
         logicop_enable = true;
         logicop_func = translateLogicOp(rt->LogicOp);
      }
      desc10.RenderTarget[i].BlendEnable =
         rt->BlendEnable && !rt->LogicOpEnable ? TRUE : FALSE;
      desc10.RenderTarget[i].SrcBlend = rt->SrcBlend;
      desc10.RenderTarget[i].DestBlend = rt->DestBlend;
      desc10.RenderTarget[i].BlendOp = rt->BlendOp;
      desc10.RenderTarget[i].SrcBlendAlpha = rt->SrcBlendAlpha;
      desc10.RenderTarget[i].DestBlendAlpha = rt->DestBlendAlpha;
      desc10.RenderTarget[i].BlendOpAlpha = rt->BlendOpAlpha;
      desc10.RenderTarget[i].RenderTargetWriteMask = rt->RenderTargetWriteMask;
   }

   CreateBlendStateFrom10_1(pDevice, &desc10, logicop_enable, logicop_func,
                            pBlendState);
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyBlendState --
 *
 *    The DestroyBlendState function destroys the specified blend
 *    state object. The blend state object can be destoyed only if
 *    it is not currently bound to a display device.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyBlendState(D3D10DDI_HDEVICE hDevice,           // IN
                  D3D10DDI_HBLENDSTATE hBlendState)   // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   BlendState *pBlendState = CastBlendState(hBlendState);

   pipe->delete_blend_state(pipe, pBlendState->handle);
}


/*
 * ----------------------------------------------------------------------
 *
 * SetBlendState --
 *
 *    The SetBlendState function sets a blend state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetBlendState(D3D10DDI_HDEVICE hDevice,      // IN
              D3D10DDI_HBLENDSTATE hState,   // IN
              const FLOAT pBlendFactor[4],   // IN
              UINT SampleMask)               // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   void *state = CastPipeBlendState(hState);

   pipe->bind_blend_state(pipe, state);

   struct pipe_blend_color color;
   color.color[0] = pBlendFactor[0];
   color.color[1] = pBlendFactor[1];
   color.color[2] = pBlendFactor[2];
   color.color[3] = pBlendFactor[3];

   pipe->set_blend_color(pipe, &color);

   pipe->set_sample_mask(pipe, SampleMask);
}


/* 强制采样数不为 0 又绑了深度模板视图或开了深度测试，是
 * D3D11.1 规格未定义的组合（要求 ForcedSampleCount 大于 0 时深度模板视图为空、
 * 深度测试关）。运行时不挡应用，驱动照画，这里每进程写一行：写字段
 *（ForcedSampleCount）、两项状态的取值与"照画"这一结论，便于开发板日志对上应用。
 *
 * "开了深度测试"按 DepthStencilState::test_enabled 判断（开了深度测试或模板
 * 测试）；模板测试同样按采样执行，同属这个组合。深度或模板测试开着本身就计入
 * 这个组合，与是否绑深度模板视图无关；日志两项分别记。
 *
 * 从两处调用：BindDepthStencilState（SetDepthStencilState 与 SetRenderTargets
 * 调用）与 Rasterizer.cpp 的 BindRasterizerState（SetRasterizerState 与
 * SetRenderTargets 调用），应用先设哪一项都盖到。 */
void
OutputMergerNoteForceSamplesDepth(Device *pDevice)
{
   const RasterizerState *rs = pDevice->rs;
   const unsigned fsc = rs ? rs->forced_sample_count : 0;
   const bool dsv_bound = pDevice->fb.zsbuf.texture != NULL;
   const bool depth_test_enabled = pDevice->dss && pDevice->dss->test_enabled;

   if (!d3d10umd_policy::ForceSampleCountDepthConflictFor(fsc, dsv_bound,
                                                          depth_test_enabled))
      return;

   static LONG logged;
   if (InterlockedExchange(&logged, 1) == 0) {
      DebugPrintf("OutputMerger: ForcedSampleCount=%u with dsv=%s depth_test=%s "
                  "(undefined combination in D3D11.1, drawing anyway) "
                  "(logged once per process)\n",
                  fsc, dsv_bound ? "bound" : "none",
                  depth_test_enabled ? "on" : "off");
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * BindDepthStencilState --
 *
 *    按当前 DSV 把 D3D 深度模板状态交给驱动。没绑 DSV 时 D3D 的深度 / 模板测试
 *    不起作用，DSV 格式没有模板分量时模板测试不起作用。gallium 驱动不一定自己
 *    屏蔽：st/mesa 只在 depthBits / stencilBits > 0 时才开（st_atom_depth.c），
 *    llvmpipe / softpipe 按 zsbuf 自己屏蔽，panfrost 不屏蔽，照样把比较函数写进
 *    绘制描述符，tile 深度从清除值起算，片元在 early-ZS 被杀。只读 DSV 的对应面
 *    照测不写。变体编号见 UmdPolicy.h 的 DsaVariantFor，第一次用到时建。
 *    force：SetDepthStencilState 每次都绑；SetRenderTargets 只在选中的变体变了
 *    时才重绑。
 *
 * ----------------------------------------------------------------------
 */

/* 按变体位改 D3D 状态的 gallium 描述（位的含义见 UmdPolicy.h 的 DsaVariantBit） */
static struct pipe_depth_stencil_alpha_state
DsaVariantDesc(const struct pipe_depth_stencil_alpha_state *base, unsigned bits)
{
   struct pipe_depth_stencil_alpha_state s = *base;

   if (bits & d3d10umd_policy::DSA_STRIP_DEPTH) {
      s.depth_enabled = 0;
      s.depth_writemask = 0;
      s.depth_func = PIPE_FUNC_ALWAYS;
   }
   if (bits & d3d10umd_policy::DSA_STRIP_STENCIL)
      memset(s.stencil, 0, sizeof s.stencil);
   if (bits & d3d10umd_policy::DSA_DEPTH_READ_ONLY)
      s.depth_writemask = 0;
   if (bits & d3d10umd_policy::DSA_STENCIL_READ_ONLY) {
      s.stencil[0].writemask = 0;
      s.stencil[1].writemask = 0;
   }
   return s;
}

/* 取变体的 CSO，没建过就建。改出来与原状态相同时用原状态的 CSO。建失败时退回
 * 原状态的 CSO 并写一行（对象、变体位）：照原状态画，只读面可能被写。 */
static void *
DsaVariantHandle(struct pipe_context *pipe, DepthStencilState *dss, unsigned bits)
{
   if (dss->variant[bits])
      return dss->variant[bits];

   const struct pipe_depth_stencil_alpha_state s = DsaVariantDesc(&dss->desc, bits);
   void *handle = dss->handle;
   if (memcmp(&s, &dss->desc, sizeof s) != 0) {
      handle = pipe->create_depth_stencil_alpha_state(pipe, &s);
      if (!handle) {
         static unsigned fail_log = 0;
         if (d3d10umd_log_slot(&fail_log)) {
            DebugPrintf("BindDepthStencilState #%u: create_depth_stencil_alpha_state "
                        "failed for state %p variant bits=0x%x, using the "
                        "unmodified state\n", fail_log, (void *)dss, bits);
         }
         return dss->handle;
      }
   }
   dss->variant[bits] = handle;
   return handle;
}

static void
BindDepthStencilState(Device *pDevice, bool force)
{
   DepthStencilState *dss = pDevice->dss;
   void *handle = NULL;

   if (dss) {
      const struct pipe_surface *zs = &pDevice->fb.zsbuf;
      const bool zs_bound = zs->texture != NULL;
      const bool has_stencil =
         zs_bound && util_format_has_stencil(util_format_description(zs->format));

      handle = DsaVariantHandle(pDevice->pipe, dss,
                                d3d10umd_policy::DsaVariantFor(
                                   zs_bound, has_stencil, pDevice->zs_read_only));
   }

   if (force || handle != pDevice->bound_dsa) {
      pDevice->pipe->bind_depth_stencil_alpha_state(pDevice->pipe, handle);
      pDevice->bound_dsa = handle;
   }

   /* DSV 或深度模板状态换了，查一次强制采样数与它的组合
    *（应用先设光栅状态、后设这一项时，Rasterizer.cpp 的绑定不会再来一次）。 */
   OutputMergerNoteForceSamplesDepth(pDevice);
}


/* 帧缓冲有没有附件（渲染目标或深度模板视图）。 */
static bool
FramebufferHasAttachment(const struct pipe_framebuffer_state *fb)
{
   return fb->nr_cbufs != 0 || fb->zsbuf.texture != NULL;
}

/* 无附件帧缓冲（只绑可读写资源、或什么都不绑）的宽高、层数与采样数。
 * gallium 在无附件时从 pipe_framebuffer_state 的 layers 与 samples 取层数与光栅化
 * 采样数（util_framebuffer_get_num_layers / _get_num_samples），有附件时取表面
 * 自己的，两项只在无附件时写。采样数取光栅状态的强制采样数（功能规范 3.5.6.4
 * 节，UmdPolicy.h 的 NoAttachmentSamplesFor）。
 *
 * 宽高：无附件时 util_framebuffer_min_size 取到 0×0，片元任务没有范围可画。
 * 片元任务的覆盖范围由视口与剪刀截出的范围再截到帧缓冲宽高（pan_cmdstream.c 的
 * panfrost_emit_viewport 与 emit_fragment_job），所以宽高只限制视口、不决定片元
 * 数量。各等级都取该等级的最大渲染目标尺寸（UmdPolicy.h 的
 * NoAttachmentFramebufferExtentFor）：10_x 上不绑附件的绘制（只做流输出或遮挡
 * 查询）同样要有片元任务，遮挡查询才按常规计数。 */
static void
FramebufferApplyNoAttachmentShape(Device *pDevice)
{
   struct pipe_framebuffer_state *fb = &pDevice->fb;

   if (FramebufferHasAttachment(fb))
      return;

   const unsigned fsc = pDevice->rs ? pDevice->rs->forced_sample_count : 0u;
   fb->layers = 1;
   fb->samples = (uint8_t)d3d10umd_policy::NoAttachmentSamplesFor(fsc);
   fb->width = fb->height =
      d3d10umd_policy::NoAttachmentFramebufferExtentFor(pDevice->pipeline_level);
}

/* 换光栅状态之后：无附件帧缓冲的采样数随强制采样数变，变了才重交帧缓冲，
 * 并更新着色器读的光栅化采样数。有附件时采样数由表面决定，不动。 */
void
OutputMergerSyncNoAttachmentSamples(Device *pDevice)
{
   struct pipe_framebuffer_state *fb = &pDevice->fb;

   if (FramebufferHasAttachment(fb))
      return;

   /* 比较按 gallium 的口径：samples 为 0（设备刚建、还没绑过帧缓冲）等于 1 */
   const unsigned fsc = pDevice->rs ? pDevice->rs->forced_sample_count : 0u;
   const unsigned samples = d3d10umd_policy::NoAttachmentSamplesFor(fsc);
   if (util_framebuffer_get_num_samples(fb) == samples)
      return;

   FramebufferApplyNoAttachmentShape(pDevice);
   pDevice->pipe->set_framebuffer_state(pDevice->pipe, fb);
   RasterCbUpdate(pDevice, samples);
}


/*
 * ----------------------------------------------------------------------
 *
 * SetRenderTargets --
 *
 *    Set the rendertargets.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetRenderTargets(D3D10DDI_HDEVICE hDevice,                              // IN
                 __in_ecount (NumViews)
                  const D3D10DDI_HRENDERTARGETVIEW *phRenderTargetView, // IN
                 UINT RTargets,                                         // IN
                 UINT ClearTargets,                                     // IN
                 D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView)          // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);

   struct pipe_context *pipe = pDevice->pipe;

   pDevice->fb.nr_cbufs = 0;
   for (unsigned i = 0; i < RTargets; ++i) {
      struct pipe_surface *psurf = CastPipeRenderTargetView(phRenderTargetView[i]);
      pipe_resource_reference(&pDevice->fb.cbufs[i].texture,
                              psurf && psurf->texture ? psurf->texture : NULL);
      if (psurf && psurf->texture) {
         pDevice->fb.nr_cbufs = i + 1;
         pDevice->fb.cbufs[i] = *psurf;
      }
   }

   for (unsigned i = RTargets; i < PIPE_MAX_COLOR_BUFS; ++i) {
      pipe_resource_reference(&pDevice->fb.cbufs[i].texture, NULL);
   }

   struct pipe_surface *zsbuf = CastPipeDepthStencilView(hDepthStencilView);
   pipe_resource_reference(&pDevice->fb.zsbuf.texture, zsbuf && zsbuf->texture ? zsbuf->texture : NULL);
   pDevice->zs_read_only = 0;
   if(zsbuf && zsbuf->texture) {
      pDevice->fb.zsbuf = *zsbuf;
      pDevice->zs_read_only = CastDepthStencilView(hDepthStencilView)->read_only;
   }

   /*
    * Calculate the width/height fields for this framebuffer.  D3D10
    * actually specifies that they be identical for all bound views.
    */
   unsigned width, height;
   util_framebuffer_min_size(&pDevice->fb, &width, &height);
   pDevice->fb.width = width;
   pDevice->fb.height = height;
   FramebufferApplyNoAttachmentShape(pDevice);

   pipe->set_framebuffer_state(pipe, &pDevice->fb);

   /* 软件屏上的多重采样目标：softpipe 在 sample_count 大于 1 时不支持这种格式，
    * 建资源已经回过 E_OUTOFMEMORY。资源若已经在手上，这里只写采样数：本入口
    * 属于不允许报错的绑定入口，调 pfnSetErrorCb 会被运行时判为致命错误而丢设备
    *（windows-driver-docs-pr/display/handling-errors.md 的 NoErrors 一类），而且
    * 帧缓冲已经交给驱动，报错也挡不住绘制。 */
   if (pDevice->screen_cookie == NULL) {
      const unsigned samples = util_framebuffer_get_num_samples(&pDevice->fb);
      const bool level_11 =
         d3d10umd_policy::Is11PipelineLevel(pDevice->pipeline_level);
      if (d3d10umd_policy::SoftwareRasterRejectFor(true, level_11,
                                                   pDevice->fb.nr_cbufs,
                                                   pDevice->fb.zsbuf.texture != NULL,
                                                   samples, false) ==
          d3d10umd_policy::SW_RASTER_MULTISAMPLE) {
         static unsigned ms_log = 0;
         if (d3d10umd_log_slot(&ms_log)) {
            DebugPrintf("SetRenderTargets #%u: framebuffer samples=%u on a "
                        "software screen (softpipe does not support "
                        "sample_count>1, rendering is undefined)\n",
                        ms_log, samples);
         }
      }
   }

   /* DSV 变了，深度模板状态要跟着换屏蔽变体 */
   BindDepthStencilState(pDevice, false);

   /* 多重采样目标进出时换光栅态变体；"rasterizer" 采样数跟着更新
    *（单采样目标 = 1，变体与基准状态同一份，dwm 的路不多绑任何东西） */
   BindRasterizerState(pDevice, false);
   RasterCbUpdate(pDevice, util_framebuffer_get_num_samples(&pDevice->fb));
}

/* 输出合并侧的 UAV 绑定在 Uav.cpp（UavBindPolicy 与计数缓冲的写法都在那里，与
 * 计算侧的 CsSetUnorderedAccessViews 共用）。声明写在调用方。 */
void
UavBindOutputMerger(Device *pDevice,
                    const D3D11DDI_HUNORDEREDACCESSVIEW
                       *phUnorderedAccessViews,
                    const UINT *pUAVInitialCounts, unsigned NumRTVs,
                    unsigned UAVStartSlot, unsigned NumUAVs,
                    unsigned UAVRangeStart, unsigned UAVRangeSize);

/* 11.x 接口的 SetRenderTargets（PFND3D11DDI_SETRENDERTARGETS，d3d10umddi.h，
 * 11.1 表同槽同类型）。11.0 在 10.x 的四个参数后加了可读写资源（UAV）的六个参数：
 * 句柄数组、计数器初值数组、起始槽、个数，以及"含绑空在内的全部更新槽"的起点与
 * 个数 [SDK: 同上]。
 *
 * UAV 转给 Uav.cpp 的 UavBindOutputMerger：图像槽与计数器槽按槽位约定
 *（rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 第 1、3 条）。本批之外被解绑的槽只经
 * UAVRangeStart / UAVRangeSize 传达，NumUAVs 为 0 时也要按它们解绑；两者都为 0
 * 时不碰 UAV 状态（dwm 每帧走的就是这一条）。 */
void APIENTRY
SetRenderTargets11(
   D3D10DDI_HDEVICE hDevice,                                       // IN
   __in_ecount(NumRTVs)
      const D3D10DDI_HRENDERTARGETVIEW *phRenderTargetView,        // IN
   UINT NumRTVs,                                                   // IN
   UINT ClearSlots,                                                // IN
   D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView,                   // IN
   __in_ecount(NumUAVs)
      const D3D11DDI_HUNORDEREDACCESSVIEW *phUnorderedAccessView,  // IN
   __in_ecount(NumUAVs) const UINT *pUAVInitialCounts,             // IN
   UINT UAVStartSlot,                                              // IN
   UINT NumUAVs,                                                   // IN
   UINT UAVRangeStart,                                             // IN
   UINT UAVRangeSize)                                              // IN
{
   LOG_ENTRYPOINT();

   /* RTV / DSV 部分与 10.x 同型，直接走现有实现（ClearSlots 就是 10.x 的
    * ClearTargets）。 */
   SetRenderTargets(hDevice, phRenderTargetView, NumRTVs, ClearSlots,
                    hDepthStencilView);

   UavBindOutputMerger(CastDevice(hDevice), phUnorderedAccessView,
                       pUAVInitialCounts, NumRTVs, UAVStartSlot, NumUAVs,
                       UAVRangeStart, UAVRangeSize);
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateDepthStencilStateSize --
 *
 *    The CalcPrivateDepthStencilStateSize function determines the size
 *    of the user-mode display driver's private region of memory (that
 *    is, the size of internal driver structures, not the size of the
 *    resource video memory) for a depth stencil state.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateDepthStencilStateSize(
   D3D10DDI_HDEVICE hDevice,                                   // IN
   __in const D3D10_DDI_DEPTH_STENCIL_DESC *pDepthStencilDesc) // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(DepthStencilState);
}


/*
 * ----------------------------------------------------------------------
 *
 * translateComparison --
 *
 *   Translate comparison function from DX10 to gallium representation.
 *
 * ----------------------------------------------------------------------
 */
static uint
translateComparison(D3D10_DDI_COMPARISON_FUNC Func)
{
   switch (Func) {
   case D3D10_DDI_COMPARISON_NEVER:
      return PIPE_FUNC_NEVER;
   case D3D10_DDI_COMPARISON_LESS:
      return PIPE_FUNC_LESS;
   case D3D10_DDI_COMPARISON_EQUAL:
      return PIPE_FUNC_EQUAL;
   case D3D10_DDI_COMPARISON_LESS_EQUAL:
      return PIPE_FUNC_LEQUAL;
   case D3D10_DDI_COMPARISON_GREATER:
      return PIPE_FUNC_GREATER;
   case D3D10_DDI_COMPARISON_NOT_EQUAL:
      return PIPE_FUNC_NOTEQUAL;
   case D3D10_DDI_COMPARISON_GREATER_EQUAL:
      return PIPE_FUNC_GEQUAL;
   case D3D10_DDI_COMPARISON_ALWAYS:
      return PIPE_FUNC_ALWAYS;
   default:
      assert(0);
      return PIPE_FUNC_ALWAYS;
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * translateStencilOp --
 *
 *   Translate stencil op from DX10 to gallium representation.
 *
 * ----------------------------------------------------------------------
 */
static uint
translateStencilOp(D3D10_DDI_STENCIL_OP StencilOp)
{
   switch (StencilOp) {
   case D3D10_DDI_STENCIL_OP_KEEP:
      return PIPE_STENCIL_OP_KEEP;
   case D3D10_DDI_STENCIL_OP_ZERO:
      return PIPE_STENCIL_OP_ZERO;
   case D3D10_DDI_STENCIL_OP_REPLACE:
      return PIPE_STENCIL_OP_REPLACE;
   case D3D10_DDI_STENCIL_OP_INCR_SAT:
      return PIPE_STENCIL_OP_INCR;
   case D3D10_DDI_STENCIL_OP_DECR_SAT:
      return PIPE_STENCIL_OP_DECR;
   case D3D10_DDI_STENCIL_OP_INVERT:
      return PIPE_STENCIL_OP_INVERT;
   case D3D10_DDI_STENCIL_OP_INCR:
      return PIPE_STENCIL_OP_INCR_WRAP;
   case D3D10_DDI_STENCIL_OP_DECR:
      return PIPE_STENCIL_OP_DECR_WRAP;
   default:
      assert(0);
      return PIPE_STENCIL_OP_KEEP;
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateDepthStencilState --
 *
 *    The CreateDepthStencilState function creates a depth stencil state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateDepthStencilState(
   D3D10DDI_HDEVICE hDevice,                                   // IN
   __in const D3D10_DDI_DEPTH_STENCIL_DESC *pDepthStencilDesc, // IN
   D3D10DDI_HDEPTHSTENCILSTATE hDepthStencilState,             // IN
   D3D10DDI_HRTDEPTHSTENCILSTATE hRTDepthStencilState)         // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   DepthStencilState *pDepthStencilState = CastDepthStencilState(hDepthStencilState);

   struct pipe_depth_stencil_alpha_state state;
   memset(&state, 0, sizeof state);

   /* Depth. */
   state.depth_enabled = (pDepthStencilDesc->DepthEnable ? 1 : 0);
   /* D3D 关深度测试时也不写深度；gallium 惯例是 writemask 只在
    * depth_enabled 时有意义（st/mesa 只在开测试时才设），panfrost 却直接拿
    * writemask 开写（DEPTH_STENCIL.depth_write_enable），DepthEnable = FALSE、
    * DepthWriteMask = ALL 这种常见组合会照写深度。 */
   state.depth_writemask = (pDepthStencilDesc->DepthEnable &&
                            pDepthStencilDesc->DepthWriteMask ? 1 : 0);
   state.depth_func = translateComparison(pDepthStencilDesc->DepthFunc);

   /* Stencil. */
   if (pDepthStencilDesc->StencilEnable) {
      struct pipe_stencil_state *face0 = &state.stencil[0];
      struct pipe_stencil_state *face1 = &state.stencil[1];

      face0->enabled   = 1;
      face0->func      = translateComparison(pDepthStencilDesc->FrontFace.StencilFunc);
      face0->fail_op   = translateStencilOp(pDepthStencilDesc->FrontFace.StencilFailOp);
      face0->zpass_op  = translateStencilOp(pDepthStencilDesc->FrontFace.StencilPassOp);
      face0->zfail_op  = translateStencilOp(pDepthStencilDesc->FrontFace.StencilDepthFailOp);
      face0->valuemask = pDepthStencilDesc->StencilReadMask;
      face0->writemask = pDepthStencilDesc->StencilWriteMask;

      face1->enabled   = 1;
      face1->func      = translateComparison(pDepthStencilDesc->BackFace.StencilFunc);
      face1->fail_op   = translateStencilOp(pDepthStencilDesc->BackFace.StencilFailOp);
      face1->zpass_op  = translateStencilOp(pDepthStencilDesc->BackFace.StencilPassOp);
      face1->zfail_op  = translateStencilOp(pDepthStencilDesc->BackFace.StencilDepthFailOp);
      face1->valuemask = pDepthStencilDesc->StencilReadMask;
      face1->writemask = pDepthStencilDesc->StencilWriteMask;
#if MESA_DEBUG
      if (!pDepthStencilDesc->FrontEnable) {
         ASSERT(face0->func == PIPE_FUNC_ALWAYS);
         ASSERT(face0->fail_op == PIPE_STENCIL_OP_KEEP);
         ASSERT(face0->zpass_op == PIPE_STENCIL_OP_KEEP);
         ASSERT(face0->zfail_op == PIPE_STENCIL_OP_KEEP);
      }

      if (!pDepthStencilDesc->BackEnable) {
         ASSERT(face1->func == PIPE_FUNC_ALWAYS);
         ASSERT(face1->fail_op == PIPE_STENCIL_OP_KEEP);
         ASSERT(face1->zpass_op == PIPE_STENCIL_OP_KEEP);
         ASSERT(face1->zfail_op == PIPE_STENCIL_OP_KEEP);
      }
#endif
   }

   pDepthStencilState->handle =
      pipe->create_depth_stencil_alpha_state(pipe, &state);

   /* 变体在绑定时按当前 DSV 才建（BindDepthStencilState），这里只记描述 */
   pDepthStencilState->desc = state;
   memset(pDepthStencilState->variant, 0, sizeof pDepthStencilState->variant);
   pDepthStencilState->variant[0] = pDepthStencilState->handle;
   pDepthStencilState->test_enabled =
      state.depth_enabled || state.stencil[0].enabled;
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyDepthStencilState --
 *
 *    The DestroyDepthStencilState function destroy a depth stencil state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyDepthStencilState(D3D10DDI_HDEVICE hDevice,                         // IN
                         D3D10DDI_HDEPTHSTENCILSTATE hDepthStencilState)   // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   DepthStencilState *pDepthStencilState = CastDepthStencilState(hDepthStencilState);

   /* 别让 SetRenderTargets 再拿已销毁的对象选变体 */
   if (pDevice->dss == pDepthStencilState) {
      pDevice->dss = NULL;
   }
   for (unsigned v = 0; v < d3d10umd_policy::DSA_VARIANT_COUNT; ++v) {
      void *h = pDepthStencilState->variant[v];
      if (!h)
         continue;
      if (pDevice->bound_dsa == h)
         pDevice->bound_dsa = NULL;
      if (h != pDepthStencilState->handle)
         pipe->delete_depth_stencil_alpha_state(pipe, h);
   }
   if (pDevice->bound_dsa == pDepthStencilState->handle)
      pDevice->bound_dsa = NULL;
   pipe->delete_depth_stencil_alpha_state(pipe, pDepthStencilState->handle);
}


/*
 * ----------------------------------------------------------------------
 *
 * SetDepthStencilState --
 *
 *    The SetDepthStencilState function sets a depth-stencil state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetDepthStencilState(D3D10DDI_HDEVICE hDevice,           // IN
                     D3D10DDI_HDEPTHSTENCILSTATE hState, // IN
                     UINT StencilRef)                    // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_stencil_ref psr;

   psr.ref_value[0] = StencilRef;
   psr.ref_value[1] = StencilRef;

   /* 按当前 DSV 选屏蔽变体再绑 */
   pDevice->dss = CastDepthStencilState(hState);
   BindDepthStencilState(pDevice, true);
   pipe->set_stencil_ref(pipe, psr);
}
