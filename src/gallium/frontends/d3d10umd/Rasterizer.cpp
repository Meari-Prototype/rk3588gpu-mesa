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
 * Rasterizer.cpp --
 *    Functions that manipulate rasterizer state.
 */


#include "Rasterizer.h"
#include "State.h"

#include "Debug.h"
#include "UmdPolicy.h"   /* ForcedSampleCountVerdictFor、RasterizerUsesMultisampleVariant */

#include "util/u_framebuffer.h"   /* util_framebuffer_get_num_samples */


/* 强制采样数（ForcedSampleCount）交到 panfrost 的光栅 CSO 上。gallium 的
 * pipe_rasterizer_state 没有这个字段，建完 CSO 后调 panfrost 的私有入口补记；
 * 声明照 Shader.cpp 对 panfrost_gs_set_rasterized_stream 的做法写在调用方
 *（panfrost 的 C 头没有 extern "C"，不引它）。该宏的实义是"DLL 链了 panfrost"；
 * 同一个 DLL 也可能建软件屏（screen_cookie 为空），软件屏的上下文不是 panfrost
 * 的，调用点按 screen_cookie 跳过。 */
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
struct pipe_context;
struct panfrost_rasterizer;
extern "C" void panfrost_rasterizer_set_force_samples(
   struct pipe_context *pctx, struct panfrost_rasterizer *rast,
   unsigned force_samples);
#endif

/* 强制采样数不为 0 又绑了深度模板视图或开了深度测试是规格未定义的组合，照画
 * 并每进程写一行。函数定义在 OutputMerger.cpp（声明写在调用方，同
 * OutputMerger.cpp 对 UavBindOutputMerger 的做法）。 */
void OutputMergerNoteForceSamplesDepth(Device *pDevice);

/* 无附件帧缓冲的采样数随光栅状态的强制采样数走：换光栅状态后按新取值重交
 * 帧缓冲（定义在 OutputMerger.cpp，有附件或取值没变时不调驱动）。 */
void OutputMergerSyncNoAttachmentSamples(Device *pDevice);


/*
 * 给驱动的视口 / 裁剪框个数按屏幕能力截断。
 *
 * 上限取屏幕报的 caps.max_viewports 与 gallium 的 PIPE_MAX_VIEWPORTS（16）中较小
 * 的一个。panfrost 在 v10 且几何着色器模拟开着时报 16（软件屏 softpipe 也报 16），
 * 关掉模拟时报 gallium 的缺省值 1；更大的值没有意义，也会写出本地数组的边界。
 *
 * 驱动按槽存两套状态各 16 组（pan_context.c 的 set 入口），起始槽与个数夹到
 * 0～15 号槽，多出的部分丢掉，不再断言。0 个（不设也不清）不调驱动，避免驱动
 * 按 0 组算。
 *
 * 截断或跳过时记一行（限频，同 LOG_ENTRYPOINT_RATELIMITED 口径），开发板日志可
 * 直接对照：没有这一行说明传入的个数都在上限内。
 */
static unsigned
clamp_viewport_count(struct pipe_context *pipe, const char *what,
                     UINT Num, UINT Clear)
{
   static unsigned log_cnt = 0;
   unsigned max = pipe->screen->caps.max_viewports;
   unsigned count = Num + Clear;

   max = MIN2(max, PIPE_MAX_VIEWPORTS);
   if (count > max) {
      count = max;
   }
   if (count != Num + Clear || count == 0) {
      unsigned n = ++log_cnt;   /* 两个入口共用，竞争无害 */
      if (n <= 8 || (n % 256u) == 0) {
         DebugPrintf("%s #%u: Num=%u Clear=%u, driver max_viewports=%u -> %s %u\n",
                     what, n, Num, Clear, max,
                     count ? "passing" : "nothing to set, skipping driver call, count", count);
      }
   }
   return count;
}


