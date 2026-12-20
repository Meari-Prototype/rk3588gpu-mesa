/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Mpo.cpp --
 *    多平面叠加能力（GetCaps 的类型 47、49）与三个查询入口
 *    （CheckDirectFlipSupport、CheckMultiPlaneOverlaySupport、
 *    CheckPresentDurationSupport）的系统侧。
 *
 *    一、做什么
 *    本文件只做两件事：把 D3DDDI 的结构换成 D3D9Mpo.h 的入参，把
 *    D3D9Mpo.h 与两个前端共用的判定函数的答案换成 D3DDDI 的出参。判定
 *    （能力折算、平面的资源检查、直接翻转的条件与原因串）在 D3D9Mpo.h、
 *    MpoPresent.h 与 pan_wddm_display.h，内核查询在 MpoKernel.cpp（与 D3D11
 *    一侧同一个入口）。本文件不另写平面数上限、格式白名单或原因串。
 *
 *    二、谁能调到
 *    dwm 在 D3D DDI 不高于 9.3 的硬件上调 CheckDirectFlipSupport；本 GPU 上
 *    dwm 用 D3D11 设备走 D3D11 一侧的同名入口。功能等级 9_x 的 D3D11 设备与
 *    DXGI 对象经 10Level9 落到 D3D9 驱动接口 [推断]：
 *    IDXGIOutput2::SupportsOverlays 与 IDXGIOutput3::CheckOverlaySupport 落到
 *    GetCaps 的类型 47 与 CheckMultiPlaneOverlaySupport，
 *    IDXGISwapChainMedia::CheckPresentDurationSupport 落到
 *    CheckPresentDurationSupport。类型 48（叠加过滤范围）是系统保留的类型，
 *    写一行原因后返回 E_NOTIMPL（D3D9Adapter.cpp 的 switch）。
 *
 *    三、返回码
 *    D3D9 运行时把设备入口的失败码记进设备错误字段，下一次 Present 直接交给
 *    应用、不调驱动。因此凡运行时在正常使用中会送来的输入，入口都返回 S_OK：
 *    做不到的一项写进出参（Supported=FALSE、两个最接近值为 0）并写原因，只有
 *    设备已判丢失才返回 D3DDDIERR_DEVICEREMOVED。GetCaps 是适配器入口，不经这
 *    条路，不支持时按 DDI 的要求返回 E_NOTIMPL。
 *
 *    四、锁与设备状态
 *    CheckDirectFlipSupport 读两个资源的字段与行距（screen 的
 *    resource_get_param），与绘制线程共用同一张屏，进 pipe_lock。核对只读
 *    资源表里已有的字段与分配句柄，不调 pipe，只过设备状态门（只读一个复位
 *    标记，见 D3D9Private.h 的 pipe_lock 说明）。呈现时长的入口只写出参。
 *
 *    五、日志
 *    成功按采样各一行（本文件名的前缀 D3D9Mpo）；拒绝写对象、字段与取值，
 *    同一原因只写第一次，之后只计数（D3D9Lock.h 的 RejectSlot）。
 * 文档：D9-PRES-MPO
 */

#include "D3D9Private.h"

#include "D3D9Mpo.h"
#include "MpoKernel.h"
#include "ResourceModifier.h"

/* 呈现时长查询走 kmod 的 Escape 0xC42（pan_wddm_kmod.h 的
 * pan_wddm_present_duration_query），与 D3D11 一侧同一个入口；两个符号都在
 * panfrost 档的 lib/kmod 里，软件屏的构建由 DxgiFns.cpp 的 /alternatename 空实现
 * 作为最后的处理。声明照 pan_wddm_kmod.h 写，不引 kmod 的 C 头。 */
extern "C" struct pan_kmod_dev *
panfrost_wddm_video_kmod_dev(struct pipe_screen *screen);
extern "C" int
pan_wddm_present_duration_query(struct pan_kmod_dev *dev, uint32_t vidpn_source_id,
                                uint32_t desired_present_duration,
                                uint32_t *out_closest_smaller,
                                uint32_t *out_closest_larger, uint32_t *out_reason,
                                uint32_t *out_status, uint32_t *out_nt);

#if D3D9_UMD_COMPILED_VERSION >= 0x3004

/* D3D9Mpo.h 的写死值与 SDK 头对齐：能力与组能力的出参结构大小、能力位、
 * 叠加的混合与拉伸质量取值。值变了先在这里编不过。这一组引用的是 9.3 档
 * 才有的多平面结构与直接翻转标志，旧档不编。 */
static_assert(sizeof(D3DDDI_MULTIPLANE_OVERLAY_CAPS) ==
                 d3d10umd_d9mpo::CAPS_SIZE,
              "D3DDDI_MULTIPLANE_OVERLAY_CAPS size drift");
static_assert(sizeof(D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS) ==
                 d3d10umd_d9mpo::GROUP_CAPS_SIZE,
              "D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS size drift");
static_assert(d3d10umd_d9mpo::CAPS_ROTATION ==
                 D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_ROTATION,
              "overlay caps rotation bit drift");
static_assert(d3d10umd_d9mpo::CAPS_VERTICAL_FLIP ==
                 D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_VERTICAL_FLIP,
              "overlay caps vertical flip bit drift");
static_assert(d3d10umd_d9mpo::CAPS_HORIZONTAL_FLIP ==
                 D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_HORIZONTAL_FLIP,
              "overlay caps horizontal flip bit drift");
static_assert(d3d10umd_d9mpo::CAPS_DEINTERLACE ==
                 D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_DEINTERLACE,
              "overlay caps deinterlace bit drift");
static_assert(d3d10umd_d9mpo::CAPS_RGB ==
                 D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_RGB,
              "overlay caps RGB bit drift");
static_assert(d3d10umd_d9mpo::CAPS_YUV ==
                 D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_YUV,
              "overlay caps YUV bit drift");
static_assert(d3d10umd_d9mpo::CAPS_BILINEAR_FILTER ==
                 D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_BILINEAR_FILTER,
              "overlay caps bilinear bit drift");
static_assert(d3d10umd_d9mpo::CAPS_HIGH_FILTER ==
                 D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_HIGH_FILTER,
              "overlay caps high filter bit drift");
static_assert(d3d10umd_d9mpo::STRETCH_BILINEAR ==
                 D3DDDI_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR &&
                 d3d10umd_d9mpo::STRETCH_BILINEAR + 1 ==
                    D3DDDI_MULTIPLANE_OVERLAY_STRETCH_QUALITY_HIGH,
              "overlay stretch quality drift");
static_assert(d3d10umd_mpo::KMT_FLAG_VERTICAL_FLIP ==
                 D3DDDI_MULTIPLANE_OVERLAY_FLAG_VERTICAL_FLIP &&
                 d3d10umd_mpo::KMT_FLAG_HORIZONTAL_FLIP ==
                    D3DDDI_MULTIPLANE_OVERLAY_FLAG_HORIZONTAL_FLIP,
              "overlay flip flags drift");
