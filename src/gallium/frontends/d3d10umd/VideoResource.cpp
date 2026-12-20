/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoResource.cpp --
 *    视频格式资源（VID-D11V-FMT）。
 *    CreateResource11 遇 NV12、P010、YUY2、AYUV 四种格式或带 BIND_DECODER 的
 *    缓冲分流到这里：一次 pfnAllocateCb 建整份分配，按 VideoFormat.h 的布局把
 *    每个平面导入一个 pipe 资源（别名），初始数据按平面写入；Resource::video 记
 *    格式、布局、别名与分配句柄；DestroyResource 收尾；共享与 OpenResource 两侧
 *    按同一模板算同一布局。
 *
 *    布局只在 VideoFormat.h 一处（验收要点 5）：本文件不另算行距、对齐高度、
 *    层大小、平面偏移，全部经 vfmtComputeLayout 取。
 *    pfnAllocateCb 与导入的写法照 Resource.cpp 的 CreateSharedResource；
 *    平面别名经 resource_from_handle 的显式层距路线导入（D3D-RES-SHR：
 *    winsys_handle.array_stride 非 0 时按显式布局，行距 / 偏移 / 层距都取
 *    winsys_handle，按分配大小核总大小）。
 *    分配分类（分配私有标志、Primary 位、源号与 NO_SCANOUT 回写）由 UmdPolicy.h
 *    的 VideoAllocPlanFor 一次给出：共享的显示候选且格式能扫描（NV12、YUY2）按
 *    可显示建（0x21），这类分配与主表面（F_SCANOUT）没有 CPU 映射，平面别名与
 *    紧凑区按 UNMAPPABLE 导入，初始数据经暂存资源写入。
 * 文档：VID-D11V-FMT
 */

/* 顺序照 VideoCaps.cpp：State.h（经 DriverIncludes.h → winddk_compat.h 定好
 * NTSTATUS 与 DDI 头）先于 Video.h（直接 include d3d10umddi.h）。 */
#include "State.h"
#include "Resource.h"
#include "Video.h"
#include "VideoResourceSlot.h"
#include "Debug.h"

#include "rk3588gpu_wddm.h"
#include "OpenAllocPriv.h"
#include "frontend/winsys_handle.h"
#include "drm-uapi/drm_fourcc.h"

#include "util/format/u_format.h"
#include "util/u_inlines.h"
#include "util/os_time.h"

#include <errno.h>
#include <string.h>
#include <stdlib.h>

/* UmdPolicy.h 里写死的 BIND_DECODER 位（与 DDI 对齐见 Resource.cpp）。 */
#include "UmdPolicy.h"

/* 视频视图的清除值换算：整数与浮点格式的取整、夹范围规则与 ClearView 的
 * 颜色语义都在这个纯逻辑头里，不另写一份。 */
#include "UavClearPolicy.h"

#include "VideoCore.h"           /* CPU 等栅栏的公共入口 VideoCoreCpuWait */
#include "VideoDecoderState.h"
#include "VideoKmod.h"           /* kmod 的等待与栅栏读数 */
#include "VideoB10State.h"

/* 属主记在 BO 的登记记录里；只认 panfrost 资源。声明与空实现的 /alternatename
 * 在 Resource.cpp 一处，这里只取 extern 声明（同一符号，链接到同一份）。 */
struct panfrost_resource;
extern "C" void panfrost_resource_set_owner(struct panfrost_resource *rsrc,
                                            uint64_t h_d3d);

/* 表面的 32 位映射的解映射（VideoDecoder.cpp 实现）。资源销毁时
 * 先 CPU 等最后一次写它的视频作业，再清地址段；Video.h 不在本文件范围，故就近
 * 声明（先例本文件下方 / 的 extern "C" 入口）。 */
void VideoDecoderSurfaceUnmap(struct VideoDevice *vid, struct VideoResource *v);

/* ：视频 → CPU 的等待要用的取数与等待入口。fence 与 kmod 设备由解码器一侧
 * 的取数口给（VideoDecoder.cpp 实现），等待与栅栏读数经 VideoKmod.h 的 kmod
 * 入口。unit 取写这份表面的那个视频单元（资源的 fence_unit）。 */
extern "C" {
int VideoDecoderContextFence(struct VideoDevice *vid, uint32_t unit,
                             struct pan_kmod_dev **out_dev,
                             struct vd_fence **out_fence);
void VideoSubmitSurfaceClear(struct VideoDevice *vid, const Resource *pRes,
                             uint32_t first_layer, uint32_t layer_count,
                             const char *where);
}

/* 视频处理硬件的等待要用的设备丢失上报口（VideoSubmit.cpp 实现，C++ 链接；
 * 声明照 VideoDecoder.cpp 的口）。 */
VideoCoreLostSink VideoSubmitLostSink(Device *pDevice);

static void
video_set_res_owner(Device *pDevice, struct pipe_resource *pres, uint64_t h_d3d)
{
   if (!pres || !pDevice || !pDevice->screen_cookie)
      return;
   panfrost_resource_set_owner((struct panfrost_resource *)pres, h_d3d);
}

void
VideoResourceSetOwner(Device *pDevice, const struct VideoResource *v, uint64_t h_d3d)
{
   if (!v || v->is_buffer)
      return;
   video_set_res_owner(pDevice, v->alias[0], h_d3d);
   video_set_res_owner(pDevice, v->alias[1], h_d3d);
   video_set_res_owner(pDevice, v->packed422, h_d3d);
   video_set_res_owner(pDevice, v->compact[0], h_d3d);
   video_set_res_owner(pDevice, v->compact[1], h_d3d);
}

/* 平面在分配内的 pipe 格式：亮度 / 色度各一个二维（或二维数组）别名。
 * 与"做法"第 6 条逐项对应：NV12 R8 / R8G8；P010 R16 / R16G16；
 * YUY2、AYUV 打包成单平面 R8G8B8A8。 */
static enum pipe_format
video_plane_format(uint32_t dxgi_format, uint32_t plane)
{
   switch (dxgi_format) {
   case DXGIF_NV12:
      return plane == 0 ? PIPE_FORMAT_R8_UNORM : PIPE_FORMAT_R8G8_UNORM;
   case DXGIF_P010:
      return plane == 0 ? PIPE_FORMAT_R16_UNORM : PIPE_FORMAT_R16G16_UNORM;
   case DXGIF_YUY2:
   case DXGIF_AYUV:
   default:
      return PIPE_FORMAT_R8G8B8A8_UNORM;
   }
}

/* 一个平面别名：按布局填 winsys_handle 与 pipe 模板，经显式层距路线导入。
 * alloc_handle 是整份分配的 KMT 句柄；offset 与 array_stride 取布局里的平面偏移
 * 与层距（单层写 0，与显式层距路线的口径相同）。alloc_size 是整份分配的大小：
 * 建方交自己请求的 RKG_ALLOC_PRIV2.Size，打开方交分配私有数据里创建方写的
 * RKG_ALLOC_PRIV2.Size；panfrost 拿它核"平面偏移 + 平面数据"不越出分配
 * （pan_resource.c 的 WDDM 分配导入），交自算的布局大小时这一核对恒成立。
 * owned 建方 1、打开方 0。
 * height 是资源的 Height，不是对齐高度：别名的 height0 是资源的逻辑高度，
 * 对齐高度已经体现在布局的平面偏移、层距与总大小里（原因见 vfmtPlaneExtent）。 */
static struct pipe_resource *
video_import_alias(struct pipe_screen *screen, enum pipe_format format,
                   uint32_t alias_width, uint32_t alias_height,
                   uint64_t offset, uint64_t stride,
                   const struct VfmtLayout *layout, uint32_t array_size,
                   uint64_t alloc_size, UINT alloc_handle,
                   D3D10DDI_HRTRESOURCE hRTResource, int owned,
                   unsigned alloc_priv_flags)
{
   struct winsys_handle wh;
   struct pipe_resource templat;

   memset(&templat, 0, sizeof templat);
   templat.target = array_size > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
   templat.format = format;
   templat.width0 = alias_width;
   templat.height0 = alias_height;
   templat.depth0 = 1;
   templat.array_size = array_size;
   templat.last_level = 0;
   templat.nr_samples = 1;
   templat.nr_storage_samples = 1;
   templat.bind = PIPE_BIND_SAMPLER_VIEW;
   templat.usage = PIPE_USAGE_DEFAULT;

   /* 分配私有标志带 F_NO_CPU_VISIBLE（可显示的共享表面）或 F_SCANOUT（主表面）
    * 时这块分配没有 CPU 映射，D3DKMTLock2 返回 0xC000000D：导入时置 UNMAPPABLE，
    * 映射、初始数据与读回都经 gallium 的暂存资源（与 Resource.cpp 的
    * CreateSharedResource 同一条口径）。标志由调用方从本驱动写进分配私有数据的
    * 同一份值给出，打开方取自创建方的 RKG_ALLOC_PRIV2。 */
   if (d3d10umd_policy::AllocPrivCpuInvisible(alloc_priv_flags))
      templat.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;

   memset(&wh, 0, sizeof wh);
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle = (void *)(uintptr_t)alloc_handle;
   wh.stride = (unsigned)stride;
   wh.offset = (unsigned)offset;
   wh.array_stride = (unsigned)layout->array_stride;
   wh.size = alloc_size;
   wh.modifier = DRM_FORMAT_MOD_LINEAR;
   wh.wddm_owned = (unsigned)owned;
   wh.wddm_hrt_resource = hRTResource.handle;

   return screen->resource_from_handle(screen, &templat, &wh, PIPE_USAGE_DEFAULT);
}

static struct pipe_resource *
video_import_plane(struct pipe_screen *screen, const struct VfmtInfo *info,
                   const struct VfmtLayout *layout, uint32_t plane,
                   uint32_t width, uint32_t height, uint32_t array_size,
                   uint64_t alloc_size, UINT alloc_handle,
                   D3D10DDI_HRTRESOURCE hRTResource, int owned,
                   unsigned alloc_priv_flags)
{
   uint32_t plane_width = 0, plane_height = 0;

   if (!vfmtPlaneExtent(info, width, height, plane, &plane_width, &plane_height))
      return NULL;
   return video_import_alias(screen, video_plane_format(info->dxgi_format, plane),
                             plane_width, plane_height,
                             layout->plane_offset[plane], layout->row_pitch,
                             layout, array_size, alloc_size, alloc_handle,
                             hRTResource, owned, alloc_priv_flags);
}

/* 紧凑区的两个源别名（只有带 BIND_DECODER 的 P010 有紧凑区）：R8_UINT，一个
 * 纹素一个字节，宽为紧凑字节宽、高为这一平面的行数（b10CompactExtent），行距与
 * 层距取布局。3D 上下文转换时按它们采样；解码单元按 32 位地址写，不经它们。
 * 与平面别名导入同一份分配（按句柄去重为同一个 BO），在资源销毁时先放。
 * 没有紧凑区时返回 1、两项留空；导入失败返回 0，已导入的已放掉。 */
static int
video_import_compact(struct pipe_screen *screen, struct VideoResource *v,
                     uint64_t alloc_size, D3D10DDI_HRTRESOURCE hRTResource,
                     int owned, unsigned alloc_priv_flags)
{
   v->compact[0] = v->compact[1] = NULL;
   if (v->layout.compact_pitch == 0)
      return 1;
   for (uint32_t p = 0; p < 2u; p++) {
      uint32_t w = 0, h = 0;
      b10CompactExtent(v->width, v->height, p, &w, &h);
      v->compact[p] = video_import_alias(screen, PIPE_FORMAT_R8_UINT, w, h,
                                         v->layout.compact_offset[p],
                                         v->layout.compact_pitch, &v->layout,
                                         v->array_size, alloc_size,
                                         v->hAllocation, hRTResource, owned,
                                         alloc_priv_flags);
      if (!v->compact[p]) {
         pipe_resource_reference(&v->compact[0], NULL);
         return 0;
      }
   }
   return 1;
}

/* 某一层的亮度与色度平面别名（Video.h 的同名声明）：旧格式（VDPU121）原生布局
 * 拷贝的目标平面。多层数组的资源级别名按第 0 层画（panfrost 的帧缓冲按表面的
 * first_layer 渲染，公共层的拷贝不取层号），画不到视图指定的层；本入口按层的
 * 平面偏移（平面偏移 + 层距 × 层号）另导一份层数为 1 的别名。写法照
 * video_import_plane：同一布局公式、同一分配句柄，格式按平面取。同一分配在
 * 建资源时已导入过（alias[0]），按句柄去重为同一个 BO，wddm_owned 与
 * hrt_resource 以首次导入为准、这里给 0 也被忽略（pan_kmod.c 的
 * pan_kmod_bo_import_wddm）。返回 0 成功；导入失败放掉已导入的、out 两项清空
 * 并回非 0。 */