/*
 * ----------------------------------------------------------------------
 *
 * SetViewports --
 *
 *    The SetViewports function sets viewports.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetViewports(D3D10DDI_HDEVICE hDevice,                                        // IN
             UINT NumViewports,                                               // IN
             UINT ClearViewports,                                             // IN
             __in_ecount (NumViewports) const D3D10_DDI_VIEWPORT *pViewports) // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_viewport_state states[PIPE_MAX_VIEWPORTS];

   ASSERT(NumViewports + ClearViewports <=
          D3D10_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);

   for (UINT i = 0; i < NumViewports; ++i) {
      const D3D10_DDI_VIEWPORT *pViewport = &pViewports[i];
      float width = pViewport->Width;
      float height = pViewport->Height;
      float x = pViewport->TopLeftX;
      float y = pViewport->TopLeftY;
      float z = pViewport->MinDepth;
      float half_width = width / 2.0f;
      float half_height = height / 2.0f;
      float depth = pViewport->MaxDepth - z;

      states[i].scale[0] = half_width;
      states[i].scale[1] = -half_height;
      states[i].scale[2] = depth;

      states[i].translate[0] = half_width + x;
      states[i].translate[1] = half_height + y;
      states[i].translate[2] = z;
   }
   if (ClearViewports) {
      memset(states + NumViewports, 0,
             sizeof(struct pipe_viewport_state) * ClearViewports);
   }
   unsigned count = clamp_viewport_count(pipe, "SetViewports", NumViewports,
                                         ClearViewports);
   if (count) {
      pipe->set_viewport_states(pipe, 0, count, states);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * SetScissorRects --
 *
 *    The SetScissorRects function marks portions of render targets
 *    that rendering is confined to.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetScissorRects(D3D10DDI_HDEVICE hDevice,                            // IN
                UINT NumScissorRects,                                // IN
                UINT ClearScissorRects,                              // IN
                __in_ecount (NumRects) const D3D10_DDI_RECT *pRects) // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_scissor_state states[PIPE_MAX_VIEWPORTS];

   ASSERT(NumScissorRects + ClearScissorRects <=
          D3D10_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);

   for (UINT i = 0; i < NumScissorRects; ++i) {
      const D3D10_DDI_RECT *pRect = &pRects[i];
      /* gallium scissor values are unsigned so lets make
      * sure that we don't overflow */
      states[i].minx = pRect->left   < 0 ? 0 : pRect->left;
      states[i].miny = pRect->top    < 0 ? 0 : pRect->top;
      states[i].maxx = pRect->right  < 0 ? 0 : pRect->right;
      states[i].maxy = pRect->bottom < 0 ? 0 : pRect->bottom;
   }
   if (ClearScissorRects) {
      memset(states + NumScissorRects, 0,
             sizeof(struct pipe_scissor_state) * ClearScissorRects);
   }
   unsigned count = clamp_viewport_count(pipe, "SetScissorRects",
                                         NumScissorRects, ClearScissorRects);
   if (count) {
      pipe->set_scissor_states(pipe, 0, count, states);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateRasterizerStateSize --
 *
 *    The CalcPrivateRasterizerStateSize function determines the size
 *    of the user-mode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the size
 *    of the resource video memory) for a rasterizer state.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateRasterizerStateSize(
   D3D10DDI_HDEVICE hDevice,                                // IN
   __in const D3D10_DDI_RASTERIZER_DESC *pRasterizerDesc)   // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(RasterizerState);
}


static uint
translate_cull_mode(D3D10_DDI_CULL_MODE CullMode)
{
   switch (CullMode) {
   case D3D10_DDI_CULL_NONE:
      return PIPE_FACE_NONE;
   case D3D10_DDI_CULL_FRONT:
      return PIPE_FACE_FRONT;
   case D3D10_DDI_CULL_BACK:
      return PIPE_FACE_BACK;
   default:
      assert(0);
      return PIPE_FACE_NONE;
   }
}