static_assert(d3d10umd_mpo::KMT_BLEND_OPAQUE ==
                 D3DDDI_MULTIPLANE_OVERLAY_BLEND_OPAQUE &&
                 d3d10umd_mpo::KMT_BLEND_ALPHABLEND ==
                    D3DDDI_MULTIPLANE_OVERLAY_BLEND_ALPHABLEND,
              "overlay blend drift");
static_assert(d3d10umd_mpo::KMT_ROTATION_IDENTITY ==
                 D3DDDI_ROTATION_IDENTITY,
              "overlay rotation identity drift");
/* 直接翻转的询问标志：D3DDDI_CHECKDIRECTFLIP_IMMEDIATE 与共用规则的同名位
 * [SDK: um/d3dumddi.h；pan_wddm_display.h 的 PAN_WDDM_DFLIP_CHECK_IMMEDIATE] */
static_assert(D3DDDI_CHECKDIRECTFLIP_IMMEDIATE ==
                 PAN_WDDM_DFLIP_CHECK_IMMEDIATE,
              "direct flip immediate flag drift");

/* 渲染上下文 → 运行时上下文 HANDLE（panfrost 的组 id 经回调传输映射；软件
 * 构建落到 DxgiFns.cpp 里的空实现，/alternatename 是链接期的、整个 DLL 生效，
 * 与 D3D9Resource.cpp 的同名声明一致）。叠加呈现的 hContext 填它，呈现包才
 * 排在此前已提交的渲染之后。 */
extern "C" void *
panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx);

/* 叠加呈现交回调之前冲一次批：各平面的资源都在同一个 pipe 上，一次 flush
 * 把这一帧的渲染一起交出去，与 D3D9Present1 交帧前的 flush 同一口径
 * （D3D9Resource.cpp 的 D3D9FlushLabeled）。那一侧的函数是静态的，这里照它
 * 的动作写一份；标签只在详细日志留痕，帮助对账呈现与帧边界。 */
static void
D3D9MpoFlushLabeled(D3D9Device *device, unsigned flags, const char *label)
{
   if (device && device->pipe && device->pipe->flush) {
      DebugPrintfV("d3d9 flush label=%s flags=0x%x\n", label, flags);
      device->pipe->flush(device->pipe, NULL, flags);
   }
}

/* 内核的每源能力（MpoKernel.h 的 MpoKernelCaps）换成 D3D9Mpo.h 的入参。
 * 取不到时 call_ok 留假、*why 写原因，答案由 D3D9MpoCapsAnswer 判不支持。 */
static void
D3D9MpoQueryKernel(D3DDDI_VIDEO_PRESENT_SOURCE_ID source,
                   d3d10umd_d9mpo::D3D9MpoKernel *out, const char **why,
                   NTSTATUS *nt, char *why_buf, size_t why_size)
{
   MpoKmtFns fns;
   const char *missing = NULL;
   d3d10umd_mpo::KernelCaps caps;
   unsigned max_yuv_planes = 0;

   memset(out, 0, sizeof *out);
   *nt = 0;
   *why = "";
   if (!MpoKmtFnsResolve(&fns, &missing)) {
      snprintf(why_buf, why_size, "gdi32 export %s is not available",
               missing ? missing : "(unknown)");
      *why = why_buf;
      return;
   }
   if (!MpoKernelCaps(fns, source, &caps, &max_yuv_planes, why, nt))
      return;

   out->call_ok = true;
   out->max_planes = caps.max_planes;
   out->max_rgb_planes = caps.max_rgb_planes;
   out->max_yuv_planes = max_yuv_planes;
   out->overlay_caps = caps.overlay_caps;
   out->max_stretch_factor = caps.max_stretch_factor;
   out->max_shrink_factor = caps.max_shrink_factor;
}

/* 能力类型 47（D3DDDICAPS_GET_MULTIPLANE_OVERLAY_CAPS）：pInfo 是一个
 * D3DDDI_VIDEO_PRESENT_SOURCE_ID，pData 是 D3DDDI_MULTIPLANE_OVERLAY_CAPS
 * [SDK: um/d3dumddi.h]。判定次序照 D3D9Mpo.h：DataSize、pInfo、
 * 开关、内核，答案由 D3D9MpoCapsAnswer 判。 */
