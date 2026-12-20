/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DcRecord.cpp --
 *    录制引擎的驱动一侧：从 hDevice 取延迟上下文、限频写日志、调本上下文的分摊处理
 *    回调，以及给资源与视图的 pipe 对象加引用（引用登记在录制流的引用表里，命令列表
 *    销毁时逐项放掉）。
 *
 *    加引用的范围见 ：资源（着色器缓冲、顶点与索引缓冲、流输出
 *    缓冲）持 pipe_resource；着色器资源视图持 pipe_sampler_view；渲染目标与深度模板
 *    视图持它们内嵌表面的纹理；可读写视图持图像资源与追加/计数缓冲；三种视频视图
 *    （解码器输出、视频处理器输入与输出）持它引用的表面资源。着色器、采样器、
 *    输入布局、状态对象与查询不加引用，存活由运行时的 API 引用保证。
 *
 *    这些对象都由句柄换算后的立即上下文对象给出（录制流里存的是立即上下文的句柄），
 *    所以这里按类型直接取字段。录制线程不取设备锁：录制不碰立即上下文的 pipe，
 *    pipe_resource_reference 与 pipe_sampler_view_reference 只改引用计数。
 *
 *    系统内存上传的源数据跨度要按资源的格式算（SourceBytes）：视频格式（NV12、
 *    P010、YUY2、AYUV）的源按平面排布（VideoFormat.h 的 vfmtInitialDataPlane），
 *    其余格式按 mip 或目的框的块列数与块行数算（压缩格式一行是一行块）。
 * 文档：D11-OPT-THRD
 */

#include "State.h"
#include "Video.h"

#include "VideoFormat.h"
#include "util/format/u_format.h"
#include "util/u_math.h"

#include "DcRecord.h"

/* VideoDecoder.cpp 与 VideoProcessor.cpp：按视频视图句柄取它引用的表面资源与层
 * 范围。三个视频视图类型的句柄结构相同，取表面的入口按视图对象自己认类型。 */
int VideoDecoderOutputViewSurface(D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView,
                                  Resource **out_res,
                                  uint32_t *out_first_slice,
                                  uint32_t *out_slice_count);
extern "C" int VideoProcessorViewSurface(void *pDrvPrivate, Resource **out_res,
                                         uint32_t *out_first_layer,
                                         uint32_t *out_layer_count);

namespace {

/* 放掉录制时加的那一份引用。函数指针存进录制流的引用表，与对象一起登记。 */
void
ReleasePipeResource(void *object)
{
   struct pipe_resource *resource = (struct pipe_resource *)object;

   pipe_resource_reference(&resource, NULL);
}

void
ReleaseSamplerView(void *object)
{
   struct pipe_sampler_view *view = (struct pipe_sampler_view *)object;

   pipe_sampler_view_reference(&view, NULL);
}

/* 录制流里的成员偏移取 2.6 表。各版接口的表都是它的前缀，这里逐项核对本层用到的
 * 几个成员在 11.1 表里的偏移相同（偏移不同就说明前缀关系不成立）。 */
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnPsSetShaderResources) ==
              offsetof(D3D11_1DDI_DEVICEFUNCS, pfnPsSetShaderResources),
              "2.6 table members are a prefix of the 11.1 table");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnSetRenderTargets) ==
              offsetof(D3D11_1DDI_DEVICEFUNCS, pfnSetRenderTargets),
              "2.6 table members are a prefix of the 11.1 table");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnCsSetUnorderedAccessViews) ==
              offsetof(D3D11_1DDI_DEVICEFUNCS, pfnCsSetUnorderedAccessViews),
              "2.6 table members are a prefix of the 11.1 table");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnSetTextFilterSize) ==
              offsetof(D3D11_1DDI_DEVICEFUNCS, pfnSetTextFilterSize),
              "2.6 table members are a prefix of the 11.1 table");

} /* namespace */

