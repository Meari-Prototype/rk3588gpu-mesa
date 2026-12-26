/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoB10.cpp --
 *    D3D11 视频接口的 10 位输出：P010 解码纹理的紧凑区给解码单元，每帧解完在
 *    设备的 3D 上下文上把紧凑区转成 P010。
 *
 *    VDPU381 写不出 P010，只写 RK 紧凑 10 位（8 位码流写 NV12）。P010 解码纹理
 *    每层在两个 P010 平面之后另有紧凑区（VideoFormat.h 的布局），解码单元的输出
 *    与参考都指紧凑区（VideoB10TargetPlanes）。解完一帧的转换（片元着色器、状态
 *    对象、两次绘制与画前画后的 pipe 状态保存与还原）在公共层（VideoCore.cpp 的
 *    VideoCoreB10Convert、VideoCoreB10Destroy），D3D9 的 DXVA2 解码同样调它；本
 *    文件只把 D3D11 的资源读数换成公共层的入参（VideoCoreB10Desc），并按资源记下
 *    转换的提交点。日志行与转换在移入公共层之前逐字相同。
 *
 *    转换画完 flush，记 3D 上下文 VM 栅栏的提交点；CPU 访问 P010 之前等到这个点
 *    （VideoB10SyncBeforeCpu）。
 *
 *    同步的另两个方向不在本文件另写：3D 等视频是提交路径在提交之后排好的 GPU
 *    等待（公共层的 VideoCoreSyncAfterSubmit，排不上时 CPU 等到本帧完成），转换
 *    排在它之后；视频等 3D 是下一次提交之前的 flush 与 GPU 等待
 *    （VideoCoreSyncBeforeDecode），覆盖本文件的转换。
 * 文档：VID-D11V-B10
 */

/* 顺序照 VideoCaps.cpp：State.h（经 DriverIncludes.h → winddk_compat.h 定好
 * NTSTATUS 与 DDI 头）先于 Video.h。转换在公共层（VideoCore.h）。 */
#include "State.h"
#include "Resource.h"
#include "VideoCore.h"
#include "Video.h"
#include "VideoB10State.h"
#include "VideoDecoderState.h"
#include "Debug.h"

#include "gallium/drivers/panfrost/pan_wddm_sync.h"

#include "util/os_time.h"

#include <errno.h>

/* kmod 的等待入口、栅栏读数与 panfrost 的取数口在 VideoKmod.h（经 VideoCore.h
 * 取到）。 */

int
VideoB10TargetPlanes(const struct VideoResource *v, uint32_t layer, int direct,
                     uint32_t *out_luma_gpu, uint32_t *out_chroma_gpu,
                     uint32_t *out_stride, uint32_t *out_aligned_height,
                     int *out_compact)
{
   *out_luma_gpu = *out_chroma_gpu = *out_stride = *out_aligned_height = 0;
   *out_compact = 0;
   if (!v || v->is_buffer || v->map_va == 0 || layer >= v->array_size)
      return -1;

   struct B10DecodeTarget t;
   if (direct)
      b10PlaneTarget(&v->layout, layer, &t);
   else
      b10DecodeTarget(&v->layout, layer, &t);
   const uint64_t luma = v->map_va + t.luma_offset;
   const uint64_t chroma = v->map_va + t.chroma_offset;
   if (chroma > 0xFFFFFFFFull || t.stride > 0xFFFFFFFFull)
      return -1;
   *out_luma_gpu = (uint32_t)luma;
   *out_chroma_gpu = (uint32_t)chroma;
   *out_stride = (uint32_t)t.stride;
   *out_aligned_height = t.aligned_height;
   *out_compact = t.compact;
   return 0;
}

/* 转换的入口：核对设备与资源，把 D3D11 的资源读数换成公共层的入参
 * （VideoCoreB10Desc）再调公共层的转换。核对用的资源指针与 VideoDevice 只在本
 * 入口的拒绝行里出现，故留在这里。 */