int
VideoResourceLayerPlanes(struct pipe_screen *screen, struct VideoResource *v,
                         uint32_t layer, struct pipe_resource *out[2])
{
   out[0] = out[1] = NULL;
   if (!screen || !v || v->is_buffer || v->hAllocation == 0 ||
       layer >= v->array_size)
      return -1;

   const struct VfmtInfo *info = vfmtGetInfo(v->dxgi_format);
   if (!info)
      return -1;

   D3D10DDI_HRTRESOURCE hrt;
   hrt.handle = NULL;
   for (uint32_t p = 0; p < 2u; ++p) {
      uint32_t plane_width = 0, plane_height = 0;
      if (!vfmtPlaneExtent(info, v->width, v->height, p, &plane_width,
                           &plane_height)) {
         pipe_resource_reference(&out[0], NULL);
         return -1;
      }
      const uint64_t offset = v->layout.plane_offset[p] +
                              (uint64_t)layer * v->layout.array_stride;
      /* 这一入口给旧格式解码输出的层平面（BIND_DECODER，分配私有标志 0、可映射）；
       * 同一分配若在建资源时已按不可映射导入，按句柄去重的 BO 沿用那一次的标志，
       * 这里传 0 不改变它。 */
      out[p] = video_import_alias(screen, video_plane_format(v->dxgi_format, p),
                                  plane_width, plane_height, offset,
                                  v->layout.row_pitch, &v->layout, 1u,
                                  v->layout.total_size, v->hAllocation, hrt, 0,
                                  0u);
      if (!out[p]) {
         pipe_resource_reference(&out[0], NULL);
         return -1;
      }
   }
   return 0;
}

/* YUY2 的全宽取样别名（VideoResource::packed422）：R8G8_R8B8_UNORM，宽为像素宽，
 * 行距与平面别名相同。panfrost 在 v7 以上把这个格式映射为 YUYV8、按 4:2:2 还原
 * 色度 [参考: src/panfrost/lib/pan_format.c 的 R8G8_R8B8_UNORM 行]；vl 的视频缓冲
 * 对 YUYV 取同一格式 [参考: src/gallium/auxiliary/vl/vl_video_buffer.c:65-66]。
 * 别的格式不导入。导入失败不让建资源失败：写一行原因，取样方遇到空指针时按
 * 缺别名拒绝。 */
static void
video_import_packed422(struct pipe_screen *screen, struct VideoResource *v,
                       uint64_t alloc_size, D3D10DDI_HRTRESOURCE hRTResource,
                       int owned, const char *entry, unsigned alloc_priv_flags)
{
   v->packed422 = NULL;
   if (v->dxgi_format != DXGIF_YUY2)
      return;
   v->packed422 = video_import_alias(screen, PIPE_FORMAT_R8G8_R8B8_UNORM,
                                     v->width, v->height,
                                     v->layout.plane_offset[0],
                                     v->layout.row_pitch, &v->layout,
                                     v->array_size, alloc_size, v->hAllocation,
                                     hRTResource, owned, alloc_priv_flags);
   if (!v->packed422) {
      static unsigned packed_log = 0;
      if (d3d10umd_log_slot(&packed_log)) {
         DebugPrintf("video: %s #%u: NOT-APPLIED object=video resource "
                     "field=packed422-alias value=NULL fmt=%u %ux%u array=%u "
                     "pitch=%llu hAllocation=0x%x (the full-width R8G8_R8B8 "
                     "alias could not be imported; video processing of this "
                     "YUY2 surface is refused)\n", entry, packed_log,
                     v->dxgi_format, v->width, v->height, v->array_size,
                     (unsigned long long)v->layout.row_pitch, v->hAllocation);
      }
   }
}

/* 一次 pfnAllocateCb 建整份分配（写法照 CreateSharedResource）：资源级私有数据
 * RKG_SURF_PRIV 写布局模板的关键项（格式、宽、高、行距、层数、绑定），打开方
 * 按同一模板重算布局；分配级私有数据 RKG_ALLOC_PRIV2 带总大小与分类给出的私有
 * 标志；Flags.Primary 与 VidPnSourceId 也由分类给出（可显示的共享视频表面要
 * 这两项，dxgkrnl 的合取检查见 rk3588gpu-win/docs/external/dxgkrnl/displayable.md）。回句柄。 */
static HRESULT
video_allocate(Device *pDevice, const struct VfmtInfo *info,
               const struct VfmtLayout *layout, const char *name,
               uint32_t width, uint32_t height, uint32_t array_size,
               UINT bind_flags, UINT misc_flags, UINT format,
               D3D10DDI_HRTRESOURCE hRTResource,
               const d3d10umd_policy::SharedAllocPlan *plan,
               UINT *out_hAllocation)
{
   RKG_SURF_PRIV surf;
   RKG_ALLOC_PRIV2 priv2;
   D3DDDI_ALLOCATIONINFO2 ai;
   D3DDDICB_ALLOCATE alloc;

   memset(&surf, 0, sizeof surf);
   surf.Magic = RKG_SURF_PRIV_MAGIC;
   surf.Version = RKG_SURF_PRIV_VERSION;
   surf.Width = width;
   surf.Height = height;
   surf.Pitch = (uint32_t)layout->row_pitch;
   surf.Format = format;
   surf.BindFlags = bind_flags;
   surf.MiscFlags = misc_flags;
   surf.MipLevels = 1;
   surf.ArraySize = array_size;
   surf.SampleCount = 1;
   surf.Modifier = RKG_SURF_MOD_LINEAR;

   memset(&priv2, 0, sizeof priv2);
   priv2.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv2.Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   priv2.Base.Flags = (uint16_t)plan->priv_flags;
   priv2.Size = layout->total_size;
   priv2.Alignment = 0;    /* 0 = 4 KiB */

   memset(&ai, 0, sizeof ai);
   if (plan->primary) {
      ai.Flags.Primary = 1;
      ai.VidPnSourceId = plan->vidpn_source_id;
   }
   ai.pPrivateDriverData = &priv2;
   ai.PrivateDriverDataSize = sizeof priv2;

   memset(&alloc, 0, sizeof alloc);
   alloc.pPrivateDriverData = &surf;
   alloc.PrivateDriverDataSize = sizeof surf;
   alloc.hResource = (HANDLE)hRTResource.handle;
   alloc.NumAllocations = 1;
   alloc.pAllocationInfo2 = &ai;

   HRESULT hr = pDevice->KTCallbacks.pfnAllocateCb(pDevice->hDevice, &alloc);
   if (FAILED(hr) || !ai.hAllocation) {
      static unsigned alloc_fail_log = 0;
      if (d3d10umd_log_slot(&alloc_fail_log)) {
         DebugPrintf("video: %s #%u: pfnAllocateCb failed hr=0x%08lx fmt=%u "
                     "%ux%u array=%u pitch=%llu size=%llu flags=0x%x "
                     "alloc2 Flags=0x%x VidPnSourceId=%u\n", name,
                     alloc_fail_log, (unsigned long)hr, format, width, height,
                     array_size, (unsigned long long)layout->row_pitch,
                     (unsigned long long)layout->total_size,
                     (unsigned)priv2.Base.Flags, ai.Flags.Value,
                     ai.VidPnSourceId);
      }
      return FAILED(hr) ? hr : E_OUTOFMEMORY;
   }
   *out_hAllocation = ai.hAllocation;
   return S_OK;
}

static void
video_release_allocation(Device *pDevice, D3D10DDI_HRTRESOURCE hRTResource)
{
   D3DDDICB_DEALLOCATE2 d2;
   memset(&d2, 0, sizeof d2);
   d2.hResource = (HANDLE)hRTResource.handle;
   pDevice->KTCallbacks.pfnDeallocate2Cb(pDevice->hDevice, &d2);
}

/* 建资源或打开在挂槽之前失败时放掉已导入的平面别名，再按 VideoResourceSlot.h 的
 * UnwindReleaseOf 定分配由谁收回：建方的别名按 wddm_owned 导入，自有 BO 最后一次
 * 放时 kmod 按 hRTResource 发 Deallocate2 [参考:
 * src/panfrost/lib/kmod/pan_wddm_kmod.h 的自有 BO 释放说明]，所以只在一个都没
 * 导入成功时由这里显式释放，分配只销毁一次；owned 为 0（打开方）时都不释放。 */
static void
video_unwind_imports(Device *pDevice, D3D10DDI_HRTRESOURCE hRTResource, int owned,
                     struct pipe_resource **planes, int imported)
{
   for (int p = 0; p < imported; p++)
      pipe_resource_reference(&planes[p], NULL);
   if (d3d10umd_vidres::UnwindReleaseOf(owned != 0, (unsigned)imported) ==
       d3d10umd_vidres::UNWIND_FRONTEND_RELEASES)
      video_release_allocation(pDevice, hRTResource);
}

/* 挂槽之后的失败与销毁共用的收尾：放紧凑区与全宽取样别名、摘下平面别名、放槽
 * 持有的亮度别名引用、释放 transfers 与视频私有区。建方的分配随最后一个自有
 * 别名的放由 kmod 销毁，这里不再显式释放。keep_slot_resource 为真时槽的 resource
 * 留给通用路径放（DestroyResource 的通用路径随后放它）。 */
static void
video_plane_ref(struct pipe_resource **dst, struct pipe_resource *src);

static void
video_detach_all(Resource *pResource, bool keep_slot_resource)
{
   struct VideoResource *v = pResource->video;
   if (!v)
      return;
   pipe_resource_reference(&v->packed422, NULL);
   pipe_resource_reference(&v->compact[0], NULL);
   pipe_resource_reference(&v->compact[1], NULL);
   d3d10umd_vidres::SlotDetach(pResource, video_plane_ref);
   if (!keep_slot_resource) {
      pipe_resource_reference(&pResource->resource, NULL);
      free(pResource->transfers);
      pResource->transfers = NULL;
   }
   free(v);
}

/* 平面别名的引用增减，交给 VideoResourceSlot.h 的两个函数用。 */
static void
video_plane_ref(struct pipe_resource **dst, struct pipe_resource *src)
{
   pipe_resource_reference(dst, src);
}

/* 把视频私有区与刚导入的平面别名挂到槽上，并填槽的其余字段。建资源与打开
 * 共享资源共用这一处：槽是运行时交来的内存，内容未定，这里先整个清零（在
 * SlotAttach 里），销毁的通用路径读到的 so_target、views、tiled 等字段才是
 * 确定的空值。planes 的引用归 v->alias[] 所有，槽的 resource 另持一次亮度
 * 别名的引用，供通用路径取有效对象。hRTResource 只有建方给，打开方给 NULL。
 * shared 恒为真：两种来源的分配都要求 DestroyResource 返回前放完 BO 的引用，
 * 通用路径据此先 flush 引用它的批次。它不表示跨进程共享：CPU 访问前的屏障另按
 * hRTResource 与两组标志判（SharedSync.h 的 SharedSyncCrossProcess），本进程自建、
 * 不带共享与呈现位的视频格式资源（例如暂存资源）不做屏障。 */
static void
video_slot_fill(Resource *pResource, struct VideoResource *v,
                struct pipe_resource *const *planes, unsigned num_planes,
                UINT bind_flags, UINT misc_flags, void *hRTResource)
{
   d3d10umd_vidres::SlotAttach(pResource, v, planes, num_planes,
                               video_plane_ref);

   pResource->Format = (DXGI_FORMAT)v->dxgi_format;
   pResource->MipLevels = 1;
   pResource->BindFlags = bind_flags;
   pResource->MiscFlags = misc_flags;
   pResource->buffer = false;
   pResource->shared = true;
   pResource->hRTResource = hRTResource;
   pResource->hAllocation = v->hAllocation;
   pResource->NumSubResources = v->array_size;
   pResource->transfers = (struct pipe_transfer **)calloc(
      pResource->NumSubResources, sizeof *pResource->transfers);
}