HRESULT
D3D9MpoCapsQuery(const D3DDDIARG_GETCAPS *data)
{
   static unsigned answer_log = 0;
   static d3d10umd_d9lock::RejectSlot bad_size_log, no_data_log, no_info_log,
      off_log, kernel_log;
   D3DDDI_MULTIPLANE_OVERLAY_CAPS *out =
      (D3DDDI_MULTIPLANE_OVERLAY_CAPS *)data->pData;
   d3d10umd_d9mpo::D3D9MpoKernel kernel = {};
   d3d10umd_d9mpo::D3D9MpoCapsResult answer;
   D3DDDI_VIDEO_PRESENT_SOURCE_ID source = 0;
   char why_buf[96];
   const char *why = "";
   NTSTATUS nt = 0;
   bool switch_on;

   if (!data->pData) {
      if (d3d10umd_d9lock::RejectHit(&no_data_log)) {
         D3D9Warnf("D3D9Mpo caps rejected owner=d3d9 reason=pData is NULL "
                   "type=%u DataSize=%u -> E_INVALIDARG (miss #%u)\n",
                   (unsigned)data->Type, data->DataSize, no_data_log.count);
      }
      return E_INVALIDARG;
   }

   if (data->DataSize != (UINT)d3d10umd_d9mpo::CAPS_SIZE) {
      if (d3d10umd_d9lock::RejectHit(&bad_size_log)) {
         D3D9Warnf("D3D9Mpo caps rejected owner=d3d9 reason=DataSize "
                   "type=%u DataSize=%u expected=%u pData=%p -> E_INVALIDARG "
                   "(miss #%u)\n",
                   (unsigned)data->Type, data->DataSize,
                   d3d10umd_d9mpo::CAPS_SIZE, data->pData,
                   bad_size_log.count);
      }
      return E_INVALIDARG;
   }

   if (!data->pInfo) {
      if (d3d10umd_d9lock::RejectHit(&no_info_log)) {
         D3D9Warnf("D3D9Mpo caps rejected owner=d3d9 reason=pInfo is NULL "
                   "type=%u DataSize=%u -> E_INVALIDARG (miss #%u)\n",
                   (unsigned)data->Type, data->DataSize, no_info_log.count);
      }
      return E_INVALIDARG;
   }

   source = *(const D3DDDI_VIDEO_PRESENT_SOURCE_ID *)data->pInfo;
   /* 开关由本进程的 RK_UMD_MPO 定（与 D3D11 一侧同一个）。
    * 关着时能力报 0 个平面：没有平面就没有可问的内核答案。 */
   switch_on = d3d10umd_mpo_enabled("GetCaps type 47");
   if (!switch_on) {
      answer = d3d10umd_d9mpo::D3D9MpoCapsAnswer(false, kernel, data->DataSize);
      if (d3d10umd_d9lock::RejectHit(&off_log)) {
         D3D9Warnf("D3D9Mpo caps rejected owner=d3d9 reason=%s "
                   "type=%u DataSize=%u source=%d -> E_NOTIMPL (miss #%u)\n",
                   answer.why, (unsigned)data->Type, data->DataSize,
                   (int)source, off_log.count);
      }
      return E_NOTIMPL;
   }

   D3D9MpoQueryKernel(source, &kernel, &why, &nt, why_buf, sizeof why_buf);
   answer = d3d10umd_d9mpo::D3D9MpoCapsAnswer(true, kernel, data->DataSize);
   if (answer.answer != d3d10umd_d9mpo::D3D9_MPO_ANSWER_OK) {
      if (d3d10umd_d9lock::RejectHit(&kernel_log)) {
         D3D9Warnf("D3D9Mpo caps rejected owner=d3d9 reason=%s detail=%s "
                   "type=%u source=%d kernel_call_ok=%d max_planes=%u "
                   "max_rgb=%u max_yuv=%u nt=0x%08lx -> E_NOTIMPL (miss #%u)\n",
                   answer.why, why, (unsigned)data->Type, (int)source,
                   kernel.call_ok ? 1 : 0, kernel.max_planes,
                   kernel.max_rgb_planes, kernel.max_yuv_planes,
                   (unsigned long)nt, kernel_log.count);
      }
      return E_NOTIMPL;
   }

   memset(data->pData, 0, data->DataSize);
   out->MaxPlanes = answer.max_planes;
   out->NumCapabilityGroups = answer.num_capability_groups;
   if (d3d10umd_log_slot(&answer_log)) {
      DebugPrintf("D3D9Mpo caps #%u: source=%d kernel max_planes=%u max_rgb=%u "
                  "max_yuv=%u overlay_caps=0x%x stretch=%g shrink=%g -> "
                  "MaxPlanes=%u NumCapabilityGroups=%u\n",
                  answer_log, (int)source, kernel.max_planes,
                  kernel.max_rgb_planes, kernel.max_yuv_planes,
                  kernel.overlay_caps, (double)kernel.max_stretch_factor,
                  (double)kernel.max_shrink_factor, out->MaxPlanes,
                  out->NumCapabilityGroups);
   }
   return S_OK;
}

/* 直接翻转快照：句柄非空即 present，其余字段取该资源与它的 pipe 资源。宽高、层数、采样数与目标类型取 pipe 资源的 mip0；
 * 级数取 D3D9 资源自己的 mip_levels（与 D3D11 一侧 DirectFlipSnapshot 取
 * MipLevels 同一口径）；行距与修饰符照 Resource.cpp 的 DirectFlipSnapshot
 * 用 screen 的 resource_get_param。 */
static void
D3D9DirectFlipSnapshot(D3D9Device *device, HANDLE hResource,
                       pan_wddm_dflip_resource *out)
{
   D3D9Resource *resource =
      hResource ? D3D9CastResource(hResource) : NULL;
   d3d10umd_d9mpo::D3D9MpoDirectFlipSource src = {};

   memset(out, 0, sizeof *out);
   if (!resource)
      return;

   src.d3d9_format = (unsigned)resource->format;
   src.has_allocation = resource->surf_count > 0 && resource->surfaces &&
                        resource->surfaces[0].allocation != 0;
   src.mip_levels = resource->mip_levels;
   if (resource->pipe_resource) {
      struct pipe_resource *r = resource->pipe_resource;
      struct pipe_screen *screen = device->screen;

      src.width = r->width0;
      src.height = r->height0;
      src.array_size = r->array_size;
      src.samples = r->nr_samples;
      src.target = r->target;
      src.modifier = ResourceModifierOf(screen, r);
      if (screen && screen->resource_get_param) {
         uint64_t value = 0;

         if (screen->resource_get_param(screen, NULL, r, 0, 0, 0,
                                        PIPE_RESOURCE_PARAM_STRIDE, 0, &value))
            src.pitch = (unsigned)value;
      }
   }
   *out = d3d10umd_d9mpo::D3D9DirectFlipFill(true, src);
}

/* 直接翻转询问（D3DDDIARG_CHECKDIRECTFLIPSUPPORT）。两份资源各取一份快照，
 * 能否直接翻转由 pan_wddm_dflip_check 判，入口返回 S_OK。 */
HRESULT APIENTRY
D3D9CheckDirectFlipSupport(HANDLE hDevice,
                           D3DDDIARG_CHECKDIRECTFLIPSUPPORT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static unsigned answer_log = 0;

   D3D9Tracef("CheckDirectFlipSupport data=%p app=%p dwm=%p flags=0x%x\n", data,
              data ? data->hAppSwapchainResource : NULL,
              data ? data->hDWMSwapchainResource : NULL,
              data ? data->CheckDirectFlipFlags : 0);

   if (!device || !data)
      return E_INVALIDARG;

   data->Supported = FALSE;

   /* 读两份资源与屏的行距，与绘制线程共用同一张屏（pipe_lock）。 */
   {
      D3D9PipeLockGuard pipe_lock(device, "CheckDirectFlipSupport");
      pan_wddm_dflip_resource app, dwm;

      D3D9_STATE_GATE(device, "CheckDirectFlipSupport");
      D3D9DirectFlipSnapshot(device, data->hAppSwapchainResource, &app);
      D3D9DirectFlipSnapshot(device, data->hDWMSwapchainResource, &dwm);
      const struct pan_wddm_dflip_decision decision =
         pan_wddm_dflip_check(&app, &dwm, data->CheckDirectFlipFlags);

      data->Supported = decision.supported ? TRUE : FALSE;
      if (d3d10umd_log_slot(&answer_log)) {
         DebugPrintf("D3D9Mpo direct flip #%u: Supported=%s reason=%s "
                     "app=[%ux%u fmt=%u pitch=%u mod=0x%llx mip=%u array=%u "
                     "samples=%u target=%u alloc=%d present=%d] "
                     "dwm=[%ux%u fmt=%u pitch=%u mod=0x%llx mip=%u array=%u "
                     "samples=%u target=%u alloc=%d present=%d] Flags=0x%x\n",
                     answer_log, data->Supported ? "TRUE" : "FALSE",
                     pan_wddm_dflip_reason_name(decision.reason), app.width,
                     app.height, app.format, app.pitch,
                     (unsigned long long)app.modifier, app.mip_levels,
                     app.array_size, app.samples, app.target,
                     app.has_allocation ? 1 : 0, app.present ? 1 : 0,
                     dwm.width, dwm.height, dwm.format, dwm.pitch,
                     (unsigned long long)dwm.modifier, dwm.mip_levels,
                     dwm.array_size, dwm.samples, dwm.target,
                     dwm.has_allocation ? 1 : 0, dwm.present ? 1 : 0,
                     data->CheckDirectFlipFlags);
      }
   }
   return S_OK;
}