int
VideoB10ConvertAfterDecode(Device *pDevice, Resource *pRes, uint32_t layer,
                           uint32_t src_bits)
{
   /* 这一项核对发生在设备的转换对象之前（设备可能不是视频设备），计数不进对象，
    * 本入口只写第一行。 */
   static struct VideoCoreB10Reason args_rejected;
   struct VideoResource *v = pRes ? pRes->video : NULL;
   if (!pDevice || !pDevice->video || !pDevice->pipe || !v || v->is_buffer) {
      if (VideoCoreB10LogFirst(&args_rejected)) {
         DebugPrintf("video: P010 convert REJECT object=video resource "
                     "field=resource value=%p device=%p (needs a panfrost "
                     "D3D11.1+ device and a video texture)\n", (void *)pRes,
                     pDevice ? (void *)pDevice->video : NULL);
      }
      return -1;
   }

   struct VideoCoreB10Desc desc;
   desc.layout = &v->layout;
   desc.dxgi_format = v->dxgi_format;
   desc.width = v->width;
   desc.height = v->height;
   desc.array_size = v->array_size;
   desc.layer = layer;
   desc.src_bits = src_bits;
   desc.hAllocation = v->hAllocation;
   desc.compact[0] = v->compact[0];
   desc.compact[1] = v->compact[1];
   desc.dst[0] = v->alias[0];
   desc.dst[1] = v->alias[1];

   /* 提交点只在 3D 上下文回答了查询时前移：转换没画成、或查询失败时保持原值，
    * CPU 访问等的仍是上一次转换的提交点。 */
   uint64_t point = v->b10_point;
   const int ret = VideoCoreB10Convert(pDevice->pipe, &pDevice->video->b10,
                                       &desc, &point);
   v->b10_point = point;
   return ret;
}

bool
VideoB10SyncBeforeCpu(Device *pDevice, const Resource *pRes, const char *where,
                      bool nowait)
{
   if (!pDevice || !pDevice->pipe || !pRes || !pRes->video)
      return true;
   const struct VideoResource *v = pRes->video;
   const uint64_t point = v->b10_point;
   if (point == 0u)
      return true;

   uint32_t group = 0;
   struct pan_wddm_fence *vm_fence = NULL;
   struct pan_kmod_dev *dev = panfrost_wddm_video_kmod_dev(pDevice->screen);
   if (!dev ||
       panfrost_wddm_video_context_sync(pDevice->pipe, &group, &vm_fence) != 0 ||
       !vm_fence)
      return true;   /* 没有 3D 时间线可等（组未建或已丢失） */

#ifdef D3D10UMD_HAVE_VCODEC
   const uint64_t current = pan_wddm_fence_read(vm_fence);
   const d3d10umd_viddec::VideoSyncStep step =
      d3d10umd_viddec::VideoSyncBeforeCpu(point, current);
   if (step.deviceLost) {
      static unsigned lost_log = 0;
      if (d3d10umd_log_slot(&lost_log)) {
         DebugPrintf("video: CPU access sees device lost (object=video resource "
                     "field=3D fence value=%llu current=%llu where=%s)\n",
                     (unsigned long long)point, (unsigned long long)current,
                     where);
      }
      CheckDeviceLost(pDevice, "P010 CPU access", true);
      return true;
   }
   if (!step.wait)
      return true;
   if (nowait)
      return false;

   /* 等到转换执行完或设备丢失（公共层 VideoCoreCpuWait，不设上限：到点照旧访问
    * 会读到转换之前的数据）。等的是 3D 上下文的 VM 栅栏（与视频栅栏同一种 kmod
    * 栅栏，按 struct pan_wddm_fence 传）；它是 3D 一侧的栅栏，设备丢失按 3D 设备的口径
    * 由 CheckDeviceLost 上报。 */
   const uint64_t start = (uint64_t)os_time_get_nano();
   const int ret = VideoCoreCpuWait(dev, vm_fence, point, NULL, "P010 CPU access");
   const double ms = (double)((uint64_t)os_time_get_nano() - start) / 1e6;

   static unsigned n, errors, log_n, fail_n;
   n++;
   if (ret != 0)
      errors++;
   if (d3d10umd_log_slot(&log_n) || (ret != 0 && ++fail_n <= 8)) {
      DebugPrintf("video: CPU wait for P010 conversion (%s): hAllocation=0x%x "
                  "point=%llu current=%llu ret=%d wait=%.3f ms | n=%u "
                  "errors=%u\n", where, v->hAllocation,
                  (unsigned long long)point, (unsigned long long)current, ret, ms,
                  n, errors);
   }
   if (ret == -ENODEV)
      CheckDeviceLost(pDevice, "P010 CPU access", true);
   return true;
#else
   /* 纯软件档没有栅栏原语（pan_wddm_fence.c 只随有硬件的档编入），也不建视频设备：
    * P010 转换不会发生，b10_point 恒 0 走不到这里。没有要等的。 */
   (void)group;
   (void)vm_fence;
   (void)dev;
   (void)where;
   (void)nowait;
   return true;
#endif
}

void
VideoB10Destroy(VideoDevice *vid)
{
   if (!vid || !vid->b10)
      return;
   VideoCoreB10Destroy(vid->pipe, &vid->b10);
}