static uint
translate_fill_mode(D3D10_DDI_FILL_MODE FillMode)
{
   switch (FillMode) {
   case D3D10_DDI_FILL_WIREFRAME:
      return PIPE_POLYGON_MODE_LINE;
   case D3D10_DDI_FILL_SOLID:
      return PIPE_POLYGON_MODE_FILL;
   default:
      assert(0);
      return PIPE_POLYGON_MODE_FILL;
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateRasterizerState --
 *
 *    The CreateRasterizerState function creates a rasterizer state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateRasterizerState(
    D3D10DDI_HDEVICE hDevice,                               // IN
    __in const D3D10_DDI_RASTERIZER_DESC *pRasterizerDesc,  // IN
    D3D10DDI_HRASTERIZERSTATE hRasterizerState,             // IN
    D3D10DDI_HRTRASTERIZERSTATE hRTRasterizerState)         // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   RasterizerState *pRasterizerState = CastRasterizerState(hRasterizerState);

   struct pipe_rasterizer_state state;
   memset(&state, 0, sizeof state);

   /* 10.x 的建状态入口没有强制采样数；11.x 的入口在这之后覆盖成应用要的值 */
   pRasterizerState->forced_sample_count = 0;

   state.flatshade_first = 1;
   state.front_ccw = (pRasterizerDesc->FrontCounterClockwise ? 1 : 0);
   state.cull_face = translate_cull_mode(pRasterizerDesc->CullMode);
   state.fill_front = translate_fill_mode(pRasterizerDesc->FillMode);
   state.fill_back = state.fill_front;
   state.scissor = (pRasterizerDesc->ScissorEnable ? 1 : 0);
   state.line_smooth = (pRasterizerDesc->AntialiasedLineEnable ? 1 : 0);
   state.offset_units = (float)pRasterizerDesc->DepthBias;
   state.offset_scale = pRasterizerDesc->SlopeScaledDepthBias;
   state.offset_clamp = pRasterizerDesc->DepthBiasClamp;
   /* 深度偏移的开关。gallium 只在 offset_tri（实心三角形）与 offset_line（按线框画的三角形）
    * 置位时才加偏移：panfrost 据 offset_tri 与本次光栅化的图元写深度模板描述符的
    * depth_bias_enable（线与点图元不加，见 pan_depth_bias.h），softpipe 的 draw 模块据这两位
    * 接偏移阶段。只填三个数值而不置位，偏移就被整个丢掉，阴影图失去偏移后
    * 物体表面自遮挡，出现随深度变化的同心条纹。
    * 规则按 D3D11.3 功能规范第 15.10 节：DepthBias 与 SlopeScaledDepthBias 都为 0 时不偏移
    *（DepthBiasClamp 单独非 0 不算）；偏移不作用于点与线图元，只作用于三角形，三角形按线框
    * 画时同样作用。D3D 没有按点画三角形的填充方式，offset_point 不置位。 */
   if (pRasterizerDesc->DepthBias != 0 ||
       pRasterizerDesc->SlopeScaledDepthBias != 0.0f) {
      state.offset_tri = 1;
      state.offset_line = 1;
   }
   state.multisample = /* pRasterizerDesc->MultisampleEnable */ 0;
   state.half_pixel_center = 1;
   state.bottom_edge_rule = 0;
   state.clip_halfz = 1;
   state.depth_clip_near = pRasterizerDesc->DepthClipEnable ? 1 : 0;
   state.depth_clip_far = pRasterizerDesc->DepthClipEnable ? 1 : 0;
   state.depth_clamp = 1;

   state.point_quad_rasterization = 1;
   state.point_size = 1.0f;
   state.point_line_tri_clip = 1;

   state.line_width = 1.0f;
   state.line_rectangular = 0;

   pRasterizerState->handle = pipe->create_rasterizer_state(pipe, &state);

   /* FL 10_1 设备另建 multisample = 1 的变体，渲染目标多重采样时由
    * BindRasterizerState 选用。FL 10_1 起 MultisampleEnable 只管线段的抗锯齿方式
    *（D3D11 文档 D3D11_RASTERIZER_DESC：三角形在 MSAA 目标上恒按多重采样光栅化），
    * 所以不看它。单采样目标仍用上面这份（multisample = 0）——dwm 的绘制一字不变。
    * 10.0 设备不建（它报不出 MSAA，建不了多重采样资源）。 */
   pRasterizerState->handle_ms = pRasterizerState->handle;
   if (CastDevice(hDevice)->fl101) {
      struct pipe_rasterizer_state ms = state;
      ms.multisample = 1;
      pRasterizerState->handle_ms = pipe->create_rasterizer_state(pipe, &ms);
      if (!pRasterizerState->handle_ms) {
         pRasterizerState->handle_ms = pRasterizerState->handle;
      }
   }
}


/* 11.x 接口的光栅状态私有区大小
 *（PFND3D11_1DDI_CALCPRIVATERASTERIZERSTATESIZE，[SDK: um/d3d10umddi.h]）。
 * ForcedSampleCount 的收与拒在 CreateRasterizerState11_1（CalcPrivate
 * 按约定不能失败）。 */
SIZE_T APIENTRY
CalcPrivateRasterizerStateSize11_1(
   D3D10DDI_HDEVICE hDevice,                                 // IN
   __in const D3D11_1_DDI_RASTERIZER_DESC *pRasterizerDesc)  // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频），口径同 10.x 的 Calc */
   return sizeof(RasterizerState);
}