/* 叠加核对（D3DDDIARG_CHECKMULTIPLANEOVERLAYSUPPORT）。逐平面取资源与
 * (hResource, SubResourceIndex) 指定的分配，交给 D3D9MpoCheckPlanes 判；
 * 合格的平面换成内核第 3 版属性后调 MpoKernelCheck3，Supported 由
 * CheckSupportedFor 合成。入口本身返回 S_OK，不支持写进 Supported 并写原因。 */
HRESULT APIENTRY
D3D9CheckMultiPlaneOverlaySupport(
   HANDLE hDevice, D3DDDIARG_CHECKMULTIPLANEOVERLAYSUPPORT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static unsigned answer_log = 0;
   static d3d10umd_d9lock::RejectSlot
      reject_logs[d3d10umd_d9mpo::D3D9_MPO_SUBRESOURCE + 1];
   static d3d10umd_d9lock::RejectSlot ask_log;
   const unsigned count = data ? data->NumPlanes : 0;

   D3D9Tracef("CheckMultiPlaneOverlaySupport data=%p source=%d planes=%u "
              "pPlanes=%p\n",
              data, data ? (int)data->VidPnSourceId : 0, count,
              data ? (void *)data->pPlanes : NULL);

   if (!device || !data)
      return E_INVALIDARG;

   data->Supported = FALSE;

   /* 开关关：与不支持叠加的驱动相同，Supported=FALSE（不移交内核）。 */
   if (!d3d10umd_mpo_enabled("CheckMultiPlaneOverlaySupport")) {
      const d3d10umd_d9mpo::D3D9MpoReject reason =
         d3d10umd_d9mpo::D3D9_MPO_OFF_SWITCH;

      if (d3d10umd_d9lock::RejectHit(&reject_logs[reason])) {
         D3D9Warnf("D3D9Mpo check rejected owner=d3d9 reason=%s source=%d "
                   "planes=%u device=%p -> Supported=FALSE (miss #%u)\n",
                   d3d10umd_d9mpo::D3D9MpoRejectName(reason),
                   (int)data->VidPnSourceId, count, (void *)device,
                   reject_logs[reason].count);
      }
      return S_OK;
   }

   D3D9_STATE_GATE(device, "CheckMultiPlaneOverlaySupport");

   {
      d3d10umd_d9mpo::D3D9MpoCheckPlane
         planes[d3d10umd_d9mpo::MAX_PLANES] = {};
      D3DKMT_HANDLE allocations[d3d10umd_d9mpo::MAX_PLANES] = {};
      d3d10umd_d9mpo::D3D9MpoCheckList list;
      D3DKMT_MULTIPLANE_OVERLAY_ATTRIBUTES3
         attr[d3d10umd_d9mpo::MAX_PLANES];
      D3DKMT_CHECK_MULTIPLANE_OVERLAY_PLANE3
         plane[d3d10umd_d9mpo::MAX_PLANES];
      D3DKMT_CHECK_MULTIPLANE_OVERLAY_PLANE3
         *pplane[d3d10umd_d9mpo::MAX_PLANES];
      MpoKmtFns fns;
      const char *missing = NULL;
      const char *why = "";
      char why_buf[96];
      bool kernel_supported = false;
      unsigned failing_plane = 0;
      unsigned try_again = 0;
      NTSTATUS nt = 0;

      /* 先按本次调用的平面表填每个平面的资源事实（子资源数与分配），判定
       * 次序在 D3D9MpoCheckPlanes。平面表为空时不读表，交它判
       * D3D9_MPO_NO_PLANES（Supported=FALSE 并写原因）。 */
      for (unsigned i = 0;
           data->pPlanes && i < count && i < d3d10umd_d9mpo::MAX_PLANES;
           ++i) {
         const D3DDDI_CHECK_MULTIPLANE_OVERLAY_SUPPORT_PLANE_INFO *info =
            &data->pPlanes[i];
         D3D9Resource *resource =
            info->hResource ? D3D9CastResource(info->hResource) : NULL;

         planes[i].resource_present = resource != nullptr;
         planes[i].subresource_index = info->SubResourceIndex;
         planes[i].subresource_count = resource ? resource->surf_count : 0;
         if (resource && info->SubResourceIndex < resource->surf_count &&
             resource->surfaces) {
            const D3D9SubResource *sub =
               &resource->surfaces[info->SubResourceIndex];

            planes[i].has_allocation = sub->allocation != 0;
            allocations[i] = sub->allocation;
         }
         planes[i].attr.dxgi_format =
            resource ? d3d10umd_d9alloc::format_to_dxgi(
                          (uint32_t)resource->format)
                     : 0;
         planes[i].attr.flags = info->PlaneAttributes.Flags;
         planes[i].attr.rotation = (unsigned)info->PlaneAttributes.Rotation;
         planes[i].attr.blend = (unsigned)info->PlaneAttributes.Blend;
         planes[i].attr.stretch_quality =
            (unsigned)info->PlaneAttributes.StretchQuality;
         planes[i].attr.ycbcr_flags = info->PlaneAttributes.YCbCrFlags;
         planes[i].attr.video_frame_format =
            (unsigned)info->PlaneAttributes.VideoFrameFormat;
      }

      list = d3d10umd_d9mpo::D3D9MpoCheckPlanes(
         data->pPlanes ? planes : nullptr, count);
      if (list.reject != d3d10umd_d9mpo::D3D9_MPO_OK) {
         const unsigned bad = list.bad_plane < d3d10umd_d9mpo::MAX_PLANES ?
            list.bad_plane : 0;
         /* 平面数为 0 或平面表为空时不读表：运行时此时没有有效的平面项 */
         const bool have_plane = data->pPlanes != NULL && count > 0;
         const D3DDDI_CHECK_MULTIPLANE_OVERLAY_SUPPORT_PLANE_INFO *info =
            have_plane ? &data->pPlanes[bad] : NULL;

         if (d3d10umd_d9lock::RejectHit(&reject_logs[list.reject])) {
            D3D9Warnf("D3D9Mpo check rejected owner=d3d9 reason=%s source=%d "
                      "planes=%u plane=%u hResource=%p sub=%u sub_count=%u "
                      "allocation=0x%lx flags=0x%x ycbcr=0x%x device=%p -> "
                      "Supported=FALSE (miss #%u)\n",
                      d3d10umd_d9mpo::D3D9MpoRejectName(list.reject),
                      (int)data->VidPnSourceId, count, bad,
                      info ? (void *)info->hResource : NULL,
                      info ? info->SubResourceIndex : 0,
                      have_plane ? planes[bad].subresource_count : 0,
                      (unsigned long)(have_plane ? allocations[bad] : 0),
                      info ? info->PlaneAttributes.Flags : 0,
                      info ? info->PlaneAttributes.YCbCrFlags : 0,
                      (void *)device, reject_logs[list.reject].count);
         }
         return S_OK;
      }

      /* 合格：换成内核第 3 版的属性与平面表。层号取平面表的下标（与 D3D11
       * 一侧同一口径：平面表按层号从小到大给）；资源句柄按该子资源的分配交
       * （UMD 手里只有分配句柄，见 MpoKernel.h）。 */
      for (unsigned i = 0; i < count; ++i) {
         const D3DDDI_MULTIPLANE_OVERLAY_ATTRIBUTES &src =
            data->pPlanes[i].PlaneAttributes;

         memset(&attr[i], 0, sizeof attr[i]);
         attr[i].Flags = list.attr[i].flags;
         attr[i].SrcRect = src.SrcRect;
         attr[i].DstRect = src.DstRect;
         attr[i].ClipRect = src.ClipRect;
         attr[i].Rotation = (D3DDDI_ROTATION)list.attr[i].rotation;
         attr[i].Blend =
            (D3DKMT_MULTIPLANE_OVERLAY_BLEND)list.attr[i].blend;
         attr[i].DirtyRectCount = src.DirtyRectCount;
         attr[i].pDirtyRects = src.pDirtyRects;
         attr[i].ColorSpace = (D3DDDI_COLOR_SPACE_TYPE)list.attr[i].color_space;
         attr[i].StretchQuality =
            (DXGKMT_MULTIPLANE_OVERLAY_STRETCH_QUALITY)
               list.attr[i].stretch_quality;
         attr[i].SDRWhiteLevel = d3d10umd_mpo::SdrWhiteLevelDefault();

         memset(&plane[i], 0, sizeof plane[i]);
         plane[i].LayerIndex = i;
         plane[i].hResource = allocations[i];
         plane[i].pPlaneAttributes = &attr[i];
         pplane[i] = &plane[i];
      }

      if (!MpoKmtFnsResolve(&fns, &missing)) {
         snprintf(why_buf, sizeof why_buf, "gdi32 export %s is not available",
                  missing ? missing : "(unknown)");
         why = why_buf;
      } else if (MpoKernelCheck3(fns, data->VidPnSourceId, pplane, count,
                                 &kernel_supported, &failing_plane,
                                 &try_again, &why, &nt)) {
         data->Supported = d3d10umd_mpo::CheckSupportedFor(
                              true, nt == 0, kernel_supported)
                              ? TRUE : FALSE;
         if (d3d10umd_log_slot(&answer_log)) {
            DebugPrintf("D3D9Mpo check #%u: source=%d planes=%u Supported=%s "
                        "kernel_supported=%d FailingPlane=%u TryAgain=%u "
                        "nt=0x%08lx device=%p\n",
                        answer_log, (int)data->VidPnSourceId, count,
                        data->Supported ? "TRUE" : "FALSE", kernel_supported,
                        failing_plane, try_again, (unsigned long)nt,
                        (void *)device);
         }
         return S_OK;
      }

      /* 问不成（缺导出、打开适配器或建设备失败）：原因在这次调用的缓冲里。 */
      if (d3d10umd_d9lock::RejectHit(&ask_log)) {
         D3D9Warnf("D3D9Mpo check rejected owner=d3d9 reason=%s source=%d "
                   "planes=%u nt=0x%08lx device=%p -> Supported=FALSE "
                   "(miss #%u)\n",
                   why, (int)data->VidPnSourceId, count, (unsigned long)nt,
                   (void *)device, ask_log.count);
      }
   }
   return S_OK;
}