void
VideoResourceCreate(D3D10DDI_HDEVICE hDevice,
                    const D3D11DDIARG_CREATERESOURCE *pCreateResource,
                    Resource *pResource,
                    D3D10DDI_HRTRESOURCE hRTResource)
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_screen *screen = pDevice->screen;
   struct pipe_context *pipe = pDevice->pipe;
   const UINT fmt = (unsigned)pCreateResource->Format;
   const int bind_decoder = !!(pCreateResource->BindFlags &
                               d3d10umd_policy::DDI_BIND_DECODER);
   /* 能被 CPU 映射的纹理按 Height 排，即使带 BIND_DECODER（vfmtDecoderLayout）。 */
   const int cpu_mappable = pCreateResource->MapFlags != 0 ||
                            pCreateResource->Usage == D3D10_DDI_USAGE_DYNAMIC ||
                            pCreateResource->Usage == D3D10_DDI_USAGE_STAGING;
   const int decoder = vfmtDecoderLayout(bind_decoder, cpu_mappable);

   const struct VfmtInfo *info = vfmtGetInfo(fmt);

   /* 解码缓冲（带 BIND_DECODER 的缓冲，"做法"第 6 条最后一点）：建成普通的
    * CPU 可读写缓冲，不导入平面别名；记 DecoderBufferType（11.1 及以上接口
    * 读这个字段）。 */
   if (pCreateResource->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
      struct pipe_resource templat;
      memset(&templat, 0, sizeof templat);
      templat.target = PIPE_BUFFER;
      templat.format = PIPE_FORMAT_R8_UINT;
      templat.width0 = pCreateResource->pMipInfoList[0].TexelWidth;
      templat.height0 = 1;
      templat.depth0 = 1;
      templat.array_size = 1;
      templat.last_level = 0;
      templat.nr_samples = 1;
      templat.bind = PIPE_BIND_SAMPLER_VIEW;
      templat.usage = PIPE_USAGE_DEFAULT;

      memset(pResource, 0, sizeof *pResource);
      pResource->Format = (DXGI_FORMAT)fmt;
      pResource->MipLevels = 1;
      pResource->BindFlags = pCreateResource->BindFlags;
      pResource->MiscFlags = pCreateResource->MiscFlags;
      pResource->buffer = true;
      pResource->resource = screen->resource_create(screen, &templat);
      if (!pResource->resource) {
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      pResource->NumSubResources = 1;
      pResource->transfers =
         (struct pipe_transfer **)calloc(1, sizeof *pResource->transfers);

      struct VideoResource *v = (struct VideoResource *)calloc(1, sizeof *v);
      if (!v) {
         pipe_resource_reference(&pResource->resource, NULL);
         free(pResource->transfers);
         pResource->transfers = NULL;
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      v->is_buffer = 1;
      v->dxgi_format = fmt;
      v->decoder_buffer_type = pCreateResource->DecoderBufferType;
      pResource->video = v;
      video_set_res_owner(pDevice, pResource->resource,
                          (uint64_t)(uintptr_t)pResource);
      return;
   }

   if (!info) {
      /* 只有四种视频格式与解码缓冲进本文件；其余（不该到这里）按不支持回错。 */
      static unsigned info_log = 0;
      if (d3d10umd_log_slot(&info_log)) {
         DebugPrintf("video: CreateResource #%u: reject object=video resource "
                     "field=Format value=%u bind=0x%x dim=%u (not a video "
                     "format)\n", info_log, fmt, pCreateResource->BindFlags,
                     (unsigned)pCreateResource->ResourceDimension);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   const uint32_t width = pCreateResource->pMipInfoList[0].TexelWidth;
   const uint32_t height = pCreateResource->pMipInfoList[0].TexelHeight;
   const uint32_t array_size = pCreateResource->ArraySize ? pCreateResource->ArraySize : 1;

   /* 拒绝带 BIND_DECODER 的 NV12 与 P010 以外的格式（判定在 vfmtCheckDecoder）、
    * 多重采样、立方体、三维、多 mip、按子采样不合格的奇数宽高（vfmtCheckSize：
    * 4:2:0 核宽高、4:2:2 核宽、4:4:4 不核），每处写对象、字段与取值。 */
   {
      const enum VfmtSizeVerdict size_verdict = vfmtCheckSize(info, width, height);
      const char *why = NULL;
      if (bind_decoder && vfmtCheckDecoder(fmt, width, height).reason == 1u)
         why = "BIND_DECODER only accepts NV12 or P010";
      else if (pCreateResource->SampleDesc.Count > 1)
         why = "multisampled";
      else if (pCreateResource->MipLevels > 1)
         why = "MipLevels > 1";
      else if (pCreateResource->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D)
         why = "not TEXTURE2D";
      else if (size_verdict == VFMT_SIZE_ODD_WIDTH)
         why = "odd Width for the chroma subsampling";
      else if (size_verdict == VFMT_SIZE_ODD_HEIGHT)
         why = "odd Height for the chroma subsampling";
      if (why) {
         static unsigned rej_log = 0;
         if (d3d10umd_log_slot(&rej_log)) {
            DebugPrintf("video: CreateResource #%u: reject fmt=%u %ux%u array=%u "
                        "mip=%u samples=%u dim=%u bind=0x%x: %s\n", rej_log, fmt,
                        width, height, array_size, pCreateResource->MipLevels,
                        pCreateResource->SampleDesc.Count,
                        (unsigned)pCreateResource->ResourceDimension,
                        pCreateResource->BindFlags, why);
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   /* 初始数据在建分配之前核对：每层的源指针不为空，SysMemPitch 放得下一行。
    * 拒绝发生在分配之前，没有要撤回的对象。 */
   const D3D10_DDIARG_SUBRESOURCE_UP *init = pCreateResource->pInitialDataUP;
   const int num_planes = (int)info->num_planes;
   for (uint32_t layer = 0; init && layer < array_size; layer++) {
      const char *field = NULL;
      unsigned long long value = 0;
      struct VfmtInitPlane ip;
      memset(&ip, 0, sizeof ip);
      if (!init[layer].pSysMem) {
         field = "pSysMem";
      } else {
         for (int p = 0; p < num_planes && !field; p++) {
            const enum VfmtInitVerdict verdict =
               vfmtInitialDataPlane(info, width, height,
                                    init[layer].SysMemPitch, p, &ip);
            if (verdict != VFMT_INIT_OK) {
               field = vfmtInitVerdictField(verdict);
               value = init[layer].SysMemPitch;
            }
         }
      }
      if (field) {
         static unsigned init_rej_log = 0;
         if (d3d10umd_log_slot(&init_rej_log)) {
            DebugPrintf("video: CreateResource #%u: reject object=video resource "
                        "initial data field=%s value=%llu layer=%u fmt=%u %ux%u "
                        "array=%u decoder=%d (a row needs %llu bytes)\n",
                        init_rej_log, field, value, layer, fmt, width, height,
                        array_size, decoder,
                        (unsigned long long)(width / info->planes[0].width_div) *
                           info->planes[0].bytes_per_pixel);
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   struct VfmtLayout layout;
   vfmtComputeLayout(info, width, height, array_size, decoder, &layout);

   /* 分配分类（UmdPolicy.h 的 VideoAllocPlanFor）：共享的显示候选且格式能扫描
    * （NV12、YUY2）按可显示建（0x21）、置 Primary 与源号；不共享且带非间接主
    * 表面描述按主表面建（F_SCANOUT）；其余私有标志 0、内核放段 1。显示候选而
    * 格式不能扫描（P010、AYUV）在描述上返回 NO_SCANOUT。视频表面只有线性一种
    * 建法，afbc 恒 0。 */
   d3d10umd_policy::SharedAllocInput alloc_in;
   alloc_in.has_primary_desc = pCreateResource->pPrimaryDesc != NULL;
   alloc_in.primary_flags = pCreateResource->pPrimaryDesc
                               ? pCreateResource->pPrimaryDesc->Flags : 0u;
   alloc_in.primary_source_id = pCreateResource->pPrimaryDesc
                                   ? pCreateResource->pPrimaryDesc->VidPnSourceId : 0u;
   alloc_in.misc_flags = pCreateResource->MiscFlags;
   alloc_in.format = fmt;
   alloc_in.afbc = false;
   d3d10umd_policy::SharedAllocPlan alloc_plan =
      d3d10umd_policy::VideoAllocPlanFor(alloc_in);

   /* 要 CPU 访问的资源不能按可显示建：0x21 档只放第 2 段、没有 CPU 映射，映射
    * 与读写都要 CPU 地址。改按普通共享建（私有标志 0、内核放段 1）；Primary 与
    * 源号照置——运行库对带可显示杂项位的资源仍置 SharedDisplayable，dxgkrnl 的
    * 合取检查要求分配带 Primary。 */
   if (alloc_plan.cls == d3d10umd_policy::SHARED_ALLOC_DISPLAYABLE && cpu_mappable) {
      static unsigned mappable_log = 0;
      if (d3d10umd_log_slot(&mappable_log)) {
         DebugPrintf("video: CreateResource #%u: displayable candidate built as plain "
                     "shared: object=video resource field=Usage/MapFlags value=%u/%u "
                     "fmt=%u %ux%u misc=0x%x (a cpu-accessible allocation needs "
                     "segment 1, class displayable -> plain)\n", mappable_log,
                     (unsigned)pCreateResource->Usage, pCreateResource->MapFlags,
                     fmt, width, height, pCreateResource->MiscFlags);
      }
      alloc_plan.cls = d3d10umd_policy::SHARED_ALLOC_PLAIN;
      alloc_plan.priv_flags = 0u;
   }

   if (alloc_plan.no_scanout)
      pCreateResource->pPrimaryDesc->DriverFlags |=
         d3d10umd_policy::DDI_PRIMARY_NO_SCANOUT;

   if (alloc_plan.source_id_replaced) {
      static unsigned bad_src_log = 0;
      if (d3d10umd_log_slot(&bad_src_log)) {
         DebugPrintf("video: CreateResource #%u: pPrimaryDesc VidPnSourceId=%u is not a "
                     "valid source id, allocation VidPnSourceId set to %u fmt=%u %ux%u "
                     "(dxgkrnl requires a Primary allocation's source id below the "
                     "device's VidPn source count)\n", bad_src_log,
                     pCreateResource->pPrimaryDesc->VidPnSourceId,
                     alloc_plan.vidpn_source_id, fmt, width, height);
      }
   }

   /* 分配私有标志带 F_NO_CPU_VISIBLE 或 F_SCANOUT 时分配没有 CPU 映射：平面别名
    * 与紧凑区按 UNMAPPABLE 导入，初始数据经暂存资源写入。 */
   const unsigned alloc_priv_flags = alloc_plan.priv_flags;

   /* 内核（surfdesc.h 的 RkgSurfYuvLayout）与打开共享资源的一侧都按 RKG_SURF_PRIV
    * 的 BIND_DECODER 位决定对齐高度。按 Height 排的纹理写进私有数据时去掉这一位，
    * 三方算出同一个色度偏移；运行时与本资源槽上的 BindFlags 保持应用给的原值。 */
   const UINT surf_bind_flags =
      decoder ? pCreateResource->BindFlags
              : (pCreateResource->BindFlags & ~d3d10umd_policy::DDI_BIND_DECODER);
   UINT hAllocation = 0;
   HRESULT hr = video_allocate(pDevice, info, &layout, "CreateResource",
                               width, height, array_size, surf_bind_flags,
                               pCreateResource->MiscFlags, fmt, hRTResource,
                               &alloc_plan, &hAllocation);
   if (FAILED(hr)) {
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   struct VideoResource *v = (struct VideoResource *)calloc(1, sizeof *v);
   if (!v) {
      video_release_allocation(pDevice, hRTResource);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   v->dxgi_format = fmt;
   v->info = *info;
   v->layout = layout;
   v->width = width;
   v->height = height;
   v->array_size = array_size;
   v->is_decoder = decoder;
   /* 解码表面映射到视频单元一侧的 32 位地址时按这个句柄找分配；打开共享资源的
    * 一侧同样记在这个字段。 */
   v->hAllocation = hAllocation;

   struct pipe_resource *planes[2] = { NULL, NULL };
   int imported = 0;
   for (int p = 0; p < num_planes; p++) {
      /* 别名按应用给的 Height 建：对齐高度只用于布局，不当作资源的高度。 */
      /* 分配大小是 video_allocate 请求的 RKG_ALLOC_PRIV2.Size（布局总大小）。 */
      planes[p] = video_import_plane(screen, info, &layout, p, width,
                                     height, array_size, layout.total_size,
                                     hAllocation, hRTResource, 1,
                                     alloc_priv_flags);
      if (!planes[p])
         break;
      imported++;
   }
   if (imported != num_planes) {
      static unsigned import_fail_log = 0;
      if (d3d10umd_log_slot(&import_fail_log)) {
         DebugPrintf("video: CreateResource #%u: plane import failed fmt=%u "
                     "%ux%u array=%u pitch=%llu size=%llu (imported %d/%d)\n",
                     import_fail_log, fmt, width, height, array_size,
                     (unsigned long long)layout.row_pitch,
                     (unsigned long long)layout.total_size, imported, num_planes);
      }
      video_unwind_imports(pDevice, hRTResource, 1, planes, imported);
      free(v);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (!video_import_compact(screen, v, layout.total_size, hRTResource, 1,
                             alloc_priv_flags)) {
      static unsigned compact_fail_log = 0;
      if (d3d10umd_log_slot(&compact_fail_log)) {
         DebugPrintf("video: CreateResource #%u: compact alias import failed "
                     "object=video resource field=compact fmt=%u %ux%u array=%u "
                     "pitch=%llu offset=%llu,%llu size=%llu\n", compact_fail_log,
                     fmt, width, height, array_size,
                     (unsigned long long)layout.compact_pitch,
                     (unsigned long long)layout.compact_offset[0],
                     (unsigned long long)layout.compact_offset[1],
                     (unsigned long long)layout.total_size);
      }
      video_unwind_imports(pDevice, hRTResource, 1, planes, num_planes);
      free(v);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   video_import_packed422(screen, v, layout.total_size, hRTResource, 1,
                          "CreateResource", alloc_priv_flags);

   video_slot_fill(pResource, v, planes, (unsigned)num_planes,
                   pCreateResource->BindFlags, pCreateResource->MiscFlags,
                   hRTResource.handle);

   VideoResourceSetOwner(pDevice, v, (uint64_t)(uintptr_t)pResource);

   /* 关键行写在初始数据之前：复制初始数据时进程异常退出，日志里仍有这一行的
    * 尺寸、句柄与调用方行距。分类与三项标志写在行尾：开发板判"这块视频表面进不进
    * 第 2 段"看这一行（class）与分配私有标志（priv）、分配上的 Primary 与描述
    * 上的 NO_SCANOUT。 */
   {
      static unsigned ok_log = 0;
      if (d3d10umd_log_slot(&ok_log)) {
         DebugPrintf("video: CreateResource #%u: fmt=%u %ux%u array=%u decoder=%d "
                     "pitch=%llu size=%llu hAllocation=0x%x init=%d src-pitch=%u "
                     "bind=0x%x misc=0x%x primary=%d class=%s priv=0x%x "
                     "noscanout=%d\n",
                     ok_log, fmt, width, height, array_size, decoder,
                     (unsigned long long)layout.row_pitch,
                     (unsigned long long)layout.total_size, hAllocation,
                     init ? 1 : 0, init ? init[0].SysMemPitch : 0u,
                     (unsigned)pCreateResource->BindFlags,
                     (unsigned)pCreateResource->MiscFlags,
                     alloc_plan.primary ? 1 : 0,
                     d3d10umd_policy::SharedAllocClassName(alloc_plan.cls),
                     (unsigned)alloc_plan.priv_flags,
                     alloc_plan.no_scanout ? 1 : 0);
      }
   }

   /* 初始数据按平面写入。子资源号 = 层号，平面不单独编号。源的平面起点、行数
    * 与每行字节数取 vfmtInitialDataPlane（按调用方的 SysMemPitch 与 Height）；
    * 目标按映射回的行距写。只写 Height 行：对齐出来的行在别名之外，调用方
    * 也没有给数据。分配按可显示或主表面建（没有 CPU 映射）时别名带 UNMAPPABLE，
    * texture_map 走 panfrost 的暂存资源，unmap 时拷回分配。 */
   for (uint32_t layer = 0; init && layer < array_size; layer++) {
      const D3D10_DDIARG_SUBRESOURCE_UP *up = &init[layer];
      for (int p = 0; p < num_planes; p++) {
         struct VfmtInitPlane ip;
         /* 入口处已对每层每平面核对过，这里不会被拒绝。 */
         (void)vfmtInitialDataPlane(info, width, height, up->SysMemPitch, p, &ip);

         struct pipe_box box;
         box.x = box.y = 0;
         box.z = (int)layer;
         box.width = (int)(width / info->planes[p].width_div);
         box.height = (int)ip.rows;
         box.depth = 1;
         struct pipe_transfer *transfer = NULL;
         void *map = pipe->texture_map(pipe, v->alias[p], 0,
                                       PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                       &box, &transfer);
         if (!map) {
            static unsigned map_fail_log = 0;
            if (d3d10umd_log_slot(&map_fail_log)) {
               DebugPrintf("video: CreateResource #%u: initial data map failed "
                           "object=video resource field=plane value=%d layer=%u "
                           "fmt=%u %ux%u array=%u hAllocation=0x%x\n",
                           map_fail_log, p, layer, fmt, width, height,
                           array_size, hAllocation);
            }
            /* 运行时在 CreateResource 失败后不调 DestroyResource：这里收掉已挂
             * 到槽上的一切，分配随最后一个自有别名的放销毁。 */
            video_detach_all(pResource, false);
            SetError(hDevice, E_OUTOFMEMORY);
            return;
         }
         const uint8_t *src = (const uint8_t *)up->pSysMem + ip.offset;
         for (uint32_t y = 0; y < ip.rows; y++) {
            memcpy((uint8_t *)map + (uint64_t)y * transfer->stride,
                   src + (uint64_t)y * up->SysMemPitch, (size_t)ip.row_bytes);
         }
         pipe_texture_unmap(pipe, transfer);
      }
   }
}

void
VideoResourceDestroy(Device *pDevice, struct pipe_context *pipe,
                     Resource *pResource)
{
   struct VideoResource *v = pResource->video;
   if (!v)
      return;

   if (v->is_buffer) {
      free(v);
      pResource->video = NULL;
      return;
   }

   /* 平面别名的引用在本函数末尾放掉；槽的 resource 持有的那一次亮度别名引用
    * 由通用路径随后放，那是最后一次。建方的整份分配随最后一个 owned BO 的
    * 最后一次放按 hRTResource 发 Deallocate2，打开方的只解除借用。 */

   /* ：表面号表可能在别的解码器里留着这一份表面的号。
    * 资源销毁后地址要解映射，先把指向这些层的项清掉并写原因（VideoSubmit.cpp
    * 实现；SurfaceClear 的调用点）。 */
   VideoSubmitSurfaceClear(pDevice->video, pResource, 0u, v->array_size,
                           "resource-destroyed");

   /* 表面的 32 位地址在放别名之前解映射——先 CPU 等最后一次写它的
    * 视频作业，再清地址段（"做法"第 5 条）。未映射时什么都不做。 */
   /* 视频处理硬件（RGA3）的作业也用这份映射：先 CPU 等它记下的栅栏，再解映射。 */
   VideoVpHwWaitUse(pDevice, &v->vp_hw, false, "resource-destroyed");

   VideoDecoderSurfaceUnmap(pDevice->video, v);

   /* 放别名之前写一行计数：亮度别名此时应为 2（别名与槽各一次），色度别名
    * 应为 1；批次已由通用路径 flush，不再持有引用。 */
   {
      static unsigned destroy_log = 0;
      if (d3d10umd_log_slot(&destroy_log)) {
         DebugPrintf("video: DestroyResource #%u: fmt=%u %ux%u array=%u "
                     "hAllocation=0x%x opened=%d luma-refs=%d chroma-refs=%d\n",
                     destroy_log, v->dxgi_format, v->width, v->height,
                     v->array_size, v->hAllocation,
                     pResource->hRTResource ? 0 : 1,
                     v->alias[0] ? (int)v->alias[0]->reference.count : 0,
                     v->alias[1] ? (int)v->alias[1]->reference.count : 0);
      }
   }

   /* 紧凑区与全宽取样别名不挂在槽上，先于平面别名放掉；槽的 resource 与
    * transfers 由通用路径随后放。 */
   VideoResourceSetOwner(pDevice, v, 0);
   video_detach_all(pResource, true);
}

/* 视频 → CPU：CPU 访问视频格式资源之前等最后一次写它的视频作业。
 * Resource::video 的 fence_value 由结束帧提交记，0 表示没有视频作业写过它，不必等。
 * 栅栏取写这份表面的那个单元的那一份（fence_unit：四种主要格式在 VDPU381，
 * JPEG 类格式在 RKJPEGD），等本单元已提交的最高值。
 * 等到作业完成或设备丢失（公共层 VideoCoreCpuWait，不设上限：到点照旧访问会读到
 * 解码之前的数据）；设备丢失交 CheckDeviceLost 上报。 */
static bool
video_sync_video_fence(Device *pDevice, const Resource *pRes, const char *where,
                       bool nowait)
{
   if (!pDevice || !pRes || !pRes->video || !pDevice->video)
      return true;

   const struct VideoResource *v = pRes->video;
   const uint64_t point = v->fence_value;
   if (point == 0u)
      return true;

   struct pan_kmod_dev *dev = NULL;
   struct vd_fence *fence = NULL;
   if (!VideoDecoderContextFence(pDevice->video, v->fence_unit, &dev, &fence) ||
       !dev || !fence)
      return true;

#ifdef D3D10UMD_HAVE_VCODEC
   const uint64_t current = pan_wddm_fence_read(fence);
   const d3d10umd_viddec::VideoSyncStep step =
      d3d10umd_viddec::VideoSyncBeforeCpu(point, current);
   if (step.deviceLost) {
      static unsigned lost_log = 0;
      if (d3d10umd_log_slot(&lost_log)) {
         DebugPrintf("video: CPU access sees device lost (object=video resource "
                     "field=fence value=%llu current=%llu where=%s)\n",
                     (unsigned long long)point,
                     (unsigned long long)current, where);
      }
      CheckDeviceLost(pDevice, "video CPU access", true);
      return true;
   }
   if (!step.wait)
      return true;
   /* DONOTWAIT 的映射不能阻塞：还有未满足的点时由调用方报"还在画"。 */
   if (nowait)
      return false;

   const uint64_t start = (uint64_t)os_time_get_nano();
   const int ret = VideoCoreCpuWait(dev, fence, point, NULL, "video CPU access");
   const double ms = (double)((uint64_t)os_time_get_nano() - start) / 1e6;

   static unsigned n, errors, log_n, fail_n;
   n++;
   if (ret != 0)
      errors++;
   if (d3d10umd_log_slot(&log_n) || (ret != 0 && ++fail_n <= 8)) {
      DebugPrintf("video: CPU wait (%s): hAllocation=0x%x fence=%llu "
                  "current=%llu ret=%d wait=%.3f ms | n=%u errors=%u\n", where,
                  v->hAllocation, (unsigned long long)point,
                  (unsigned long long)current, ret, ms, n, errors);
   }
   if (ret == -ENODEV)
      CheckDeviceLost(pDevice, "video CPU access", true);
   return true;
#else
   /* 纯软件档没有栅栏原语（pan_wddm_fence.c 只随有硬件的档编入），也不建视频设备：
    * fence_value 恒 0，走不到这里。没有要等的作业。 */
   (void)dev;
   (void)fence;
   (void)where;
   (void)nowait;
   return true;
#endif
}

/* ---- 视频处理硬件（RGA3）的表面与寿命 ---- */

/* 跟踪槽的等待：ctx 为空、栅栏为 0 或已到点时不等；nowait 且未到点返回 false。
 * 口径与 video_sync_video_fence 相同（无限等待，设备丢失上报一次后照旧访问）。 */
bool
VideoVpHwWaitUse(Device *pDevice, const struct VideoVpHwUse *use, bool nowait,
                 const char *where)
{
   if (!VideoVpHwWaitNeeded(use))
      return true;

#ifdef D3D10UMD_HAVE_VCODEC
   struct VideoNodeCtx *ctx = use->ctx;
   if (ctx->dev == NULL || ctx->fence.handle == 0)
      return true;

   const uint64_t point = use->fence;
   const uint64_t current = pan_wddm_fence_read(&ctx->fence);
   const d3d10umd_viddec::VideoSyncStep step =
      d3d10umd_viddec::VideoSyncBeforeCpu(point, current);
   if (step.deviceLost) {
      static unsigned lost_log = 0;
      if (d3d10umd_log_slot(&lost_log)) {
         DebugPrintf("video: RGA3 fence wait sees device lost (object=video "
                     "processing surface field=fence value=%llu current=%llu "
                     "where=%s)\n", (unsigned long long)point,
                     (unsigned long long)current, where);
      }
      CheckDeviceLost(pDevice, "video processing fence", true);
      return true;
   }
   if (!step.wait)
      return true;
   /* DONOTWAIT 的映射不能阻塞：还有未满足的点时由调用方报"还在画"。 */
   if (nowait)
      return false;

   const uint64_t start = (uint64_t)os_time_get_nano();
   const VideoCoreLostSink lost = VideoSubmitLostSink(pDevice);
   const int ret = VideoCoreCpuWait(ctx->dev, &ctx->fence, point, &lost,
                                    "video processing surface");
   const double ms = (double)((uint64_t)os_time_get_nano() - start) / 1e6;

   static unsigned n, log_n;
   n++;
   if (d3d10umd_log_slot(&log_n)) {
      DebugPrintf("video: RGA3 CPU wait (%s): fence=%llu current=%llu ret=%d "
                  "wait=%.3f ms | n=%u\n", where, (unsigned long long)point,
                  (unsigned long long)current, ret, ms, n);
   }
   if (ret == -ENODEV)
      CheckDeviceLost(pDevice, "video processing fence", true);
   return true;
#else
   /* 纯软件档没有栅栏原语，也没有视频处理硬件的作业：跟踪槽不会被填（写它的三个
    * 调用点都随 D3D10UMD_HAVE_VCODEC 不编），这里没有要等的。 */
   (void)pDevice;
   (void)nowait;
   (void)where;
   return true;
#endif
}

/* 普通纹理的跟踪槽收尾：先等跟踪的作业，再解映射它为这块纹理建的 32 位地址，
 * 最后释放结构。跟踪槽的上下文在拆设备之前一直有效（资源先于设备销毁是运行时
 * 的约定）。 */
void
VideoVpHwResourceDestroy(Device *pDevice, Resource *pRes)
{
   struct VideoVpHwUse *use = pRes ? pRes->vp_hw : NULL;
   if (use == NULL)
      return;

   if (VideoVpHwWaitNeeded(use))
      VideoVpHwWaitUse(pDevice, use, false, "resource-destroyed");
#ifdef D3D10UMD_HAVE_VCODEC
   if (use->va != 0 && use->ctx != NULL && use->ctx->dev != NULL)
      pan_wddm_kmod_video_unmap(use->ctx->dev, use->va, use->va_size, 0);
#endif

   free(use);
   pRes->vp_hw = NULL;
}

/* 表面描述失败：why 写原因、valid 清 0，每种原因第一次写一行（对象、字段与
 * 取值）。 */
static int
vp_hw_surface_refuse(struct VideoCoreVpHwSurface *out, uint32_t why,
                     Resource *pRes, uint32_t layer, uint32_t level)
{
   static unsigned why_log[VIDEO_VP_HW_SURF_LEVEL + 1];

   out->valid = false;
   out->why = why;
   if (why <= (uint32_t)VIDEO_VP_HW_SURF_LEVEL && d3d10umd_log_slot(&why_log[why])) {
      DebugPrintf("video: rga3 surface refused (object=surface field=reason "
                  "value=%s fmt=%u layer=%u level=%u)\n",
                  VideoCoreVpHwWhyText(why),
                  pRes ? (unsigned)pRes->Format : 0u, (unsigned)layer,
                  (unsigned)level);
   }
   return -1;
}

/* 一块表面的表面描述：视频格式资源用整份分配的一次映射（与解码同一份），普通
 * 纹理用 panfrost 的布局并按 make_linear 转线性。失败时 valid 为 0、why 写原因
 * 并写一行（每种原因第一次）。 */
int
VideoVpHwSurfaceOfResource(struct VideoDevice *vid, Resource *pRes,
                           uint32_t layer, uint32_t level, bool make_linear,
                           struct VideoCoreVpHwSurface *out)
{
   if (out == NULL)
      return -1;
   memset(out, 0, sizeof *out);

   if (pRes == NULL || pRes->resource == NULL)
      return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_ALLOC, pRes, layer,
                                  level);

   struct VideoResource *v = pRes->video;
   const uint32_t layers = (v != NULL && !v->is_buffer) ? v->array_size
                                                        : pRes->resource->array_size;
   if (level != 0 || layer >= layers)
      return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_LEVEL, pRes, layer,
                                  level);

   if (v != NULL && !v->is_buffer) {
      if (v->hAllocation == 0 || v->layout.total_size == 0)
         return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_ALLOC, pRes,
                                     layer, level);
      if (VideoResourceEnsureVa(vid, v) != 0)
         return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_MAP, pRes, layer,
                                     level);
      if (!VideoVpHwSurfaceFromLayout(&v->layout, v->map_va, layer, out))
         return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_MAP, pRes, layer,
                                     level);
      out->res = v;
      out->use = &v->vp_hw;

      static unsigned ok_log;
      if (d3d10umd_log_slot(&ok_log)) {
         DebugPrintf("video: rga3 surface fmt=%u layer=%u va=0x%X,0x%X "
                     "pitch=%u aligned-height=%u\n", v->dxgi_format,
                     (unsigned)layer, out->va_y, out->va_c, out->stride,
                     out->aligned_height);
      }
      return 0;
   }

   /* 普通纹理：panfrost 的布局，输出侧按需转成线性（分配换了要重新映射）。 */
   struct pipe_context *pctx = vid ? vid->pipe : NULL;
   if (pctx == NULL)
      return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_MAP, pRes, layer,
                                  level);

#ifdef D3D10UMD_HAVE_VCODEC
   struct vd_raster raster;
   if (panfrost_wddm_video_resource_raster(pctx, pRes->resource, make_linear,
                                           &raster) != 0) {
      const uint32_t why = raster.linear ? VIDEO_VP_HW_SURF_NO_ALLOC
                                         : VIDEO_VP_HW_SURF_NOT_LINEAR;
      out->linear = raster.linear;
      return vp_hw_surface_refuse(out, why, pRes, layer, level);
   }

   struct VideoVpHwUse *use = pRes->vp_hw;
   if (use == NULL) {
      use = (struct VideoVpHwUse *)calloc(1, sizeof *use);
      if (use == NULL)
         return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_MAP, pRes, layer,
                                     level);
      pRes->vp_hw = use;
   }

   /* 分配换了（转过线性会换 BO）：先等旧作业、解映射旧的，再映射新的。 */
   if (use->va != 0 && use->alloc != raster.alloc_handle) {
      VideoVpHwWaitUse(vid->device, use, false, "surface-remap");
      if (use->ctx != NULL && use->ctx->dev != NULL)
         pan_wddm_kmod_video_unmap(use->ctx->dev, use->va, use->va_size, 0);
      use->va = 0;
      use->va_size = 0;
      use->alloc = 0;
   }

   if (use->va == 0) {
      struct VideoNodeCtx *ctx = VideoVpHwMapCtx(vid);
      const uint64_t bytes = vfmtAlignUp(raster.alloc_size, 4096);
      uint64_t va = 0;

      if (ctx == NULL || bytes == 0 ||
          VideoCoreMap32(ctx->dev, &ctx->cmdbuf, raster.alloc_handle, bytes,
                         &va) != 0)
         return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_MAP, pRes, layer,
                                     level);
      use->ctx = ctx;
      use->va = va;
      use->va_size = bytes;
      use->alloc = raster.alloc_handle;
   }

   if (!VideoVpHwSurfaceFromRaster(use->va, layer, raster.offset,
                                   raster.layer_stride, raster.row_stride,
                                   pRes->resource->height0, out))
      return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_MAP, pRes, layer,
                                  level);
   out->res = NULL;
   out->use = use;

   static unsigned raster_log;
   if (d3d10umd_log_slot(&raster_log)) {
      DebugPrintf("video: rga3 raster surface format=%u layer=%u va=0x%X "
                  "pitch=%u height=%u converted=%d\n", (unsigned)pRes->Format,
                  (unsigned)layer, out->va_y, out->stride, out->aligned_height,
                  raster.converted ? 1 : 0);
   }
   return 0;
#else
   /* 纯软件构建里 panfrost 的布局入口没有编入：普通纹理不交视频处理硬件。 */
   return vp_hw_surface_refuse(out, VIDEO_VP_HW_SURF_NO_MAP, pRes, layer, level);
#endif
}

/* 视频格式资源的整份分配在视频单元一侧的 32 位映射：已映射时直接沿用；否则
 * 按下表选分页队列（有解码主上下文用它，没有用 RGA3 上下文），映射整份分配。 */
int
VideoResourceEnsureVa(struct VideoDevice *vid, struct VideoResource *v)
{
   if (v == NULL || v->is_buffer)
      return -1;
   if (v->map_va != 0)
      return 0;
#ifdef D3D10UMD_HAVE_VCODEC
   if (v->hAllocation == 0 || v->layout.total_size == 0) {
      static unsigned noalloc_log = 0;
      if (d3d10umd_log_slot(&noalloc_log)) {
         DebugPrintf("video: rga3 surface map failed (object=video surface "
                     "field=hAllocation value=0x%x size=%llu fmt=%u %ux%u)\n",
                     v->hAllocation, (unsigned long long)v->layout.total_size,
                     v->dxgi_format, v->width, v->height);
      }
      return -1;
   }

   struct VideoNodeCtx *ctx = VideoVpHwMapCtx(vid);
   if (ctx == NULL) {
      static unsigned noctx_log = 0;
      if (d3d10umd_log_slot(&noctx_log)) {
         DebugPrintf("video: rga3 surface map failed (object=video surface "
                     "field=video context value=NULL fmt=%u %ux%u)\n",
                     v->dxgi_format, v->width, v->height);
      }
      return -1;
   }

   const uint64_t bytes = vfmtAlignUp(v->layout.total_size, 4096);
   uint64_t va = 0;
   if (VideoCoreMap32(ctx->dev, &ctx->cmdbuf, v->hAllocation, bytes, &va) != 0) {
      static unsigned map_log = 0;
      if (d3d10umd_log_slot(&map_log)) {
         DebugPrintf("video: rga3 surface map failed (object=video surface "
                     "field=alloc value=0x%x bytes=%llu fmt=%u %ux%u array=%u)\n",
                     v->hAllocation, (unsigned long long)bytes, v->dxgi_format,
                     v->width, v->height, v->array_size);
      }
      return -1;
   }
   v->map_va = va;
   v->map_size = bytes;

   static unsigned ok_log = 0;
   if (d3d10umd_log_slot(&ok_log)) {
      DebugPrintf("video: rga3 surface mapped fmt=%u %ux%u array=%u alloc=0x%x "
                  "va=0x%llX bytes=%llu\n", v->dxgi_format, v->width, v->height,
                  v->array_size, v->hAllocation, (unsigned long long)va,
                  (unsigned long long)bytes);
   }
   return 0;
#else
   /* 纯软件档没有视频单元一侧的 32 位映射入口（VideoCoreMap32 随视频核心不编），
    * 整份分配映射不出来；调用方按"取不到地址"处理。 */
   (void)vid;
   return -1;
#endif
}

/* 本设备的路径能不能交 RGA3（三项：开关、节点映射、没有停用）。 */
bool
VideoCoreVpHwReady(const struct VideoDevice *vid)
{
   if (vid == NULL || vid->vp_hw_disabled)
      return false;
   if (!d3d10umd_vidcaps::VpHwAllowed(vid->vp_hw_kind, vid->vp_hw_value))
      return false;

   const Adapter *adapter = vid->adapter;
   if (adapter == NULL || !adapter->video_nodes_read)
      return false;
   return adapter->video_node_ordinal[d3d10umd_vidcaps::VIDEO_UNIT_RGA3 - 1] != 0;
}

/* CPU 访问视频格式资源之前的等待：先等最后一次写它的视频作业，再等最后一次
 * 写它的 10 位输出转换（P010 解码纹理的两个 P010 平面最后由 3D 上下文写，
 * VideoB10SyncBeforeCpu，口径同上）。视频处理硬件的作业也要等（视频格式资源记
 * 在 video 的同名字段，普通纹理记在 Resource::vp_hw）。nowait 时任一项没满足即
 * 返回 false。 */
extern "C" bool
VideoSyncBeforeCpuAccess(Device *pDevice, const Resource *pRes, const char *where,
                         bool nowait)
{
   if (pRes->vp_hw != NULL &&
       !VideoVpHwWaitUse(pDevice, pRes->vp_hw, nowait, where))
      return false;
   if (pRes->video != NULL &&
       !VideoVpHwWaitUse(pDevice, &pRes->video->vp_hw, nowait, where))
      return false;
   if (!video_sync_video_fence(pDevice, pRes, where, nowait))
      return false;
   return VideoB10SyncBeforeCpu(pDevice, pRes, where, nowait);
}

void
VideoResourceOpenShared(D3D10DDI_HDEVICE hDevice,
                        const D3D10DDIARG_OPENRESOURCE *pOpenResource,
                        Resource *pResource)
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_screen *screen = pDevice->screen;
   const RKG_SURF_PRIV *surf =
      (const RKG_SURF_PRIV *)pOpenResource->pPrivateDriverData;
   const D3DDDI_OPENALLOCATIONINFO2 *oai = &pOpenResource->pOpenAllocationInfo2[0];
   const d3d10umd_openpriv::OpenedAllocPriv2 opened =
      d3d10umd_openpriv::OpenedAllocPriv2Of(oai->pPrivateDriverData,
                                            oai->PrivateDriverDataSize);
   const bool has_priv2 = opened.priv2 != NULL;
   const uint64_t alloc_size = has_priv2 ? opened.priv2->Size : 0;
   /* 创建方写下的分配私有标志：带 F_NO_CPU_VISIBLE 或 F_SCANOUT 时这块分配没有
    * CPU 映射，平面别名按 UNMAPPABLE 导入（映射经暂存资源）。 */
   const unsigned alloc_priv_flags = has_priv2 ? opened.priv2->Base.Flags : 0u;
   const UINT fmt = surf->Format;
   const int decoder = !!(surf->BindFlags & d3d10umd_policy::DDI_BIND_DECODER);

   const struct VfmtInfo *info = vfmtGetInfo(fmt);
   if (!info) {
      static unsigned info_log = 0;
      if (d3d10umd_log_slot(&info_log)) {
         DebugPrintf("video: OpenResource #%u: refuse object=shared video "
                     "resource field=RKG_SURF_PRIV.Format value=%u bind=0x%x "
                     "(not a video format)\n", info_log, fmt, surf->BindFlags);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   const uint32_t array_size = surf->ArraySize ? surf->ArraySize : 1;
   struct VfmtLayout layout;
   vfmtComputeLayout(info, surf->Width, surf->Height, array_size, decoder, &layout);

   /* 行距取创建方写进 RKG_SURF_PRIV 的值：两平面格式的色度起点 = 行距 × 对齐高度，
    * 用自己重算的行距打开别人按另一行距建的表面，色度平面会落在别处（亮度正常、
    * 颜色错乱）。本驱动建的视频资源写的就是 vfmtComputeLayout 的行距，布局不变；
    * 行距不同时按创建方的重排并写一行，行距不合格时拒绝打开。 */
   const uint64_t own_pitch = layout.row_pitch;
   if (!vfmtLayoutWithPitch(info, surf->Width, array_size, surf->Pitch, &layout)) {
      static unsigned pitch_rej_log = 0;
      if (d3d10umd_log_slot(&pitch_rej_log)) {
         DebugPrintf("video: OpenResource #%u: refuse object=shared video resource "
                     "field=RKG_SURF_PRIV.Pitch value=%u (below a row of plane 0 or "
                     "not a multiple of 16) fmt=%u %ux%u array=%u\n", pitch_rej_log,
                     surf->Pitch, fmt, surf->Width, surf->Height, array_size);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (layout.row_pitch != own_pitch) {
      static unsigned pitch_log = 0;
      if (d3d10umd_log_slot(&pitch_log)) {
         DebugPrintf("video: OpenResource #%u: creator pitch %u differs from this "
                     "driver's %llu; planes laid out with the creator pitch (chroma "
                     "at %llu) fmt=%u %ux%u array=%u\n", pitch_log, surf->Pitch,
                     (unsigned long long)own_pitch,
                     (unsigned long long)layout.plane_offset[1], fmt, surf->Width,
                     surf->Height, array_size);
      }
   }

   /* 分配大小取创建方写进 RKG_ALLOC_PRIV2 的 Size：缺它时拒绝，布局总大小超过它
    * 时拒绝（vfmtCheckOpenAllocSize）；平面别名按它交给 panfrost 核越界。 */
   const enum VfmtOpenSizeVerdict size_verdict =
      vfmtCheckOpenAllocSize(has_priv2, alloc_size, layout.total_size);
   if (size_verdict != VFMT_OPEN_SIZE_OK) {
      static unsigned size_rej_log = 0;
      if (d3d10umd_log_slot(&size_rej_log)) {
         if (size_verdict == VFMT_OPEN_SIZE_NO_PRIV2) {
            DebugPrintf("video: OpenResource #%u: refuse object=shared video "
                        "resource field=pOpenAllocationInfo2[0].pPrivateDriverData "
                        "value=%u bytes magic=0x%08x version=%u (not an "
                        "RKG_ALLOC_PRIV2; the allocation size is unknown) fmt=%u "
                        "%ux%u array=%u layout-total=%llu\n", size_rej_log,
                        oai->PrivateDriverDataSize, opened.magic,
                        opened.version, fmt, surf->Width, surf->Height, array_size,
                        (unsigned long long)layout.total_size);
         } else {
            DebugPrintf("video: OpenResource #%u: refuse object=shared video "
                        "resource field=RKG_ALLOC_PRIV2.Size value=%llu (below the "
                        "layout total %llu) fmt=%u %ux%u array=%u\n", size_rej_log,
                        (unsigned long long)alloc_size,
                        (unsigned long long)layout.total_size, fmt, surf->Width,
                        surf->Height, array_size);
         }
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   struct VideoResource *v = (struct VideoResource *)calloc(1, sizeof *v);
   if (!v) {
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   v->dxgi_format = fmt;
   v->info = *info;
   v->layout = layout;
   v->width = surf->Width;
   v->height = surf->Height;
   v->array_size = array_size;
   v->is_decoder = decoder;
   v->hAllocation = oai->hAllocation;

   D3D10DDI_HRTRESOURCE hrt;
   hrt.handle = NULL;   /* 借来：不记 hRTResource（owner 与 Deallocate 走通用路径） */

   const int num_planes = (int)info->num_planes;
   struct pipe_resource *planes[2] = { NULL, NULL };
   int imported = 0;
   for (int p = 0; p < num_planes; p++) {
      /* 别名按建方写进私有数据的 Height 建，与建方的别名同高；对齐高度由同一
       * 份私有数据重算的布局给出，不从分配大小反推。 */
      planes[p] = video_import_plane(screen, info, &layout, p, surf->Width,
                                     surf->Height, array_size, alloc_size,
                                     oai->hAllocation, hrt, 0,
                                     alloc_priv_flags);
      if (!planes[p])
         break;
      imported++;
   }
   if (imported != num_planes) {
      static unsigned import_fail_log = 0;
      if (d3d10umd_log_slot(&import_fail_log)) {
         DebugPrintf("video: OpenResource #%u: plane import failed fmt=%u "
                     "%ux%u array=%u pitch=%llu size=%llu hAllocation=0x%x "
                     "(imported %d/%d)\n", import_fail_log, fmt, surf->Width,
                     surf->Height, array_size,
                     (unsigned long long)layout.row_pitch,
                     (unsigned long long)layout.total_size, oai->hAllocation,
                     imported, num_planes);
      }
      video_unwind_imports(pDevice, hrt, 0, planes, imported);
      free(v);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (!video_import_compact(screen, v, alloc_size, hrt, 0, alloc_priv_flags)) {
      static unsigned compact_fail_log = 0;
      if (d3d10umd_log_slot(&compact_fail_log)) {
         DebugPrintf("video: OpenResource #%u: compact alias import failed "
                     "object=video resource field=compact fmt=%u %ux%u array=%u "
                     "pitch=%llu hAllocation=0x%x\n", compact_fail_log, fmt,
                     surf->Width, surf->Height, array_size,
                     (unsigned long long)layout.compact_pitch, oai->hAllocation);
      }
      video_unwind_imports(pDevice, hrt, 0, planes, num_planes);
      free(v);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   video_import_packed422(screen, v, alloc_size, hrt, 0, "OpenResource",
                          alloc_priv_flags);

   video_slot_fill(pResource, v, planes, (unsigned)num_planes, surf->BindFlags,
                   surf->MiscFlags, NULL);

   VideoResourceSetOwner(pDevice, v, (uint64_t)(uintptr_t)pResource);

   static unsigned ok_log = 0;
   if (d3d10umd_log_slot(&ok_log)) {
      DebugPrintf("video: OpenResource #%u: opened fmt=%u %ux%u array=%u "
                  "pitch=%llu size=%llu hAllocation=0x%x\n", ok_log, fmt,
                  surf->Width, surf->Height, array_size,
                  (unsigned long long)layout.row_pitch,
                  (unsigned long long)layout.total_size, oai->hAllocation);
   }
}
/* ============================================================================
 * 视频格式资源上的平面视图（VID-D11V-FMT）。
 *   SRV / RTV / UAV 按视图格式从 VideoFormat.h 的视图兼容表选亮度或色度
 *   别名，建成该别名上的普通视图；二维数组视图的层范围由三入口沿用现有
 *   字段照给，这里只负责"把视图建在哪一个平面别名上、要不要拒绝"。
 *   格式不在表里、维度不是 TEXTURE2D、该视图类型在表里对应位为 0、或
 *   YUY2 的 R8G8_B8G8_UNORM 视图而 panfrost 屏不支持该格式时，写原因拒绝，
 *   由调用点按其现有回错口径报错（验收要点 5：布局与判定只从 VideoFormat.h
 *   一处取；。
 *
 *   入口在 Shader.cpp（SRV）、OutputMerger.cpp（RTV）、Uav.cpp（UAV）与
 *   DeviceFuncsWddm.cpp（WDDM 2.0 三个建视图入口）各加一处分流；这些入口的
 *   非视频资源路径逐位不变（分流只认 Resource::video 非空，写法先例 ）。
 *   Video.h 不在  的文件归属里，故声明放各消费文件的 extern "C" 块，不改头。
 * ========================================================================== */

/* 是否视频格式资源（非解码缓冲）：供建视图入口判断走不走视频分流。
 * 解码缓冲（is_buffer）建成普通 CPU 可读写缓冲，走通用路径，不当视频资源对待。 */
extern "C" int
VideoResourceIsVideo(D3D10DDI_HRESOURCE hDrvResource)
{
   Resource *pRes = CastResource(hDrvResource);
   return (pRes && pRes->video && !pRes->video->is_buffer) ? 1 : 0;
}

/* 平面视图分流。view_kind：0=SRV、1=RTV、2=UAV。
 * 返回 0：不是视频格式资源，通用路径不动；
 * 返回 1：是视频资源且视图成立，*out_alias 给出目标平面别名（调用点把视图建在
 *         它上，视图格式仍由调用点按视图格式解析）；
 * 返回 2：是视频资源但视图不成立（内部已写原因），调用点按现有口径回错。 */
extern "C" int
VideoViewResolve(D3D10DDI_HDEVICE hDevice,
                 D3D10DDI_HRESOURCE hDrvResource,
                 unsigned view_dxgi_format,
                 unsigned resource_dimension,
                 int view_kind,
                 struct pipe_resource **out_alias)
{
   if (out_alias)
      *out_alias = NULL;

   Device *pDevice = CastDevice(hDevice);
   Resource *pRes = CastResource(hDrvResource);
   if (!pRes || !pRes->video || pRes->video->is_buffer)
      return 0;   /* 非视频资源（或解码缓冲）：通用路径逐位不变 */

   struct VideoResource *v = pRes->video;

   /* 视频资源的视图维度只能是 TEXTURE2D（数组用 ArraySize 表达，"做法"第 6 条
    * 建资源时已把非 TEXTURE2D 拒掉，这里再核一次视图侧送来的维度）。 */
   if (resource_dimension != D3D10DDIRESOURCE_TEXTURE2D) {
      static unsigned dim_log = 0;
      if (d3d10umd_log_slot(&dim_log)) {
         DebugPrintf("video: View #%u: reject res=%u view=%u dim=%u kind=%d: "
                     "video view dimension must be TEXTURE2D\n", dim_log,
                     v->dxgi_format, view_dxgi_format, resource_dimension,
                     view_kind);
      }
      return 2;
   }

   const struct VfmtViewEntry *e =
      vfmtFindView(v->dxgi_format, view_dxgi_format);
   if (!e) {
      static unsigned fmt_log = 0;
      if (d3d10umd_log_slot(&fmt_log)) {
         DebugPrintf("video: View #%u: reject res=%u view=%u kind=%d: view "
                     "format not in compatibility table\n", fmt_log,
                     v->dxgi_format, view_dxgi_format, view_kind);
      }
      return 2;
   }

   const int allowed =
      (view_kind == 0) ? e->srv : (view_kind == 1) ? e->rtv : e->uav;
   if (!allowed) {
      static unsigned kind_log = 0;
      if (d3d10umd_log_slot(&kind_log)) {
         DebugPrintf("video: View #%u: reject res=%u view=%u kind=%d: view "
                     "kind not allowed for this plane format\n", kind_log,
                     v->dxgi_format, view_dxgi_format, view_kind);
      }
      return 2;
   }

   /* YUY2 的 R8G8_B8G8_UNORM 视图：只在屏支持该格式时建（运行时判，不硬编码），
    * 不支持时写原因拒绝。此视图按表只可能是 SRV，绑采样视图查询。 */
   if (view_dxgi_format == (unsigned)DXGIF_R8G8_B8G8_UNORM && pDevice->screen) {
      struct pipe_resource *a0 = v->alias[e->plane_index];
      enum pipe_texture_target tgt = a0 ? a0->target : PIPE_TEXTURE_2D;
      unsigned samples = a0 ? a0->nr_samples : 1;
      unsigned storage = a0 ? a0->nr_storage_samples : 1;
      if (!pDevice->screen->is_format_supported(pDevice->screen,
             PIPE_FORMAT_R8G8_B8G8_UNORM, tgt, samples, storage,
             PIPE_BIND_SAMPLER_VIEW)) {
         static unsigned yuy2_log = 0;
         if (d3d10umd_log_slot(&yuy2_log)) {
            DebugPrintf("video: View #%u: reject YUY2 R8G8_B8G8_UNORM: screen "
                        "does not support the format\n", yuy2_log);
         }
         return 2;
      }
   }

   /* R8G8_B8G8_UNORM 视图的宽是像素宽（D3D11.3 §5.3.11 的视频视图表：比
    * R8G8B8A8 视图宽一倍），建在全宽取样别名上；半宽的平面别名上建这种视图只
    * 看得到半幅。 */
   struct pipe_resource *alias =
      view_dxgi_format == (unsigned)DXGIF_R8G8_B8G8_UNORM
         ? v->packed422 : v->alias[e->plane_index];
   if (!alias) {
      static unsigned alias_log = 0;
      if (d3d10umd_log_slot(&alias_log)) {
         DebugPrintf("video: View #%u: reject res=%u view=%u plane=%u: plane "
                     "alias missing\n", alias_log, v->dxgi_format,
                     view_dxgi_format, e->plane_index);
      }
      return 2;
   }

   if (out_alias)
      *out_alias = alias;
   return 1;
}

/* ============================================================================
 * 视频格式资源的映射口径与拷贝 / 系统内存上传（VID-D11V-FMT，
 * 改到 D3D-RES-FMT、D3D-RES-UPLD）。
 *   做法第 7 条：NV12 / P010 暂存资源的映射 pData 指层起点、RowPitch = 行距、
 *   UV 在 pData + RowPitch × Height、DepthPitch = 层大小；初始数据与
 *   UpdateSubresourceUP 的源同样排法；子资源号 = 层号、平面不单独编号；拷贝框
 *   按平面拆（4:2:0 的 x/y/宽/高、4:2:2 的 x/宽须为偶数，色度框减半；越界拒）。
 *   验收要点 5：行距 / 层大小 / 平面偏移 / 减半后的框全部从 VideoFormat.h 取
 *   （vfmtGetMapInfo、vfmtSplitCopyBox），本文件不另算。
 *
 *   Video.h 不在  的文件归属里，故下列函数是 extern "C" 定义、在消费方
 *   Resource.cpp 里 extern 声明（同 VideoViewResolve 的先例）。Resource.cpp 的
 *   非视频路径逐位不变：分流只认 Resource::video 非空且非解码缓冲。
 *   CPU 访问前的视频→CPU 等待属 （做法 8），本文件只做拆分本身。
 * ========================================================================== */

/* 映射口径：ResourceMap 通用路已把 pData 指向亮度别名（resource = alias[0]，
 * plane_offset[0] = 0）在该子资源（层）的起点——同一份分配整块 BO 的持久映射，
 * UV 就在 pData + RowPitch × Height 处、可读可写、随同一次 unmap 冲刷。这里只
 * 按 VideoFormat.h 的布局覆写返回给运行时的 RowPitch / DepthPitch（做法 7：
 * RowPitch = 行距、DepthPitch = 层大小；多元素时 DepthPitch = 层距，单元素层距
 * 写 0 时以层大小作为最后的处理，避免运行时拿不到层步长）。 */
extern "C" void
VideoResourceMapFillRowDepth(const Resource *pResource, UINT SubResource,
                             D3D10DDI_MAPPED_SUBRESOURCE *pMapped)
{
   const struct VideoResource *v = pResource->video;
   struct VfmtMapInfo mi;
   vfmtGetMapInfo(&v->info, &v->layout, SubResource, &mi);
   pMapped->RowPitch = (UINT)mi.row_pitch;
   pMapped->DepthPitch = (UINT)(mi.depth_pitch ? mi.depth_pitch : v->layout.slice_size);
}

/* 整份拷贝（做法 7：按平面拆开）。两份资源同格式（运行时保证 CopyResource 同
 * 格式），逐层逐平面在对应的别名间直接拷（平面 pipe 格式两边相同，资源兼容），
 * 盒取别名的尺寸，即资源的逻辑宽高；对齐出来的行没有内容，不拷。两边的布局
 * 可以不同（带 BIND_DECODER 的一边色度偏移按对齐高度），各自的别名已带偏移。 */
extern "C" void
VideoResourceCopy(D3D10DDI_HDEVICE hDevice,
                  D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc)
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   Resource *dst = CastResource(hDst);
   Resource *src = CastResource(hSrc);
   struct VideoResource *dv = dst->video;
   struct VideoResource *sv = src->video;

   const uint32_t num_planes = dv->info.num_planes;

   for (uint32_t layer = 0; layer < dv->array_size; layer++) {
      for (uint32_t p = 0; p < num_planes; p++) {
         struct pipe_box box;
         memset(&box, 0, sizeof box);
         box.x = 0;
         box.y = 0;
         box.z = (int)layer;
         box.width  = (int)dv->alias[p]->width0;
         box.height = (int)dv->alias[p]->height0;
         box.depth  = 1;
         pipe->resource_copy_region(pipe,
                                    dv->alias[p], 0, 0, 0, (int)layer,
                                    sv->alias[p], 0, &box);
      }
   }
}

/* 区域拷贝（含 11.1 的版本转调到这里）。源框经 vfmtSplitCopyBox 按平面拆：不满足
 * 偶数约束或越界（框越过平面）时写原因、跳过（void 入口，按现有不报错口径）。
 * 平面 pipe 格式两边相同（同视频格式），直接 resource_copy_region。 */
extern "C" void
VideoResourceCopyRegion(D3D10DDI_HDEVICE hDevice,
                        D3D10DDI_HRESOURCE hDst, UINT DstSubResource,
                        UINT DstX, UINT DstY, UINT DstZ,
                        D3D10DDI_HRESOURCE hSrc, UINT SrcSubResource,
                        const D3D10_DDI_BOX *pSrcBox)
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   Resource *dst = CastResource(hDst);
   Resource *src = CastResource(hSrc);
   struct VideoResource *dv = dst->video;
   struct VideoResource *sv = src->video;

   /* 视频区域拷贝只认两边同格式（跨格式 / 视频与非视频由通用路处理，这里不接手）。 */
   if (dv->dxgi_format != sv->dxgi_format) {
      static unsigned fmt_log = 0;
      if (d3d10umd_log_slot(&fmt_log)) {
         DebugPrintf("video: CopyRegion #%u: reject dst_fmt=%u src_fmt=%u: video "
                     "region copy needs matching formats\n", fmt_log,
                     dv->dxgi_format, sv->dxgi_format);
      }
      return;
   }

   struct VfmtCopyBox src0;
   if (pSrcBox) {
      src0.x = pSrcBox->left;
      src0.y = pSrcBox->top;
      src0.w = pSrcBox->right  - pSrcBox->left;
      src0.h = pSrcBox->bottom - pSrcBox->top;
   } else {
      src0.x = 0;
      src0.y = 0;
      src0.w = sv->width;
      src0.h = sv->height;
   }

   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;
   const uint32_t num_planes =
      vfmtSplitCopyBox(&sv->info, &src0, sv->width, sv->height, planes, &rej);
   if (rej.rejected) {
      static const char *field[] = { "x", "y", "width", "height" };
      static unsigned rej_log = 0;
      if (d3d10umd_log_slot(&rej_log)) {
         DebugPrintf("video: CopyRegion #%u: reject fmt=%u box=(%u,%u,%u,%u) "
                     "res=%ux%u: odd or out-of-plane %s\n", rej_log,
                     sv->dxgi_format, src0.x, src0.y, src0.w, src0.h,
                     sv->width, sv->height, field[rej.bad_field & 3]);
      }
      return;
   }

   const uint32_t dst_layer = DstSubResource;
   const uint32_t src_layer = SrcSubResource;

   /* 源框与目标起点都换成平面别名上的纹素坐标（vfmtPlaneBox）：YUY2 的别名一个
    * 纹素是一对像素，NV12、P010 的色度平面半宽半高。 */
   struct VfmtCopyBox dst_pixels;
   dst_pixels.x = DstX;
   dst_pixels.y = DstY;
   dst_pixels.w = src0.w;
   dst_pixels.h = src0.h;
   for (uint32_t p = 0; p < num_planes; p++) {
      const struct VfmtCopyBox d = vfmtPlaneBox(&dv->info, p, &dst_pixels);
      struct pipe_box box;
      memset(&box, 0, sizeof box);
      box.x = planes[p].x;
      box.y = planes[p].y;
      box.z = (int)src_layer;
      box.width  = planes[p].w;
      box.height = planes[p].h;
      box.depth  = 1;
      pipe->resource_copy_region(pipe,
                                 dv->alias[p], 0, (int)d.x, (int)d.y,
                                 (int)(DstZ + dst_layer),
                                 sv->alias[p], 0, &box);
   }
}

/* 系统内存上传（含 11.1 的版本转调到这里）。目标框经 vfmtSplitCopyBox 按平面拆成
 * 纹素框，不满足偶数约束 / 越界写原因、跳过。源只含框内的数据，排法取
 * vfmtUploadPlane：亮度从 pSysMemUP 起，4:2:0 的色度在 pSysMemUP + RowPitch × 框高，
 * 按传入的 RowPitch 逐行推进，逐平面拷进别名。DepthPitch 在单层上传时不出现。 */
extern "C" void
VideoResourceUpdateSubResourceUP(D3D10DDI_HDEVICE hDevice,
                                 D3D10DDI_HRESOURCE hDst, UINT DstSubResource,
                                 const D3D10_DDI_BOX *pDstBox,
                                 const void *pSysMemUP, UINT RowPitch,
                                 UINT DepthPitch)
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   Resource *dst = CastResource(hDst);
   struct VideoResource *v = dst->video;

   (void)DepthPitch;   /* 上传的子资源即单层，层间步长不在源内出现 */

   struct VfmtCopyBox dst0;
   if (pDstBox) {
      dst0.x = pDstBox->left;
      dst0.y = pDstBox->top;
      dst0.w = pDstBox->right  - pDstBox->left;
      dst0.h = pDstBox->bottom - pDstBox->top;
   } else {
      dst0.x = 0;
      dst0.y = 0;
      dst0.w = v->width;
      dst0.h = v->height;
   }

   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;
   const uint32_t num_planes =
      vfmtSplitCopyBox(&v->info, &dst0, v->width, v->height, planes, &rej);
   if (rej.rejected) {
      static const char *field[] = { "x", "y", "width", "height" };
      static unsigned rej_log = 0;
      if (d3d10umd_log_slot(&rej_log)) {
         DebugPrintf("video: UpdateSubresourceUP #%u: reject fmt=%u box=(%u,%u,"
                     "%u,%u) res=%ux%u: odd or out-of-plane %s\n", rej_log,
                     v->dxgi_format, dst0.x, dst0.y, dst0.w, dst0.h,
                     v->width, v->height, field[rej.bad_field & 3]);
      }
      return;
   }

   const uint32_t layer = DstSubResource;

   /* 源只含框内的数据：每个平面从 vfmtUploadPlane 给的起点读，行间隔是
    * RowPitch。行距不够一行时拒绝，不读出调用方缓冲之外。 */
   struct VfmtInitPlane src_planes[2];
   memset(src_planes, 0, sizeof src_planes);
   for (uint32_t p = 0; p < num_planes; p++) {
      const enum VfmtInitVerdict verdict =
         vfmtUploadPlane(&v->info, &dst0, RowPitch, p, &src_planes[p]);
      if (verdict != VFMT_INIT_OK) {
         static unsigned pitch_log = 0;
         if (d3d10umd_log_slot(&pitch_log)) {
            DebugPrintf("video: UpdateSubresourceUP #%u: reject object=video "
                        "resource field=%s value=%u layer=%u fmt=%u "
                        "box=(%u,%u,%u,%u)\n", pitch_log,
                        vfmtInitVerdictField(verdict), RowPitch, layer,
                        v->dxgi_format, dst0.x, dst0.y, dst0.w, dst0.h);
         }
         return;
      }
   }

   for (uint32_t p = 0; p < num_planes; p++) {
      const uint8_t *src_base = (const uint8_t *)pSysMemUP + src_planes[p].offset;
      struct pipe_box box;
      memset(&box, 0, sizeof box);
      box.x = planes[p].x;
      box.y = planes[p].y;
      box.z = (int)layer;
      box.width  = planes[p].w;
      box.height = planes[p].h;
      box.depth  = 1;

      struct pipe_transfer *transfer = NULL;
      uint8_t *map = (uint8_t *)pipe->texture_map(pipe, v->alias[p], 0,
                                                  PIPE_MAP_WRITE |
                                                  PIPE_MAP_DISCARD_RANGE,
                                                  &box, &transfer);
      if (!map) {
         static unsigned mapfail_log = 0;
         if (d3d10umd_log_slot(&mapfail_log)) {
            DebugPrintf("video: UpdateSubresourceUP #%u: reject object=video "
                        "resource field=plane-map value=%u layer=%u fmt=%u "
                        "box=(%u,%u,%u,%u) hAllocation=0x%x (the plane alias "
                        "could not be mapped)\n", mapfail_log, p, layer,
                        v->dxgi_format, planes[p].x, planes[p].y, planes[p].w,
                        planes[p].h, v->hAllocation);
         }
         continue;
      }

      for (uint32_t y = 0; y < src_planes[p].rows; y++) {
         memcpy(map + (uint64_t)y * transfer->stride,
                src_base + (uint64_t)y * RowPitch,
                (size_t)src_planes[p].row_bytes);
      }
      pipe_texture_unmap(pipe, transfer);
   }
}

/* ============================================================================
 * 三种视频视图的 ClearView（视频处理器输入视图、视频处理器输出视图、解码器
 * 输出视图）
 *
 * D3D11.3 §5.2.3.3：ClearView 可以作用在视频视图上（视频处理器输入视图、
 * 视频处理器输出视图、解码器输出视图）。与 RTV / UAV 的两点不同：
 *   - 按逻辑尺寸清：矩形在原始宽高的坐标系里给出，不是平面视图的坐标系
 *     （§5.2.3.3.1）；平面的矩形按子采样比换算。
 *   - 颜色按视频视图的映射取：Color[0] = Y、Color[1] = U/Cb、Color[2] = V/Cr、
 *     Color[3] = A；YUV 格式不做颜色空间转换，格式名没写 UNORM / UINT 时按
 *     UINT 收整数值。
 * 各平面的分量映射见下面的通道表（NV12、P010 的亮度与色度，YUY2、AYUV 的
 * 打包元素）。RGB 输出表面上的视频视图走与 RTV 相同的颜色换算。
 *
 * 清除经 pipe 的 clear_texture 做：它按格式把清除值整块填进纹理（硬件路径
 * 失败时退回映射后填写），不要求平面格式能当渲染目标，也不做颜色空间转换。
 * 一层的清按视图的层范围做，数组各层得到同一结果。
 *
 * 入口在 OutputMerger.cpp 的 ClearView11_1 一处，非视频路径逐位不变。
 * ========================================================================== */

/* ClearView 要取的两种视图的资源与层范围：解码器输出视图在 VideoDecoder.cpp
 * 定义取值入口；视频处理器的两种视图在 VideoProcessor.cpp 定义取值入口。 */
int VideoDecoderOutputViewSurface(D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView,
                                  Resource **out_res, uint32_t *out_first_slice,
                                  uint32_t *out_slice_count);
extern "C" int VideoProcessorViewSurface(void *pDrvPrivate, Resource **out_res,
                                         uint32_t *out_first_layer,
                                         uint32_t *out_layer_count);

/* 视频视图的清除值在各平面元素里的分量次序。索引是 Color[] 的下标：
 * 0 = Y、1 = U/Cb、2 = V/Cr、3 = A；-1 表示这个通道不写。 */
static const int8_t kClearLumaMap[4]   = { 0, -1, -1, -1 };  /* Y -> R */
static const int8_t kClearChromaMap[4] = { 1,  2, -1, -1 };  /* U -> R, V -> G */
static const int8_t kClearYuy2Map[4]   = { 0,  1,  0,  2 };  /* Y0->R, U->G, Y1->B, V->A */
static const int8_t kClearAyuvMap[4]   = { 2,  1,  0,  3 };  /* V->R, U->G, Y->B, A->A */

/* 一个平面的分量映射；表外格式回空指针。 */
static const int8_t *
ClearChannelMap(uint32_t dxgi_format, uint32_t plane)
{
   switch (dxgi_format) {
   case DXGIF_NV12:
   case DXGIF_P010:
      return plane == 0 ? kClearLumaMap : kClearChromaMap;
   case DXGIF_YUY2:
      return kClearYuy2Map;
   case DXGIF_AYUV:
      return kClearAyuvMap;
   default:
      return NULL;
   }
}

/* 一个平面的清除值字节数。视频格式按通道表把 Y/U/V/A 排进该平面的元素：
 * 通道位宽由平面视图的每像素字节数与非空通道数得出（R8、R8G8 为 8 位，
 * R16、R16G16 为 16 位，R8G8B8A8 为 8 位），多字节通道按小端写。
 * 非视频格式走 RTV 的清除换算（PackClearViewColor：整数格式收整数值，其余按
 * 格式缩放与夹范围）。返回 0 表示这一面不能清。 */
static unsigned
PackClearPlaneValue(const Resource *pRes, uint32_t plane, const FLOAT Color[4],
                    uint8_t out[16])
{
   const struct VideoResource *v = pRes->video;
   if (v == NULL || v->is_buffer) {
      uint8_t pattern[d3d10umd_uavclear::CLEAR_PATTERN_MAX];
      unsigned size = 0;
      const d3d10umd_uavclear::ClearVerdict verdict =
         d3d10umd_uavclear::PackClearViewColor(pRes->resource->format, Color,
                                               pattern, &size);
      if (verdict != d3d10umd_uavclear::CLEAR_OK || size == 0 || size > 16)
         return 0;
      memcpy(out, pattern, size);
      return size;
   }

   const struct VfmtPlane *pl = &v->info.planes[plane];
   const int8_t *map = ClearChannelMap(v->dxgi_format, plane);
   if (map == NULL || pl->bytes_per_pixel == 0 || pl->bytes_per_pixel > 16)
      return 0;

   unsigned channels = 0;
   for (unsigned c = 0; c < 4; c++)
      if (map[c] >= 0)
         channels++;
   if (channels == 0 || pl->bytes_per_pixel % channels != 0)
      return 0;

   const unsigned channel_bytes = pl->bytes_per_pixel / channels;
   if (channel_bytes != 1 && channel_bytes != 2)
      return 0;

   memset(out, 0, 16);
   unsigned written = 0;
   for (unsigned c = 0; c < 4; c++) {
      if (map[c] < 0)
         continue;
      const uint32_t value = d3d10umd_uavclear::FloatToClearIntBits(
         Color[map[c]], channel_bytes * 8, false);
      out[written++] = (uint8_t)(value & 0xff);
      if (channel_bytes == 2)
         out[written++] = (uint8_t)((value >> 8) & 0xff);
   }
   return written;
}

/* 一个平面的一个矩形。逻辑矩形按子采样比换算到平面坐标，边界向外取整：
 * 请求的范围落在像素对内部时，D3D11.3 §5.2.3.3 把这种矩形定义为未定义，
 * 驱动按整个像素对复制同一个颜色。平面坐标再夹到平面尺寸。 */
static void
ClearVideoPlaneRect(struct pipe_context *pipe, struct pipe_resource *alias,
                    const uint8_t *pattern, const struct VfmtInfo *info,
                    uint32_t plane,
                    const d3d10umd_uavclear::ClearRectSpan &span,
                    uint32_t first_layer, uint32_t layer_count)
{
   unsigned x0 = span.x, y0 = span.y;
   unsigned x1 = span.x + span.width, y1 = span.y + span.height;
   if (info != NULL) {
      struct VfmtCopyBox pixels;
      pixels.x = span.x;
      pixels.y = span.y;
      pixels.w = span.width;
      pixels.h = span.height;
      const struct VfmtCopyBox t = vfmtPlaneBoxOutward(info, plane, &pixels);
      x0 = t.x;
      y0 = t.y;
      x1 = t.x + t.w;
      y1 = t.y + t.h;
   }

   if (x1 > alias->width0)
      x1 = alias->width0;
   if (y1 > alias->height0)
      y1 = alias->height0;
   if (x1 <= x0 || y1 <= y0)
      return;

   struct pipe_box box;
   box.x = (int)x0;
   box.y = (int)y0;
   box.z = (int)first_layer;
   box.width = (int)(x1 - x0);
   box.height = (int)(y1 - y0);
   box.depth = (int)layer_count;
   pipe->clear_texture(pipe, alias, 0, &box, pattern);
}

/* 三种视频视图的 ClearView。视图类型不属于这三种时什么都不做（调用方已筛）。
 * 视图没建好、设备没有 pipe 上下文或这一面不能清时写一行原因（对象、字段与
 * 取值），同一原因只在首次与采样点写出。 */
extern "C" void
VideoViewClearViewRects(D3D10DDI_HDEVICE hDevice, unsigned view_type,
                        void *hView, const FLOAT Color[4],
                        const D3D10_DDI_RECT *pRects, UINT NumRects)
{
   using namespace d3d10umd_uavclear;

   enum {
      CV_VIDEO_NO_RES = 0,
      CV_VIDEO_NO_PIPE,
      CV_VIDEO_NO_PATTERN,
      CV_VIDEO_LOG_COUNT
   };
   static unsigned cnt[CV_VIDEO_LOG_COUNT];

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice != NULL ? pDevice->pipe : NULL;

   Resource *pRes = NULL;
   uint32_t first_layer = 0;
   uint32_t layer_count = 0;
   if (view_type == (unsigned)D3D11_1DDI_HT_VIDEODECODEROUTPUTVIEW) {
      D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hDov;
      hDov.pDrvPrivate = hView;
      VideoDecoderOutputViewSurface(hDov, &pRes, &first_layer, &layer_count);
   } else if (view_type == (unsigned)D3D11_1DDI_HT_VIDEOPROCESSORINPUTVIEW ||
              view_type == (unsigned)D3D11_1DDI_HT_VIDEOPROCESSOROUTPUTVIEW) {
      VideoProcessorViewSurface(hView, &pRes, &first_layer, &layer_count);
   } else {
      return;
   }

   if (pRes == NULL || pRes->resource == NULL || layer_count == 0) {
      if (d3d10umd_log_slot(&cnt[CV_VIDEO_NO_RES])) {
         DebugPrintf("video: ClearView #%u: reject object=video view viewType=%u "
                     "field=hView value=%p (the view is not live)\n",
                     cnt[CV_VIDEO_NO_RES], view_type, hView);
      }
      return;
   }
   if (pipe == NULL || pipe->clear_texture == NULL) {
      if (d3d10umd_log_slot(&cnt[CV_VIDEO_NO_PIPE])) {
         DebugPrintf("video: ClearView #%u: reject object=video view viewType=%u "
                     "field=pipe value=%p (the device has no texture clear)\n",
                     cnt[CV_VIDEO_NO_PIPE], view_type, (void *)pipe);
      }
      return;
   }

   const struct VideoResource *v = pRes->video;
   const int video = (v != NULL && !v->is_buffer);
   const uint32_t logical_w = video ? v->width : pRes->resource->width0;
   const uint32_t logical_h = video ? v->height : pRes->resource->height0;
   const uint32_t planes = video ? v->info.num_planes : 1u;

   for (uint32_t p = 0; p < planes; p++) {
      struct pipe_resource *alias = video ? v->alias[p] : pRes->resource;
      if (alias == NULL)
         continue;


      uint8_t pattern[16];
      const unsigned pattern_size = PackClearPlaneValue(pRes, p, Color, pattern);
      if (pattern_size == 0) {
         if (d3d10umd_log_slot(&cnt[CV_VIDEO_NO_PATTERN])) {
            DebugPrintf("video: ClearView #%u: reject object=video view "
                        "viewType=%u field=plane value=%u resource-format=%u "
                        "plane-format=%u (the format cannot be cleared)\n",
                        cnt[CV_VIDEO_NO_PATTERN], view_type, p,
                        video ? v->dxgi_format : (uint32_t)pRes->Format,
                        (unsigned)alias->format);
         }
         return;
      }

      /* 视频格式资源按平面的子采样换成纹素矩形；RGB 资源按像素。 */
      const struct VfmtInfo *plane_info = video ? &v->info : NULL;

      if (ClearViewClearsWhole(pRects, NumRects)) {
         ClearRectSpan whole;
         whole.x = 0;
         whole.y = 0;
         whole.width = logical_w;
         whole.height = logical_h;
         ClearVideoPlaneRect(pipe, alias, pattern, plane_info, p, whole,
                             first_layer, layer_count);
         continue;
      }

      for (UINT i = 0; i < NumRects; i++) {
         ClearRectSpan span;
         if (!ClipClearPixelRect((int)pRects[i].left, (int)pRects[i].top,
                                 (int)pRects[i].right, (int)pRects[i].bottom,
                                 logical_w, logical_h, &span))
            continue;
         ClearVideoPlaneRect(pipe, alias, pattern, plane_info, p, span,
                             first_layer, layer_count);
      }
   }
}