/* 11.x 接口的建光栅状态（PFND3D11_1DDI_CREATERASTERIZERSTATE，[SDK: um/d3d10umddi.h]）。
 * D3D11_1_DDI_RASTERIZER_DESC 比 10.x 多一个末尾字段 ForcedSampleCount
 * [SDK: um/d3d10umddi.h 的 D3D11_1_DDI_RASTERIZER_DESC]，收与拒按 UmdPolicy.h 的强制采样数判定：0、1、4、8、16
 * 收下（功能规范 3.5.6.1 节），2 与其余值拒；软件屏上大于 1 也拒（没有 panfrost
 * 的私有入口，做不出与目标无关的光栅化）。gallium 状态按 10.x 的字段建，强制
 * 采样数记在 RasterizerState 上；panfrost 屏上大于 0 的取值原样交
 * panfrost_rasterizer_set_force_samples，两个变体都记，驱动按它选采样图样、在
 * 多重采样变体上取应用的 SampleMask。运行时不在 10_1 设备上挡 1，dwm 就送 1。
 * 拒绝按"拒绝要写原因"（SetError(E_OUTOFMEMORY)：别的错误码会被运行时当致命
 * 错误丢设备），日志记原值（限频）。其余字段与 10.x 同名同义，逐字段抄成 10.x
 * 结构走现有路径（不做 reinterpret_cast：11.1 结构只保证了前缀同布局，按字段抄
 * 不依赖这个）。 */