namespace d3d10umd_record {

d3d10umd_dc::DeferredContext *
DriverAccess::FromHandle(D3D10DDI_HDEVICE hDevice)
{
   return static_cast<d3d10umd_dc::DeferredContext *>(hDevice.pDrvPrivate);
}

void
DriverAccess::Log(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                  const char *reason, unsigned *log_count)
{
   if (!d3d10umd_log_slot(log_count))
      return;
   DebugPrintf("d3d10umd deferred context record %p: member=%s (#%u): %s\n",
               (void *)pCtx, member != NULL ? member : "?", *log_count, reason);
}

void
DriverAccess::Amortized(d3d10umd_dc::DeferredContext *pCtx)
{
   /* 一块用完时运行时要处理到期的资源与延迟销毁。用本上下文自己的回调与核心层句柄；
    * 10.x 的延迟上下文不存在（运行时不建），回调表为空时跳过。 */
   if (pCtx == NULL || pCtx->um_callbacks == NULL)
      return;
   if (pCtx->um_callbacks->pfnPerformAmortizedProcessingCb != NULL)
      pCtx->um_callbacks->pfnPerformAmortizedProcessingCb(pCtx->hRTCoreLayer);
}

bool
DriverAccess::HoldResource(d3d10umd_dc::DeferredContext *pCtx, const char *,
                           void *object, unsigned *)
{
   Resource *pResource = (Resource *)object;
   struct pipe_resource *hold = NULL;
   HoldState state;

   if (pResource == NULL || pResource->resource == NULL)
      return true;
   state = d3d10umd_record::HoldAdd(StreamOf(pCtx), pResource->resource,
                                    &ReleasePipeResource);
   if (state == d3d10umd_record::HOLD_FAILED)
      return false;
   if (state == d3d10umd_record::HOLD_ADDED)
      pipe_resource_reference(&hold, pResource->resource);
   return true;
}

bool
DriverAccess::HoldShaderResourceView(d3d10umd_dc::DeferredContext *pCtx,
                                     const char *, void *object, unsigned *)
{
   ShaderResourceView *pView = (ShaderResourceView *)object;
   struct pipe_sampler_view *hold = NULL;
   HoldState state;

   if (pView == NULL || pView->handle == NULL)
      return true;
   state = d3d10umd_record::HoldAdd(StreamOf(pCtx), pView->handle,
                                    &ReleaseSamplerView);
   if (state == d3d10umd_record::HOLD_FAILED)
      return false;
   if (state == d3d10umd_record::HOLD_ADDED)
      pipe_sampler_view_reference(&hold, pView->handle);
   return true;
}

bool
DriverAccess::HoldRenderTargetView(d3d10umd_dc::DeferredContext *pCtx,
                                   const char *, void *object, unsigned *)
{
   RenderTargetView *pView = (RenderTargetView *)object;
   struct pipe_resource *hold = NULL;
   HoldState state;

   if (pView == NULL || pView->surface.texture == NULL)
      return true;
   state = d3d10umd_record::HoldAdd(StreamOf(pCtx), pView->surface.texture,
                                    &ReleasePipeResource);
   if (state == d3d10umd_record::HOLD_FAILED)
      return false;
   if (state == d3d10umd_record::HOLD_ADDED)
      pipe_resource_reference(&hold, pView->surface.texture);
   return true;
}

bool
DriverAccess::HoldDepthStencilView(d3d10umd_dc::DeferredContext *pCtx,
                                   const char *, void *object, unsigned *)
{
   DepthStencilView *pView = (DepthStencilView *)object;
   struct pipe_resource *hold = NULL;
   HoldState state;

   if (pView == NULL || pView->surface.texture == NULL)
      return true;
   state = d3d10umd_record::HoldAdd(StreamOf(pCtx), pView->surface.texture,
                                    &ReleasePipeResource);
   if (state == d3d10umd_record::HOLD_FAILED)
      return false;
   if (state == d3d10umd_record::HOLD_ADDED)
      pipe_resource_reference(&hold, pView->surface.texture);
   return true;
}

bool
DriverAccess::HoldUnorderedAccessView(d3d10umd_dc::DeferredContext *pCtx,
                                      const char *, void *object, unsigned *)
{
   UnorderedAccessView *pView = (UnorderedAccessView *)object;
   struct pipe_resource *hold = NULL;

   if (pView == NULL)
      return true;
   if (pView->image.resource != NULL) {
      HoldState state = d3d10umd_record::HoldAdd(StreamOf(pCtx),
                                                 pView->image.resource,
                                                 &ReleasePipeResource);

      if (state == d3d10umd_record::HOLD_FAILED)
         return false;
      if (state == d3d10umd_record::HOLD_ADDED)
         pipe_resource_reference(&hold, pView->image.resource);
   }
   if (pView->counter != NULL) {
      HoldState state = d3d10umd_record::HoldAdd(StreamOf(pCtx), pView->counter,
                                                 &ReleasePipeResource);

      if (state == d3d10umd_record::HOLD_FAILED)
         return false;
      if (state == d3d10umd_record::HOLD_ADDED)
         pipe_resource_reference(&hold, pView->counter);
   }
   return true;
}

/* 视频格式资源（NV12、P010、YUY2、AYUV）的系统内存上传跨度。源按平面排布（* VideoFormat.h 的 vfmtInitialDataPlane）：亮度从偏移 0 起，4:2:0 的色度从
 * RowPitch × 框高起，行数按子采样比，行内字节数按平面宽 × 每像素字节数；行与行之间
 * 的间隔是 RowPitch。与立即路径 VideoResourceUpdateSubResourceUP 的读法相同。框不
 * 满足偶数约束或越界、行距不够平面一行时立即路径不读源，这里同样返回 0 并写原因。 */
static unsigned long long
VideoUploadSpan(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                const struct VideoResource *v, const D3D10_DDI_BOX *box,
                UINT row_pitch, unsigned *log_count)
{
   struct VfmtCopyBox pixels;
   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;
   struct VfmtInitPlane src_planes[2];
   unsigned long long span = 0;
   char why[192];
   uint32_t num_planes;
   uint32_t p;

   if (box != NULL) {
      pixels.x = (uint32_t)box->left;
      pixels.y = (uint32_t)box->top;
      pixels.w = (uint32_t)(box->right - box->left);
      pixels.h = (uint32_t)(box->bottom - box->top);
   } else {
      pixels.x = 0;
      pixels.y = 0;
      pixels.w = v->width;
      pixels.h = v->height;
   }

   num_planes = vfmtSplitCopyBox(&v->info, &pixels, v->width, v->height, planes,
                                 &rej);
   if (rej.rejected) {
      static const char *field[] = { "x", "y", "width", "height" };

      snprintf(why, sizeof why,
               "member=%s format=%u box=(%u,%u,%u,%u) res=%ux%u: odd or "
               "out-of-plane %s; the upload reads no source data",
               member != NULL ? member : "?", v->dxgi_format, pixels.x, pixels.y,
               pixels.w, pixels.h, v->width, v->height, field[rej.bad_field & 3]);
      DriverAccess::Log(pCtx, member, why, log_count);
      return 0;
   }

   for (p = 0; p < num_planes; ++p) {
      const enum VfmtInitVerdict verdict =
         vfmtUploadPlane(&v->info, &pixels, row_pitch, p, &src_planes[p]);

      if (verdict != VFMT_INIT_OK) {
         snprintf(why, sizeof why,
                  "member=%s format=%u plane=%u field=%s value=%u res=%ux%u box="
                  "(%u,%u,%u,%u): the row pitch is short for this plane; the "
                  "upload reads no source data", member != NULL ? member : "?",
                  v->dxgi_format, p, vfmtInitVerdictField(verdict), row_pitch,
                  v->width, v->height, pixels.x, pixels.y, pixels.w, pixels.h);
         DriverAccess::Log(pCtx, member, why, log_count);
         return 0;
      }

      const unsigned long long tail =
         src_planes[p].offset +
         (src_planes[p].rows > 0
             ? (unsigned long long)(src_planes[p].rows - 1) * row_pitch +
                  src_planes[p].row_bytes
             : 0ull);

      if (tail > span)
         span = tail;
   }
   return span;
}

unsigned long long
DriverAccess::SourceBytes(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                          D3D10DDI_HRESOURCE hResource, UINT subresource,
                          const D3D10_DDI_BOX *box, UINT row_pitch,
                          UINT depth_pitch, unsigned *log_count)
{
   Resource *pResource = (Resource *)hResource.pDrvPrivate;
   struct pipe_resource *resource;
   unsigned level;
   unsigned width;
   unsigned height;
   unsigned depth;
   unsigned rows;
   unsigned block;
   unsigned long long row_bytes;
   unsigned long long span;
   char why[192];

   /* 句柄已换算成立即上下文的资源。资源没有 pipe 对象时算不出源数据范围：写
    * 一行原因，按空载荷录（重放时驱动会拒绝没有源数据的上传）。 */
   if (pResource == NULL || pResource->resource == NULL) {
      snprintf(why, sizeof why,
               "member=%s resource=%p: the resource has no pipe object; the "
               "source data span can not be sized and is recorded empty",
               member != NULL ? member : "?", (void *)pResource);
      Log(pCtx, member, why, log_count);
      return 0;
   }

   /* 视频格式纹理：立即路径分流到 VideoResourceUpdateSubResourceUP，源按平面排法
    * 读（亮度别名 R8_UNORM 的行列数算不出色度平面）。 */
   if (pResource->video != NULL && !pResource->video->is_buffer)
      return VideoUploadSpan(pCtx, member, pResource->video, box, row_pitch,
                             log_count);

   resource = pResource->resource;
   level = subresource % (resource->last_level + 1);

   if (box != NULL) {
      /* 空框与倒置框（任一维的终点不大于起点）是空操作，不读源数据。
       * 不先判就相减，无符号回绕会把跨度算成接近 4 GiB 的值。 */
      if (box->right <= box->left || box->bottom <= box->top ||
          box->back <= box->front) {
         snprintf(why, sizeof why,
                  "member=%s resource=%p subresource=%u box=(%d,%d,%d)-(%d,%d,%d): "
                  "the box is empty or inverted; no source data is recorded",
                  member != NULL ? member : "?", (void *)pResource, subresource,
                  (int)box->left, (int)box->top, (int)box->front, (int)box->right,
                  (int)box->bottom, (int)box->back);
         Log(pCtx, member, why, log_count);
         return 0;
      }
      width = (unsigned)(box->right - box->left);
      height = (unsigned)(box->bottom - box->top);
      depth = (unsigned)(box->back - box->front);
   } else {
      width = u_minify(resource->width0, level);
      height = u_minify(resource->height0, level);
      depth = u_minify(resource->depth0, level);
   }

   /* 源数据从 (0,0) 起、按行距排布（ResourceUpdateSubResourceUP 用 util_copy_rect
    * 读源）。最后一行只读到框或子资源的宽度：按格式的块宽取整，压缩格式按块算。
    * 行数同样按块行算（BlockRowCount），行距是块行的行距；按像素高算会读出应用
    * 的源缓冲。层与层之间按 DepthPitch 排。 */
   block = util_format_get_blocksize(resource->format);
   row_bytes = (unsigned long long)util_format_get_nblocksx(resource->format,
                                                           width) * block;
   rows = BlockRowCount(height, util_format_get_blockheight(resource->format));
   span = (unsigned long long)(depth > 0 ? depth - 1 : 0) *
             (unsigned long long)depth_pitch +
          (unsigned long long)(rows > 0 ? rows - 1 : 0) *
             (unsigned long long)row_pitch +
          (rows > 0 ? row_bytes : 0u);

   if (span > 0xFFFFFFFFull) {
      snprintf(why, sizeof why,
               "member=%s resource=%p subresource=%u box=%d span=%llu: the "
               "source data span exceeds the 4 GiB record limit and is recorded "
               "empty", member != NULL ? member : "?", (void *)pResource,
               subresource, box != NULL ? 1 : 0, span);
      Log(pCtx, member, why, log_count);
      return 0;
   }
   return span;
}

/* 视频视图引用的表面资源加一份引用。三种视图的重放在重放入口里按视图对象取表面
 * （VideoDecoderOutputViewSurface / VideoProcessorViewSurface），所以录制时要让那份
 * 资源活到命令列表执行。取不到表面资源（视图没建好或资源已被摘掉）时写一行原因、
 * 不加引用，录制仍然进行（重放时由驱动按同一原因拒绝）。 */
bool
DriverAccess::HoldVideoView(d3d10umd_dc::DeferredContext *pCtx, const char *member,
                            unsigned view_type, void *object, unsigned *log_count)
{
   Resource *pRes = NULL;
   HoldState state;
   char why[192];

   /* 句柄换算把本地句柄区里的对象指针写进了 pDrvPrivate；三种视频视图的私有区
    * 就从对象指针起，取表面的入口按对象自己认类型。 */
   if (view_type == (unsigned)D3D11_1DDI_HT_VIDEODECODEROUTPUTVIEW) {
      D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView = { object };

      VideoDecoderOutputViewSurface(hView, &pRes, NULL, NULL);
   } else if (view_type == (unsigned)D3D11_1DDI_HT_VIDEOPROCESSORINPUTVIEW ||
              view_type == (unsigned)D3D11_1DDI_HT_VIDEOPROCESSOROUTPUTVIEW) {
      VideoProcessorViewSurface(object, &pRes, NULL, NULL);
   } else {
      snprintf(why, sizeof why,
               "member=%s view=%p type=%u: not one of the three video view types; "
               "no surface reference is recorded", member != NULL ? member : "?",
               object, view_type);
      Log(pCtx, member, why, log_count);
      return false;
   }

   if (pRes == NULL || pRes->resource == NULL) {
      snprintf(why, sizeof why,
               "member=%s view=%p type=%u resource=%p pipe-resource=%p: the view "
               "has no live surface (the resource was detached); no reference is "
               "recorded", member != NULL ? member : "?", object, view_type,
               (void *)pRes, pRes != NULL ? (void *)pRes->resource : NULL);
      Log(pCtx, member, why, log_count);
      return false;
   }

   state = d3d10umd_record::HoldAdd(StreamOf(pCtx), pRes->resource,
                                    &ReleasePipeResource);
   if (state == d3d10umd_record::HOLD_FAILED) {
      snprintf(why, sizeof why,
               "member=%s view=%p type=%u resource=%p: the pipe reference could "
               "not be recorded (out of memory); the surface may be freed before "
               "replay", member != NULL ? member : "?", object, view_type,
               (void *)pRes);
      Log(pCtx, member, why, log_count);
      return false;
   }
   if (state == d3d10umd_record::HOLD_ADDED) {
      struct pipe_resource *hold = NULL;

      pipe_resource_reference(&hold, pRes->resource);
   }
   return true;
}

} /* namespace d3d10umd_record */
