/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DcMap.cpp --
 *    延迟上下文上 Map 的驱动一侧：给 DcRecord.h 的 MapSlot 提供一次映射的子资源
 *    几何（行距、层距、行内有效字节数、行数与层数，以及资源是不是动态）。
 *
 *    一、几何从哪来
 *    行距与层距必须与立即上下文对该资源 Map 时给出的值相同：重放时切片按这两个值
 *    逐行、逐层拷进立即上下文的映射区，两边不一致就会写错行或写出映射区。立即上下文
 *    的 ResourceMap 取 pipe_transfer 的 stride 与 layer_stride，这两个值就是资源布局
 *    的行距与层距；这里用 pipe_screen 的 resource_get_param（PIPE_RESOURCE_PARAM_
 *    STRIDE 与 LAYER_STRIDE）取同一份量。行内有效字节数按宽与格式的块算、行数按
 *    高与格式的块高算（压缩格式一行是一行块，与立即上下文的一致），动态与否看
 *    pipe_resource 的 usage（建设备时 Usage 为 D3D10_DDI_USAGE_DYNAMIC 才映到
 *    PIPE_USAGE_DYNAMIC）。
 *
 *    二、拒绝
 *    取不到几何时回失败与原因串，调用点（DcRecord.h 的 MapSlot）经延迟上下文自己的
 *    pfnSetErrorCb 报 E_INVALIDARG，并写对象、子资源号与原因。这里另写一行带取值
 *    的原因，便于排障。原因只在第一次出现时写全，之后由调用点的限频计数器控制。
 *
 *    三、锁
 *    延迟上下文的入口不取设备锁（同一个延迟上下文一次只有一个线程进来）。读取
 *    资源的布局与 usage 只读不变的数据；resource_get_param 不提交、不改资源。
 * 文档：D11-OPT-THRD
 */

#include "State.h"

#include "util/format/u_format.h"
#include "util/u_math.h"

#include "DcRecord.h"

namespace {

/* 映射类型的取值与 ThreadPolicy.h 的常量逐项相同 [SDK: um/d3d10umddi.h 的
 * D3D10_DDI_MAP]。 */
static_assert(d3d10umd_thread::MAP_READ == (unsigned)D3D10_DDI_MAP_READ &&
              d3d10umd_thread::MAP_WRITE == (unsigned)D3D10_DDI_MAP_WRITE &&
              d3d10umd_thread::MAP_READWRITE == (unsigned)D3D10_DDI_MAP_READWRITE &&
              d3d10umd_thread::MAP_WRITE_DISCARD ==
                 (unsigned)D3D10_DDI_MAP_WRITE_DISCARD &&
              d3d10umd_thread::MAP_WRITE_NOOVERWRITE ==
                 (unsigned)D3D10_DDI_MAP_WRITE_NOOVERWRITE,
              "D3D10_DDI_MAP values drift");

/* 驱动侧的 MapSlot 与 WDK 的两个原型逐项相同（填表处直接赋给槽）。 */
static_assert(std::is_same<decltype(&d3d10umd_record::MapSlot<
                               d3d10umd_record::DriverAccess,
                               d3d10umd_dc::NameTag_pfnResourceMap>::Map),
                           PFND3D10DDI_RESOURCEMAP>::value,
              "deferred-context ResourceMap signature drift");
static_assert(std::is_same<decltype(&d3d10umd_record::MapSlot<
                               d3d10umd_record::DriverAccess,
                               d3d10umd_dc::NameTag_pfnResourceUnmap>::Unmap),
                           PFND3D10DDI_RESOURCEUNMAP>::value,
              "deferred-context ResourceUnmap signature drift");

} /* namespace */