/* 叠加呈现（D3DDDIARG_PRESENTMULTIPLANEOVERLAY）。判定次序同 D3D11 一侧
 * （MpoPresent.h 的 BuildPresentList）：开关、平面数、开着的平面的分配与颜色
 * 空间；资源与 (hResource, SubResourceIndex) 由 D3D9MpoCheckPlanes 判
 * 层号不判、不重排。开着的平面按该子资源的分配
 * 交给 pfnPresentMultiPlaneOverlayCb，没开着的平面分配写 0；子资源号照平面原值
 * 带进 AllocationInfo。
 *
 * Flags、FlipInterval 与 Reserved 只记日志：回调结构
 * D3DDDICB_PRESENTMULTIPLANEOVERLAY 没有这三项，翻页间隔与立即翻页标志由运行时
 * 送进内核的呈现结构 [SDK: um/d3dumddi.h 的 D3DDDICB_PRESENTMULTIPLANEOVERLAY]。 */
HRESULT APIENTRY
D3D9PresentMultiPlaneOverlay(
   HANDLE hDevice, const D3DDDIARG_PRESENTMULTIPLANEOVERLAY *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static unsigned ok_log = 0;
   static unsigned fail_log = 0;
   static unsigned layer_log = 0;
   static d3d10umd_d9lock::RejectSlot
      reject_logs[d3d10umd_d9mpo::D3D9_MPO_SUBRESOURCE + 1];
   static d3d10umd_d9lock::RejectSlot cb_log, hctx_log;

   if (!device || !data)
      return E_INVALIDARG;

   /* Reserved 在 WDDM1_3 档才有 [SDK: um/d3dumddi.h]；日志里照原值写出。 */
   const unsigned reserved =
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
      data->Reserved;
#else
      0;
#endif
   const unsigned count = data->PresentPlaneCount;

   D3D9Tracef("PresentMultiPlaneOverlay data=%p source=%d planes=%u "
              "pPlanes=%p Flags=0x%x FlipInterval=%u Reserved=%u\n",
              data, (int)data->VidPnSourceId, count,
              (void *)data->pPresentPlanes, data->Flags.Value,
              (unsigned)data->FlipInterval, reserved);

   /* 开关关：与不支持叠加的驱动相同，返回 E_NOTIMPL 并写开关来源（D3D9 没有
    * DXGI_DDI_ERR_UNSUPPORTED）。 */
   if (!d3d10umd_mpo_enabled("PresentMultiPlaneOverlay")) {
      const d3d10umd_d9mpo::D3D9MpoReject reason =
         d3d10umd_d9mpo::D3D9_MPO_OFF_SWITCH;

      if (d3d10umd_d9lock::RejectHit(&reject_logs[reason])) {
         D3D9Warnf("D3D9Mpo present rejected owner=d3d9 reason=%s source=%d "
                   "planes=%u device=%p -> E_NOTIMPL (miss #%u)\n",
                   d3d10umd_d9mpo::D3D9MpoRejectName(reason),
                   (int)data->VidPnSourceId, count, (void *)device,
                   reject_logs[reason].count);
      }
      return E_NOTIMPL;
   }

   /* 冲批与交回调都在 pipe_lock 里：运行时可能在工作线程里调入口，冲批与
    * 绘制共用同一个 pipe（D3D9Private.h 的 pipe_lock 说明）。 */
   D3D9PipeLockGuard pipe_lock(device, "PresentMultiPlaneOverlay");
   D3D9_STATE_GATE(device, "PresentMultiPlaneOverlay");

   {
      d3d10umd_d9mpo::D3D9MpoCheckPlane
         checks[d3d10umd_d9mpo::MAX_PLANES] = {};
      d3d10umd_d9mpo::D3D9MpoPresentPlane
         planes[d3d10umd_d9mpo::MAX_PLANES] = {};
      d3d10umd_d9mpo::D3D9MpoCheckList checked;
      d3d10umd_d9mpo::D3D9MpoPresentPlan list;

      for (unsigned i = 0;
           data->pPresentPlanes && i < count && i < d3d10umd_d9mpo::MAX_PLANES;
           ++i) {
         const D3DDDI_PRESENT_MULTIPLANE_OVERLAY &src =
            data->pPresentPlanes[i];
         D3D9Resource *resource =
            src.hResource ? D3D9CastResource(src.hResource) : NULL;
         const D3D9SubResource *sub = NULL;

         if (resource && src.SubResourceIndex < resource->surf_count &&
             resource->surfaces)
            sub = &resource->surfaces[src.SubResourceIndex];

         planes[i].layer = src.LayerIndex;
         planes[i].enabled = src.Enabled != FALSE;
         planes[i].allocation = sub ? sub->allocation : 0;
         planes[i].sub_resource = src.SubResourceIndex;
         planes[i].dxgi_format =
            resource ? d3d10umd_d9alloc::format_to_dxgi(
                          (uint32_t)resource->format)
                     : 0;
         planes[i].ycbcr_flags = src.PlaneAttributes.YCbCrFlags;

         checks[i].resource_present = resource != nullptr;
         checks[i].subresource_index = src.SubResourceIndex;
         checks[i].subresource_count = resource ? resource->surf_count : 0;
         checks[i].has_allocation = sub && sub->allocation != 0;
         checks[i].attr.dxgi_format = planes[i].dxgi_format;
         checks[i].attr.flags = src.PlaneAttributes.Flags;
         checks[i].attr.rotation = (unsigned)src.PlaneAttributes.Rotation;
         checks[i].attr.blend = (unsigned)src.PlaneAttributes.Blend;
         checks[i].attr.stretch_quality =
            (unsigned)src.PlaneAttributes.StretchQuality;
         checks[i].attr.ycbcr_flags = src.PlaneAttributes.YCbCrFlags;
         checks[i].attr.video_frame_format =
            (unsigned)src.PlaneAttributes.VideoFrameFormat;

         /* 资源检查只覆盖开着的平面（D3D11 一侧的呈现清单同一口径）：没开着的
          * 平面不必有资源，填一组通过检查的空项。 */
         if (!planes[i].enabled) {
            checks[i].resource_present = true;
            checks[i].subresource_index = 0;
            checks[i].subresource_count = 1;
            checks[i].has_allocation = true;
            checks[i].attr.dxgi_format = 0;
            checks[i].attr.ycbcr_flags = 0;
         }
      }

      checked = d3d10umd_d9mpo::D3D9MpoCheckPlanes(
         data->pPresentPlanes ? checks : nullptr, count);
      if (checked.reject != d3d10umd_d9mpo::D3D9_MPO_OK) {
         const unsigned bad = checked.bad_plane < d3d10umd_d9mpo::MAX_PLANES ?
            checked.bad_plane : 0;
         const bool have_plane = data->pPresentPlanes != NULL && count > 0;
         const D3DDDI_PRESENT_MULTIPLANE_OVERLAY *src =
            have_plane ? &data->pPresentPlanes[bad] : NULL;

         if (d3d10umd_d9lock::RejectHit(&reject_logs[checked.reject])) {
            D3D9Warnf("D3D9Mpo present rejected owner=d3d9 reason=%s source=%d "
                      "planes=%u plane=%u layer=%u hResource=%p sub=%u "
                      "sub_count=%u allocation=0x%lx -> E_INVALIDARG (miss "
                      "#%u)\n",
                      d3d10umd_d9mpo::D3D9MpoRejectName(checked.reject),
                      (int)data->VidPnSourceId, count, bad,
                      src ? src->LayerIndex : 0,
                      src ? (void *)src->hResource : NULL,
                      src ? src->SubResourceIndex : 0,
                      have_plane ? checks[bad].subresource_count : 0,
                      (unsigned long)(have_plane ? planes[bad].allocation : 0),
                      reject_logs[checked.reject].count);
         }
         return E_INVALIDARG;
      }

      list = d3d10umd_d9mpo::D3D9MpoPresentList(
         true, data->pPresentPlanes ? planes : nullptr, count);
      if (list.reject != d3d10umd_d9mpo::D3D9_MPO_OK) {
         /* 上面的检查已覆盖这一层的拒绝原因；到这里说明两处的口径出现分叉，
          * 照拒绝写一行（平面号与分配取清单找到的那一项）。 */
         const unsigned bad = list.bad_plane < d3d10umd_d9mpo::MAX_PLANES ?
            list.bad_plane : 0;
         const bool have_plane = data->pPresentPlanes != NULL && count > 0;
         const D3DDDI_PRESENT_MULTIPLANE_OVERLAY *src =
            have_plane ? &data->pPresentPlanes[bad] : NULL;

         if (d3d10umd_d9lock::RejectHit(&reject_logs[list.reject])) {
            D3D9Warnf("D3D9Mpo present rejected owner=d3d9 reason=%s source=%d "
                      "planes=%u plane=%u layer=%u hResource=%p sub=%u "
                      "allocation=0x%lx -> E_INVALIDARG (miss #%u)\n",
                      d3d10umd_d9mpo::D3D9MpoRejectName(list.reject),
                      (int)data->VidPnSourceId, count, bad,
                      src ? src->LayerIndex : 0,
                      src ? (void *)src->hResource : NULL,
                      src ? src->SubResourceIndex : 0,
                      (unsigned long)(have_plane ? planes[bad].allocation : 0),
                      reject_logs[list.reject].count);
         }
         return E_INVALIDARG;
      }

      if (!device->callbacks.pfnPresentMultiPlaneOverlayCb) {
         if (d3d10umd_d9lock::RejectHit(&cb_log)) {
            D3D9Warnf("D3D9Mpo present rejected owner=d3d9 "
                      "reason=pfnPresentMultiPlaneOverlayCb is NULL device=%p "
                      "rt_device=%p planes=%u -> E_NOTIMPL (miss #%u)\n",
                      (void *)device, device->hRTDevice, count, cb_log.count);
         }
         return E_NOTIMPL;
      }

      void *hctx = device->pipe ?
         panfrost_wddm_context_runtime_hcontext(device->pipe) : NULL;
      if (!hctx) {
         if (d3d10umd_d9lock::RejectHit(&hctx_log)) {
            D3D9Warnf("D3D9Mpo present rejected owner=d3d9 "
                      "reason=no runtime hContext for the pipe context "
                      "device=%p pipe=%p planes=%u -> E_NOTIMPL (miss #%u)\n",
                      (void *)device, (void *)device->pipe, count,
                      hctx_log.count);
         }
         return E_NOTIMPL;
      }

      /* 冲一次批：各平面的资源都在同一个 pipe 上，一次 flush 把这一帧的渲染
       * 一起交出去（与 D3D9Present1 交帧前同一口径）。 */
      D3D9MpoFlushLabeled(device, 0,
                          "D3D9 present multi-plane pre-flush");

      D3DDDICB_PRESENTMULTIPLANEOVERLAY cb;
      memset(&cb, 0, sizeof cb);
      cb.hContext = hctx;
      cb.BroadcastContextCount = 0;
      cb.AllocationInfoCount = list.count;
      for (unsigned i = 0; i < list.count; ++i) {
         cb.AllocationInfo[i].PresentAllocation =
            (D3DKMT_HANDLE)list.allocation[i];
         cb.AllocationInfo[i].SubResourceIndex = list.sub_resource[i];
      }

      const HRESULT hr =
         device->callbacks.pfnPresentMultiPlaneOverlayCb(device->hRTDevice,
                                                         &cb);

      unsigned *counter = SUCCEEDED(hr) ? &ok_log : &fail_log;
      if (d3d10umd_log_slot(counter)) {
         DebugPrintf("D3D9Mpo present cb %s #%u: hr=0x%08lx hRTDevice=%p "
                     "hContext=%p AllocationInfoCount=%u PresentPlaneCount=%u "
                     "VidPnSourceId=%d\n",
                     SUCCEEDED(hr) ? "ok" : "FAILED", *counter,
                     (unsigned long)hr, device->hRTDevice, hctx,
                     cb.AllocationInfoCount, count,
                     (int)data->VidPnSourceId);
      }

      /* 层号与下标不同的平面表（dwm 只换叠加层时只有一项、层号 1）：分配按
       * 平面表次序交，层号由运行时配对，写出每项的层号与分配供与内核翻页行
       * 对照（与 D3D11 一侧同一口径）。 */
      if (list.layer_order_differs && d3d10umd_log_slot(&layer_log)) {
         char text[d3d10umd_d9mpo::MAX_PLANES * 64 + 1];
         size_t used = 0;

         text[0] = '\0';
         for (unsigned i = 0; i < list.count && used < sizeof text; ++i) {
            const int n = snprintf(text + used, sizeof text - used,
                                   " [%u] layer %u enabled %d allocation=0x%x",
                                   i, planes[i].layer,
                                   planes[i].enabled ? 1 : 0,
                                   list.allocation[i]);
            if (n < 0)
               break;
            used += (size_t)n;
         }
         DebugPrintf("D3D9Mpo present #%u: plane order differs from layer "
                     "order, allocations handed over in plane-table order, "
                     "hr=0x%08lx PresentPlaneCount=%u VidPnSourceId=%d:%s\n",
                     layer_log, (unsigned long)hr, count,
                     (int)data->VidPnSourceId, text);
      }

      return D3D9DeviceFailureResult(device, hr, "PresentMultiPlaneOverlay");
   }
}