void APIENTRY
CreateRasterizerState11_1(
    D3D10DDI_HDEVICE hDevice,                                // IN
    __in const D3D11_1_DDI_RASTERIZER_DESC *pRasterizerDesc, // IN
    D3D10DDI_HRASTERIZERSTATE hRasterizerState,              // IN
    D3D10DDI_HRTRASTERIZERSTATE hRTRasterizerState)          // IN
{
   LOG_ENTRYPOINT();

   /* 软件屏（screen_cookie 为空）= softpipe / llvmpipe：没有 panfrost 的私有
    * 入口，强制采样数接不到帧缓冲描述符上。 */
   const bool software_screen = CastDevice(hDevice)->screen_cookie == NULL;
   const UINT fsc = pRasterizerDesc->ForcedSampleCount;
   switch (d3d10umd_policy::ForcedSampleCountVerdictFor(fsc, software_screen)) {
   case d3d10umd_policy::FSC_ACCEPT:
   case d3d10umd_policy::FSC_ACCEPT_FORCED:
      break;
   case d3d10umd_policy::FSC_REJECT:
   default: {
      static unsigned fsc_software_log = 0;
      static unsigned fsc_value_log = 0;
      if (software_screen && fsc > 1) {
         if (d3d10umd_log_slot(&fsc_software_log)) {
            DebugPrintf("CreateRasterizerState11_1 #%u: REJECT "
                        "ForcedSampleCount=%u (software screen: no panfrost "
                        "force_samples entry, target-independent rasterization "
                        "needs the Mali driver)\n",
                        fsc_software_log, fsc);
         }
      } else if (d3d10umd_log_slot(&fsc_value_log)) {
         DebugPrintf("CreateRasterizerState11_1 #%u: REJECT "
                     "ForcedSampleCount=%u (accepted values are 0, 1, 4, 8, "
                     "16)\n", fsc_value_log, fsc);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   }

   D3D10_DDI_RASTERIZER_DESC desc10;
   memset(&desc10, 0, sizeof desc10);
   desc10.FillMode = pRasterizerDesc->FillMode;
   desc10.CullMode = pRasterizerDesc->CullMode;
   desc10.FrontCounterClockwise = pRasterizerDesc->FrontCounterClockwise;
   desc10.DepthBias = pRasterizerDesc->DepthBias;
   desc10.DepthBiasClamp = pRasterizerDesc->DepthBiasClamp;
   desc10.SlopeScaledDepthBias = pRasterizerDesc->SlopeScaledDepthBias;
   desc10.DepthClipEnable = pRasterizerDesc->DepthClipEnable;
   desc10.ScissorEnable = pRasterizerDesc->ScissorEnable;
   desc10.MultisampleEnable = pRasterizerDesc->MultisampleEnable;
   desc10.AntialiasedLineEnable = pRasterizerDesc->AntialiasedLineEnable;

   CreateRasterizerState(hDevice, &desc10, hRasterizerState,
                         hRTRasterizerState);

   /* 记下应用要的强制采样数（10.x 的建状态入口已记 0）。绑哪一份变体由
    * UmdPolicy.h 的 RasterizerUsesMultisampleVariant 决定（BindRasterizerState）。 */
   CastRasterizerState(hRasterizerState)->forced_sample_count = fsc;

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   /* 交给 panfrost 的光栅 CSO：两个变体都记同一个取值，绑哪一个由帧缓冲采样数与
    * 强制采样数决定。0 不调（CSO 建出来就是 0）。软件屏的 CSO 不是 panfrost 的
    * 结构，不调。 */
   RasterizerState *rs = CastRasterizerState(hRasterizerState);
   struct pipe_context *pipe = CastPipeContext(hDevice);

   if (fsc != 0 && !software_screen) {
      if (rs->handle) {
         panfrost_rasterizer_set_force_samples(
            pipe, reinterpret_cast<struct panfrost_rasterizer *>(rs->handle),
            fsc);
      }
      if (rs->handle_ms && rs->handle_ms != rs->handle) {
         panfrost_rasterizer_set_force_samples(
            pipe,
            reinterpret_cast<struct panfrost_rasterizer *>(rs->handle_ms),
            fsc);
      }
   }
#endif
}


/*
 * ----------------------------------------------------------------------
 *
 * BindRasterizerState --
 *
 *    按当前帧缓冲把 D3D 光栅态交给驱动（写法同 OutputMerger.cpp 的
 *    BindDepthStencilState）：帧缓冲多重采样或强制采样数大于 1 → multisample = 1
 *    的变体，否则原样；判定见 UmdPolicy.h 的 RasterizerUsesMultisampleVariant。
 *
 * ----------------------------------------------------------------------
 */

void
BindRasterizerState(Device *pDevice, bool force)
{
   const RasterizerState *rs = pDevice->rs;
   void *handle = NULL;

   if (rs) {
      /* 多重采样变体的 multisample 为 1，v10 的绘制描述符才打开
       * multisample_enable 并取应用的采样掩码。 */
      const unsigned fb_samples = util_framebuffer_get_num_samples(&pDevice->fb);
      handle = d3d10umd_policy::RasterizerUsesMultisampleVariant(
                  rs->forced_sample_count, fb_samples)
                  ? rs->handle_ms
                  : rs->handle;
   }

   if (force || handle != pDevice->bound_rs) {
      pDevice->pipe->bind_rasterizer_state(pDevice->pipe, handle);
      pDevice->bound_rs = handle;
   }

   /* 换光栅状态之后也查一次强制采样数与深度模板的组合
    *（应用先设深度模板状态、后设光栅状态时，OutputMerger.cpp 的绑定不会再来
    * 一次）。SetRenderTargets 里先 BindDepthStencilState 再到这里，两条入口都
    * 盖到。 */
   OutputMergerNoteForceSamplesDepth(pDevice);
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyRasterizerState --
 *
 *    The DestroyRasterizerState function destroys the specified
 *    rasterizer state object. The rasterizer state object can be
 *    destoyed only if it is not currently bound to a display device.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyRasterizerState(D3D10DDI_HDEVICE hDevice,                     // IN
                       D3D10DDI_HRASTERIZERSTATE hRasterizerState)   // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   RasterizerState *pRasterizerState = CastRasterizerState(hRasterizerState);

   /* 别让 SetRenderTargets 再拿已销毁的对象选变体（同 DSS） */
   if (pDevice->rs == pRasterizerState) {
      pDevice->rs = NULL;
   }
   if (pDevice->bound_rs == pRasterizerState->handle ||
       pDevice->bound_rs == pRasterizerState->handle_ms) {
      pDevice->bound_rs = NULL;
   }
   if (pRasterizerState->handle_ms != pRasterizerState->handle) {
      pipe->delete_rasterizer_state(pipe, pRasterizerState->handle_ms);
   }
   pipe->delete_rasterizer_state(pipe, pRasterizerState->handle);
}


/*
 * ----------------------------------------------------------------------
 *
 * SetRasterizerState --
 *
 *    The SetRasterizerState function sets the rasterizer state.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetRasterizerState(D3D10DDI_HDEVICE hDevice,                   // IN
                   D3D10DDI_HRASTERIZERSTATE hRasterizerState) // IN
{
   LOG_ENTRYPOINT();

   /* 先按新的强制采样数更新无附件帧缓冲的采样数，再按帧缓冲选变体绑定 */
   Device *pDevice = CastDevice(hDevice);
   pDevice->rs = CastRasterizerState(hRasterizerState);
   OutputMergerSyncNoAttachmentSamples(pDevice);
   BindRasterizerState(pDevice, true);
}