namespace d3d10umd_record {

MapInfoAnswer
DriverAccess::MapInfo(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                      D3D10DDI_HRESOURCE hResource, UINT subresource,
                      unsigned *log_count)
{
   MapInfoAnswer answer = { false, { 0u, 0u, 0u, 0u, 0u, false },
                            "the resource can not be mapped on a deferred context" };
   Resource *pResource = (Resource *)hResource.pDrvPrivate;
   Device *pDevice = pCtx != NULL ? pCtx->device : NULL;
   struct pipe_screen *screen;
   struct pipe_resource *resource;
   unsigned level;
   unsigned layer;
   uint64_t row_pitch = 0;
   uint64_t layer_stride = 0;
   char why[192];

   if (pResource == NULL || pResource->resource == NULL) {
      snprintf(why, sizeof why,
               "member=%s resource=%p: the resource has no immediate-context pipe "
               "object",
               member != NULL ? member : "?", (void *)pResource);
      Log(pCtx, member, why, log_count);
      answer.reason = "the resource has no immediate-context pipe object";
      return answer;
   }
   resource = pResource->resource;

   if (pDevice == NULL || (screen = pDevice->screen) == NULL) {
      snprintf(why, sizeof why,
               "member=%s resource=%p: the deferred context has no device screen",
               member != NULL ? member : "?", (void *)pResource);
      Log(pCtx, member, why, log_count);
      answer.reason = "the deferred context has no device screen";
      return answer;
   }
   if (screen->resource_get_param == NULL) {
      snprintf(why, sizeof why,
               "member=%s resource=%p screen=%p: the screen can not report "
               "subresource strides",
               member != NULL ? member : "?", (void *)pResource, (void *)screen);
      Log(pCtx, member, why, log_count);
      answer.reason = "the screen can not report subresource strides";
      return answer;
   }
   if (subresource >= pResource->NumSubResources) {
      snprintf(why, sizeof why,
               "member=%s resource=%p subresource=%u NumSubResources=%u: the "
               "subresource is out of range",
               member != NULL ? member : "?", (void *)pResource, subresource,
               pResource->NumSubResources);
      Log(pCtx, member, why, log_count);
      answer.reason = "the subresource is out of range";
      return answer;
   }

   /* 子资源号按 MipLevels 分成级号与层号（与立即上下文的 subResourceBox 相同）。 */
   level = subresource % (resource->last_level + 1);
   layer = subresource / (resource->last_level + 1);

   if (!screen->resource_get_param(screen, pDevice->pipe, resource, 0, layer,
                                   level, PIPE_RESOURCE_PARAM_STRIDE, 0u,
                                   &row_pitch) ||
       !screen->resource_get_param(screen, pDevice->pipe, resource, 0, layer,
                                   level, PIPE_RESOURCE_PARAM_LAYER_STRIDE, 0u,
                                   &layer_stride) ||
       row_pitch > 0xFFFFFFFFull || layer_stride > 0xFFFFFFFFull) {
      snprintf(why, sizeof why,
               "member=%s resource=%p subresource=%u level=%u layer=%u "
               "row_pitch=%llu layer_stride=%llu: the screen did not report usable "
               "strides",
               member != NULL ? member : "?", (void *)pResource, subresource, level,
               layer, (unsigned long long)row_pitch,
               (unsigned long long)layer_stride);
      Log(pCtx, member, why, log_count);
      answer.reason = "the screen did not report usable strides";
      return answer;
   }

   answer.geometry.row_pitch = (unsigned)row_pitch;
   answer.geometry.depth_pitch = (unsigned)layer_stride;
   /* 缓冲没有行与层的概念：运行时给 TexelHeight / TexelDepth 为 1；取到 0 时按 1
    * 算，避免切片的跨度算成 0。纹理的行数按块行算（BlockRowCount）：行距取的是
    * 块行的行距，压缩格式按像素高算会让写回写出立即上下文的映射区。 */
   if (resource->target == PIPE_BUFFER) {
      answer.geometry.height = 1u;
      answer.geometry.depth = 1u;
   } else {
      answer.geometry.height =
         BlockRowCount(u_minify(resource->height0, level),
                       util_format_get_blockheight(resource->format));
      answer.geometry.depth = u_minify(resource->depth0, level);
   }
   answer.geometry.row_bytes =
      (unsigned)util_format_get_nblocksx(resource->format,
                                        u_minify(resource->width0, level)) *
      (unsigned)util_format_get_blocksize(resource->format);
   answer.geometry.dynamic = resource->usage == PIPE_USAGE_DYNAMIC;
   answer.ok = true;
   return answer;
}

/* Map 的拒绝经延迟上下文自己的 pfnSetErrorCb，不经立即上下文的回调。 */
void
DriverAccess::ReportError(d3d10umd_dc::DeferredContext *pCtx, HRESULT hr)
{
   d3d10umd_dc::ReportContextError(pCtx, hr);
}

} /* namespace d3d10umd_record */