#endif /* D3D9_UMD_COMPILED_VERSION >= 0x3004 */

#if D3D9_UMD_COMPILED_VERSION >= 0x4002

/* 能力类型 49（D3DDDICAPS_GET_MULTIPLANE_OVERLAY_GROUP_CAPS）：pInfo 是
 * D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS_INPUT（VidPnSourceId 与 GroupIndex），
 * pData 是 D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS [SDK: um/d3dumddi.h]。 */
HRESULT
D3D9MpoGroupCapsQuery(const D3DDDIARG_GETCAPS *data)
{
   static unsigned answer_log = 0;
   static d3d10umd_d9lock::RejectSlot bad_size_log, no_data_log, no_info_log,
      off_log, index_log, kernel_log;
   const D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS_INPUT *in =
      (const D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS_INPUT *)data->pInfo;
   D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS *out =
      (D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS *)data->pData;
   d3d10umd_d9mpo::D3D9MpoKernel kernel = {};
   d3d10umd_d9mpo::D3D9MpoGroupCapsResult answer;
   D3DDDI_VIDEO_PRESENT_SOURCE_ID source = 0;
   unsigned group_index = 0;
   char why_buf[96];
   const char *why = "";
   NTSTATUS nt = 0;
   bool switch_on;

   if (!data->pData) {
      if (d3d10umd_d9lock::RejectHit(&no_data_log)) {
         D3D9Warnf("D3D9Mpo group caps rejected owner=d3d9 reason=pData is "
                   "NULL type=%u DataSize=%u -> E_INVALIDARG (miss #%u)\n",
                   (unsigned)data->Type, data->DataSize, no_data_log.count);
      }
      return E_INVALIDARG;
   }

   if (data->DataSize != (UINT)d3d10umd_d9mpo::GROUP_CAPS_SIZE) {
      if (d3d10umd_d9lock::RejectHit(&bad_size_log)) {
         D3D9Warnf("D3D9Mpo group caps rejected owner=d3d9 reason=DataSize "
                   "type=%u DataSize=%u expected=%u pData=%p -> E_INVALIDARG "
                   "(miss #%u)\n",
                   (unsigned)data->Type, data->DataSize,
                   d3d10umd_d9mpo::GROUP_CAPS_SIZE, data->pData,
                   bad_size_log.count);
      }
      return E_INVALIDARG;
   }

   if (!in) {
      if (d3d10umd_d9lock::RejectHit(&no_info_log)) {
         D3D9Warnf("D3D9Mpo group caps rejected owner=d3d9 reason=pInfo is "
                   "NULL type=%u DataSize=%u -> E_INVALIDARG (miss #%u)\n",
                   (unsigned)data->Type, data->DataSize, no_info_log.count);
      }
      return E_INVALIDARG;
   }

   source = in->VidPnSourceId;
   group_index = in->GroupIndex;
   switch_on = d3d10umd_mpo_enabled("GetCaps type 49");
   if (!switch_on) {
      answer = d3d10umd_d9mpo::D3D9MpoGroupCapsAnswer(false, kernel,
                                                      data->DataSize,
                                                      group_index);
      if (d3d10umd_d9lock::RejectHit(&off_log)) {
         D3D9Warnf("D3D9Mpo group caps rejected owner=d3d9 reason=%s "
                   "type=%u source=%d GroupIndex=%u -> E_NOTIMPL (miss #%u)\n",
                   answer.why, (unsigned)data->Type, (int)source, group_index,
                   off_log.count);
      }
      return E_NOTIMPL;
   }

   D3D9MpoQueryKernel(source, &kernel, &why, &nt, why_buf, sizeof why_buf);
   answer = d3d10umd_d9mpo::D3D9MpoGroupCapsAnswer(true, kernel,
                                                   data->DataSize, group_index);
   if (answer.answer == d3d10umd_d9mpo::D3D9_MPO_ANSWER_INVALIDARG) {
      /* 组号越界：写出实际的组数（内核报了 YUV 平面时是 2 组）。 */
      const d3d10umd_mpo::Caps caps = d3d10umd_mpo::CapsFor(
         true, d3d10umd_d9mpo::D3D9MpoSharedKernel(kernel),
         kernel.max_yuv_planes);

      if (d3d10umd_d9lock::RejectHit(&index_log)) {
         D3D9Warnf("D3D9Mpo group caps rejected owner=d3d9 reason=%s "
                   "type=%u source=%d GroupIndex=%u groups=%u -> E_INVALIDARG "
                   "(miss #%u)\n",
                   answer.why, (unsigned)data->Type, (int)source, group_index,
                   caps.num_capability_groups, index_log.count);
      }
      return E_INVALIDARG;
   }
   if (answer.answer != d3d10umd_d9mpo::D3D9_MPO_ANSWER_OK) {
      if (d3d10umd_d9lock::RejectHit(&kernel_log)) {
         D3D9Warnf("D3D9Mpo group caps rejected owner=d3d9 reason=%s detail=%s "
                   "type=%u source=%d GroupIndex=%u kernel_call_ok=%d "
                   "max_planes=%u nt=0x%08lx -> E_NOTIMPL (miss #%u)\n",
                   answer.why, why, (unsigned)data->Type, (int)source,
                   group_index, kernel.call_ok ? 1 : 0, kernel.max_planes,
                   (unsigned long)nt, kernel_log.count);
      }
      return E_NOTIMPL;
   }

   memset(data->pData, 0, data->DataSize);
   out->NumPlanes = answer.num_planes;
   out->MaxStretchFactor = answer.max_stretch_factor;
   out->MaxShrinkFactor = answer.max_shrink_factor;
   out->OverlayCaps = answer.overlay_caps;
   if (d3d10umd_log_slot(&answer_log)) {
      DebugPrintf("D3D9Mpo group caps #%u: source=%d GroupIndex=%u "
                  "kernel overlay_caps=0x%x stretch=%g shrink=%g max_yuv=%u -> "
                  "NumPlanes=%u MaxStretchFactor=%g MaxShrinkFactor=%g "
                  "OverlayCaps=0x%x\n",
                  answer_log, (int)source, group_index, kernel.overlay_caps,
                  (double)kernel.max_stretch_factor,
                  (double)kernel.max_shrink_factor, kernel.max_yuv_planes,
                  out->NumPlanes, (double)out->MaxStretchFactor,
                  (double)out->MaxShrinkFactor, out->OverlayCaps);
   }
   return S_OK;
}

/* 呈现时长（D3DDDIARG_CHECKPRESENTDURATIONSUPPORT）。答案在 GPU 内核驱动：入口把
 * 源号与请求的时长原样经 kmod 的 Escape 0xC42 转给内核，两个最接近值与原因码原样
 * 写进出参；拿不到内核的回答时两个值都写 0 并在日志行里写原因。DDI 要求这个入口
 * 一律回成功 [参考: ext-src/ms-ddi-d3d9-mpo-opt/
 * nc-d3dumddi-pfnd3dddi_checkpresentdurationsupport.md]。判定与原因串在 UmdPolicy.h
 * 的 PresentDurationAnswerFor，与 D3D11 一侧的 _CheckPresentDurationSupport 同一口径。 */
HRESULT APIENTRY
D3D9CheckPresentDurationSupport(
   HANDLE hDevice, D3DDDIARG_CHECKPRESENTDURATIONSUPPORT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static unsigned answer_log = 0;
   d3d10umd_policy::PresentDurationReply reply = {};
   d3d10umd_policy::PresentDurationRequest request;
   d3d10umd_policy::PresentDurationAnswer answer;
   struct pan_kmod_dev *kdev;
   uint32_t smaller = 0, larger = 0, reason = 0, status = 0, nt = 0;

   D3D9Tracef("CheckPresentDurationSupport data=%p source=%d desired=%u\n",
              data, data ? (int)data->VidPnSourceId : 0,
              data ? data->DesiredPresentDuration : 0);

   if (!data)
      return E_INVALIDARG;

   request.vidpn_source_id = (int)data->VidPnSourceId;
   request.desired = data->DesiredPresentDuration;

   kdev = device ? panfrost_wddm_video_kmod_dev(device->screen) : NULL;
   if (kdev == NULL) {
      reply.channel = d3d10umd_policy::PRESENT_DURATION_NO_DEVICE;
   } else if (pan_wddm_present_duration_query(
                 kdev, (uint32_t)data->VidPnSourceId,
                 data->DesiredPresentDuration, &smaller, &larger, &reason, &status,
                 &nt) == 0) {
      reply.channel = d3d10umd_policy::PRESENT_DURATION_OK;
      reply.closest_smaller = smaller;
      reply.closest_larger = larger;
      reply.reason = reason;
   } else {
      reply.channel = (nt != 0) ? d3d10umd_policy::PRESENT_DURATION_SEND_FAILED
                                : d3d10umd_policy::PRESENT_DURATION_REFUSED;
   }
   reply.nt = nt;
   reply.status = status;

   answer = d3d10umd_policy::PresentDurationAnswerFor(request, reply);
   data->ClosestSmallerDuration = answer.closest_smaller;
   data->ClosestLargerDuration = answer.closest_larger;
   if (d3d10umd_log_slot(&answer_log)) {
      DebugPrintf("D3D9Mpo present duration #%u: source=%d DesiredPresentDuration=%u "
                  "-> smaller=%u larger=%u reason=%s nt=0x%08x status=0x%08x "
                  "device=%p\n",
                  answer_log, answer.source, answer.desired, answer.closest_smaller,
                  answer.closest_larger, answer.reason_name, answer.nt, answer.status,
                  (void *)device);
   }
   return S_OK;
}

#endif /* D3D9_UMD_COMPILED_VERSION >= 0x4002 */
