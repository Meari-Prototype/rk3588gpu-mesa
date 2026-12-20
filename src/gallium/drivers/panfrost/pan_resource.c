/*
 * Copyright (C) 2008 VMware, Inc.
 * Copyright (C) 2012 Rob Clark <robclark@freedesktop.org>
 * Copyright (C) 2014-2017 Broadcom
 * Copyright (C) 2018-2019 Alyssa Rosenzweig
 * Copyright (C) 2019 Collabora, Ltd.
 * Copyright (C) 2023 Amazon.com, Inc. or its affiliates
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <xf86drm.h>
#include "drm-uapi/drm_fourcc.h"
#include "nir/pipe_nir.h"
#include "nir_builder.h"

#include "frontend/winsys_handle.h"
#include "util/format/u_format.h"
#include "util/u_debug_image.h"
#include "util/u_drm.h"
#include "util/u_gen_mipmap.h"
#include "util/u_memory.h"
#include "util/u_resource.h"
#include "util/u_surface.h"
#include "util/u_transfer.h"
#include "util/u_transfer_helper.h"
#include "util/u_string.h"
#include "util/perf/cpu_trace.h"
#include "util/ralloc.h"
#include "util/simple_mtx.h"
#include "util/streaming-load-memcpy.h"

#include "decode.h"
#include "pan_afbc.h"
#include "pan_afrc.h"
#include "pan_bo.h"
#include "pan_clear_layers.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_resource.h"
#include "pan_resource_access.h"
#include "pan_resource_ext_mem_win32.h"
#include "pan_resource_layout.h"
#include "pan_resource_map_fail.h"
#include "pan_screen.h"
#include "pan_tiling.h"
#include "pan_util.h"
#ifdef _WIN32
/* 分配日志的属主与重命名位（WDDM 分配句柄 = BO 的 handle） */
#include "lib/kmod/pan_wddm_kmod.h"
/* 按 NT 句柄打开共享资源拿回的核对过的表面描述 */
#include "lib/kmod/pan_wddm_xport.h"
/* 两个前端共用的 WDDM 共享布局函数（打开 D3D12 建的资源时按它重算，与
 * 创建方同一份）。 */
#include "lib/pan_wddm_shared_layout.h"
/* panfrost_wait_context_fence 的无限超时取 OS_TIMEOUT_INFINITE */
#include "util/os_time.h"
#endif

/* 多层视图的清除：能分层绘制时 u_blitter 一次写完一段里的所有层，一段最多
 * PAN_MAX_LAYERS 层；不能分层绘制时 u_blitter 一次只清一层，于是逐层分段
 * （pan_clear_layers.h）。屏幕是否能分层绘制与 u_blitter 的判法相同。这里每进程
 * 写一行：视图的层范围、层数、段数与每段层数，用来确认清除走了分段。 */
static bool
panfrost_clear_has_layered(const struct pipe_context *pipe)
{
   return pipe->screen->caps.vs_instanceid &&
          pipe->screen->caps.vs_layer_viewport;
}

static void
panfrost_log_clear_chunks(const struct pipe_surface *dst, unsigned chunks,
                          bool has_layered)
{
   static bool logged;

   if (chunks <= 1 || logged)
      return;

   logged = true;
   mesa_logi("panfrost: clear of layers [%u, %u] (%u layers) of a %s view is "
             "split into %u draws of at most %u layers each (layered clear "
             "%s; logged once per process)",
             dst->first_layer, dst->last_layer,
             pan_layer_range_count(dst->first_layer, dst->last_layer),
             util_format_short_name(dst->format), chunks,
             pan_clear_layers_per_chunk(has_layered),
             has_layered ? "available" : "unavailable");
}

static void
panfrost_clear_depth_stencil(struct pipe_context *pipe,
                             struct pipe_surface *dst, unsigned clear_flags,
                             double depth, unsigned stencil, unsigned dstx,
                             unsigned dsty, unsigned width, unsigned height,
                             bool render_condition_enabled)
{
   struct panfrost_context *ctx = pan_context(pipe);

   if (render_condition_enabled && !panfrost_render_condition_check(ctx))
      return;

   /* Legalize here because it could trigger a recursive blit otherwise */
   struct panfrost_resource *rdst = pan_resource(dst->texture);
   enum pipe_format dst_view_format = util_format_linear(dst->format);

   /* blitter 的清除（含它前面的格式合法化 blit）是内部绘制，
    * 不进管线统计 */
   panfrost_internal_draw_begin(ctx);
   pan_legalize_format(ctx, rdst, dst_view_format, true, false);

   /* 层范围分段，每段保存一次状态、清一次（pan_clear_layers.h）。只有一段时
    * 起止层是视图的原值。 */
   const bool has_layered = panfrost_clear_has_layered(pipe);
   const unsigned chunks =
      pan_clear_chunk_count(dst->first_layer, dst->last_layer, has_layered);

   panfrost_log_clear_chunks(dst, chunks, has_layered);

   for (unsigned i = 0; i < chunks; i++) {
      const struct pan_layer_range range =
         pan_clear_chunk(dst->first_layer, dst->last_layer, i, has_layered);
      struct pipe_surface part = *dst;

      part.first_layer = range.first_layer;
      part.last_layer = range.last_layer;

      panfrost_blitter_save(
         ctx, render_condition_enabled ? PAN_RENDER_COND : PAN_RENDER_BASE);
      util_blitter_clear_depth_stencil(ctx->blitter, &part, clear_flags, depth,
                                       stencil, dstx, dsty, width, height);
   }
   panfrost_internal_draw_end(ctx);
}

static void
panfrost_clear_render_target(struct pipe_context *pipe,
                             struct pipe_surface *dst,
                             const union pipe_color_union *color, unsigned dstx,
                             unsigned dsty, unsigned width, unsigned height,
                             bool render_condition_enabled)
{
   struct panfrost_context *ctx = pan_context(pipe);

   if (render_condition_enabled && !panfrost_render_condition_check(ctx))
      return;

   /* Legalize here because it could trigger a recursive blit otherwise */
   struct panfrost_resource *rdst = pan_resource(dst->texture);
   enum pipe_format dst_view_format = util_format_linear(dst->format);

   /* blitter 的清除（含它前面的格式合法化 blit）是内部绘制，
    * 不进管线统计 */
   panfrost_internal_draw_begin(ctx);
   pan_legalize_format(ctx, rdst, dst_view_format, true, false);

   /* 分段的规则与 panfrost_clear_depth_stencil 相同。 */
   const bool has_layered = panfrost_clear_has_layered(pipe);
   const unsigned chunks =
      pan_clear_chunk_count(dst->first_layer, dst->last_layer, has_layered);

   panfrost_log_clear_chunks(dst, chunks, has_layered);

   for (unsigned i = 0; i < chunks; i++) {
      const struct pan_layer_range range =
         pan_clear_chunk(dst->first_layer, dst->last_layer, i, has_layered);
      struct pipe_surface part = *dst;

      part.first_layer = range.first_layer;
      part.last_layer = range.last_layer;

      panfrost_blitter_save(
         ctx, (render_condition_enabled ? PAN_RENDER_COND : PAN_RENDER_BASE) | PAN_SAVE_FRAGMENT_CONSTANT);
      util_blitter_clear_render_target(ctx->blitter, &part, color, dstx, dsty,
                                       width, height);
   }
   panfrost_internal_draw_end(ctx);
}

static bool
panfrost_resource_init_image(
   struct pipe_screen *screen, struct panfrost_resource *rsc,
   const struct pan_image_props *iprops, unsigned plane_idx,
   const struct pan_image_layout_constraints *explicit_layout)
{
   struct panfrost_device *dev = pan_device(screen);
   const unsigned format_plane_count = util_format_get_num_planes(iprops->format);

   /* Some planar formats are lowered by the frontend, assume each plane is
    * independent in that case. */
   if (format_plane_count == 1)
      plane_idx = 0;

   rsc->image = (struct pan_image){
      .mod_handler = pan_mod_get_handler(dev->arch, iprops->modifier),
      .props = *iprops,
   };
   rsc->image.planes[plane_idx] = &rsc->plane;

   if (!pan_image_layout_init(dev->arch, &rsc->image, plane_idx,
                              explicit_layout))
      return false;

   /* The rest of the resource planes will be initialized when we hit the first
    * plane. */
   if (plane_idx > 0 || format_plane_count == 1)
      return true;

   plane_idx = 1;
   for (struct panfrost_resource *plane = pan_resource(rsc->base.next);
        plane && plane_idx < ARRAY_SIZE(rsc->image.planes);
        plane = pan_resource(plane->base.next))
      rsc->image.planes[plane_idx++] = &plane->plane;

   assert(plane_idx == util_format_get_num_planes(iprops->format));

   for (struct panfrost_resource *plane = pan_resource(rsc->base.next);
        plane; plane = pan_resource(plane->base.next)) {
      memcpy(plane->image.planes, rsc->image.planes, sizeof(plane->image.planes));
   }

   return true;
}

#ifdef _WIN32
/* D3D 用户态驱动建共享线性纹理时的布局（d3d10umd 的 CreateSharedResource 调，单
 * mip 与多 mip 都经这里）。
 *
 * 单 mip、单层：第 0 级行距 = 一行块的字节数按 row_pitch_align 向上取整，行数是
 * 块行数（pan_resource_layout.h 的 pan_wddm_shared_linear_pitch），再以这个行距作
 * 显式布局（wsi_row_pitch_B）交 pan_image_layout_init 核对，总大小取它给出的数据
 * 大小（行距 × 块行数）。这是可扫描的一档：内核显示路径要求扫描缓冲的行距是
 * 256 字节的倍数（driver/dispout_calc.c 的 RkgDispCalcPrimaryPitch），对齐值由
 * 调用方给。打开方（panfrost_resource_from_handle）按私有数据里的行距走显式布局，
 * pan_mod.c 对块压缩格式按块行解释行距。
 *
 * 多 mip 或多层：隐式路线，pan_image_layout_init 不给显式约束（显式布局只收单级
 * 单层，pan_layout.c）：逐级累加各 mip 的 offset/stride，array_stride 按 64 B 取整
 * 乘层数，总大小再按 4096 取整；row_pitch_align 不参与（内核的 RkgSurfValidate 只
 * 描述单级单层的表面，这类分配不会被扫描）。这段只看 arch、format、modifier 与
 * 尺寸，不查硬件状态，同一份驱动在两个进程对同一模板算出的布局逐字节相同，打开方
 * （WDDM 模板路线）按同一模板重算后核"总大小不超过分配大小"，不信任私有数据里的
 * 行距。
 *
 * screen 只用来取 arch，调用点在共享分流之后（panfrost 屏）。mip 上限
 * MAX_MIP_LEVELS 作为最后的处理：d3d10umd 侧的形状判定（SharedAllocShapeOk）收 15 级。
 * 返回 false 时 *out_* 不写；单 mip 时 row_pitch_align 为 0 也返回 false。
 * 声明在调用方自写（extern "C"，与 d3d10umd 对 panfrost 其它入口的写法相同）。 */
bool
panfrost_wddm_shared_linear_layout(struct pipe_screen *pscreen,
                                   enum pipe_format format, unsigned width,
                                   unsigned height, unsigned last_level,
                                   unsigned array_size,
                                   uint32_t row_pitch_align,
                                   uint32_t *out_row_stride0,
                                   uint64_t *out_size)
{
   struct panfrost_device *dev = pan_device(pscreen);
   struct pan_image_layout_constraints explicit_layout = { 0 };
   const bool single = last_level == 0 && array_size == 1;

   if (last_level + 1 > MAX_MIP_LEVELS)
      return false;

   if (single) {
      uint64_t unused_size;

      if (!pan_wddm_shared_linear_pitch(
             util_format_get_stride(format, width),
             util_format_get_nblocksy(format, height), row_pitch_align,
             &explicit_layout.wsi_row_pitch_B, &unused_size))
         return false;
   }

   struct pan_image_plane plane;
   struct pan_image img = {
      .props = {
         .modifier = DRM_FORMAT_MOD_LINEAR,
         .format = format,
         .extent_px = { .width = width, .height = height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = last_level + 1,
         .array_size = array_size,
      },
      .mod_handler = pan_mod_get_handler(dev->arch, DRM_FORMAT_MOD_LINEAR),
   };
   img.planes[0] = &plane;

   if (!pan_image_layout_init(dev->arch, &img, 0,
                              single ? &explicit_layout : NULL))
      return false;

   *out_row_stride0 = plane.layout.slices[0].tiled_or_linear.row_stride_B;
   *out_size = plane.layout.data_size_B;
   return true;
}
#endif /* _WIN32 */

static bool
adjust_mtk_tiled_props(struct panfrost_resource *rsc,
                       struct pan_image_props *iprops, unsigned plane_idx,
                       struct pan_image_layout_constraints *explicit_layout)
{
   bool is_uv_plane =
      iprops->format == PIPE_FORMAT_R8G8_UNORM ||
      (iprops->format == PIPE_FORMAT_R8_G8B8_420_UNORM && plane_idx > 0);
   unsigned tile_w_px, tile_h_px, blksz_B;

   if (is_uv_plane) {
      tile_w_px = 8;
      tile_h_px = 16;
      blksz_B = 2;
      iprops->format = PIPE_FORMAT_R8G8_UNORM;
   } else {
      tile_w_px = 16;
      tile_h_px = 32;
      blksz_B = 1;
      iprops->format = PIPE_FORMAT_R8_UNORM;
   }

   /* SW detiling on MTK_TILED resources. This forces us to treat such
    * resources as linear images with:
    *    width = tile_width * tile_height
    *    height = (wsi_row_stride / (tile_width * blksize)) * (height /
    * tile_height)
    */
   iprops->extent_px.width = tile_w_px * tile_h_px;
   iprops->extent_px.height =
      (explicit_layout->wsi_row_pitch_B / (blksz_B * tile_w_px)) *
      DIV_ROUND_UP(rsc->base.height0, tile_h_px);

   /* Reject the import if the pitch is not aligned on a tile or if it's not
    * covering the resource width. */
   unsigned min_row_pitch_B = rsc->base.width0 * blksz_B;
   unsigned row_pitch_align_req_B = blksz_B * tile_w_px;

   if (explicit_layout->strict &&
       (explicit_layout->wsi_row_pitch_B % row_pitch_align_req_B != 0 ||
        explicit_layout->wsi_row_pitch_B < min_row_pitch_B))
      return false;

   /* Now adjust the row pitch. */
   explicit_layout->wsi_row_pitch_B = iprops->extent_px.width * blksz_B;
   return true;
}

static void
pan_resource_afbcp_restart(struct panfrost_resource *prsrc)
{
   assert(prsrc->base.array_size == 1);

   if (!prsrc->afbcp) {
      prsrc->afbcp = calloc(1, sizeof(struct pan_afbcp));
      return;
   }

   if (prsrc->afbcp->layout_bo) {
      panfrost_bo_unreference(prsrc->afbcp->layout_bo);
      prsrc->afbcp->layout_bo = NULL;
   }
   if (prsrc->afbcp->packed_bo) {
      panfrost_bo_unreference(prsrc->afbcp->packed_bo);
      prsrc->afbcp->packed_bo = NULL;
   }

   prsrc->afbcp->size = 0;
   prsrc->afbcp->ratio = 0.0f;
   prsrc->afbcp->nr_consecutive_reads = 0;
}

static void
pan_resource_afbcp_stop(struct panfrost_resource *prsrc)
{
   if (!prsrc->afbcp)
      return;

   if (prsrc->afbcp->layout_bo)
      panfrost_bo_unreference(prsrc->afbcp->layout_bo);
   if (prsrc->afbcp->packed_bo)
      panfrost_bo_unreference(prsrc->afbcp->packed_bo);

   free(prsrc->afbcp);
   prsrc->afbcp = NULL;
}

static void
panfrost_resource_destroy(struct pipe_screen *screen, struct pipe_resource *pt)
{
   MESA_TRACE_FUNC();

   struct panfrost_device *dev = pan_device(screen);
   struct panfrost_resource *rsrc = (struct panfrost_resource *)pt;

#ifdef _WIN32
   /* rk3588gpu-win：renderonly.c 在 Windows 不编；dev->ro 恒 NULL（pan_screen.c
    * :1114 只由 panfrost_wddm_screen_create 传 NULL 写入），scanout 恒 NULL */
   (void)dev;
#else
   if (rsrc->scanout)
      renderonly_scanout_destroy(rsrc->scanout, dev->ro);
#endif

   if (rsrc->shadow_image)
      pipe_resource_reference(
         (struct pipe_resource **)&rsrc->shadow_image, NULL);

   /* 只有 GPU 地址的平铺资源：放身份分配（kmod 随即按预留起点整段 Free）。
    * 身份分配不进批次的 BO 表，没有访问记录可等；GPU 空闲的等待由前端在销毁
    * 资源之前完成（panfrost_wddm_tile_wait_idle）。rsrc->bo 恒 NULL，下面的
    * 普通 BO 路径不走 */
   if (rsrc->gpu_va_bo) {
      if (rsrc->owns_label) {
         char *label = (char *)panfrost_bo_replace_label(
            rsrc->gpu_va_bo, "Destroyed tiled resource", false);

         free(label);
      }
      panfrost_bo_unreference(rsrc->gpu_va_bo);
      rsrc->gpu_va_bo = NULL;
   }

   if (rsrc->bo) {
      if (rsrc->owns_label) {
         /* The resource owns the label, which it dynamically allocated, so
          * it is safe to discard the const qualifier */
         char *rsrc_label = (char *)panfrost_bo_replace_label(rsrc->bo, "Destroyed resource", false);
         free(rsrc_label);
      }
      panfrost_bo_unreference(rsrc->bo);
   }

   pan_resource_afbcp_stop(rsrc);

   free(rsrc->index_cache);
   free(rsrc->damage.tile_map.data);

   util_range_destroy(&rsrc->valid_buffer_range);
   free(rsrc);
}

static int
panfrost_resource_import_bo(struct panfrost_resource *rsc,
                            struct panfrost_device *dev, int fd)
{
   if (!rsc)
      return -1;

   rsc->owns_label = false;

   rsc->bo = panfrost_bo_import(dev, fd);
   if (!rsc->bo)
      return -1;

   return 0;
}

#ifdef _WIN32
/* winsys_handle.type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION 的导入（d3d10umd 共享
 * 资源：创建方自有 + 打开方借来，都走这里）。size 与归属经 winsys_handle 带下来
 * （回调传输没有查分配大小的入口）。模板带 PIPE_RESOURCE_FLAG_UNMAPPABLE 时这块
 * 分配 CPU 映射不了（前端从分配的私有数据得知），BO 置 NO_MMAP，映射经暂存资源。
 * scanout_only 由打开方按分配的私有数据判定：只能放在扫描段的分配进驻留管理时
 * 固定取 1 s 宽限期，与 NO_MMAP 分开带下来。 */
static int
panfrost_resource_import_bo_wddm(struct panfrost_resource *rsc,
                                 struct panfrost_device *dev,
                                 const struct winsys_handle *whandle)
{
   if (!rsc)
      return -1;

   rsc->owns_label = false;

   rsc->bo = panfrost_bo_import_wddm(
      dev, (uint32_t)(uintptr_t)whandle->handle, whandle->size,
      whandle->wddm_owned != 0, whandle->wddm_hrt_resource,
      (rsc->base.flags & PIPE_RESOURCE_FLAG_UNMAPPABLE) != 0,
      whandle->wddm_scanout_only != 0);
   if (!rsc->bo)
      return -1;

   return 0;
}

/* WINSYS_HANDLE_TYPE_WIN32_HANDLE 的导入——按 NT 句柄打开共享分配。两种来源共用
 * 这一条：D3D11 建的共享纹理带表面描述（RKG_SURF_PRIV），建缓冲或线性二维纹理；
 * GL 互操作导出的分配没有表面描述（PanVK 导出），按句柄给出的布局导入。
 * 回来的 BO 不拥有底层分配：最后一次放只关本进程这次打开得到的句柄，对方的分配
 * 归建侧（与 Vulkan 驱动导入交换链纹理相同）。import 回填打开结果，调用方按
 * head_valid 分路。 */
static int
panfrost_resource_import_bo_shared_nt(struct panfrost_resource *rsc,
                                      struct panfrost_device *dev,
                                      const struct winsys_handle *whandle,
                                      struct pan_wddm_shared_import *import)
{
   if (!rsc)
      return -1;

   rsc->owns_label = false;

   rsc->bo = panfrost_bo_import_shared_nt(
      dev, whandle->handle, import,
      (rsc->base.flags & PIPE_RESOURCE_FLAG_UNMAPPABLE) != 0);
   if (!rsc->bo)
      return -1;

   return 0;
}

/* WINSYS_HANDLE_TYPE_SHARED 的导入——按 32 位全局共享句柄打开 D3D 用户态驱动
 * 建的共享分配（D3D10 的 MISC_SHARED 与 D3D9Ex 的 pSharedHandle 都是这一种）。
 *
 * 步骤与 NT 句柄一路相同：kmod 用 QueryResourceInfo + OpenResource2 打开、核对两
 * 级私有数据，回来的 BO 不拥有底层分配，最后一次放只关本进程这次打开的资源句柄。
 *
 * kmod 的入口交回的是 kmod 层的 BO（按分配句柄登记在句柄表里），gallium 层的 BO
 * 要经 panfrost_bo_import_wddm 建立。同一份分配已导入过时（同一 NV12 表面的第二个
 * 平面），kmod 的打开发现句柄表命中，立即关掉这次多余打开、复用同一块 BO；
 * gallium 层按句柄去重，所以两个平面资源引用同一块 BO，引用计数由 BO 自己管。
 * 这次调用从 kmod 拿到的引用在挂上 gallium 之后放掉，与 NT 句柄一路相同。 */
static int
panfrost_resource_import_bo_shared_global(struct panfrost_resource *rsc,
                                          struct panfrost_device *dev,
                                          const struct winsys_handle *whandle,
                                          struct pan_wddm_shared_surf *surf)
{
   struct pan_kmod_bo *kmod_bo;
   uint32_t h_allocation;

   if (!rsc)
      return -1;

   rsc->owns_label = false;

   kmod_bo = pan_wddm_kmod_bo_import_shared_global_handle(
      dev->kmod.dev, (uint32_t)(uintptr_t)whandle->handle, surf);
   if (!kmod_bo)
      return -1;

   h_allocation = pan_kmod_bo_handle(kmod_bo);
   rsc->bo = panfrost_bo_import_wddm(
      dev, h_allocation, surf->size, false, NULL,
      (rsc->base.flags & PIPE_RESOURCE_FLAG_UNMAPPABLE) != 0, false);
   /* 挂上 gallium 之后放掉这次打开拿到的引用；失败时也同样放掉 */
   pan_kmod_bo_put(kmod_bo);
   if (!rsc->bo)
      return -1;

   return 0;
}

/* 导入被拒时的原因行。写对象、句柄类型与句柄值、平面号、格式、模板的目标与格式、
 * 宽高、描述的行距、句柄给出的行距、偏移与修饰符、描述的修饰符、要的字节数与
 * 分配字节数；同一个原因第一次写全，之后只计数（每 1000 次补一行计数），避免
 * 重复行占满日志。 */
void
pan_resource_ext_mem_win32_log_reject(
   const struct pan_resource_ext_mem_win32_reject *reject)
{
   static simple_mtx_t lock = SIMPLE_MTX_INITIALIZER;
   static unsigned counts[PAN_RESOURCE_EXT_MEM_WIN32_STATUS_COUNT];
   const unsigned reason = (unsigned)reject->status;
   unsigned count;

   if (reason >= ARRAY_SIZE(counts))
      return;

   simple_mtx_lock(&lock);
   count = ++counts[reason];
   simple_mtx_unlock(&lock);

   if (count == 1) {
      mesa_loge("panfrost: shared handle import refused, object=%s "
                "handle_type=%s handle=0x%" PRIx64 " plane=%u dxgi_format=%u "
                "template=%ux%u target=%s format=%s imported=%ux%u "
                "pitch=%u handle_stride=%u handle_offset=%" PRIu64
                " handle_modifier=0x%016" PRIx64 " surface_modifier=0x%016"
                PRIx64 " wanted=%" PRIu64 " shared=%" PRIu64 ": %s",
                reject->object,
                pan_resource_ext_mem_win32_handle_type_name(reject->handle_type),
                reject->handle, reject->plane, reject->dxgi_format,
                reject->width, reject->height,
                pan_resource_ext_mem_win32_target_name(reject->target),
                util_format_name((enum pipe_format)reject->pipe_format),
                reject->imported_width, reject->imported_height, reject->pitch,
                reject->handle_stride, reject->handle_offset,
                reject->handle_modifier, reject->surface_modifier,
                reject->wanted, reject->shared,
                pan_resource_ext_mem_win32_status_name(reject->status));
   } else if ((count % 1000) == 0) {
      mesa_loge("panfrost: shared handle import refused for the same reason "
                "%u times, last object=%s handle_type=%s: %s",
                count, reject->object,
                pan_resource_ext_mem_win32_handle_type_name(reject->handle_type),
                pan_resource_ext_mem_win32_status_name(reject->status));
   }
}

/* 没有表面描述时的原因行。写对象、句柄与修饰符、目标、模板格式与采样数、宽高深、
 * 层数、级数、行距、偏移、要的字节数与分配字节数；同一个原因第一次写全，之后每
 * 1000 次补一行计数（与上面同口径）。 */
void
pan_resource_ext_mem_win32_log_reject_gl(
   const struct pan_resource_ext_mem_win32_gl_reject *reject)
{
   static simple_mtx_t lock = SIMPLE_MTX_INITIALIZER;
   static unsigned counts[PAN_RESOURCE_EXT_MEM_WIN32_STATUS_COUNT];
   const unsigned reason = (unsigned)reject->status;
   unsigned count;

   if (reason >= ARRAY_SIZE(counts))
      return;

   simple_mtx_lock(&lock);
   count = ++counts[reason];
   simple_mtx_unlock(&lock);

   if (count == 1) {
      mesa_loge("panfrost: shared handle layout import refused, object=%s "
                "handle=0x%" PRIx64 " modifier=0x%016" PRIx64
                " target=%s format=%s samples=%u %ux%ux%u array=%u mips=%u "
                "stride=%u offset=%" PRIu64 " wanted=%" PRIu64
                " shared=%" PRIu64 ": %s",
                reject->object, reject->handle, reject->modifier,
                pan_resource_ext_mem_win32_gl_target_name(reject->target),
                util_format_name((enum pipe_format)reject->pipe_format),
                reject->nr_samples, reject->width, reject->height,
                reject->depth, reject->array_size, reject->mip_levels,
                reject->pitch, reject->offset, reject->wanted, reject->shared,
                pan_resource_ext_mem_win32_status_name(reject->status));
   } else if ((count % 1000) == 0) {
      mesa_loge("panfrost: shared handle layout import refused for the same "
                "reason %u times, last object=%s handle=0x%" PRIx64 ": %s",
                count, reject->object, reject->handle,
                pan_resource_ext_mem_win32_status_name(reject->status));
   }
}

/* 头部无效、描述块带 VK_EXPORT 时的原因行。写对象、句柄与句柄类型、模板（目标、
 * 格式、采样数、宽高深、层数、级数）、描述块一侧（格式、宽高、层数、级数、采样数、
 * 布局类别、修饰符、行距、层距、起点、布局总长或缓冲字节数）、分配字节数，以及
 * 描述块核不过时它交回的字段名、原值与原因短语；同一个原因第一次写全，之后每 1000
 * 次补一行计数（与上面两支同口径）。 */
void
pan_resource_ext_mem_win32_log_reject_vk(
   const struct pan_resource_ext_mem_win32_vk_reject *reject)
{
   static simple_mtx_t lock = SIMPLE_MTX_INITIALIZER;
   static unsigned counts[PAN_RESOURCE_EXT_MEM_WIN32_STATUS_COUNT];
   const unsigned reason = (unsigned)reject->status;
   unsigned count;

   if (reason >= ARRAY_SIZE(counts))
      return;

   simple_mtx_lock(&lock);
   count = ++counts[reason];
   simple_mtx_unlock(&lock);

   if (count == 1) {
      mesa_loge("panfrost: shared handle vulkan layout import refused, "
                "object=%s handle_type=%s handle=0x%" PRIx64 " "
                "template=%s %s %ux%ux%u samples=%u array=%u mips=%u "
                "desc=%ux%u layers=%u mips=%u samples=%u dxgi_format=%u "
                "layout_class=%u modifier=0x%016" PRIx64
                " row_pitch=%" PRIu64 " slice_pitch=%" PRIu64
                " offset=%" PRIu64 " wanted=%" PRIu64
                " buffer_byte_size=%" PRIu64 " shared=%" PRIu64
                " desc_field=%s desc_value=%" PRIu64 " desc_reason=%s: %s",
                reject->object,
                pan_resource_ext_mem_win32_handle_type_name(reject->handle_type),
                reject->handle,
                pan_resource_ext_mem_win32_gl_target_name(reject->target),
                util_format_name((enum pipe_format)reject->pipe_format),
                reject->width, reject->height, reject->depth,
                reject->nr_samples, reject->array_size, reject->mip_levels,
                reject->desc_width, reject->desc_height, reject->desc_layers,
                reject->desc_mip_levels, reject->desc_sample_count,
                reject->dxgi_format, reject->layout_class, reject->modifier,
                reject->row_pitch, reject->slice_pitch, reject->offset,
                reject->wanted, reject->buffer_byte_size, reject->shared,
                reject->field != NULL ? reject->field : "none", reject->value,
                reject->reason != NULL ? reject->reason : "none",
                pan_resource_ext_mem_win32_status_name(reject->status));
   } else if ((count % 1000) == 0) {
      mesa_loge("panfrost: shared handle vulkan layout import refused for the "
                "same reason %u times, last object=%s handle=0x%" PRIx64 ": %s",
                count, reject->object, reject->handle,
                pan_resource_ext_mem_win32_status_name(reject->status));
   }
}

/* 设资源属主（分配日志的 hD3DAllocation = D3D 资源的
 * hResource.pDrvPrivate）。属主记在 kmod 的登记记录里，跟着 BO 走：资源换 BO
 * （带丢弃的映射、改修饰符不建影子）时新 BO 靠 pan_wddm_kmod_bo_owner / _set_owner
 * 继承它。前端在建设备、建 / 开 / 毁资源与轮换身份时调；BO 还没建好
 * （rsrc->bo 为空）时什么都不做。 */
void
panfrost_resource_set_owner(struct panfrost_resource *rsrc, uint64_t h_d3d)
{
   if (!rsrc || !rsrc->bo)
      return;

   pan_wddm_kmod_bo_set_owner(rsrc->bo->dev->kmod.dev, rsrc->bo->kmod_bo, h_d3d,
                              false);
}

/* 改资源 BO 销毁时交给 Deallocate2 的运行时资源句柄（D3D10/11 前端轮换交换链
 * 缓冲身份之后调，理由见 pan_wddm_kmod.h 的 pan_wddm_kmod_bo_set_rt_resource）。
 * 同一分配的各个平面别名按句柄去重为同一个 kmod BO，改一次即可。返回 false：
 * BO 还没建好，或 BO 不是带运行时资源句柄的自有导入。 */
bool
panfrost_resource_set_rt_resource(struct panfrost_resource *rsrc,
                                  void *h_rt_resource)
{
   if (!rsrc || !rsrc->bo)
      return false;

   return pan_wddm_kmod_bo_set_rt_resource(rsrc->bo->kmod_bo, h_rt_resource);
}

/* 运行时即将回收 h_rt_resource：仍以它为销毁句柄的自有 BO 改为按句柄表销毁
 * （pan_wddm_kmod.h 的 pan_wddm_kmod_dev_forget_rt_resource）。回改了的块数。 */
unsigned
panfrost_wddm_forget_rt_resource(struct pipe_screen *pscreen, void *h_rt_resource)
{
   if (!pscreen)
      return 0;

   return pan_wddm_kmod_dev_forget_rt_resource(pan_device(pscreen)->kmod.dev,
                                               h_rt_resource);
}

/* 读资源 BO 当前的销毁句柄；BO 还没建好或不是带句柄的自有导入时返回 NULL。 */
void *
panfrost_resource_get_rt_resource(struct panfrost_resource *rsrc)
{
   if (!rsrc || !rsrc->bo)
      return NULL;

   return pan_wddm_kmod_bo_rt_resource(rsrc->bo->kmod_bo);
}

/* 把资源的 BO 标为可显示分配（翻页模型交换链的后备缓冲与主表面）。D3D10/11 前端
 * 建带 MISC_DISPLAYABLE_SURFACE 的资源时调一次；写这块 BO 的批在提交时把分配句柄
 * 填进 WrittenPrimaries（pan_csf.c 的 csf_collect_written_primaries）。标记在分配
 * 上，运行时轮换资源身份不影响；同一分配的各个平面别名是同一个 kmod BO。BO 还没
 * 建好时不做。 */
void
panfrost_wddm_mark_displayable(struct pipe_resource *pres)
{
   struct panfrost_resource *rsrc = pan_resource(pres);

   if (!rsrc || !rsrc->bo)
      return;

   pan_wddm_kmod_bo_set_displayable(rsrc->bo->kmod_bo);
}
#endif

/* SetResourceMinLOD 的值记在资源上（不分平台；其它
 * 平台没有调用方）。缓冲没有 mip 链，值无处生效，照记不拦——值什么时候
 * 写进来都行，纹理描述符在建（含 panfrost_update_sampler_view 发现下限
 * 变了重建）时才取。取值不在这里夹：视图的第一级与级数在描述符一侧才知道
 *（pan_min_lod_view_space / pan_min_lod_descriptor）。 */
void
panfrost_resource_set_min_lod(struct pipe_resource *pres, float min_lod)
{
   if (!pres)
      return;

   pan_resource(pres)->min_lod = min_lod;
}

#ifdef _WIN32
/* 资源级让出与收回的实现。公共顺序与判定在
 * pan_resource.h 的 pan_resource_offer_bos / pan_resource_reclaim_rsrc，这里
 * 只把 BO 级入口与批次提交接过去。
 *
 * DXGI 入口拿到的优先级原样传到 VidMm；BO 缓存钩子照旧传 LOW。
 * 共享 BO 不让出：导入的 BO 带 PAN_BO_SHARED，另一个进程或另一个资源还在用它，
 * 让出后 VidMm 可能把它丢弃。共享资源的同步由应用持键控互斥后自行处理，
 * 驱动判断不了，所以按拒绝处理。
 */

struct panfrost_resource_offer_call {
   struct panfrost_context *ctx;
   struct panfrost_resource *rsrc;
};

static void
panfrost_resource_offer_flush(void *opaque)
{
   struct panfrost_resource_offer_call *call = opaque;

   /* 引用它的批次要先提交：VidMm 只排在已提交的工作之后 */
   panfrost_flush_batches_accessing_rsrc(call->ctx, call->rsrc,
                                         "OfferResources");
}

static void
panfrost_resource_offer_unmap(UNUSED void *opaque, struct panfrost_bo *bo)
{
   /* kmod 在调传输层之前就丢整 BO 的 Lock2 映射，这一层缓存
    * 的 CPU 指针随之失效；让出成功与失败都一样，不能留。 */
   bo->ptr.cpu = NULL;
}

static bool
panfrost_resource_offer_one(UNUSED void *opaque, struct panfrost_bo *bo,
                            unsigned priority)
{
   return pan_wddm_kmod_bo_offer(bo->dev->kmod.dev, bo->kmod_bo, priority);
}

static int
panfrost_resource_reclaim_one(UNUSED void *opaque, struct panfrost_bo *bo)
{
   return (int)pan_wddm_kmod_bo_reclaim(bo->dev->kmod.dev, bo->kmod_bo);
}

static const struct pan_resource_offer_ops panfrost_resource_offer_ops = {
   .flush = panfrost_resource_offer_flush,
   .unmap = panfrost_resource_offer_unmap,
   .offer = panfrost_resource_offer_one,
   .reclaim = panfrost_resource_reclaim_one,
};

bool
panfrost_resource_offer(struct pipe_context *pctx,
                        struct panfrost_resource *rsrc, unsigned priority)
{
   struct panfrost_resource_offer_call call = {
      .ctx = pan_context(pctx),
      .rsrc = rsrc,
   };
   struct pan_resource_bo_set set;
   struct pan_resource_offer_outcome out;

   if (priority < PAN_RESOURCE_OFFER_MIN_PRIORITY ||
       priority > PAN_RESOURCE_OFFER_MAX_PRIORITY) {
      static bool logged = false;

      if (!logged) {
         logged = true;
         mesa_loge("panfrost: offer refused, rsc=%p priority=%u out of %u..%u, "
                   "the BO-level offer was not called", (void *)rsrc, priority,
                   PAN_RESOURCE_OFFER_MIN_PRIORITY,
                   PAN_RESOURCE_OFFER_MAX_PRIORITY);
      }
      return false;
   }

   /* 平铺资源本身运行时不让出（规格 5.9.2.7）：它的身份分配只有地址，
    * 内容在平铺池的分配里，池的让出由池那条路径做 */
   if (rsrc->gpu_va_only) {
      static bool logged = false;

      if (!logged) {
         logged = true;
         mesa_loge("panfrost: offer refused, rsc=%p gpu_va_only=1 gpu=0x%" PRIx64
                   ", it has no offerable allocation; a tiled resource itself "
                   "is never offered", (void *)rsrc, rsrc->gpu_va);
      }
      return false;
   }

   pan_resource_collect_bos(rsrc, &set);

   for (unsigned i = 0; i < PAN_RESOURCE_BO_SLOTS; i++) {
      struct panfrost_bo *bo = set.bo[i];

      if (!bo || !(bo->flags & PAN_BO_SHARED))
         continue;

      {
         static bool logged = false;

         if (!logged) {
            logged = true;
            mesa_loge("panfrost: offer refused, rsc=%p bo=%p alloc=0x%zx slot=%s "
                      "is shared, the resource is left resident", (void *)rsrc,
                      (void *)bo, panfrost_bo_handle(bo),
                      pan_resource_bo_slot_name(i));
         }
      }
      return false;
   }

   out = pan_resource_offer_bos(&set, &panfrost_resource_offer_ops, &call,
                                priority);

   if (out.failed) {
      static bool logged = false;

      if (!logged) {
         logged = true;
         mesa_loge("panfrost: offer failed, rsc=%p bo=%p alloc=0x%zx slot=%s "
                   "priority=%u, %u of the resource's BOs were not offered "
                   "(the pan_wddm_kmod line has the NTSTATUS)", (void *)rsrc,
                   (void *)out.first_failed,
                   panfrost_bo_handle(out.first_failed),
                   pan_resource_bo_slot_name(out.first_failed_slot), priority,
                   out.failed);
      }
   }

   return out.failed == 0;
}

/* 资源当前的 BO 块数（六个槽位里非空的个数）。DXGI 入口的让出
 * 日志按它报"让出了几块 BO"；前端只把这个数写进日志，不引 panfrost 的资源布局。
 * 资源没有 BO 时返回 0。 */
unsigned
panfrost_resource_bo_count(struct panfrost_resource *rsrc)
{
   struct pan_resource_bo_set set;
   unsigned n = 0;

   if (!rsrc)
      return 0;

   pan_resource_collect_bos(rsrc, &set);

   for (unsigned i = 0; i < PAN_RESOURCE_BO_SLOTS; i++)
      n += set.bo[i] ? 1u : 0u;

   return n;
}

bool
panfrost_resource_reclaim(struct panfrost_resource *rsrc)
{
   struct pan_resource_reclaim_outcome out;

   /* 平铺资源本身没让出过，也就没有内容要收回；池的收回由池那条路径做 */
   if (rsrc->gpu_va_only) {
      static bool logged = false;

      if (!logged) {
         logged = true;
         mesa_loge("panfrost: reclaim refused, rsc=%p gpu_va_only=1 gpu=0x%" PRIx64
                   ", it was never offered; a tiled resource itself is never "
                   "offered", (void *)rsrc, rsrc->gpu_va);
      }
      return false;
   }

   out = pan_resource_reclaim_rsrc(rsrc, &panfrost_resource_offer_ops, NULL);

   if (out.failed) {
      static bool logged = false;

      if (!logged) {
         logged = true;
         mesa_loge("panfrost: reclaim failed, rsc=%p bo=%p alloc=0x%zx slot=%s, "
                   "the resource's contents are treated as discarded (the "
                   "pan_wddm_kmod line has the reason)", (void *)rsrc,
                   (void *)out.first_failed,
                   panfrost_bo_handle(out.first_failed),
                   pan_resource_bo_slot_name(out.first_failed_slot));
      }
   }

   return out.discarded;
}
#endif

static const char *
panfrost_resource_type_str(struct panfrost_resource *rsrc)
{
   /* Guess a label based on the bind */
   unsigned bind = rsrc->base.bind;
   const char *type = (bind & PIPE_BIND_INDEX_BUFFER)     ? "Index buffer"
                      : (bind & PIPE_BIND_SCANOUT)        ? "Scanout"
                      : (bind & PIPE_BIND_DISPLAY_TARGET) ? "Display target"
                      : (bind & PIPE_BIND_SHARED)         ? "Shared resource"
                      : (bind & PIPE_BIND_RENDER_TARGET)  ? "Render target"
                      : (bind & PIPE_BIND_DEPTH_STENCIL)
                         ? "Depth/stencil buffer"
                      : (bind & PIPE_BIND_SAMPLER_VIEW)    ? "Texture"
                      : (bind & PIPE_BIND_VERTEX_BUFFER)   ? "Vertex buffer"
                      : (bind & PIPE_BIND_CONSTANT_BUFFER) ? "Constant buffer"
                      : (bind & PIPE_BIND_GLOBAL)          ? "Global memory"
                      : (bind & PIPE_BIND_SHADER_BUFFER)   ? "Shader buffer"
                      : (bind & PIPE_BIND_SHADER_IMAGE)    ? "Shader image"
                                                           : "Other resource";
   return type;
}

static char *
panfrost_resource_new_label(struct panfrost_resource *rsrc,
                            uint64_t modifier,
                            const char *user_label)
{
   char *new_label = NULL;

   asprintf(&new_label,
            "%s format=%s extent=%ux%ux%u array_size=%u mip_count=%u samples=%u modifier=0x%"PRIx64"%s%s",
            panfrost_resource_type_str(rsrc),
            util_format_short_name(rsrc->base.format),
            rsrc->base.width0, rsrc->base.height0, rsrc->base.depth0,
            rsrc->base.array_size, rsrc->base.last_level,
            rsrc->base.nr_storage_samples, modifier,
            user_label ? " user_label=" : "",
            user_label ? : "");

   return new_label;
}

static bool
strict_import(struct panfrost_device *dev, uint64_t mod,
              enum pipe_format format)
{
   if (dev->debug & PAN_DBG_STRICT_IMPORT)
      return true;

   /* AFBC(YUV) has been introduced after the stricter import rules, let's
    * make them strict by default. */
   if (drm_is_afbc(mod) && pan_format_is_yuv(format) && !dev->relaxed_afbc_yuv_imports)
      return true;

   /* Linear and u-tiled imports have always been strict. The only ones that
    * were lax are AFBC, AFRC and MTK_TILED. Make sure we encourage new
    * modifiers to enforce strict rules by default. */
   return !(drm_is_afbc(mod) || drm_is_afrc(mod) || drm_is_mtk_tiled(mod));
}

static struct pipe_resource *
panfrost_resource_from_handle(struct pipe_screen *pscreen,
                              const struct pipe_resource *templat,
                              struct winsys_handle *whandle, unsigned usage)
{
   struct panfrost_device *dev = pan_device(pscreen);
   struct panfrost_resource *rsc;
   struct pipe_resource *prsc;

#ifdef _WIN32
   /* 多认两种共享句柄型（NT 句柄与 32 位全局共享句柄，都是 explicit 线性布局，
    * 行距与起点从导入侧的私有数据来）与 WDDM 分配句柄型（explicit 线性布局，
    * stride 从 winsys_handle.stride 来；modifier 恒线性由前端保证）。FD 那一格
    * 在 Windows 上是 NT 句柄（WINSYS_HANDLE_TYPE_WIN32_HANDLE）。 */
   assert(whandle->type == WINSYS_HANDLE_TYPE_WIN32_HANDLE ||
          whandle->type == WINSYS_HANDLE_TYPE_SHARED ||
          whandle->type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION);
#else
   assert(whandle->type == WINSYS_HANDLE_TYPE_FD);
#endif

   rsc = CALLOC_STRUCT(panfrost_resource);
   if (!rsc)
      return NULL;

   prsc = &rsc->base;

   *prsc = *templat;

   pipe_reference_init(&prsc->reference, 1);
   util_range_init(&rsc->valid_buffer_range);
   prsc->screen = pscreen;

   uint64_t mod = whandle->modifier == DRM_FORMAT_MOD_INVALID
                     ? DRM_FORMAT_MOD_LINEAR
                     : whandle->modifier;
   /* 布局用的行距与起点。NT 句柄与全局句柄两条共享导入路取自导入侧的私有数据
    * （NV12 平面导入的起点是色度平面的偏移），其余类型照 winsys_handle */
   uint32_t wsi_row_pitch = whandle->stride;
   uint64_t wsi_offset = whandle->offset;

   /* 有没有按没有表面描述的 GL 一路导入；建出布局之后再与共用布局函数逐项核对。 */
   bool gl_layout_import = false;
#ifdef _WIN32
   struct pan_image_layout gl_layout = { 0 };
   /* 有没有按描述块（PanVK 导出的分配，flags 带 VK_EXPORT）还原：显式行距、
    * 级数与层数、以及建出布局之后与共用布局函数的核对都跟着它走。计划与重算的
    * 布局在这里声明，分路的 if 里赋值，建完之后还要用。 */
   bool vk_desc_import = false;
   bool vk_desc_image = false;
   struct pan_image_layout vk_desc_layout = { 0 };
   struct pan_resource_ext_mem_win32_vk_plan vk_plan;
   enum pan_resource_ext_mem_win32_status vk_plan_status =
      PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC;
#endif

#ifdef _WIN32
   /* WINSYS_HANDLE_TYPE_WIN32_HANDLE 是 NT 句柄，WINSYS_HANDLE_TYPE_SHARED 在
    * Windows 上是 32 位全局共享句柄：两者导入 D3D 用户态驱动建的共享分配，建缓冲、
    * 线性二维纹理或 NV12 的一个平面。判定次序：句柄类型 → 句柄非空（NT 句柄与
    * 全局句柄各按自己的位宽判）→ 两种来源都不收的目标（在打开分配之前拒）→
    * 打开分配 → 按打开结果分路。有表面描述的一路在打开之后按目标、级数与层数判
    * （GL 一路收的目标比这里多，所以不能在打开前按描述口径拒），再核句柄与描述
    * 一致、格式、行距与大小；没有表面描述的一路按目标、采样数、级数与层数、
    * 修饰符、格式、行距、布局、偏移与大小判。每步拒绝都写对象、字段与取值。
    *
    * d3d10umd 的源码里没有 WINSYS_HANDLE_TYPE_SHARED 的写法，它传 WDDM 分配句柄
    * （另有一处按 WIN32 句柄传内核资源句柄），所以全局共享句柄这一支对它不可达。 */
   const bool shared_nt = whandle->type == WINSYS_HANDLE_TYPE_WIN32_HANDLE;
   const bool shared_global = whandle->type == WINSYS_HANDLE_TYPE_SHARED;
   struct pan_resource_ext_mem_win32_reject reject = {
      .object = "resource_from_handle",
      .handle = (uint64_t)(uintptr_t)whandle->handle,
      .handle_type = whandle->type,
      .plane = whandle->plane,
      .pipe_format = templat->format,
      .target = templat->target,
      .width = templat->width0,
      .height = templat->height0,
      .handle_stride = whandle->stride,
      .handle_offset = whandle->offset,
      .handle_modifier = whandle->modifier,
   };

   if (shared_nt || shared_global) {
      enum pan_resource_ext_mem_win32_status status =
         pan_resource_ext_mem_win32_check_handle_type(whandle->type);

      if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
         status = shared_nt
                     ? pan_resource_ext_mem_win32_check_handle(
                          (uint64_t)(uintptr_t)whandle->handle)
                     : pan_resource_ext_mem_win32_check_global_handle(
                          (uint64_t)(uintptr_t)whandle->handle);
      }
      /* 两种来源都不收的目标：打开分配之前按"有表面描述"一路的原因拒，不为一条
       * 没有可能导入的请求打开分配。其余目标要等打开回来的 head_valid 决定走哪
       * 一路（GL 互操作导出的分配没有表面描述）。 */
      if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
          pan_resource_ext_mem_win32_check_gl_target(templat->target) !=
             PAN_RESOURCE_EXT_MEM_WIN32_OK) {
         status = pan_resource_ext_mem_win32_check_target(templat->target);
      }

      if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
         reject.status = status;
         pan_resource_ext_mem_win32_log_reject(&reject);
         panfrost_resource_destroy(pscreen, &rsc->base);
         return NULL;
      }

      /* 有表面描述的一路先按目标、级数与层数判。失败时先不拒：
       * 这块分配可能没有表面描述（GL 一路收二维多级 mip 与数组、三维、立方体），
       * 打开回来的 head_valid 才是分流的依据。 */
      enum pan_resource_ext_mem_win32_status desc_status =
         pan_resource_ext_mem_win32_check_target(templat->target);
      if (desc_status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
         desc_status = pan_resource_ext_mem_win32_check_layers(
            templat->last_level, templat->array_size, templat->nr_samples,
            templat->depth0);
      }

      /* 打开失败时 kmod 侧已写出句柄、哪次调用与返回码，这里不重复 */
      struct pan_wddm_shared_surf global_surf = { 0 };
      struct pan_wddm_shared_import import = { 0 };
      const int ret = shared_nt
                         ? panfrost_resource_import_bo_shared_nt(rsc, dev,
                                                                whandle, &import)
                         : panfrost_resource_import_bo_shared_global(
                              rsc, dev, whandle, &global_surf);
      if (ret) {
         panfrost_resource_destroy(pscreen, &rsc->base);
         return NULL;
      }

      const struct pan_wddm_shared_surf *surf =
         shared_nt ? &import.surf : &global_surf;
      /* GL 互操作导出的分配没有 RKG_SURF_PRIV（PanVK 导出）；全局共享句柄的
       * 两路都来自 D3D 用户态驱动，一定有表面描述。 */
      const bool has_desc = !shared_nt || import.head_valid;

      if (has_desc) {
         if (desc_status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            reject.status = desc_status;
            pan_resource_ext_mem_win32_log_reject(&reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return NULL;
         }

         reject.dxgi_format = surf->format;
         reject.imported_width = surf->width;
         reject.imported_height = surf->height;
         reject.pitch = surf->pitch;
         reject.surface_modifier = surf->modifier;
         reject.shared = surf->size;

         /* 句柄给出的布局要与描述一致：有描述的一路布局以描述为准。调用方不给
          * 这些字段时（外部内存与 D3D11 共享一路传 0）照旧。 */
         status = pan_resource_ext_mem_win32_check_desc_layout(
            whandle->stride, whandle->offset, whandle->modifier, surf->pitch,
            surf->modifier);
         if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            reject.status = status;
            pan_resource_ext_mem_win32_log_reject(&reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return NULL;
         }

         if (surf->format == PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12) {
            /* NV12 按平面导入：一张表面分两次导入（plane 0 亮度、plane 1 色度），
             * 两个资源引用同一块 BO。模板的格式、宽高按该平面核。 */
            uint64_t plane_offset_B = 0;
            uint32_t plane_width = 0;
            uint32_t plane_height = 0;
            uint32_t plane_format = 0;

            status = templat->target == PIPE_TEXTURE_2D
                        ? PAN_RESOURCE_EXT_MEM_WIN32_OK
                        : PAN_RESOURCE_EXT_MEM_WIN32_NV12_TARGET_UNSUPPORTED;
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
               status = pan_resource_ext_mem_win32_nv12_plane(
                  surf->width, surf->height, surf->pitch, surf->bind_flags,
                  whandle->plane, &plane_offset_B, &plane_width, &plane_height,
                  &plane_format);
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               reject.imported_width = plane_width;
               reject.imported_height = plane_height;
               status = pan_resource_ext_mem_win32_check_plane_format(
                  templat->format, plane_format);
            }
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
               status = pan_resource_ext_mem_win32_check_extent(
                  templat->width0, templat->height0, plane_width, plane_height);
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               reject.wanted = pan_resource_ext_mem_win32_nv12_plane_end(
                  surf->height, surf->pitch, surf->bind_flags, whandle->plane);
               status = pan_resource_ext_mem_win32_check_plane_size(
                  reject.wanted, surf->size);
            }
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               /* 行距照表面的 Pitch，起点写色度平面的偏移：布局从它开始算，
                * 不另开一份 BO */
               wsi_row_pitch = (uint32_t)surf->pitch;
               wsi_offset = plane_offset_B;
               mod = DRM_FORMAT_MOD_LINEAR;
            }
         } else {
            /* 8 种线性格式只有平面 0：plane 非 0 时按拒绝处理，不按半宽半高重算 */
            status =
               pan_resource_ext_mem_win32_check_plane(surf->format, whandle->plane);
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
                templat->target == PIPE_BUFFER) {
               /* 缓冲不看行距与格式：对象大小就是资源的宽度 */
               reject.wanted = templat->width0;
               status = pan_resource_ext_mem_win32_check_size(templat->width0,
                                                              surf->size);
            } else if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               status = pan_resource_ext_mem_win32_check_texture(
                  surf->format, surf->width, surf->pitch);
               if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
                  status = pan_resource_ext_mem_win32_check_extent(
                     templat->width0, templat->height0, surf->width, surf->height);
               if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
                  reject.wanted = (uint64_t)surf->pitch * surf->height;
                  status = pan_resource_ext_mem_win32_check_size(reject.wanted,
                                                                 surf->size);
               }
            }
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               /* 行距与大小以导入侧核过的描述为准；缓冲让布局按宽度自己算行距 */
               wsi_row_pitch =
                  (templat->target == PIPE_BUFFER) ? 0 : (uint32_t)surf->pitch;
               mod = DRM_FORMAT_MOD_LINEAR;
            }
         }

         if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            reject.status = status;
            pan_resource_ext_mem_win32_log_reject(&reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return NULL;
         }
      } else if ((vk_plan_status = pan_resource_ext_mem_win32_plan_vk_export(
                     shared_nt ? import.res_priv : NULL,
                     shared_nt ? import.res_priv_size : 0, surf->size,
                     &vk_plan)) != PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC) {
         /* 头部无效、资源级私有数据里带本驱动（PanVK）导出的描述块（flags 带
          * VK_EXPORT）：按描述块还原资源与布局（A6.11）。
          *
          * 次序：描述块算还原计划（纯函数，判定见
          * pan_resource_ext_mem_win32.h 的 plan_vk_export）→ 与模板逐项核（目标、
          * 级数、层数、采样数、宽高、格式块几何）→ 大小 → 按创建方同一份
          * pan_wddm_shared_layout 重算布局、与描述块记的行距、层距、起点与总长
          * 逐值核对（pan_wddm_shared_layout_check，三个打开方共用的那一份）。
          * 描述块在就是这份分配的真实布局来源，任何一处不符都拒绝整次导入，不
          * 退回 GL 一路：退回后按句柄给的行距重算会读错布局。
          *
          * 描述块记的修饰符真的用上（线性、16x16 交错、AFBC 0x51），不再一律
          * 写成 DRM_FORMAT_MOD_LINEAR；表外的类别与修饰符在计划里已经被拒绝。 */
         struct pan_resource_ext_mem_win32_vk_reject vk_reject = {
            .object = "resource_from_handle",
            .handle = (uint64_t)(uintptr_t)whandle->handle,
            .handle_type = whandle->type,
            .target = templat->target,
            .pipe_format = templat->format,
            .width = templat->width0,
            .height = templat->height0,
            .depth = templat->depth0,
            .array_size = templat->array_size,
            .mip_levels = templat->last_level + 1,
            .nr_samples = templat->nr_samples,
            .dxgi_format = vk_plan.dxgi_format,
            .desc_width = vk_plan.width,
            .desc_height = vk_plan.height,
            .desc_layers = vk_plan.depth_or_layers,
            .desc_mip_levels = vk_plan.mip_levels,
            .desc_sample_count = vk_plan.sample_count,
            .layout_class = vk_plan.layout_class,
            .modifier = vk_plan.modifier,
            .row_pitch = vk_plan.row_pitch,
            .slice_pitch = vk_plan.slice_pitch,
            .offset = vk_plan.offset_B,
            .wanted = vk_plan.image_size,
            .buffer_byte_size = vk_plan.buffer_byte_size,
            .shared = surf->size,
            .field = vk_plan.field,
            .value = vk_plan.value,
            .reason = vk_plan.reason,
         };
         /* 显式行距只对单级、单层、单平面的二维图像生效，与共用布局函数的
          * use_explicit 条件相同；多级 mip 与多层走隐式布局（创建方按同一组属性
          * 排的层距，重算后与描述块逐值核对）。缓冲不给行距，按宽度算。 */
         const uint32_t vk_explicit_stride =
            vk_plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D &&
                  vk_plan.mip_levels == 1 && vk_plan.depth_or_layers == 1
               ? (uint32_t)vk_plan.row_pitch
               : 0;

         if (vk_plan_status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
            vk_plan_status = pan_resource_ext_mem_win32_check_vk_template(
               &vk_plan, templat->target, templat->width0, templat->height0,
               templat->depth0, templat->array_size, templat->last_level,
               templat->nr_samples,
               util_format_get_blockwidth(templat->format),
               util_format_get_blockheight(templat->format),
               util_format_get_blocksize(templat->format));
         if (vk_plan_status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
            vk_plan_status = pan_resource_ext_mem_win32_check_vk_size(
               &vk_plan, templat->width0, surf->size);

         if (vk_plan_status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             vk_plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D) {
            const struct pan_wddm_shared_desc *vk_desc =
               (const struct pan_wddm_shared_desc *)((const uint8_t *)
                                                        import.res_priv +
                                                     PAN_WDDM_SHARED_HEAD_BYTES);
            struct pan_wddm_shared_layout_facts vk_facts;
            struct pan_wddm_shared_diff vk_diff;

            if (!pan_wddm_shared_layout(
                   dev->arch, templat->format, MALI_TEXTURE_DIMENSION_2D,
                   templat->width0, templat->height0, templat->array_size,
                   templat->last_level + 1, vk_plan.modifier,
                   vk_explicit_stride, &vk_desc_layout)) {
               /* 共用布局函数自己写了原因行（架构、格式、修饰符与格式不配） */
               vk_plan_status =
                  PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_UNSUPPORTED;
            } else {
               (void)pan_wddm_shared_layout_facts_of(
                  dev->arch, templat->format, vk_plan.modifier,
                  templat->array_size, 1, &vk_desc_layout, NULL, &vk_facts);
               if (!pan_wddm_shared_layout_check(vk_desc, &vk_facts,
                                                 &vk_diff)) {
                  /* 描述块记的布局与本进程重算的不是逐值相同：写第一处差异
                   * 的字段、描述块的值与原因短语 */
                  vk_plan_status =
                     PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_MISMATCH;
                  vk_reject.field = vk_diff.field;
                  vk_reject.value = vk_diff.recorded;
                  vk_reject.reason = vk_diff.reason;
               }
            }
         }

         if (vk_plan_status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            vk_reject.status = vk_plan_status;
            pan_resource_ext_mem_win32_log_reject_vk(&vk_reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return NULL;
         }

         vk_desc_import = true;
         vk_desc_image =
            vk_plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D;
         wsi_row_pitch = vk_explicit_stride;
         wsi_offset = vk_plan.offset_B;
         mod = vk_plan.modifier;
      } else {
         /* 没有本驱动导出的描述块（GL 互操作导出的分配，以及只有 56 字节头部的
          * D3D11 共享纹理）：按 winsys_handle 给出的行距、偏移、修饰符与模板算
          * 布局。判定次序：目标 → 采样数、级数与层数 → 修饰符 → 格式（平面数与
          * 屏能否建）→ 线性行距 → 布局 → 偏移 → 大小；打开分配是分流的依据，
          * 已在上一步完成。这一路的行为与加描述块还原路之前逐字节相同。 */
         struct pan_resource_ext_mem_win32_gl_reject gl_reject = {
            .object = "resource_from_handle",
            .handle = (uint64_t)(uintptr_t)whandle->handle,
            .modifier = whandle->modifier,
            .target = templat->target,
            .pipe_format = templat->format,
            .width = templat->width0,
            .height = templat->height0,
            .depth = templat->depth0,
            .array_size = templat->array_size,
            .mip_levels = templat->last_level + 1,
            .nr_samples = templat->nr_samples,
            .pitch = whandle->stride,
            .offset = whandle->offset,
            .shared = surf->size,
         };
         const enum mali_texture_dimension gl_dim =
            panfrost_translate_texture_dimension(templat->target);
         const uint32_t gl_depth_or_layers =
            templat->target == PIPE_TEXTURE_3D ? templat->depth0
                                               : templat->array_size;
         /* 显式行距只对单级、单层、单采样二维（含矩形）生效，与共用布局函数的
          * use_explicit 条件相同；其余形状走隐式布局，从分配起点排。 */
         const bool gl_explicit_2d =
            (templat->target == PIPE_TEXTURE_2D ||
             templat->target == PIPE_TEXTURE_RECT) &&
            templat->last_level == 0 && templat->array_size == 1 &&
            templat->depth0 == 1 && templat->nr_samples <= 1;
         const uint32_t gl_explicit_stride =
            gl_explicit_2d ? whandle->stride : 0;

         status = pan_resource_ext_mem_win32_check_gl_target(templat->target);
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            status = pan_resource_ext_mem_win32_check_gl_levels(
               templat->target, templat->last_level + 1, gl_depth_or_layers,
               templat->array_size, templat->nr_samples);
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
            status = pan_resource_ext_mem_win32_check_gl_modifier(mod);
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             util_format_get_num_planes(templat->format) != 1) {
            status = PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_PLANES;
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             templat->target != PIPE_BUFFER &&
             !pscreen->is_format_supported(
                pscreen, templat->format, templat->target,
                MAX2(templat->nr_samples, 1), MAX2(templat->nr_samples, 1),
                templat->bind)) {
            status = PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_NOT_SUPPORTED;
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             mod == DRM_FORMAT_MOD_LINEAR && templat->target != PIPE_BUFFER) {
            /* 线性图像的导出行距要装得下一行像素（脚本第 3 节）。 */
            status = pan_resource_ext_mem_win32_check_gl_linear_pitch(
               whandle->stride,
               util_format_get_stride(templat->format, templat->width0));
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            if (!pan_wddm_shared_layout(
                   dev->arch, templat->format, gl_dim, templat->width0,
                   templat->height0, gl_depth_or_layers,
                   templat->last_level + 1, mod, gl_explicit_stride,
                   &gl_layout)) {
               status = PAN_RESOURCE_EXT_MEM_WIN32_GL_LAYOUT_UNSUPPORTED;
            }
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             whandle->offset != 0 && gl_explicit_stride == 0) {
            status = PAN_RESOURCE_EXT_MEM_WIN32_GL_OFFSET_UNSUPPORTED;
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            gl_reject.wanted = gl_layout.data_size_B;
            status = pan_resource_ext_mem_win32_check_gl_size(
               gl_layout.data_size_B, whandle->offset, surf->size);
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            status = pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
               gl_depth_or_layers, templat->array_size, gl_layout.data_size_B,
               whandle->offset, surf->size);
         }

         if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            /* 分配比一级 mip 的布局大：没报出的 mip 级数未知，日志写 0 */
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN)
               gl_reject.mip_levels = 0;
            gl_reject.status = status;
            pan_resource_ext_mem_win32_log_reject_gl(&gl_reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return NULL;
         }

         gl_layout_import = true;
         wsi_row_pitch = gl_explicit_stride;
         wsi_offset = whandle->offset;
      }
   }
#endif

   enum mali_texture_dimension dim =
      panfrost_translate_texture_dimension(templat->target);
   struct pan_image_layout_constraints explicit_layout = {
      .offset_B = wsi_offset,
      .wsi_row_pitch_B = wsi_row_pitch,
      .wsi_array_stride_B = whandle->array_stride,
      .strict = strict_import(dev, mod, templat->format),
   };
#ifdef _WIN32
   /* 没有表面描述的一路按句柄给的行距落位，与共用布局函数的 strict 口径同一组
    * 前提（AFBC 也按这个行距，不按宽度重算）。描述块还原路同理：单级单层按描述块
    * 记的行距落位，AFBC 也不按宽度重算。 */
   if (gl_layout_import || vk_desc_import)
      explicit_layout.strict = true;
#endif

#ifdef _WIN32
   /* winsys_handle 带描述块的 WDDM 分配（D3D 用户态驱动按描述块打开 D3D12 建的资源
    * 或 PanVK 导出的内存），按创建方同一份 pan_wddm_shared_layout 重算。显式行距
    * 按 strict 口径落位——AFBC 也按创建方给的行距，pan_mod.c 在非 strict 时按
    * 宽度重算、忽略它（pan_mod_afbc_init_slice_layout 的 use_explicit_layout 分支）。
    * 算不出来、或描述块记的布局与重算的布局有一项不同（三个打开方共用的
    * pan_wddm_shared_layout_check：修饰符、平面数、行距、层距、平面 1 起点、按
    * 4 KiB 取整后的总长）时按不可信输入拒，写对象、模板、修饰符、行距与第一处
    * 差异。导入出来的布局与这次算的逐字段相同由下面的建成后核对管。不带描述块的
    * 路径（D3D11 建的资源、dwm 的交换链缓冲、NT 句柄导入）行为逐字节不变。 */
   const struct pan_wddm_shared_desc *wddm_shared_desc =
      whandle->type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION
         ? whandle->wddm_shared_desc
         : NULL;
   const bool wddm_shared_layout = wddm_shared_desc != NULL;
   struct pan_image_layout shared_layout = { 0 };

   if (wddm_shared_layout) {
      struct pan_wddm_shared_layout_facts facts;
      struct pan_wddm_shared_diff diff;

      if (!pan_wddm_shared_layout(dev->arch, templat->format, dim,
                                  templat->width0, templat->height0,
                                  templat->array_size, templat->last_level + 1,
                                  mod, whandle->stride, &shared_layout)) {
         static unsigned shared_shape_refuse_count;
         const unsigned n = ++shared_shape_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused WDDM_ALLOCATION "
                      "shared layout (#%u): %ux%u mips %u array %u fmt %s "
                      "modifier 0x%" PRIx64 " row_pitch %u: the shared layout "
                      "function rejected the shape",
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), mod, whandle->stride);
         }
         panfrost_resource_destroy(pscreen, &rsc->base);
         return NULL;
      }
      (void)pan_wddm_shared_layout_facts_of(dev->arch, templat->format, mod,
                                            templat->array_size, 1,
                                            &shared_layout, NULL, &facts);
      if (!pan_wddm_shared_layout_check(wddm_shared_desc, &facts, &diff)) {
         static unsigned shared_desc_refuse_count;
         const unsigned n = ++shared_desc_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused WDDM_ALLOCATION "
                      "shared layout (#%u): %ux%u mips %u array %u fmt %s "
                      "modifier 0x%" PRIx64 " row_pitch %u: description block "
                      "%s=%" PRIu64 ", recomputed %" PRIu64 " (%s)",
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), mod, whandle->stride,
                      diff.field, diff.recorded, diff.local, diff.reason);
         }
         panfrost_resource_destroy(pscreen, &rsc->base);
         return NULL;
      }
      /* 显式行距按创建方给的值落位：AFBC 也按它，不按宽度重算——与
       * pan_wddm_shared_layout 的 strict 口径同一组前提。 */
      explicit_layout.strict = true;
   }
#endif

#ifdef _WIN32
   /* WDDM_ALLOCATION 的多 mip、多层二维纹理走"按模板算布局"：
    * nr_slices 照模板、array_size 照模板、不给 wsi_row_pitch（隐式布局），由
    * pan_image_layout_init 的线性隐式路线逐级算。同一份驱动对同一模板逐字节
    * 一致（见 panfrost_wddm_shared_linear_layout 的注释），打开方不信任私有数据
    * 里的行距。算出的总大小要与分配大小（winsys_handle.size，创建方记进
    * RKG_ALLOC_PRIV2.Size 的那份）对上，超了按不可信输入拒。单 mip、单层仍走
    * 上面的显式布局（行距来自 winsys_handle），行为逐位不变；NT 句柄那条路
    * （WINSYS_HANDLE_TYPE_WIN32_HANDLE）已在 check_layers 拒掉多 mip、多层，
    * 不会到模板路线。winsys_handle.array_stride 非 0 时改走下面的显式层距路线，
    * 不进模板路线。 */
   const bool wddm_explicit_array =
      whandle->type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION &&
      whandle->array_stride != 0;
   const bool wddm_template_layout =
      whandle->type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION &&
      !wddm_explicit_array &&
      (templat->target == PIPE_TEXTURE_2D ||
       templat->target == PIPE_TEXTURE_2D_ARRAY) &&
      (templat->last_level > 0 || templat->array_size > 1);
#else
   const bool wddm_explicit_array = false;
   const bool wddm_template_layout = false;
#endif

   rsc->modifier = mod;

   bool h_subsamp =
      util_format_get_plane_width(templat->format, whandle->plane, 2) == 1;
   bool v_subsamp =
      util_format_get_plane_height(templat->format, whandle->plane, 2) == 1;
   struct pan_image_props iprops = {
      /* pan_layout doesn't know about MTK modifiers, so make it
       * linear before calling pan_image_layout_init(). */
      .modifier = panfrost_is_emulated_mod(mod) ? DRM_FORMAT_MOD_LINEAR : mod,
      .format = templat->format,
      .dim = dim,
      .extent_px = {
         /* pan_layout_init() wants the property of the full image, not the
          * plane, but pipe_resource encodes the properties of the plane.
          * We need to adjust the width/height according to the subsampling
          * properties. */
         .width = prsc->width0 * (h_subsamp ? 2 : 1),
         .height = prsc->height0 * (v_subsamp ? 2 : 1),
         .depth = prsc->depth0,
      },
      .array_size = prsc->array_size,
      .nr_samples = MAX2(prsc->nr_samples, 1),
      /* 描述块还原路（PanVK 导出的分配）可以有多级 mip：级数照模板，与创建方
       * 排布局时用的是同一个数 */
      .nr_slices = (wddm_template_layout || gl_layout_import || vk_desc_import)
                       ? templat->last_level + 1
                       : 1,
   };

   if (drm_is_mtk_tiled(mod) &&
       !adjust_mtk_tiled_props(rsc, &iprops, whandle->plane,
                               &explicit_layout)) {
      panfrost_resource_destroy(pscreen, &rsc->base);
      return NULL;
   }

   bool valid = panfrost_resource_init_image(pscreen, rsc, &iprops,
                                             whandle->plane,
                                             wddm_template_layout
                                                ? NULL
                                                : &explicit_layout);
   if (valid && wddm_template_layout &&
       rsc->plane.layout.data_size_B > whandle->size) {
      /* 模板布局的总大小超过分配本身：私有数据描述的资源装不进这块分配（AUTO_VA
       * 会映出分配外、CPU 读回越界），按不可信输入拒。写对象、模板与两个大小；
       * 前 8 次全打，之后每 1000 次一条（pan_resource_ext_mem_win32_log_reject
       * 同口径）。 */
      static unsigned refuse_count;
      const unsigned n = ++refuse_count;

      if (n <= 8 || (n % 1000) == 0) {
         mesa_loge("panfrost: resource_from_handle refused WDDM_ALLOCATION "
                   "(#%u): template %ux%u mips %u array %u fmt %s needs "
                   "%" PRIu64 " > allocation %" PRIu64,
                   n, templat->width0, templat->height0,
                   templat->last_level + 1, templat->array_size,
                   util_format_name(templat->format),
                   rsc->plane.layout.data_size_B, (uint64_t)whandle->size);
      }
      valid = false;
    }
    if (valid && wddm_explicit_array &&
        (uint64_t)whandle->offset + rsc->plane.layout.data_size_B >
           whandle->size) {
       /* 显式层距路线：本层起点（winsys_handle.offset）加上按层距铺开的全部层
        * 超出分配本身（winsys_handle.size）——导入侧给的行距、偏移、层距与这块
        * 分配对不上，按不可信输入拒。写对象、模板、三个显式值与两个大小；前 8 次
        * 全打、之后每 1000 次一条，与模板路线同口径。 */
       static unsigned explicit_array_refuse_count;
       const unsigned n = ++explicit_array_refuse_count;

       if (n <= 8 || (n % 1000) == 0) {
          mesa_loge("panfrost: resource_from_handle refused WDDM_ALLOCATION "
                    "explicit layer stride (#%u): %ux%u array %u fmt %s "
                    "row_pitch %u offset %u layer_stride %u reaches "
                    "%" PRIu64 " > allocation %" PRIu64,
                    n, templat->width0, templat->height0, templat->array_size,
                    util_format_name(templat->format), whandle->stride,
                    whandle->offset, whandle->array_stride,
                    (uint64_t)whandle->offset + rsc->plane.layout.data_size_B,
                    whandle->size);
       }
       valid = false;
    }
#ifdef _WIN32
   if (valid && wddm_shared_layout) {
      /* 同一个布局函数在两侧算出不同结果：导入方复现不了创建方那份（各级偏移、
       * 级大小、行距、层距或总长有一项不同），按不可信输入拒。写对象、模板、
       * 修饰符、行距与第一处不同的字段和两个值；前 8 次全打，之后每 1000 次一条，
       * 与上面两条同口径。 */
      unsigned level = 0;
      uint64_t imported_value = 0;
      uint64_t shared_value = 0;
      const char *field = pan_wddm_shared_layout_compare(
         &rsc->plane.layout, &shared_layout, templat->last_level + 1, mod,
         &level, &imported_value, &shared_value);

      if (field != NULL) {
         static unsigned shared_import_refuse_count;
         const unsigned n = ++shared_import_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused WDDM_ALLOCATION "
                      "shared layout import (#%u): %ux%u mips %u array %u fmt %s "
                      "modifier 0x%" PRIx64 " row_pitch %u: imported %s "
                      "(level %u) %" PRIu64 " != shared layout %" PRIu64,
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), mod, whandle->stride,
                      field, level, imported_value, shared_value);
         }
         valid = false;
      }
   }
   if (valid && gl_layout_import) {
      /* 本进程按句柄给的行距、偏移与模板建出的布局，要与共用布局函数对同一组
       * 属性算出的布局逐项相同（各级偏移与大小、行距、层距、总长）；不同时按
       * 不可信输入拒，写模板、修饰符、行距与第一处不同的字段和两个值。 */
      unsigned level = 0;
      uint64_t imported_value = 0;
      uint64_t shared_value = 0;
      const char *field = pan_wddm_shared_layout_compare(
         &rsc->plane.layout, &gl_layout, templat->last_level + 1, mod, &level,
         &imported_value, &shared_value);

      if (field != NULL) {
         static unsigned gl_import_refuse_count;
         const unsigned n = ++gl_import_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused GL layout import "
                      "(#%u): %ux%u mips %u array %u fmt %s samples=%u "
                      "modifier 0x%" PRIx64
                      " row_pitch %u: built %s (level %u) %" PRIu64
                      " != shared layout %" PRIu64,
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), templat->nr_samples,
                      mod, whandle->stride,
                      field, level, imported_value, shared_value);
         }
         valid = false;
      }
   }
   if (valid && vk_desc_image) {
      /* 描述块还原路：本进程按描述块的格式、尺寸、级数、层数与修饰符建出的布局，
       * 要与共用布局函数对同一组属性算出的布局逐项相同（各级偏移与大小、行距、
       * 层距、总长）；不同时按不可信输入拒，写模板、修饰符、行距、缓冲字节数与
       * 第一处不同的字段和两个值。缓冲没有布局可核，不进这一段。 */
      unsigned level = 0;
      uint64_t imported_value = 0;
      uint64_t shared_value = 0;
      const char *field = pan_wddm_shared_layout_compare(
         &rsc->plane.layout, &vk_desc_layout, templat->last_level + 1,
         vk_plan.modifier, &level, &imported_value, &shared_value);

      if (field != NULL) {
         static unsigned vk_import_refuse_count;
         const unsigned n = ++vk_import_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused Vulkan layout "
                      "import (#%u): %ux%u mips %u array %u fmt %s samples=%u "
                      "modifier 0x%016" PRIx64
                      " row_pitch %" PRIu64 " buffer_byte_size %" PRIu64
                      ": built %s (level %u) %" PRIu64
                      " != shared layout %" PRIu64,
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), templat->nr_samples,
                      vk_plan.modifier, vk_plan.row_pitch,
                      vk_plan.buffer_byte_size, field, level, imported_value,
                      shared_value);
         }
         valid = false;
      }
   }
#endif
   if (!valid) {
      panfrost_resource_destroy(pscreen, &rsc->base);
      return NULL;
   }

#ifdef _WIN32
   /* _WIN32 + FD 型：winsys_handle.handle 是 HANDLE，import_bo 收 dmabuf fd，
    * 强转只让 Windows 编过（真 fd 导入路径在 Windows 上不存在）。
    * NT 句柄与全局句柄两条路要在布局之前拿到行距与大小，已经在上面导入过 BO，
    * 这里不重复。 */
   int ret;
   if (shared_nt || shared_global)
      ret = 0;
   else if (whandle->type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION)
      ret = panfrost_resource_import_bo_wddm(rsc, dev, whandle);
   else
      ret = panfrost_resource_import_bo(rsc, dev, (int)(uintptr_t)whandle->handle);
#else
   int ret = panfrost_resource_import_bo(rsc, dev, whandle->handle);
#endif
   /* Sometimes an import can fail e.g. on an invalid buffer fd, out of
    * memory space to mmap it etc.
    */
   if (ret) {
      panfrost_resource_destroy(pscreen, &rsc->base);
      return NULL;
   }

   rsc->plane.base = rsc->bo->ptr.gpu;
   rsc->modifier_constant = true;

   BITSET_SET(rsc->valid.data, 0);
   panfrost_resource_set_damage_region(pscreen, &rsc->base, 0, NULL);

#ifdef _WIN32
   /* rk3588gpu-win：同 panfrost_resource_destroy，dev->ro 恒 NULL，不引用 renderonly.c */
#else
   if (dev->ro) {
      rsc->scanout =
         renderonly_create_gpu_import_for_resource(prsc, dev->ro, NULL);
      /* failure is expected in some cases.. */
   }
#endif

   return prsc;
}

static void
panfrost_set_resource_label(UNUSED struct pipe_screen *pscreen,
                            struct pipe_resource *presource,
                            const char *user_label)

{
   struct panfrost_resource *rsrc = pan_resource(presource);
   const char *new_label;

   /* We don't manage labels for resources with imported BOs */
   if (!rsrc->owns_label)
      return;

   new_label = panfrost_resource_new_label(rsrc,
                                           rsrc->image.props.modifier,
                                           user_label);
   if (!new_label)
      return;

   char *old_label = (char *)panfrost_bo_set_label(rsrc->bo, new_label);
   free(old_label);
}

static bool
panfrost_resource_get_handle(struct pipe_screen *pscreen,
                             struct pipe_context *ctx, struct pipe_resource *pt,
                             struct winsys_handle *handle, unsigned usage)
{
   struct panfrost_device *dev = pan_device(pscreen);
   struct panfrost_resource *rsrc = pan_resource(pt);
   struct renderonly_scanout *scanout;

   if (handle->plane >= ARRAY_SIZE(rsrc->image.planes) ||
       !rsrc->image.planes[handle->plane])
      return false;

   scanout = rsrc->scanout;

   handle->modifier = rsrc->modifier;
   rsrc->modifier_constant = true;

   if (handle->type == WINSYS_HANDLE_TYPE_KMS && dev->ro) {
      return renderonly_get_handle(scanout, handle);
   } else if (handle->type == WINSYS_HANDLE_TYPE_KMS) {
#ifdef _WIN32
      /* Windows 没有 GEM 句柄可交（winsys_handle.handle
       * 是 HANDLE），返回 false，不静默返回 true。 */
      return false;
#else
      handle->handle = panfrost_bo_handle(rsrc->bo);
#endif
   } else if (handle->type == WINSYS_HANDLE_TYPE_FD) {
      int fd = panfrost_bo_export(rsrc->bo);

      if (fd < 0)
         return false;

#ifdef _WIN32
      handle->handle = (void *)(uintptr_t)fd;
#else
      handle->handle = fd;
#endif
   } else {
      /* Other handle types not supported */
      return false;
   }

   handle->stride = pan_image_get_wsi_row_pitch(&rsrc->image, handle->plane, 0);
   handle->offset = pan_image_get_wsi_offset(&rsrc->image, handle->plane, 0);

   /* SW detiling on MTK_TILED resources. This forces us to treat such
    * resources as linear images with:
    *    width = tile_width * tile_height
    *    height = (wsi_row_stride / (tile_width * blksize)) * (height / tile_height)
    *
    * We need to extract the original WSI row pitch from this.
    */
   if (drm_is_mtk_tiled(rsrc->modifier)) {
      bool subsamp = handle->plane > 0 ||
                     rsrc->image.props.format == PIPE_FORMAT_R8G8_UNORM;
      unsigned blksz_B = subsamp ? 2 : 1;
      unsigned tile_w_px = 16 / (subsamp ? 2 : 1);
      unsigned tile_h_px = 32 / (subsamp ? 2 : 1);
      unsigned row_stride_tl = rsrc->image.props.extent_px.height /
                               DIV_ROUND_UP(rsrc->base.height0, tile_h_px);

      handle->stride = row_stride_tl * tile_w_px * blksz_B;
   }

   return true;
}

/* 一级的布局量（pan_resource_layout.h）。AFBC 的切片距离在 afbc 一支里。 */
static struct pan_resource_level_layout
panfrost_resource_level_layout(const struct panfrost_resource *rsrc,
                               unsigned plane, unsigned level)
{
   const struct pan_image_slice_layout *slice =
      &rsrc->image.planes[plane]->layout.slices[level];

   return (struct pan_resource_level_layout){
      .offset_B = slice->offset_B,
      .size_B = slice->size_B,
      .row_stride_B = slice->tiled_or_linear.row_stride_B,
      .surface_stride_B = drm_is_afbc(rsrc->image.props.modifier)
                             ? slice->afbc.surface_stride_B
                             : slice->tiled_or_linear.surface_stride_B,
   };
}

static bool
panfrost_resource_get_param(struct pipe_screen *pscreen,
                            struct pipe_context *pctx,
                            struct pipe_resource *prsc, unsigned plane,
                            unsigned layer, unsigned level,
                            enum pipe_resource_param param, unsigned usage,
                            uint64_t *value)
{
   struct panfrost_resource *rsrc =
      pan_resource(util_resource_at_index(prsc, plane));

   /* Lowered multi plane resource gets each plane allocated independently. */
   if (!rsrc->image.planes[plane])
      plane = 0;

   /* 层距、偏移与行距按 panfrost 排出的布局给（pan_resource_layout.h）。级号与
    * 层号越界时返回 false，不读布局数组之外。 */
   const bool is_3d = rsrc->base.target == PIPE_TEXTURE_3D;

   if (param == PIPE_RESOURCE_PARAM_STRIDE ||
       param == PIPE_RESOURCE_PARAM_OFFSET ||
       param == PIPE_RESOURCE_PARAM_LAYER_STRIDE) {
      const unsigned layers =
         prsc->target == PIPE_BUFFER ? 1
         : is_3d                     ? u_minify(rsrc->base.depth0, level)
                                     : rsrc->base.array_size;

      if (level >= rsrc->image.props.nr_slices || layer >= layers)
         return false;
   }

   switch (param) {
   case PIPE_RESOURCE_PARAM_STRIDE:
      *value = pan_image_get_wsi_row_pitch(&rsrc->image, plane, level);
      return true;
   case PIPE_RESOURCE_PARAM_OFFSET: {
      const struct pan_resource_level_layout lv =
         panfrost_resource_level_layout(rsrc, plane, level);

      *value = pan_resource_layer_offset(
         is_3d, rsrc->image.planes[plane]->layout.array_stride_B, &lv, layer);
      return true;
   }
   case PIPE_RESOURCE_PARAM_LAYER_STRIDE: {
      const struct pan_resource_level_layout lv =
         panfrost_resource_level_layout(rsrc, plane, level);

      *value = pan_resource_layer_stride(
         is_3d, rsrc->image.planes[plane]->layout.array_stride_B, &lv);
      return true;
   }
   case PIPE_RESOURCE_PARAM_MODIFIER:
      *value = rsrc->modifier;
      return true;
   case PIPE_RESOURCE_PARAM_NPLANES:
      *value = util_resource_num(prsc);
      return true;
   default:
      return false;
   }
}

static void
panfrost_flush_resource(struct pipe_context *pctx, struct pipe_resource *prsc)
{
   /* TODO */
}

static inline bool
panfrost_is_2d(const struct panfrost_resource *pres)
{
   return (pres->base.target == PIPE_TEXTURE_2D) ||
          (pres->base.target == PIPE_TEXTURE_RECT);
}

/* Based on the usage, determine if it makes sense to use u-inteleaved tiling.
 * We only have routines to tile 2D textures of sane bpps. On the hardware
 * level, not all usages are valid for tiling. Finally, if the app is hinting
 * that the contents frequently change, tiling will be a loss.
 *
 * On platforms where it is supported, AFBC is even better. */

/* 暂存纹理（D3D 的 STAGING 资源，没有任何绑定，只给 CPU 读写）按线性建，深度
 * 模板保留 GPU 布局（pan_resource_access.h） */
static bool
panfrost_staging_is_linear(const struct panfrost_resource *pres,
                           enum pipe_format fmt)
{
   return pan_staging_is_linear(pres->base.usage, fmt);
}

static bool
panfrost_should_afbc(struct panfrost_device *dev,
                     const struct panfrost_resource *pres, enum pipe_format fmt)
{
   /* AFBC resources may be rendered to, textured from, or shared across
    * processes, but may not be used as e.g buffers */
   const unsigned valid_binding =
      PIPE_BIND_DEPTH_STENCIL | PIPE_BIND_RENDER_TARGET | PIPE_BIND_BLENDABLE |
      PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_DISPLAY_TARGET | PIPE_BIND_SCANOUT |
      PIPE_BIND_SHARED;

   if (pres->base.bind & ~valid_binding)
      return false;

   /* AFBC support is optional */
   if (!dev->has_afbc)
      return false;

   /* AFBC<-->staging is expensive */
   if (pres->base.usage == PIPE_USAGE_STREAM)
      return false;

   /* 暂存纹理（D3D 的 STAGING，供 CPU 读写）按线性建，见 panfrost_staging_is_linear */
   if (panfrost_staging_is_linear(pres, fmt))
      return false;

   /* If constant (non-data-dependent) format is requested, don't AFBC: */
   if (pres->base.bind & PIPE_BIND_CONST_BW)
      return false;

   /* We can't do AFBC(Z32)+S8 on v7- because the AFBC ZS target layout overlaps
    * the S target layout. Since we don't know at this point if the Z32 buffer
    * will be attached an S8 buffer, we have to reject AFBC(Z32)
    * unconditionally. */
   if (dev->arch <= 7 && fmt == PIPE_FORMAT_Z32_FLOAT)
      return false;

   /* Only a small selection of formats are AFBC'able */
   if (!pan_afbc_supports_format(dev->arch, fmt))
      return false;

   /* According to the GL spec, -2^(b-1) and -2^(b-1)+1 both map to -1 in the
    * SNORM representation. The Mali implementation seems to clamp the value
    * to the [-2^(b-1)+1, 2^(b-1)-1] range, which is problematic in our
    * staging_resource (LINEAR) -> final_resource (AFBC) transfer path, because
    * we need a bit-exact copy (typically fails tests like
    * dEQP-GLES31.functional.copy_image.non_compressed.viewclass_16_bits.rg8_snorm_r16ui.texture2d_to_renderbuffer
    * if we don't).
    * FIXME: We could get away with src/dst view format adjustments
    * (SNORM->UNORM) in our blits, but we'd have to clearly identify which
    * copies/blits we want to act like that and which ones we don't, and this is
    * far from obvious when looking at the code, so let's filter out AFBC(SNORM)
    * for now. */
   if (util_format_is_snorm(fmt))
      return false;

   /* AFBC does not support layered (GLES3 style) multisampling. Use
    * EXT_multisampled_render_to_texture instead */
   if (pres->base.nr_samples > 1)
      return false;

   switch (pres->base.target) {
   case PIPE_TEXTURE_2D:
   case PIPE_TEXTURE_RECT:
   case PIPE_TEXTURE_2D_ARRAY:
   case PIPE_TEXTURE_CUBE:
   case PIPE_TEXTURE_CUBE_ARRAY:
      break;

   case PIPE_TEXTURE_3D:
      /* 3D AFBC is only supported on Bifrost v7+. It's supposed to
       * be supported on Midgard but it doesn't seem to work */
      if (dev->arch < 7)
         return false;

      break;

   default:
      return false;
   }

   /* For one tile, AFBC is a loss compared to u-interleaved */
   if (pres->base.width0 <= 16 && pres->base.height0 <= 16)
      return false;

   /* AFBC headers point to their tile with a 32-bit offset, so we can't
    * have a body size that's bigger than UINT32_MAX. */
   uint64_t body_size = (uint64_t)pres->base.width0 * pres->base.height0 *
                        pres->base.depth0 *
                        util_format_get_blocksize(pres->base.format);
   if (body_size > UINT32_MAX)
      return false;

   /* Otherwise, we'd prefer AFBC as it is dramatically more efficient
    * than linear or usually even u-interleaved */
   return true;
}

/*
 * For a resource we want to use AFBC with, should we use AFBC with tiled
 * headers? On GPUs that support it, this is believed to be beneficial for
 * images that are at least 128x128.
 */
static bool
panfrost_should_tile_afbc(const struct panfrost_screen *screen,
                          const struct panfrost_resource *pres)
{
   return screen->afbc_tiled && pan_afbc_can_tile(screen->dev.arch) &&
          pres->base.width0 >= 128 && pres->base.height0 >= 128;
}

bool
panfrost_should_pack_afbc(struct panfrost_device *dev,
                          const struct panfrost_resource *prsrc)
{
   const unsigned valid_binding = PIPE_BIND_DEPTH_STENCIL |
                                  PIPE_BIND_RENDER_TARGET |
                                  PIPE_BIND_SAMPLER_VIEW;

   BITSET_WORD mask = BITSET_MASK(prsrc->base.last_level + 1);
   const bool mipmap_chain_valid = BITSET_EQUAL(prsrc->valid.data, &mask);

   return pan_afbc_can_pack(prsrc->base.format) && panfrost_is_2d(prsrc) &&
          drm_is_afbc(prsrc->modifier) &&
          (prsrc->modifier & AFBC_FORMAT_MOD_SPARSE) &&
          !(prsrc->modifier & AFBC_FORMAT_MOD_SPLIT) &&
          (prsrc->base.bind & ~valid_binding) == 0 &&
          !prsrc->modifier_constant && prsrc->base.array_size == 1 &&
          prsrc->base.width0 >= 32 && prsrc->base.height0 >= 32 &&
          mipmap_chain_valid;
}

static bool
panfrost_should_tile(struct panfrost_device *dev,
                     const struct panfrost_resource *pres, enum pipe_format fmt)
{
   const unsigned valid_binding =
      PIPE_BIND_DEPTH_STENCIL | PIPE_BIND_RENDER_TARGET | PIPE_BIND_BLENDABLE |
      PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_DISPLAY_TARGET | PIPE_BIND_SCANOUT |
      PIPE_BIND_SHARED;

   /* The purpose of tiling is improving locality in both X- and
    * Y-directions. If there is only a single pixel in either direction,
    * tiling does not make sense; using a linear layout instead is optimal
    * for both memory usage and performance.
    */
   if (MIN2(pres->base.width0, pres->base.height0) < 2)
      return false;

   bool can_tile = (pres->base.target != PIPE_BUFFER) &&
                   ((pres->base.bind & ~valid_binding) == 0);

   if (panfrost_staging_is_linear(pres, fmt))
      return false;

   return can_tile && (pres->base.usage != PIPE_USAGE_STREAM);
}

static bool
panfrost_should_afrc(struct panfrost_device *dev,
                     const struct panfrost_resource *pres, enum pipe_format fmt)
{
   const unsigned valid_binding = PIPE_BIND_RENDER_TARGET |
                                  PIPE_BIND_BLENDABLE | PIPE_BIND_SAMPLER_VIEW |
                                  PIPE_BIND_DISPLAY_TARGET | PIPE_BIND_SHARED;

   if (pres->base.bind & ~valid_binding)
      return false;

   /* AFRC support is optional */
   if (!dev->has_afrc)
      return false;

   /* AFRC<-->staging is expensive */
   if (pres->base.usage == PIPE_USAGE_STREAM)
      return false;

   /* Only a small selection of formats are AFRC'able */
   if (!pan_afrc_supports_format(fmt))
      return false;

   /* AFRC does not support layered (GLES3 style) multisampling. Use
    * EXT_multisampled_render_to_texture instead */
   if (pres->base.nr_samples > 1)
      return false;

   switch (pres->base.target) {
   case PIPE_TEXTURE_2D:
   case PIPE_TEXTURE_RECT:
   case PIPE_TEXTURE_2D_ARRAY:
   case PIPE_TEXTURE_CUBE:
   case PIPE_TEXTURE_CUBE_ARRAY:
   case PIPE_TEXTURE_3D:
      break;

   default:
      return false;
   }

   return true;
}

static uint64_t
panfrost_best_modifier(struct pipe_screen *pscreen,
                       const struct panfrost_resource *pres,
                       enum pipe_format fmt)
{
   struct panfrost_screen *screen = pan_screen(pscreen);
   struct panfrost_device *dev = pan_device(pscreen);

   /* Force linear textures when debugging tiling/compression */
   if (unlikely(dev->debug & PAN_DBG_LINEAR))
      return DRM_FORMAT_MOD_LINEAR;

   int afrc_rate = screen->force_afrc_rate;
   if (afrc_rate < 0)
      afrc_rate = pres->base.compression_rate;
   if (afrc_rate > PIPE_COMPRESSION_FIXED_RATE_NONE &&
       panfrost_should_afrc(dev, pres, fmt)) {
      /* It's not really possible to decide on a global AFRC-rate,
       * because the set of valid AFRC rates varies from format to
       * format. So instead, treat this as a minimum rate, and search
       * for the next valid one.
       */
      for (int i = afrc_rate; i < 12; ++i) {
         if (pan_afrc_get_modifiers(fmt, i, 0, NULL)) {
            afrc_rate = i;
            break;
         }
      }
   }

   if (afrc_rate != PIPE_COMPRESSION_FIXED_RATE_NONE &&
       panfrost_should_afrc(dev, pres, fmt)) {
      uint64_t mod;
      unsigned num_mods = 0;

      STATIC_ASSERT(PIPE_COMPRESSION_FIXED_RATE_DEFAULT == PAN_AFRC_RATE_DEFAULT);
      num_mods = pan_afrc_get_modifiers(fmt, afrc_rate, 1, &mod);
      if (num_mods > 0) {
         return mod;
      }
   }

   if (panfrost_should_afbc(dev, pres, fmt)) {
      uint64_t afbc = AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 | AFBC_FORMAT_MOD_SPARSE;

      if (pan_afbc_can_ytr(pres->base.format))
         afbc |= AFBC_FORMAT_MOD_YTR;

      if (panfrost_should_tile_afbc(screen, pres))
         afbc |= AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SC;

      return DRM_FORMAT_MOD_ARM_AFBC(afbc);
   } else if (panfrost_should_tile(dev, pres, fmt))
      return DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED;
   else
      return DRM_FORMAT_MOD_LINEAR;
}

static bool
panfrost_should_checksum(const struct panfrost_device *dev,
                         const struct panfrost_resource *pres)
{
   /* When checksumming is enabled, the tile data must fit in the
    * size of the writeback buffer, so don't checksum formats
    * that use too much space. */

   unsigned bytes_per_pixel_max = (dev->arch == 6) ? 6 : 4;

   unsigned bytes_per_pixel = MAX2(pres->base.nr_samples, 1) *
                              util_format_get_blocksize(pres->base.format);

   return pres->base.bind & PIPE_BIND_RENDER_TARGET && panfrost_is_2d(pres) &&
          bytes_per_pixel <= bytes_per_pixel_max &&
          pres->base.last_level == 0 && !(dev->debug & PAN_DBG_NO_CRC);
}

static bool
panfrost_resource_try_setup(struct pipe_screen *screen,
                            struct panfrost_resource *pres, uint64_t modifier,
                            enum pipe_format fmt, unsigned plane_idx)
{
   struct panfrost_device *dev = pan_device(screen);
   uint64_t chosen_mod = modifier != DRM_FORMAT_MOD_INVALID
                            ? modifier
                            : panfrost_best_modifier(screen, pres, fmt);
   enum mali_texture_dimension dim =
      panfrost_translate_texture_dimension(pres->base.target);

   /* We can only switch tiled->linear if the resource isn't already
    * linear and if we control the modifier */
   pres->modifier_constant = !(chosen_mod != DRM_FORMAT_MOD_LINEAR &&
                               modifier == DRM_FORMAT_MOD_INVALID);

   /* Z32_S8X24 variants are actually stored in 2 planes (one per
    * component), we have to adjust the format on the first plane.
    */
   if (fmt == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT)
      fmt = PIPE_FORMAT_Z32_FLOAT;

   pres->modifier = chosen_mod;

   bool h_subsamp = util_format_get_plane_width(fmt, plane_idx, 2) == 1;
   bool v_subsamp = util_format_get_plane_height(fmt, plane_idx, 2) == 1;
   struct pan_image_props iprops = {
      .modifier = panfrost_is_emulated_mod(chosen_mod) ? DRM_FORMAT_MOD_LINEAR
                                                       : chosen_mod,
      .format = fmt,
      .dim = dim,
      .extent_px = {
         /* pan_layout_init() wants the property of the full image, not the
          * plane, but pipe_resource encodes the properties of the plane.
          * We need to adjust the width/height according to the subsampling
          * properties. */
         .width = pres->base.width0 * (h_subsamp ? 2 : 1),
         .height = pres->base.height0 * (v_subsamp ? 2 : 1),
         .depth = pres->base.depth0,
      },
      .array_size = pres->base.array_size,
      .nr_samples = MAX2(pres->base.nr_samples, 1),
      .nr_slices = pres->base.last_level + 1,
      .crc = panfrost_should_checksum(dev, pres),
   };

   /* Update the compression rate with the correct value as we
    * want the real bitrate and not DEFAULT */
   pres->base.compression_rate = pan_afrc_get_rate(fmt, chosen_mod);

   return panfrost_resource_init_image(screen, pres, &iprops, plane_idx, NULL);
}

static void
panfrost_resource_setup(struct pipe_screen *screen,
                        struct panfrost_resource *pres, uint64_t modifier,
                        enum pipe_format fmt, unsigned plane_idx)
{
   ASSERTED bool valid =
      panfrost_resource_try_setup(screen, pres, modifier, fmt, plane_idx);

   assert(valid);
}

static int
panfrost_resource_init_afbc_headers(struct panfrost_resource *pres)
{
   if (panfrost_bo_mmap(pres->bo))
      return -1;

   for (unsigned i = 0; i < pres->base.array_size; ++i) {
      for (unsigned l = 0; l <= pres->base.last_level; ++l) {
         struct pan_image_slice_layout *slice = &pres->plane.layout.slices[l];
         unsigned z_slice_count = u_minify(pres->base.depth0, l);

         for (unsigned z = 0; z < z_slice_count; ++z) {
            void *ptr = pres->bo->ptr.cpu +
                        (i * pres->plane.layout.array_stride_B) +
                        slice->offset_B + (z * slice->afbc.surface_stride_B);

            /* Zero-ed AFBC headers seem to encode a plain
             * black. Let's use this pattern to keep the
             * initialization simple.
             */
            memset(ptr, 0, slice->afbc.header.surface_size_B);
         }
      }
   }
   return 0;
}

void
panfrost_resource_set_damage_region(struct pipe_screen *screen,
                                    struct pipe_resource *res,
                                    unsigned int nrects,
                                    const struct pipe_box *rects)
{
   struct panfrost_device *dev = pan_device(screen);
   struct panfrost_resource *pres = pan_resource(res);
   struct pipe_scissor_state *damage_extent = &pres->damage.extent;
   unsigned int i;

   /* Partial updates are implemented with a tile enable map only on v5.
    * Later architectures have a more efficient method of implementing
    * partial updates (frame shaders), while earlier architectures lack
    * tile enable maps altogether.
    */
   if (dev->arch == 5 && nrects > 1) {
      if (!pres->damage.tile_map.data) {
         pres->damage.tile_map.stride =
            ALIGN_POT(DIV_ROUND_UP(res->width0, 32 * 8), 64);
         pres->damage.tile_map.size =
            pres->damage.tile_map.stride * DIV_ROUND_UP(res->height0, 32);
         pres->damage.tile_map.data = malloc(pres->damage.tile_map.size);
      }

      memset(pres->damage.tile_map.data, 0, pres->damage.tile_map.size);
      pres->damage.tile_map.enable = true;
   } else {
      pres->damage.tile_map.enable = false;
   }

   /* Track the damage extent: the quad including all damage regions. Will
    * be used restrict the rendering area */

   damage_extent->minx = 0xffff;
   damage_extent->miny = 0xffff;

   unsigned enable_count = 0;

   for (i = 0; i < nrects; i++) {
      int x = rects[i].x, w = rects[i].width, h = rects[i].height;
      int y = res->height0 - (rects[i].y + h);

      damage_extent->minx = MIN2(damage_extent->minx, x);
      damage_extent->miny = MIN2(damage_extent->miny, y);
      damage_extent->maxx = MAX2(damage_extent->maxx, MIN2(x + w, res->width0));
      damage_extent->maxy =
         MAX2(damage_extent->maxy, MIN2(y + h, res->height0));

      if (!pres->damage.tile_map.enable)
         continue;

      unsigned t_x_start = x / 32;
      unsigned t_x_end = (x + w - 1) / 32;
      unsigned t_y_start = y / 32;
      unsigned t_y_end = (y + h - 1) / 32;

      for (unsigned t_y = t_y_start; t_y <= t_y_end; t_y++) {
         for (unsigned t_x = t_x_start; t_x <= t_x_end; t_x++) {
            unsigned b = (t_y * pres->damage.tile_map.stride * 8) + t_x;

            if (BITSET_TEST(pres->damage.tile_map.data, b))
               continue;

            BITSET_SET(pres->damage.tile_map.data, b);
            enable_count++;
         }
      }
   }

   if (nrects == 0) {
      damage_extent->minx = 0;
      damage_extent->miny = 0;
      damage_extent->maxx = res->width0;
      damage_extent->maxy = res->height0;
   }

   if (pres->damage.tile_map.enable) {
      unsigned t_x_start = damage_extent->minx / 32;
      unsigned t_x_end = damage_extent->maxx / 32;
      unsigned t_y_start = damage_extent->miny / 32;
      unsigned t_y_end = damage_extent->maxy / 32;
      unsigned tile_count =
         (t_x_end - t_x_start + 1) * (t_y_end - t_y_start + 1);

      /* Don't bother passing a tile-enable-map if the amount of
       * tiles to reload is to close to the total number of tiles.
       */
      if (tile_count - enable_count < 10)
         pres->damage.tile_map.enable = false;
   }
}

static bool
panfrost_can_create_resource(struct pipe_screen *screen,
                             const struct pipe_resource *template)
{
   struct panfrost_resource tmp;
   tmp.base = *template;

   if (!panfrost_resource_try_setup(screen, &tmp, DRM_FORMAT_MOD_INVALID,
                                    template->format, 0))
      return false;

   uint64_t system_memory;
   if (!os_get_total_physical_memory(&system_memory))
      return false;

   /* Limit maximum texture size to a quarter of the system memory, to avoid
    * allocating huge textures on systems with little memory.
    */
   return tmp.plane.layout.data_size_B <= system_memory / 4;
}

static struct pipe_resource *
panfrost_resource_create_with_modifier(struct pipe_screen *screen,
                                       const struct pipe_resource *template,
                                       uint64_t modifier, unsigned plane_idx)
{
   MESA_TRACE_FUNC();

   struct panfrost_device *dev = pan_device(screen);

   struct panfrost_resource *so = CALLOC_STRUCT(panfrost_resource);

   if (!so)
      return NULL;

   so->base = *template;
   so->base.screen = screen;

   pipe_reference_init(&so->base.reference, 1);

   util_range_init(&so->valid_buffer_range);

   if (template->bind & PAN_BIND_SHARED_MASK) {
      /* For compatibility with older consumers that may not be
       * modifiers aware, treat INVALID as LINEAR for shared
       * resources.
       */
      if (modifier == DRM_FORMAT_MOD_INVALID)
         modifier = DRM_FORMAT_MOD_LINEAR;

      /* At any rate, we can't change the modifier later for shared
       * resources, since we have no way to propagate the modifier
       * change.
       */
      so->modifier_constant = true;
   }

   panfrost_resource_setup(screen, so, modifier, template->format, plane_idx);

   if (dev->ro && (template->bind & PIPE_BIND_SCANOUT)) {
      struct winsys_handle handle;

      /* Block-based texture formats are only used for texture
       * compression (not framebuffer compression!), which doesn't
       * make sense to share across processes.
       */
      assert(util_format_get_blockwidth(template->format) == 1);
      assert(util_format_get_blockheight(template->format) == 1);

      /* Present a resource with similar dimensions that, if allocated
       * as a linear image, is big enough to fit the resource in the
       * actual layout. For linear images, this is a no-op. For 16x16
       * tiling, this aligns the dimensions to 16x16.
       *
       * For AFBC, this aligns the width to the superblock width (as
       * expected) and adds extra rows to account for the header. This
       * is a bit of a lie, but it's the best we can do with dumb
       * buffers, which are extremely not meant for AFBC. And yet this
       * has to work anyway...
       *
       * Moral of the story: if you're reading this comment, that
       * means you're working on WSI and so it's already too late for
       * you. I'm sorry.
       */
      unsigned stride = pan_image_get_wsi_row_pitch(&so->image, plane_idx, 0);
      enum pipe_format plane_format =
         util_format_get_plane_format(template->format, plane_idx);
      unsigned width = stride / util_format_get_blocksize(plane_format);
      unsigned size = so->plane.layout.data_size_B;
      unsigned effective_rows = DIV_ROUND_UP(size, stride);

      struct pipe_resource scanout_tmpl = {
         .target = so->base.target,
         .format = template->format,
         .width0 = width,
         .height0 = effective_rows,
         .depth0 = 1,
         .array_size = 1,
      };

      so->scanout =
         renderonly_scanout_for_resource(&scanout_tmpl, dev->ro, &handle);

      if (!so->scanout) {
         mesa_loge("Failed to create scanout resource\n");
         panfrost_resource_destroy(screen, &so->base);
         return NULL;
      }
      assert(handle.type == WINSYS_HANDLE_TYPE_FD);
#ifdef _WIN32
      /* _WIN32：winsys_handle.handle 是 HANDLE（void*），import_bo() 收 fd，
       * close() 收 int。这里只做强转，让 Windows 能编译；Windows 上的导入走
       * panfrost_resource_from_handle 的 WDDM 分配句柄与 NT 句柄两条路。
       */
      int ret = panfrost_resource_import_bo(so, dev, (int)(uintptr_t)handle.handle);
      close((int)(uintptr_t)handle.handle);
#else
      int ret = panfrost_resource_import_bo(so, dev, handle.handle);
      close(handle.handle);
#endif

      if (ret) {
         panfrost_resource_destroy(screen, &so->base);
         return NULL;
      }

      so->plane.base = so->bo->ptr.gpu;
   } else {
      /* We create a BO immediately but don't bother mapping, since we don't
       * care to map e.g. FBOs which the CPU probably won't touch */
      uint32_t flags = PAN_BO_DELAY_MMAP;

      /* If the resource is never exported, we can make the BO private. */
      if (template->bind & PIPE_BIND_SHARED)
         flags |= PAN_BO_SHAREABLE;

      char *res_label =
         panfrost_resource_new_label(so, so->image.props.modifier , NULL);

      so->bo =
         panfrost_bo_create(dev, so->plane.layout.data_size_B, flags, res_label);

      if (!so->bo) {
         panfrost_resource_destroy(screen, &so->base);
         return NULL;
      }

      so->plane.base = so->bo->ptr.gpu;

      so->constant_stencil = true;
      so->owns_label = true;
   }

   if (drm_is_afbc(so->modifier)) {
      if (panfrost_resource_init_afbc_headers(so)) {
         panfrost_resource_destroy(screen, &so->base);
         return NULL;
      }
   }

   panfrost_resource_set_damage_region(screen, &so->base, 0, NULL);

   if (template->bind & PIPE_BIND_INDEX_BUFFER)
      so->index_cache = CALLOC_STRUCT(pan_minmax_cache);

   return (struct pipe_resource *)so;
}

/* Default is to create a resource as don't care */

static struct pipe_resource *
panfrost_resource_create(struct pipe_screen *screen,
                         const struct pipe_resource *template)
{
   return panfrost_resource_create_with_modifier(screen, template,
                                                 DRM_FORMAT_MOD_INVALID, 0);
}

/* If no modifier is specified, we'll choose. Otherwise, the order of
 * preference is compressed, tiled, linear. */

static struct pipe_resource *
panfrost_resource_create_with_modifiers(struct pipe_screen *screen,
                                        const struct pipe_resource *template,
                                        const uint64_t *modifiers, int count)
{
   PANFROST_EMULATED_MODIFIERS(emulated_mods);
   PAN_SUPPORTED_MODIFIERS(native_mods);

   for (unsigned i = 0; i < ARRAY_SIZE(native_mods); ++i) {
      /* 64 KiB 交错布局没有实现 WSI 与显式修饰符的导出，查询修饰符时也不报
       * （pan_screen.c），应用给的列表里即使有它也不选 */
      if (native_mods[i] == DRM_FORMAT_MOD_ARM_INTERLEAVED_64K)
         continue;

      if (drm_find_modifier(native_mods[i], modifiers, count)) {
         return panfrost_resource_create_with_modifier(screen, template,
                                                       native_mods[i], 0);
      }
   }

   for (unsigned i = 0; i < ARRAY_SIZE(emulated_mods); ++i) {
      if (drm_find_modifier(emulated_mods[i], modifiers, count)) {
         return panfrost_resource_create_with_modifier(screen, template,
                                                       emulated_mods[i], 0);
      }
   }

   /* If we didn't find one, app specified invalid */
   assert(count == 1 && modifiers[0] == DRM_FORMAT_MOD_INVALID);
   return panfrost_resource_create(screen, template);
}

#ifdef _WIN32
/* 平铺缓冲的身份分配：线性布局，一个 64 KiB 块是一段连续地址，不用
 * row_align_B 与 array_align_B，也不用 AFBC 与 CRC。GPU 地址在建立时预留，
 * 预留长度是线性布局的字节数向上取整到 64 KiB（等于块数 × 64 KiB），不建
 * CPU 映射。 */
static struct pipe_resource *
panfrost_resource_create_gpu_va_buffer(struct pipe_screen *screen,
                                       const struct pipe_resource *template,
                                       const struct panfrost_gpu_va_layout *layout,
                                       uint64_t *out_va)
{
   struct panfrost_device *dev = pan_device(screen);
   struct panfrost_resource *rsc;
   char *res_label;
   uint64_t bytes, aligned, va = 0;

   (void)layout;
   if (template->width0 == 0) {
      mesa_loge("panfrost: tiled buffer refused, size=0");
      return NULL;
   }

   /* 平铺资源不允许常量缓冲绑定 [参考:
    * D3D11.3 功能规范
    * 5.9.2.3 "Supported Bind Flags ... (not _CONSTANT_BUFFER ...)"]。推送常量要从
    * 常量缓冲的 CPU 映射取字，这种缓冲没有 CPU 映射（pan_push_const.h）。 */
   if (template->bind & PIPE_BIND_CONSTANT_BUFFER) {
      mesa_loge("panfrost: tiled buffer refused, bind=0x%x includes "
                "PIPE_BIND_CONSTANT_BUFFER (%u bytes)",
                template->bind, template->width0);
      return NULL;
   }

   rsc = CALLOC_STRUCT(panfrost_resource);
   if (!rsc)
      return NULL;

   rsc->base = *template;
   rsc->base.screen = screen;
   pipe_reference_init(&rsc->base.reference, 1);
   util_range_init(&rsc->valid_buffer_range);

   /* 线性布局：缓冲没有 U 形交错与数组步长，panfrost 按 width0 给出
    * row_stride 与 data_size_B，最后按 64 KiB 对齐成预留段长。 */
   panfrost_resource_setup(screen, rsc, DRM_FORMAT_MOD_LINEAR,
                           template->format, 0);

   bytes = rsc->plane.layout.data_size_B;
   aligned = ALIGN_POT(bytes, 65536);

   res_label = panfrost_resource_new_label(rsc, DRM_FORMAT_MOD_LINEAR, NULL);
   rsc->gpu_va_bo = panfrost_bo_create_gpu_va(dev, aligned, PAN_BO_INVISIBLE,
                                              res_label, &va);
   if (!rsc->gpu_va_bo) {
      free(res_label);
      panfrost_resource_destroy(screen, &rsc->base);
      return NULL;
   }

   rsc->gpu_va = va;
   rsc->gpu_va_only = true;
   rsc->owns_label = true;
   rsc->modifier = DRM_FORMAT_MOD_LINEAR;
   rsc->modifier_constant = true;
   rsc->base.compression_rate = PIPE_COMPRESSION_FIXED_RATE_NONE;
   rsc->constant_stencil = true;
   rsc->plane.base = va;

   /* 块在 GPU 地址上的位置由后续的页表更新路径写，这里不映射 */

   panfrost_resource_set_damage_region(screen, &rsc->base, 0, NULL);

   *out_va = va;
   return &rsc->base;
}

/* 平铺资源的身份分配：固定 U 形交错、row_align_B = 4096、数组步长 64 KiB
 * 对齐，不用 AFBC 与 CRC；GPU 地址在建立时预留，预留长度取本入口排出的布局
 * 字节数向上取整到 64 KiB，不建 CPU 映射。见 pan_resource.h 的声明注与
 * tiled-objects/design.md。 */
struct pipe_resource *
panfrost_resource_create_gpu_va(struct pipe_screen *screen,
                                const struct pipe_resource *template,
                                const struct panfrost_gpu_va_layout *layout,
                                uint64_t *out_va)
{
   struct panfrost_device *dev = pan_device(screen);
   struct panfrost_resource *rsc;
   struct pan_image_props iprops;
   struct pan_image_layout_constraints constraints;
   enum mali_texture_dimension dim;
   char *res_label;
   uint64_t bytes, aligned, va = 0;
   enum pipe_format format;

   if (!out_va) {
      mesa_loge("panfrost: tiled resource refused (out_va=NULL, %ux%u %s)",
                template ? template->width0 : 0,
                template ? template->height0 : 0,
                template ? util_format_short_name(template->format) : "?");
      return NULL;
   }
   *out_va = 0;

   if (!template || !layout) {
      mesa_loge("panfrost: tiled resource refused (template=%p layout=%p)",
                (const void *)template, (const void *)layout);
      return NULL;
   }

   /* 平铺缓冲走线性布局，没有 U 形交错与数组步长。 */
   if (template->target == PIPE_BUFFER)
      return panfrost_resource_create_gpu_va_buffer(screen, template, layout,
                                                    out_va);

   /* 固定布局的三项由前端按 TileLayout.h 给；不是这一组就不属于平铺资源 */
   if (layout->row_align_B != 4096 || layout->array_align_B != 65536) {
      mesa_loge("panfrost: tiled resource refused, row_align_B=%u "
                "array_align_B=%u (expected 4096 and 65536)",
                layout->row_align_B, layout->array_align_B);
      return NULL;
   }

   /* Tier 1 只有 Texture2D[Array]（含立方），1 与 4 个采样 */
   dim = panfrost_translate_texture_dimension(template->target);
   if ((dim != MALI_TEXTURE_DIMENSION_2D && dim != MALI_TEXTURE_DIMENSION_CUBE) ||
       template->depth0 != 1) {
      mesa_loge("panfrost: tiled resource refused, target=%u dim=%u depth0=%u "
                "(only 2D textures, arrays and cubes are supported)",
                (unsigned)template->target, (unsigned)dim, template->depth0);
      return NULL;
   }
   if (template->nr_samples != 1 && template->nr_samples != 4) {
      mesa_loge("panfrost: tiled resource refused, samples=%u (Tier 1 allows "
                "1 or 4)", template->nr_samples);
      return NULL;
   }
   if (template->bind & PAN_BIND_SHARED_MASK) {
      mesa_loge("panfrost: tiled resource refused, bind=0x%x includes a shared "
                "or scanout bit", template->bind);
      return NULL;
   }

   format = template->format;
   if (util_format_has_stencil(util_format_description(format)) ||
       util_format_is_yuv(format) || util_format_get_blocksize(format) == 12) {
      mesa_loge("panfrost: tiled resource refused, format=%s (Tier 1 excludes "
                "stencil, video and 96-bit formats)",
                util_format_short_name(format));
      return NULL;
   }

   rsc = CALLOC_STRUCT(panfrost_resource);
   if (!rsc)
      return NULL;

   rsc->base = *template;
   rsc->base.screen = screen;
   pipe_reference_init(&rsc->base.reference, 1);
   util_range_init(&rsc->valid_buffer_range);

   /* 固定布局：U 形交错、不用 CRC，数组步长按 64 KiB */
   iprops = (struct pan_image_props){
      .modifier = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
      .format = format,
      .dim = dim,
      .extent_px = {
         .width = template->width0,
         .height = template->height0,
         .depth = 1,
      },
      .array_size = template->array_size,
      .nr_samples = MAX2(template->nr_samples, 1),
      .nr_slices = template->last_level + 1,
      .crc = false,
   };
   constraints = (struct pan_image_layout_constraints){
      .array_align_B = layout->array_align_B,
      .u_tiled.row_align_B = layout->row_align_B,
   };

   if (!panfrost_resource_init_image(screen, rsc, &iprops, 0, &constraints)) {
      mesa_loge("panfrost: tiled resource refused, panfrost layout rejected "
                "%ux%u %s array_size=%u mip_count=%u samples=%u",
                template->width0, template->height0,
                util_format_short_name(format), template->array_size,
                template->last_level, template->nr_samples);
      panfrost_resource_destroy(screen, &rsc->base);
      return NULL;
   }

   bytes = rsc->plane.layout.data_size_B;
   aligned = ALIGN_POT(bytes, 65536);

   /* 前端按 panfrost 给出的每级偏移、行距与层距把块拆成地址段，前提是各级逐级
    * 相接、行距按 row_align_B 对齐、层距按 array_align_B 对齐（pan_resource_layout.h）。
    * 逐级核对，不只核总字节数：不符时块会落到错误的地址上而建立时不报错。 */
   {
      struct pan_resource_level_layout levels[MAX_MIP_LEVELS];
      uint32_t tile_rows[MAX_MIP_LEVELS];
      const unsigned tile_h_el = pan_u_interleaved_tile_size_el(format).height;
      unsigned bad_level = 0;

      for (unsigned l = 0; l < iprops.nr_slices; l++) {
         levels[l] = panfrost_resource_level_layout(rsc, 0, l);
         tile_rows[l] = DIV_ROUND_UP(
            util_format_get_nblocksy(format, u_minify(template->height0, l)),
            tile_h_el);
      }

      enum pan_gpu_va_layout_status st = pan_gpu_va_layout_check(
         levels, tile_rows, iprops.nr_slices, iprops.nr_samples,
         rsc->plane.layout.array_stride_B, template->array_size,
         layout->row_align_B, layout->array_align_B, aligned, &bad_level);

      if (st != PAN_GPU_VA_LAYOUT_OK) {
         const unsigned l = MIN2(bad_level, iprops.nr_slices - 1);

         mesa_loge("panfrost: tiled resource refused, panfrost layout does not "
                   "match the tile addressing (%s) at %s %u: offset=%" PRIu64
                   " size=%" PRIu64 " row_stride=%u surface_stride=%" PRIu64
                   " tile_rows=%u array_stride=%" PRIu64 " reserved=%" PRIu64
                   " (%ux%u %s array_size=%u mip_count=%u samples=%u)",
                   pan_gpu_va_layout_status_name(st),
                   bad_level < iprops.nr_slices ? "mip" : "after mip", l,
                   levels[l].offset_B, levels[l].size_B, levels[l].row_stride_B,
                   levels[l].surface_stride_B, tile_rows[l],
                   (uint64_t)rsc->plane.layout.array_stride_B, aligned,
                   template->width0, template->height0,
                   util_format_short_name(format), template->array_size,
                   iprops.nr_slices, iprops.nr_samples);
         panfrost_resource_destroy(screen, &rsc->base);
         return NULL;
      }
   }

   res_label = panfrost_resource_new_label(rsc, iprops.modifier, NULL);
   rsc->gpu_va_bo = panfrost_bo_create_gpu_va(dev, aligned, PAN_BO_INVISIBLE,
                                              res_label, &va);
   if (!rsc->gpu_va_bo) {
      free(res_label);
      panfrost_resource_destroy(screen, &rsc->base);
      return NULL;
   }

   rsc->gpu_va = va;
   rsc->gpu_va_only = true;
   rsc->owns_label = true;
   rsc->modifier = iprops.modifier;
   rsc->modifier_constant = true;
   rsc->base.compression_rate = PIPE_COMPRESSION_FIXED_RATE_NONE;
   rsc->constant_stencil = true;
   rsc->plane.base = va;

   /* 块在 GPU 地址上的位置由后续的页表更新路径写，这里不映射 */

   panfrost_resource_set_damage_region(screen, &rsc->base, 0, NULL);

   *out_va = va;
   return &rsc->base;
}

bool
panfrost_resource_gpu_va_sample_stride(struct pipe_resource *prsc,
                                       unsigned level, uint64_t *out_stride_B)
{
   struct panfrost_resource *rsrc = pan_resource(prsc);

   if (!rsrc || !out_stride_B || !rsrc->gpu_va_only ||
       prsc->target == PIPE_BUFFER || level >= rsrc->image.props.nr_slices)
      return false;

   *out_stride_B = panfrost_resource_level_layout(rsrc, 0, level).surface_stride_B;
   return true;
}
#endif

void
panfrost_resource_change_format(struct panfrost_resource *rsrc,
                                enum pipe_format new_format,
                                struct panfrost_resource *save)
{
   if (!rsrc)
      return;

   assert(rsrc->image.props.modifier == DRM_FORMAT_MOD_LINEAR);
   assert(util_format_get_num_planes(new_format) == 1);
   assert(util_format_get_blockwidth(new_format) == 1 &&
          util_format_get_blockheight(new_format) == 1);
   assert(util_format_get_blockwidth(rsrc->image.props.format) == 1 &&
          util_format_get_blockheight(rsrc->image.props.format) == 1);

   if (new_format == rsrc->image.props.format)
      return;

   *save = *rsrc;

   unsigned old_res_plane_idx = pan_resource_plane_index(rsrc);
   enum pipe_format old_format =
      util_format_get_plane_format(rsrc->image.props.format, old_res_plane_idx);
   unsigned old_width =
      util_format_get_plane_width(rsrc->image.props.format, old_res_plane_idx,
                                  rsrc->image.props.extent_px.width);

   unsigned old_fmt_blksize = util_format_get_blocksize(old_format);
   unsigned new_fmt_blksize = util_format_get_blocksize(new_format);

   if (old_fmt_blksize != new_fmt_blksize) {
      assert((old_fmt_blksize * rsrc->base.width0) % new_fmt_blksize == 0);
      rsrc->base.width0 =
         (old_fmt_blksize * rsrc->base.width0) / new_fmt_blksize;
      rsrc->image.props.extent_px.width =
         (old_fmt_blksize * old_width) /
         new_fmt_blksize;
      rsrc->image.props.extent_px.height =
         util_format_get_plane_height(rsrc->image.props.format, old_res_plane_idx,
                                      rsrc->image.props.extent_px.height);
   }

   rsrc->base.next = NULL;
   rsrc->base.format = new_format;
   rsrc->image.props.format = new_format;
   rsrc->image.planes[0] = &rsrc->plane;
   rsrc->image.planes[1] = NULL;
   rsrc->image.planes[2] = NULL;
}

void
panfrost_resource_restore_format(struct panfrost_resource *rsrc,
                                 const struct panfrost_resource *saved)
{
   if (!rsrc)
      return;

   rsrc->base.next = saved->base.next;
   memcpy(rsrc->image.planes, saved->image.planes, sizeof(rsrc->image.planes));
   rsrc->base.format = saved->base.format;
   rsrc->image.props.format = saved->image.props.format;
   rsrc->base.width0 = saved->base.width0;
   rsrc->image.props.extent_px.width = saved->image.props.extent_px.width;
   rsrc->image.props.extent_px.height = saved->image.props.extent_px.height;
}

/* ------------------------------------------------------------------------
 * resource_copy_region：先走 GPU，GPU 做不了的才退回 util_resource_copy_region
 * （CPU 映射两边逐行拷）。
 *
 * 参考：freedreno 的 fd_resource_copy_region（先 blit，再 3D 管线拷贝，最后才软件
 * 拷贝）与 radeonsi 的 si_resource_copy_region、si_gfx_copy_image（缓冲走 GPU 缓冲
 * 拷贝；纹理在格式会改变取值时两边视图换成同字节数的 UINT 格式再 blit，逐位保留）
 * [参考: src/gallium/drivers/freedreno/freedreno_blitter.c 的 fd_resource_copy_region、
 * src/gallium/drivers/radeonsi/si_blit.c 的 si_resource_copy_region 与 si_gfx_copy_image]。
 *
 * 为什么要 GPU 优先：CPU 拷贝要先把两边的批交出去并等 GPU 完成（同步映射），还要
 * 两边都能 CPU 映射。只有 GPU 地址的平铺资源与导入时标了
 * PIPE_RESOURCE_FLAG_UNMAPPABLE 的共享分配映射不了，CPU 拷贝对它们只能经暂存资源，
 * 而暂存资源本身又要靠 GPU 拷贝。
 *
 * 纹理的 GPU 拷贝有两条：能渲染的格式 blit（panfrost_copy_texture_gpu）；blit 不了
 * 的（块压缩、96 位等）按块寻址的计算着色器拷贝（panfrost_copy_blocks_gpu，判定见
 * pan_resource_access.h 的 pan_copy_blocks_ok）。
 * ------------------------------------------------------------------------ */

/* 缓冲拷贝着色器的参数，经常量缓冲 0 传入 */
struct panfrost_copy_buffer_info {
   uint64_t src;
   uint64_t dst;
   uint32_t count; /* 本次派发要拷的单元数 */
   uint32_t pad;
};

/* 一个线程拷一个单元：16、4 或 1 字节，取两边地址与长度都能整除的最大者
 * （pan_copy_buffer_unit）。下表的次序就是着色器变体的编号。 */
#define PANFROST_COPY_BUFFER_WG_SIZE 64
#define PANFROST_COPY_BUFFER_MAX_WG  65535 /* pan_screen.c 报的 max_grid_size */

static const unsigned panfrost_copy_buffer_units[] = {16, 4, 1};

static_assert(ARRAY_SIZE(panfrost_copy_buffer_units) ==
                 PANFROST_COPY_BUFFER_VARIANTS,
              "panfrost_context::copy_buffer_cso has one slot per unit");

static nir_shader *
panfrost_create_copy_buffer_shader(struct panfrost_device *dev, unsigned unit)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(dev->arch),
      "panfrost_copy_buffer(unit=%u)", unit);

   b.shader->info.workgroup_size[0] = PANFROST_COPY_BUFFER_WG_SIZE;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_variable *info_ubo = nir_variable_create(
      b.shader, nir_var_mem_ubo,
      glsl_array_type(glsl_uint_type(),
                      sizeof(struct panfrost_copy_buffer_info) / 4, 0),
      "info_ubo");
   info_ubo->data.driver_location = 0;

   nir_def *src = nir_load_ubo(
      &b, 1, 64, nir_imm_int(&b, 0),
      nir_imm_int(&b, offsetof(struct panfrost_copy_buffer_info, src)),
      .align_mul = 8, .range = ~0);
   nir_def *dst = nir_load_ubo(
      &b, 1, 64, nir_imm_int(&b, 0),
      nir_imm_int(&b, offsetof(struct panfrost_copy_buffer_info, dst)),
      .align_mul = 8, .range = ~0);
   nir_def *count = nir_load_ubo(
      &b, 1, 32, nir_imm_int(&b, 0),
      nir_imm_int(&b, offsetof(struct panfrost_copy_buffer_info, count)),
      .align_mul = 4, .range = ~0);
   nir_def *idx = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);

   nir_push_if(&b, nir_ult(&b, idx, count));
   {
      nir_def *offset = nir_imul_imm(&b, nir_u2u64(&b, idx), unit);
      const unsigned comps = unit == 16 ? 4 : 1;
      const unsigned bits = unit == 1 ? 8 : 32;
      nir_def *v = nir_load_global(&b, comps, bits, nir_iadd(&b, src, offset),
                                   .align_mul = unit);

      nir_store_global(&b, v, nir_iadd(&b, dst, offset), .align_mul = unit);
   }
   nir_pop_if(&b, NULL);

   b.shader->info.num_ubos = 1;
   /* panfrost 按这一位判断 UBO 0 是不是用户 UBO（同 pan_mod_conv_cso.c） */
   b.shader->info.first_ubo_is_default_ubo = true;
   return b.shader;
}

/* 块拷贝着色器的参数，经常量缓冲 0 传入。坐标与尺寸以块计（块压缩格式一个压缩
 * 块，其余格式一个像素）。 */
struct panfrost_copy_blocks_info {
   uint64_t src;                /* 源 (level, 第一层) 的起点 */
   uint64_t dst;                /* 目标 (level, 第一层) 的起点 */
   uint64_t src_layer_stride_B; /* 相邻两层（3D 是两个深度切片）的字节距离 */
   uint64_t dst_layer_stride_B;
   uint32_t src_row_stride_B;   /* 线性：一行块；交错：一行微块 */
   uint32_t dst_row_stride_B;
   uint32_t src_x, src_y;
   uint32_t dst_x, dst_y;
   uint32_t width, height;
   uint32_t src_tile_shift;     /* 0 = 线性；否则交错布局微块边长的 log2 */
   uint32_t dst_tile_shift;
};

#define PANFROST_COPY_BLOCKS_WG 8 /* 工作组 8x8 个块 */

/* 块字节数的各个变体，次序就是着色器变体的编号（pan_copy_block_bytes_ok） */
static const unsigned panfrost_copy_block_sizes[] = {1, 2, 3, 4, 6, 8, 12, 16};

static_assert(ARRAY_SIZE(panfrost_copy_block_sizes) ==
                 PANFROST_COPY_BLOCKS_VARIANTS,
              "panfrost_context::copy_blocks_cso has one slot per block size");

/* NIR 里的 pan_block_offset（pan_resource_layout.h，主机单测按它与 pan_tiling.c
 * 核对）：块 (bx, by) 相对起点的字节偏移。tile_shift 是 uniform，线性与交错两种
 * 都算出来再按它选。 */
static nir_def *
panfrost_nir_space4(nir_builder *b, nir_def *v)
{
   nir_def *r = nir_iand_imm(b, v, 1);

   r = nir_ior(b, r, nir_ishl_imm(b, nir_iand_imm(b, v, 2), 1));
   r = nir_ior(b, r, nir_ishl_imm(b, nir_iand_imm(b, v, 4), 2));
   return nir_ior(b, r, nir_ishl_imm(b, nir_iand_imm(b, v, 8), 3));
}

static nir_def *
panfrost_nir_block_offset(nir_builder *b, nir_def *tile_shift,
                          nir_def *row_stride, unsigned block_B, nir_def *bx,
                          nir_def *by)
{
   nir_def *row64 = nir_u2u64(b, row_stride);
   nir_def *linear =
      nir_iadd(b, nir_imul(b, nir_u2u64(b, by), row64),
               nir_u2u64(b, nir_imul_imm(b, bx, block_B)));

   nir_def *mask =
      nir_iadd_imm(b, nir_ishl(b, nir_imm_int(b, 1), tile_shift), -1);
   nir_def *within = nir_ixor(
      b, nir_imul_imm(b, panfrost_nir_space4(b, nir_iand(b, by, mask)), 3),
      panfrost_nir_space4(b, nir_iand(b, bx, mask)));
   nir_def *tile = nir_ishl(b, nir_ushr(b, bx, tile_shift),
                            nir_iadd(b, tile_shift, tile_shift));
   nir_def *tiled = nir_iadd(
      b, nir_imul(b, nir_u2u64(b, nir_ushr(b, by, tile_shift)), row64),
      nir_u2u64(b, nir_imul_imm(b, nir_iadd(b, tile, within), block_B)));

   return nir_bcsel(b, nir_ieq_imm(b, tile_shift, 0), linear, tiled);
}

static nir_def *
panfrost_nir_info32(nir_builder *b, unsigned offset)
{
   return nir_load_ubo(b, 1, 32, nir_imm_int(b, 0), nir_imm_int(b, offset),
                       .align_mul = 4, .range = ~0);
}

static nir_def *
panfrost_nir_info64(nir_builder *b, unsigned offset)
{
   return nir_load_ubo(b, 1, 64, nir_imm_int(b, 0), nir_imm_int(b, offset),
                       .align_mul = 8, .range = ~0);
}

/* 一个线程拷一个块。块按 4、2 或 1 字节的单元逐个搬（取能整除块字节数的最大
 * 单元），单元的地址都按单元大小对齐：起点与行距按 64 字节对齐，块在行内与微块
 * 内的偏移都是块字节数的倍数。 */
static nir_shader *
panfrost_create_copy_blocks_shader(struct panfrost_device *dev,
                                   unsigned block_B)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(dev->arch),
      "panfrost_copy_blocks(block=%u)", block_B);
   const unsigned unit = block_B % 4 == 0 ? 4 : block_B % 2 == 0 ? 2 : 1;

   b.shader->info.workgroup_size[0] = PANFROST_COPY_BLOCKS_WG;
   b.shader->info.workgroup_size[1] = PANFROST_COPY_BLOCKS_WG;
   b.shader->info.workgroup_size[2] = 1;

   nir_variable *info_ubo = nir_variable_create(
      b.shader, nir_var_mem_ubo,
      glsl_array_type(glsl_uint_type(),
                      sizeof(struct panfrost_copy_blocks_info) / 4, 0),
      "info_ubo");
   info_ubo->data.driver_location = 0;

#define INFO32(f)                                                              \
   panfrost_nir_info32(&b, offsetof(struct panfrost_copy_blocks_info, f))
#define INFO64(f)                                                              \
   panfrost_nir_info64(&b, offsetof(struct panfrost_copy_blocks_info, f))
   nir_def *id = nir_load_global_invocation_id(&b, 32);
   nir_def *x = nir_channel(&b, id, 0);
   nir_def *y = nir_channel(&b, id, 1);
   nir_def *z = nir_u2u64(&b, nir_channel(&b, id, 2));

   nir_push_if(&b, nir_iand(&b, nir_ult(&b, x, INFO32(width)),
                            nir_ult(&b, y, INFO32(height))));
   {
      nir_def *src = nir_iadd(
         &b,
         nir_iadd(&b, INFO64(src), nir_imul(&b, z, INFO64(src_layer_stride_B))),
         panfrost_nir_block_offset(&b, INFO32(src_tile_shift),
                                   INFO32(src_row_stride_B), block_B,
                                   nir_iadd(&b, INFO32(src_x), x),
                                   nir_iadd(&b, INFO32(src_y), y)));
      nir_def *dst = nir_iadd(
         &b,
         nir_iadd(&b, INFO64(dst), nir_imul(&b, z, INFO64(dst_layer_stride_B))),
         panfrost_nir_block_offset(&b, INFO32(dst_tile_shift),
                                   INFO32(dst_row_stride_B), block_B,
                                   nir_iadd(&b, INFO32(dst_x), x),
                                   nir_iadd(&b, INFO32(dst_y), y)));

      for (unsigned i = 0; i < block_B; i += unit) {
         nir_def *v = nir_load_global(&b, 1, unit * 8, nir_iadd_imm(&b, src, i),
                                      .align_mul = unit);

         nir_store_global(&b, v, nir_iadd_imm(&b, dst, i), .align_mul = unit);
      }
   }
   nir_pop_if(&b, NULL);
#undef INFO32
#undef INFO64

   b.shader->info.num_ubos = 1;
   /* panfrost 按这一位判断 UBO 0 是不是用户 UBO（同 pan_mod_conv_cso.c） */
   b.shader->info.first_ubo_is_default_ubo = true;
   return b.shader;
}

/* 拷贝着色器放在上下文里（panfrost_context 的 copy_buffer_cso、copy_blocks_cso），
 * 第一次用到时建。同一上下文只在一个线程上用（gallium 的约定），建着色器不用加锁。
 * 无法创建（pipe_shader_from_nir 返回 NULL）时调用方走别的拷贝路径。 */
static void *
panfrost_copy_buffer_cso(struct panfrost_context *ctx, unsigned variant)
{
   struct pipe_context *pctx = &ctx->base;

   if (!ctx->copy_buffer_cso[variant]) {
      nir_shader *nir = panfrost_create_copy_buffer_shader(
         pan_device(pctx->screen), panfrost_copy_buffer_units[variant]);

      ctx->copy_buffer_cso[variant] = pipe_shader_from_nir(pctx, nir);
   }

   return ctx->copy_buffer_cso[variant];
}

static void *
panfrost_copy_blocks_cso(struct panfrost_context *ctx, unsigned variant)
{
   struct pipe_context *pctx = &ctx->base;

   if (!ctx->copy_blocks_cso[variant]) {
      nir_shader *nir = panfrost_create_copy_blocks_shader(
         pan_device(pctx->screen), panfrost_copy_block_sizes[variant]);

      ctx->copy_blocks_cso[variant] = pipe_shader_from_nir(pctx, nir);
   }

   return ctx->copy_blocks_cso[variant];
}

void
panfrost_resource_context_destroy(struct panfrost_context *ctx)
{
   struct pipe_context *pctx = &ctx->base;

   for (unsigned i = 0; i < PANFROST_COPY_BUFFER_VARIANTS; i++) {
      if (ctx->copy_buffer_cso[i])
         pctx->delete_compute_state(pctx, ctx->copy_buffer_cso[i]);
      ctx->copy_buffer_cso[i] = NULL;
   }
   for (unsigned i = 0; i < PANFROST_COPY_BLOCKS_VARIANTS; i++) {
      if (ctx->copy_blocks_cso[i])
         pctx->delete_compute_state(pctx, ctx->copy_blocks_cso[i]);
      ctx->copy_blocks_cso[i] = NULL;
   }
}

/* 资源的 GPU 地址起点。只有 GPU 地址的资源没有 BO，地址取预留段起点 plane.base；
 * 普通资源的 plane.base 与 bo->ptr.gpu 相同。 */
static uint64_t
panfrost_resource_gpu_base(const struct panfrost_resource *rsrc)
{
   return rsrc->plane.base;
}

/* 拷贝着色器派发前后的状态：两块资源经全局缓冲登记进批次，派发时按写记
 * （panfrost_launch_grid_on_batch），之后读写它们的批与 CPU 映射据此等这次拷贝；
 * 计算着色器与常量缓冲 0 派发完恢复，登记摘掉。 */
struct panfrost_copy_dispatch {
   unsigned saved_globals;
   struct pipe_constant_buffer saved_const;
   void *saved_cso;
};

static bool
panfrost_copy_dispatch_begin(struct panfrost_context *ctx, void *cso,
                             struct pipe_resource *src,
                             struct pipe_resource *dst,
                             struct panfrost_copy_dispatch *d)
{
   struct pipe_context *pctx = &ctx->base;

   d->saved_globals =
      util_dynarray_num_elements(&ctx->global_buffers, struct pipe_resource *);
   struct pipe_resource **slots =
      util_dynarray_grow(&ctx->global_buffers, struct pipe_resource *, 2);

   if (!slots)
      return false;

   slots[0] = NULL;
   slots[1] = NULL;
   pipe_resource_reference(&slots[0], src);
   pipe_resource_reference(&slots[1], dst);

   memset(&d->saved_const, 0, sizeof(d->saved_const));
   d->saved_cso = ctx->uncompiled[MESA_SHADER_COMPUTE];
   util_copy_constant_buffer(&d->saved_const,
                             &ctx->constant_buffer[MESA_SHADER_COMPUTE].cb[0]);
   pctx->bind_compute_state(pctx, cso);
   return true;
}

static void
panfrost_copy_dispatch_launch(struct panfrost_context *ctx, const void *info,
                              unsigned info_size,
                              const struct pipe_grid_info *grid)
{
   struct pipe_context *pctx = &ctx->base;
   struct pipe_constant_buffer cbuf = {
      .buffer_size = info_size,
      .user_buffer = info,
   };

   pctx->set_constant_buffer(pctx, MESA_SHADER_COMPUTE, 0, &cbuf);
   pctx->launch_grid(pctx, grid);
}

static void
panfrost_copy_dispatch_end(struct panfrost_context *ctx,
                           struct panfrost_copy_dispatch *d)
{
   struct pipe_context *pctx = &ctx->base;

   pctx->bind_compute_state(pctx, d->saved_cso);
   pctx->set_constant_buffer(pctx, MESA_SHADER_COMPUTE, 0, &d->saved_const);
   pipe_resource_reference(&d->saved_const.buffer, NULL);

   /* launch_grid 可能改写全局缓冲表的存储（重新分配），按下标取 */
   struct pipe_resource **g =
      util_dynarray_element(&ctx->global_buffers, struct pipe_resource *,
                            d->saved_globals);
   pipe_resource_reference(&g[0], NULL);
   pipe_resource_reference(&g[1], NULL);
   ctx->global_buffers.size = d->saved_globals * sizeof(struct pipe_resource *);
}

/* 在 GPU 上把 src 的 [src_x, src_x + size) 拷到 dst 的 dst_x 起。返回 false =
 * 没有拷（着色器无法创建），调用方退回别的路径。 */
static bool
panfrost_copy_buffer_gpu(struct panfrost_context *ctx, struct pipe_resource *dst,
                         unsigned dst_x, struct pipe_resource *src,
                         unsigned src_x, unsigned size)
{
   const uint64_t src_va = panfrost_resource_gpu_base(pan_resource(src)) + src_x;
   const uint64_t dst_va = panfrost_resource_gpu_base(pan_resource(dst)) + dst_x;

   if (size == 0)
      return true;

   const unsigned unit = pan_copy_buffer_unit(src_va, dst_va, size);
   unsigned variant = 0;

   while (panfrost_copy_buffer_units[variant] != unit)
      variant++;
   void *cso = panfrost_copy_buffer_cso(ctx, variant);

   if (!cso) {
      static uint32_t logged;

      if (p_atomic_inc_return(&logged) <= 4)
         mesa_loge("panfrost: GPU buffer copy unavailable (shader unit=%u could "
                   "not be created); copying %u bytes on the CPU", unit, size);
      return false;
   }

   struct panfrost_copy_dispatch d;

   if (!panfrost_copy_dispatch_begin(ctx, cso, src, dst, &d))
      return false;

   const uint64_t units = size / unit;
   const uint64_t per_launch =
      (uint64_t)PANFROST_COPY_BUFFER_WG_SIZE * PANFROST_COPY_BUFFER_MAX_WG;

   for (uint64_t done = 0; done < units; done += per_launch) {
      const uint32_t count = (uint32_t)MIN2(units - done, per_launch);
      struct panfrost_copy_buffer_info info = {
         .src = src_va + done * unit,
         .dst = dst_va + done * unit,
         .count = count,
      };
      struct pipe_grid_info grid = {
         .block = {PANFROST_COPY_BUFFER_WG_SIZE, 1, 1},
         .grid = {DIV_ROUND_UP(count, PANFROST_COPY_BUFFER_WG_SIZE), 1, 1},
      };

      panfrost_copy_dispatch_launch(ctx, &info, sizeof(info), &grid);
   }

   panfrost_copy_dispatch_end(ctx, &d);
   return true;
}

/* 资源在块拷贝里的布局（pan_resource_access.h 的 pan_copy_layout）。按实际排出的
 * 布局（image.props.modifier）判，不按对外的修饰符。 */
static enum pan_copy_layout
panfrost_copy_layout(const struct panfrost_resource *rsrc)
{
   if (rsrc->base.target == PIPE_BUFFER)
      return PAN_COPY_LAYOUT_OTHER;
   if (rsrc->image.props.modifier == DRM_FORMAT_MOD_LINEAR)
      return PAN_COPY_LAYOUT_LINEAR;
   if (rsrc->image.props.modifier ==
       DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED)
      return PAN_COPY_LAYOUT_U_INTERLEAVED;
   return PAN_COPY_LAYOUT_OTHER;
}

static bool
panfrost_copy_blocks_supported(const struct panfrost_resource *src,
                               const struct panfrost_resource *dst)
{
   return pan_copy_blocks_ok(src->image.props.format, panfrost_copy_layout(src),
                             MAX2(src->base.nr_samples, 1),
                             dst->image.props.format, panfrost_copy_layout(dst),
                             MAX2(dst->base.nr_samples, 1));
}

/* 块拷贝一边的寻址量：(level, layer0) 的起点、层距、行距与微块边长的 log2 */
static void
panfrost_copy_blocks_side(const struct panfrost_resource *rsrc, unsigned level,
                          unsigned layer0, uint64_t *base,
                          uint64_t *layer_stride, uint32_t *row_stride,
                          uint32_t *tile_shift)
{
   const bool is_3d = rsrc->base.target == PIPE_TEXTURE_3D;
   const uint64_t array_stride = rsrc->image.planes[0]->layout.array_stride_B;
   const struct pan_resource_level_layout lv =
      panfrost_resource_level_layout(rsrc, 0, level);

   *base = panfrost_resource_gpu_base(rsrc) +
           pan_resource_layer_offset(is_3d, array_stride, &lv, layer0);
   *layer_stride = pan_resource_layer_stride(is_3d, array_stride, &lv);
   *row_stride = lv.row_stride_B;
   *tile_shift = panfrost_copy_layout(rsrc) == PAN_COPY_LAYOUT_U_INTERLEAVED
                    ? pan_copy_block_tile_shift(rsrc->image.props.format)
                    : 0;
}

/* 在 GPU 上按块拷贝纹理：src 的 (src_level, src_box) 拷到 dst 的 (dst_level, dstx,
 * dsty, dstz)。坐标与盒以像素计，两边各按自己的块宽高换算成块；盒的宽高不是块
 * 宽高的倍数时（末几级小于一个块）向上取整，与 D3D 对块压缩拷贝的约定相同。返回
 * false = 这一对不能块拷贝（pan_copy_blocks_ok）或着色器无法创建，调用方走别的
 * 路径或拒绝。 */
static bool
panfrost_copy_blocks_gpu(struct panfrost_context *ctx,
                         struct pipe_resource *dst, unsigned dst_level,
                         unsigned dstx, unsigned dsty, unsigned dstz,
                         struct pipe_resource *src, unsigned src_level,
                         const struct pipe_box *src_box)
{
   struct panfrost_resource *psrc = pan_resource(src);
   struct panfrost_resource *pdst = pan_resource(dst);
   const enum pipe_format sfmt = psrc->image.props.format;
   const enum pipe_format dfmt = pdst->image.props.format;

   if (!panfrost_copy_blocks_supported(psrc, pdst))
      return false;
   if (src_box->width <= 0 || src_box->height <= 0 || src_box->depth <= 0)
      return true;

   const unsigned block_B = util_format_get_blocksize(sfmt);
   unsigned variant = 0;

   while (panfrost_copy_block_sizes[variant] != block_B)
      variant++;
   void *cso = panfrost_copy_blocks_cso(ctx, variant);

   if (!cso) {
      static uint32_t logged;

      if (p_atomic_inc_return(&logged) == 1)
         mesa_loge("panfrost: GPU block copy unavailable (shader block=%u could "
                   "not be created) for %s -> %s", block_B,
                   util_format_short_name(sfmt), util_format_short_name(dfmt));
      return false;
   }

   struct panfrost_copy_blocks_info info = {
      .src_x = src_box->x / util_format_get_blockwidth(sfmt),
      .src_y = src_box->y / util_format_get_blockheight(sfmt),
      .dst_x = dstx / util_format_get_blockwidth(dfmt),
      .dst_y = dsty / util_format_get_blockheight(dfmt),
      .width = util_format_get_nblocksx(sfmt, src_box->width),
      .height = util_format_get_nblocksy(sfmt, src_box->height),
   };

   panfrost_copy_blocks_side(psrc, src_level, src_box->z, &info.src,
                             &info.src_layer_stride_B, &info.src_row_stride_B,
                             &info.src_tile_shift);
   panfrost_copy_blocks_side(pdst, dst_level, dstz, &info.dst,
                             &info.dst_layer_stride_B, &info.dst_row_stride_B,
                             &info.dst_tile_shift);

   struct panfrost_copy_dispatch d;

   if (!panfrost_copy_dispatch_begin(ctx, cso, src, dst, &d))
      return false;

   const struct pipe_grid_info grid = {
      .block = {PANFROST_COPY_BLOCKS_WG, PANFROST_COPY_BLOCKS_WG, 1},
      .grid = {DIV_ROUND_UP(info.width, PANFROST_COPY_BLOCKS_WG),
               DIV_ROUND_UP(info.height, PANFROST_COPY_BLOCKS_WG),
               (unsigned)src_box->depth},
   };

   panfrost_copy_dispatch_launch(ctx, &info, sizeof(info), &grid);
   panfrost_copy_dispatch_end(ctx, &d);

   /* 目标这一级有了内容；校验和与 CPU 写同样作废（panfrost_ptr_unmap） */
   BITSET_SET(pdst->valid.data, dst_level);
   pdst->valid.crc = false;
   return true;
}

/* 在 GPU 上 blit 拷贝纹理。返回 false = 这一对不能 blit，调用方改走块拷贝
 * （panfrost_copy_blocks_gpu）。块压缩格式不能作渲染目标，在这里直接返回 false。 */
static bool
panfrost_copy_texture_gpu(struct panfrost_context *ctx,
                          struct pipe_resource *dst, unsigned dst_level,
                          unsigned dstx, unsigned dsty, unsigned dstz,
                          struct pipe_resource *src, unsigned src_level,
                          const struct pipe_box *src_box)
{
   if (util_format_is_compressed(src->format) ||
       util_format_is_compressed(dst->format) ||
       util_format_get_blocksize(src->format) !=
          util_format_get_blocksize(dst->format) ||
       MAX2(src->nr_samples, 1) != MAX2(dst->nr_samples, 1))
      return false;

   struct pipe_blit_info info = {0};

   info.src.resource = src;
   info.src.level = src_level;
   info.src.box = *src_box;
   info.dst.resource = dst;
   info.dst.level = dst_level;
   u_box_3d(dstx, dsty, dstz, src_box->width, src_box->height, src_box->depth,
            &info.dst.box);
   info.filter = PIPE_TEX_FILTER_NEAREST;
   info.render_condition_enable = false;

   if (util_format_is_depth_or_stencil(src->format) ||
       util_format_is_depth_or_stencil(dst->format)) {
      /* 深度模板只按原格式拷：UINT 视图不能作深度模板附件 */
      if (src->format != dst->format)
         return false;
      info.src.format = info.dst.format = src->format;
   } else {
      const enum pipe_format view =
         pan_copy_view_format(src->format, dst->format);

      if (view == PIPE_FORMAT_NONE)
         return false;
      info.src.format = info.dst.format = view;
   }
   info.mask = util_format_get_mask(info.src.format);

   if (!util_blitter_is_blit_supported(ctx->blitter, &info))
      return false;

   panfrost_blit(&ctx->base, &info);
   return true;
}

static bool panfrost_map_uses_staging(const struct panfrost_resource *rsrc);
static bool panfrost_staging_roundtrip_ok(struct panfrost_context *ctx,
                                          struct panfrost_resource *rsrc,
                                          const struct pipe_box *box);

/* 资源的 (level, box) 能不能经 CPU 映射读写：直接映射，或经暂存资源往返。与
 * panfrost_ptr_map 暂存分支的判据相同（panfrost_staging_roundtrip_ok）。 */
static bool
panfrost_resource_cpu_copy_ok(struct panfrost_context *ctx,
                              struct pipe_resource *prsc,
                              const struct pipe_box *box)
{
   struct panfrost_resource *rsrc = pan_resource(prsc);

   return !panfrost_map_uses_staging(rsrc) ||
          panfrost_staging_roundtrip_ok(ctx, rsrc, box);
}

static void
panfrost_resource_copy_region(struct pipe_context *pctx,
                              struct pipe_resource *dst, unsigned dst_level,
                              unsigned dstx, unsigned dsty, unsigned dstz,
                              struct pipe_resource *src, unsigned src_level,
                              const struct pipe_box *src_box)
{
   struct panfrost_context *ctx = pan_context(pctx);

   if (dst->target == PIPE_BUFFER && src->target == PIPE_BUFFER) {
      if (panfrost_copy_buffer_gpu(ctx, dst, dstx, src, src_box->x,
                                   src_box->width))
         return;
   } else if (dst->target != PIPE_BUFFER && src->target != PIPE_BUFFER) {
      if (panfrost_copy_texture_gpu(ctx, dst, dst_level, dstx, dsty, dstz, src,
                                    src_level, src_box))
         return;
      if (panfrost_copy_blocks_gpu(ctx, dst, dst_level, dstx, dsty, dstz, src,
                                   src_level, src_box))
         return;
   }

   struct pipe_box dst_box;

   u_box_3d(dstx, dsty, dstz, src_box->width, src_box->height, src_box->depth,
            &dst_box);
   if (!panfrost_resource_cpu_copy_ok(ctx, src, src_box) ||
       !panfrost_resource_cpu_copy_ok(ctx, dst, &dst_box)) {
      static uint32_t logged;

      if (p_atomic_inc_return(&logged) == 1)
         mesa_loge("panfrost: resource_copy_region refused: src %s modifier "
                   "0x%" PRIx64 " %s level %u box %d,%d,%d %dx%dx%d -> dst %s "
                   "modifier 0x%" PRIx64 " %s level %u at %u,%u,%u: no GPU copy "
                   "fits this pair, and a side without a CPU mapping cannot "
                   "round-trip through a linear staging resource (later "
                   "refusals are only counted)",
                   util_format_short_name(src->format),
                   pan_resource(src)->image.props.modifier,
                   pan_resource(src)->gpu_va_only ? "gpu-va-only" : "bo",
                   src_level, src_box->x, src_box->y, src_box->z,
                   src_box->width, src_box->height, src_box->depth,
                   util_format_short_name(dst->format),
                   pan_resource(dst)->image.props.modifier,
                   pan_resource(dst)->gpu_va_only ? "gpu-va-only" : "bo",
                   dst_level, dstx, dsty, dstz);
      return;
   }

   util_resource_copy_region(pctx, dst, dst_level, dstx, dsty, dstz, src,
                             src_level, src_box);
}

/* Most of the time we can do CPU-side transfers, but sometimes we need to use
 * the 3D pipe for this. Let's wrap u_blitter to blit to/from staging textures.
 * Code adapted from freedreno */

/* 生成暂存资源的模板：线性、单个 LOD、大小取映射范围。创建暂存资源与计算它的
 * 字节数共用这一份模板，两处的布局因此一致。 */
static void
pan_staging_template(const struct panfrost_resource *rsc,
                     const struct pipe_box *box, struct pipe_resource *tmpl)
{
   *tmpl = rsc->base;

   tmpl->width0 = box->width;
   tmpl->height0 = box->height;
   /* for array textures, box->depth is the array_size, otherwise
    * for 3d textures, it is the depth:
    */
   if (tmpl->array_size > 1) {
      if (tmpl->target == PIPE_TEXTURE_CUBE)
         tmpl->target = PIPE_TEXTURE_2D_ARRAY;
      tmpl->array_size = box->depth;
      tmpl->depth0 = 1;
   } else {
      tmpl->array_size = 1;
      tmpl->depth0 = box->depth;
   }
   tmpl->last_level = 0;
   tmpl->bind |= PIPE_BIND_LINEAR;
   tmpl->bind &= ~PAN_BIND_SHARED_MASK;
   /* 暂存资源是本进程新建的线性资源，CPU 映射得了 */
   tmpl->flags &= ~PIPE_RESOURCE_FLAG_UNMAPPABLE;
   tmpl->compression_rate = PIPE_COMPRESSION_FIXED_RATE_NONE;
}

/* 创建暂存资源。返回 NULL 表示无法创建（BO 分配失败，例如设备已被移除），调用方
 * 按映射失败处理。 */
static struct panfrost_resource *
pan_alloc_staging(struct panfrost_context *ctx, struct panfrost_resource *rsc,
                  unsigned level, const struct pipe_box *box)
{
   struct pipe_context *pctx = &ctx->base;
   struct pipe_resource tmpl;

   pan_staging_template(rsc, box, &tmpl);

   struct pipe_resource *pstaging =
      pctx->screen->resource_create(pctx->screen, &tmpl);
   if (!pstaging)
      return NULL;

   return pan_resource(pstaging);
}

/* 计算暂存资源按布局要分配的字节数，仅计算布局，不分配。用于暂存资源无法创建时
 * 写入原因行，与 pan_wddm_kmod 那一行的分配大小对照；那一行的大小是本值按 4 KiB
 * 向上取整的结果（panfrost_bo_create）。
 *
 * 当格式有多个平面时，模板的 next 指向原资源的其余平面，计算布局会改写那些平面
 * 的指针；断开 next 又会使平面数的断言失败。因此，多平面格式不计算，返回 0。
 * 布局无法计算时同样返回 0。 */
static uint64_t
pan_staging_bytes(struct pipe_screen *screen,
                  const struct panfrost_resource *rsc,
                  const struct pipe_box *box)
{
   struct panfrost_resource layout = {0};

   pan_staging_template(rsc, box, &layout.base);
   if (util_format_get_num_planes(layout.base.format) != 1)
      return 0;

   layout.base.next = NULL;
   if (!panfrost_resource_try_setup(screen, &layout, DRM_FORMAT_MOD_INVALID,
                                    layout.base.format, 0))
      return 0;

   return layout.plane.layout.data_size_B;
}

/* 纹理与它的暂存资源之间一个方向的 blit（to_staging 为真是原资源 → 暂存资源）。
 * 暂存资源是同格式、单级的线性资源，盒在暂存资源里从原点开始。 */
static void
pan_staging_blit_info(struct pipe_resource *rsc, unsigned level,
                      const struct pipe_box *box, struct pipe_resource *staging,
                      bool to_staging, struct pipe_blit_info *blit)
{
   struct pipe_box staging_box = *box;

   staging_box.x = 0;
   staging_box.y = 0;
   staging_box.z = 0;

   memset(blit, 0, sizeof(*blit));
   if (to_staging) {
      blit->src.resource = rsc;
      blit->src.format = rsc->format;
      blit->src.level = level;
      blit->src.box = *box;
      blit->dst.resource = staging;
      blit->dst.format = staging->format;
      blit->dst.level = 0;
      blit->dst.box = staging_box;
   } else {
      blit->src.resource = staging;
      blit->src.format = staging->format;
      blit->src.level = 0;
      blit->src.box = staging_box;
      blit->dst.resource = rsc;
      blit->dst.format = rsc->format;
      blit->dst.level = level;
      blit->dst.box = *box;
   }
   blit->mask = util_format_get_mask(blit->src.format);
   blit->filter = PIPE_TEX_FILTER_NEAREST;
}

/* 经暂存资源映射的资源，(level, box) 能不能与暂存资源往返：缓冲用 GPU 缓冲拷贝，
 * 恒可以；纹理要两个方向都能 blit（u_blitter 只看格式、目标与采样数，暂存资源
 * 按模板判，不用建），或者能按块拷贝（panfrost_copy_blocks_gpu，暂存资源是线性
 * 布局）。都不行时（例如 AFBC 的不可渲染格式）映射拒绝并写原因，不进
 * panfrost_blit 的 UNREACHABLE。 */
static bool
panfrost_staging_roundtrip_ok(struct panfrost_context *ctx,
                              struct panfrost_resource *rsrc,
                              const struct pipe_box *box)
{
   if (rsrc->base.target == PIPE_BUFFER)
      return true;

   struct pipe_resource tmpl;
   struct pipe_blit_info to, from;

   pan_staging_template(rsrc, box, &tmpl);
   pan_staging_blit_info(&rsrc->base, 0, box, &tmpl, true, &to);
   pan_staging_blit_info(&rsrc->base, 0, box, &tmpl, false, &from);
   if (util_blitter_is_blit_supported(ctx->blitter, &to) &&
       util_blitter_is_blit_supported(ctx->blitter, &from))
      return true;

   return pan_copy_blocks_ok(rsrc->image.props.format, panfrost_copy_layout(rsrc),
                             MAX2(rsrc->base.nr_samples, 1),
                             rsrc->image.props.format, PAN_COPY_LAYOUT_LINEAR,
                             MAX2(tmpl.nr_samples, 1));
}

/* 纹理与暂存资源之间拷一次：能 blit 就 blit，否则按块拷贝。映射之前已按
 * panfrost_staging_roundtrip_ok 核过，块拷贝只会因着色器无法创建而失败（那里
 * 已写原因），这里再写一行哪一次往返没有做。 */
static void
pan_staging_copy(struct pipe_context *pctx, struct panfrost_transfer *trans,
                 bool to_staging)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct pipe_resource *rsc = trans->base.resource;
   struct pipe_resource *staging = trans->staging.rsrc;
   struct pipe_blit_info blit;

   pan_staging_blit_info(rsc, trans->base.level, &trans->base.box, staging,
                         to_staging, &blit);
   if (util_blitter_is_blit_supported(ctx->blitter, &blit)) {
      panfrost_blit_no_afbc_legalization(pctx, &blit);
      return;
   }

   if (panfrost_copy_blocks_gpu(ctx, blit.dst.resource, blit.dst.level,
                                blit.dst.box.x, blit.dst.box.y, blit.dst.box.z,
                                blit.src.resource, blit.src.level,
                                &blit.src.box))
      return;

   static uint32_t logged;

   if (p_atomic_inc_return(&logged) == 1)
      mesa_loge("panfrost: staging %s for %s modifier 0x%" PRIx64 " level %u "
                "box %d,%d,%d %dx%dx%d was not done (no blit and no block "
                "copy); later failures are only counted",
                to_staging ? "read" : "write-back",
                util_format_short_name(rsc->format),
                pan_resource(rsc)->image.props.modifier, trans->base.level,
                trans->base.box.x, trans->base.box.y, trans->base.box.z,
                trans->base.box.width, trans->base.box.height,
                trans->base.box.depth);
}

/* 缓冲的暂存往返：缓冲不能 blit，用 GPU 缓冲拷贝。拷不了（着色器无法创建）时
 * 不退回 CPU 拷贝：原缓冲映射不了，CPU 拷贝又会走回暂存，写一行原因。 */
static void
pan_copy_buffer_staging(struct panfrost_context *ctx, struct pipe_resource *dst,
                        unsigned dst_x, struct pipe_resource *src,
                        unsigned src_x, unsigned size, const char *what)
{
   if (panfrost_copy_buffer_gpu(ctx, dst, dst_x, src, src_x, size))
      return;

   static uint32_t logged;

   if (p_atomic_inc_return(&logged) <= 8)
      mesa_loge("panfrost: staging %s of %u bytes for a buffer without a CPU "
                "mapping was not done (no GPU buffer copy)", what, size);
}

static void
pan_blit_from_staging(struct pipe_context *pctx,
                      struct panfrost_transfer *trans)
{
   struct pipe_resource *dst = trans->base.resource;

   if (dst->target == PIPE_BUFFER) {
      pan_copy_buffer_staging(pan_context(pctx), dst, trans->base.box.x,
                              trans->staging.rsrc, 0, trans->base.box.width,
                              "write-back");
      return;
   }

   pan_staging_copy(pctx, trans, false);
}

static void
pan_blit_to_staging(struct pipe_context *pctx, struct panfrost_transfer *trans)
{
   struct pipe_resource *src = trans->base.resource;

   if (src->target == PIPE_BUFFER) {
      pan_copy_buffer_staging(pan_context(pctx), trans->staging.rsrc, 0, src,
                              trans->base.box.x, trans->base.box.width,
                              "read");
      return;
   }

   pan_staging_copy(pctx, trans, true);
}

static void
panfrost_load_tiled_images(struct panfrost_transfer *transfer,
                           struct panfrost_resource *rsrc)
{
   struct pipe_transfer *ptrans = &transfer->base;
   unsigned level = ptrans->level;

   /* If the requested level of the image is uninitialized, it's not
    * necessary to copy it. Leave the result unintiialized too.
    */
   if (!BITSET_TEST(rsrc->valid.data, level))
      return;

   struct panfrost_bo *bo = rsrc->bo;
   unsigned stride =
      rsrc->image.props.dim == MALI_TEXTURE_DIMENSION_3D
         ? rsrc->plane.layout.slices[level].tiled_or_linear.surface_stride_B
         : rsrc->plane.layout.array_stride_B;

   /* Otherwise, load each layer separately, required to load from 3D and
    * array textures.
    */
   for (unsigned z = 0; z < ptrans->box.depth; ++z) {
      void *dst = transfer->map + (ptrans->layer_stride * z);
      uint8_t *map = bo->ptr.cpu + rsrc->plane.layout.slices[level].offset_B +
                     (z + ptrans->box.z) * stride;

      pan_load_tiled_image(
         dst, map, ptrans->box.x, ptrans->box.y, ptrans->box.width,
         ptrans->box.height, ptrans->stride,
         rsrc->plane.layout.slices[level].tiled_or_linear.row_stride_B,
         rsrc->image.props.format, PAN_INTERLEAVE_NONE);
   }
}

#if MESA_DEBUG

static void
dump_headerblock(struct panfrost_resource *rsrc, uint32_t idx)
{
   panfrost_bo_wait(rsrc->bo, INT64_MAX, false);

   uint8_t *ptr = rsrc->bo->ptr.cpu;
   struct pan_afbc_headerblock *header = (struct pan_afbc_headerblock *)
      (ptr + (idx * AFBC_HEADER_BYTES_PER_TILE));
   uint32_t *header_u32 = (uint32_t *)header;
   uint32_t *body = (uint32_t *)(ptr + header->payload.offset);
   struct pan_image_block_size block_sz =
      pan_afbc_subblock_size(rsrc->modifier);
   unsigned pixel_sz = util_format_get_blocksize(rsrc->base.format);
   unsigned uncompressed_size = pixel_sz * block_sz.width * block_sz.height;
   uint32_t size = pan_afbc_payload_size(7, *header, uncompressed_size);

   fprintf(stderr, "  Header: %08x %08x %08x %08x (size: %u bytes)\n",
           header_u32[0], header_u32[1], header_u32[2], header_u32[3], size);
   if (size > 0) {
      fprintf(stderr, "  Body:   %08x %08x %08x %08x\n", body[0], body[1],
              body[2], body[3]);
   } else {
      fprintf(stderr, "  Color:  0x%02x%02x%02x%02x\n",
              header->color.rgba8888.r, header->color.rgba8888.g,
              header->color.rgba8888.b, header->color.rgba8888.a);
   }
   fprintf(stderr, "\n");
}

void
pan_dump_resource(struct panfrost_context *ctx, struct panfrost_resource *rsc)
{
   struct pipe_context *pctx = &ctx->base;
   struct pipe_resource tmpl = rsc->base;
   struct pipe_resource *plinear = NULL;
   struct panfrost_resource *linear = rsc;
   struct pipe_blit_info blit = {0};
   struct pipe_box box;
   char buffer[1024];

   if (rsc->modifier != DRM_FORMAT_MOD_LINEAR) {
      tmpl.bind |= PIPE_BIND_LINEAR;
      tmpl.bind &= ~PAN_BIND_SHARED_MASK;

      plinear = pctx->screen->resource_create(pctx->screen, &tmpl);
      u_box_2d(0, 0, rsc->base.width0, rsc->base.height0, &box);

      blit.src.resource = &rsc->base;
      blit.src.format = rsc->base.format;
      blit.src.level = 0;
      blit.src.box = box;
      blit.dst.resource = plinear;
      blit.dst.format = rsc->base.format;
      blit.dst.level = 0;
      blit.dst.box = box;
      blit.mask = util_format_get_mask(blit.dst.format);
      blit.filter = PIPE_TEX_FILTER_NEAREST;

      panfrost_blit(pctx, &blit);

      linear = pan_resource(plinear);
   }

   panfrost_flush_writer(ctx, linear, "dump image");
   panfrost_bo_wait(linear->bo, INT64_MAX, false);

   if (!panfrost_bo_mmap(linear->bo)) {
      static unsigned frame_count = 0;
      frame_count++;
      snprintf(buffer, sizeof(buffer), "dump_image.%04d", frame_count);

      debug_dump_image(
         buffer, rsc->base.format, 0 /* UNUSED */, rsc->base.width0,
         rsc->base.height0,
         linear->plane.layout.slices[0].tiled_or_linear.row_stride_B,
         linear->bo->ptr.cpu);
   } else {
      mesa_loge("failed to mmap, not dumping resource");
   }

   if (plinear)
      pipe_resource_reference(&plinear, NULL);
}

#endif

static void
panfrost_store_tiled_images(struct panfrost_transfer *transfer,
                            struct panfrost_resource *rsrc)
{
   struct panfrost_bo *bo = rsrc->bo;
   struct pipe_transfer *ptrans = &transfer->base;
   unsigned level = ptrans->level;
   unsigned stride =
      rsrc->image.props.dim == MALI_TEXTURE_DIMENSION_3D
         ? rsrc->plane.layout.slices[level].tiled_or_linear.surface_stride_B
         : rsrc->plane.layout.array_stride_B;

   /* Otherwise, store each layer separately, required to store to 3D and
    * array textures.
    */
   for (unsigned z = 0; z < ptrans->box.depth; ++z) {
      void *src = transfer->map + (ptrans->layer_stride * z);
      uint8_t *map = bo->ptr.cpu + rsrc->plane.layout.slices[level].offset_B +
                     (z + ptrans->box.z) * stride;

      pan_store_tiled_image(
         map, src, ptrans->box.x, ptrans->box.y, ptrans->box.width,
         ptrans->box.height,
         rsrc->plane.layout.slices[level].tiled_or_linear.row_stride_B,
         ptrans->stride, rsrc->image.props.format, PAN_INTERLEAVE_NONE);
   }
}

static bool
panfrost_box_covers_resource(const struct pipe_resource *resource,
                             const struct pipe_box *box)
{
   return resource->last_level == 0 &&
          util_texrange_covers_whole_level(resource, 0, box->x, box->y, box->z,
                                           box->width, box->height, box->depth);
}

static bool
panfrost_can_discard(struct pipe_resource *resource, const struct pipe_box *box,
                     unsigned usage)
{
   struct panfrost_resource *rsrc = pan_resource(resource);

   /* 只有 GPU 地址的平铺资源 bo 为空（pan_resource_access.h 的 pan_map_can_discard） */
   return pan_map_can_discard(
      usage & PIPE_MAP_DISCARD_RANGE, usage & PIPE_MAP_UNSYNCHRONIZED,
      resource->flags & PIPE_RESOURCE_FLAG_MAP_PERSISTENT,
      panfrost_box_covers_resource(resource, box), rsrc->bo != NULL,
      rsrc->bo && (rsrc->bo->flags & PAN_BO_SHARED));
}

/* 资源的映射是否经暂存资源：AFBC、AFRC 没有软件读写例程；只有 GPU 地址的平铺
 * 资源与导入时标了 PIPE_RESOURCE_FLAG_UNMAPPABLE 的共享分配没有 CPU 映射。暂存
 * 资源是线性的，读映射之前由 GPU 从原资源拷进来，写映射在 unmap 时由 GPU 拷回。 */
static bool
panfrost_map_uses_staging(const struct panfrost_resource *rsrc)
{
   return pan_map_uses_staging(drm_is_afbc(rsrc->modifier),
                               drm_is_afrc(rsrc->modifier), rsrc->gpu_va_only,
                               pan_bo_is_unmappable_import(rsrc->bo));
}

/* ---- 映射要等 GPU 时的诊断（判定与行的写法在
 * pan_resource_map_fail.h） ---- */

#ifdef _WIN32
/* 读回分段等待的日志口：前端（d3d10umd）经 panfrost_set_map_wait_sink 交一个写进
 * 用户态驱动日志的函数（行不含换行）；没交时走 mesa_loge（Windows 上只到 stderr
 * 与调试器，录屏的 capprobe 的 stderr 不进开发板转出的日志）。进程级。 */
static void (*panfrost_map_wait_sink)(const char *line);

/* 读数：本上下文已交出的最后一个点与提交栅栏的当前值、bo 的访问记录里没到点的
 * 项（bo 为 NULL 时不读记录）、本上下文里还用着 bo 的未交出批数，以及最近一次
 * 提交排在前面的 GPU 等待（分页栅栏的快照只读值，SEH 包裹，见 pan_wddm_fence.h） */
static void
panfrost_map_wait_note_fill(struct panfrost_context *ctx,
                            const struct panfrost_bo *bo,
                            enum pan_map_busy_why why, bool wait_readers,
                            struct pan_map_wait_note *n)
{
   memset(n, 0, sizeof(*n));
   n->why = why;
   if (bo)
      panfrost_bo_sync_pending_note((struct panfrost_bo *)bo, ctx->fence_holder,
                                    wait_readers, n);
   n->ctx_point = ctx->point;
   n->ctx_value = pan_wddm_fence_read(&ctx->fence);
   n->unsubmitted = panfrost_count_batches_using_bo(ctx, bo);
   n->gpu_waits = ctx->last_submit_gpu_waits;
   n->paging_point = ctx->last_submit_paging_point;
   n->paging_value = ctx->last_submit_paging_point
                        ? pan_wddm_fence_read(&ctx->last_submit_paging_fence)
                        : 0;
}
#endif

/* DONTBLOCK 的映射报忙时记下原因与读数（上下文的 map_busy），返回 true（调用方原样
 * 作"会阻塞"返回）。在交出写者之后调：记录与未交出批数都是交出之后的读数。 */
static bool
panfrost_map_busy_record(struct panfrost_context *ctx,
                         const struct panfrost_bo *bo,
                         enum pan_map_busy_why why, bool wait_readers)
{
#ifdef _WIN32
   panfrost_map_wait_note_fill(ctx, bo, why, wait_readers, &ctx->map_busy);
#else
   (void)ctx;
   (void)bo;
   (void)why;
   (void)wait_readers;
#endif
   return true;
}

void
panfrost_set_map_wait_sink(void (*sink)(const char *line))
{
#ifdef _WIN32
   p_atomic_set(&panfrost_map_wait_sink, sink);
#else
   (void)sink;
#endif
}

unsigned
panfrost_map_busy_describe(struct pipe_context *pctx, char *buf, unsigned size)
{
   if (!buf || size == 0)
      return 0;
   buf[0] = '\0';
#ifdef _WIN32
   if (!pctx)
      return 0;

   const struct panfrost_context *ctx = pan_context(pctx);

   if (ctx->map_busy.why == PAN_MAP_BUSY_NONE)
      return 0;

   const int n = pan_map_wait_note_format(buf, size, &ctx->map_busy);

   if (n <= 0)
      return 0;
   return (unsigned)n < size ? (unsigned)n : size - 1;
#else
   (void)pctx;
   return 0;
#endif
}

/* PIPE_MAP_DONTBLOCK（d3d10umd ResourceMap 的 D3D10_DDI_MAP_FLAG_DONOTWAIT）的
 * gallium 约定是"映射要等 GPU 就别等，返回 NULL"；资源仍被 GPU 占用时前端报
 * DXGI_DDI_ERR_WASSTILLDRAWING [SDK: um/d3d10umddi.h 的 D3D10_DDI_MAP_FLAG_DONOTWAIT]。
 * 前端自己判不了"这个资源还在被 GPU 用"（待提交的批、已提交未完成的访问都在
 * panfrost 内部），只靠上下文级的 fence 会把无关的 GPU 工作也算成忙、让轮询方
 * 饿死，所以判忙放在这里，按与同步分支相同的条件：
 *   - UNSYNCHRONIZED：本就不等，不拦；
 *   - 经暂存资源的映射（panfrost_map_uses_staging）：写映射在映射时不等任何东西
 *     （拷回排在 unmap 时），不拦；读映射要等写原资源的批：待提交的批异步交出后
 *     回"会阻塞"，已提交的按原资源 BO 的访问记录判（只有 GPU 地址的资源没有 BO，
 *     按本上下文的提交栅栏判，见下）；
 *   - DISCARD 且 BO 非共享：映射会换新 BO，不等，不拦（BO 共享时那条路退回
 *     flush + 等，要拦）；
 *   - 其余：写映射要等所有访问它的批（待提交的 + 已提交未完成的），读映射只等
 *     写它的批。待提交的批会被异步交出（不等），让调用方后面的轮询能看到完成；
 *     已提交的用 panfrost_bo_wait(bo, 0, …) 判（只读栅栏值，不进内核）。
 * 返回 true = 会阻塞，调用方返回 NULL（不建 transfer）。每个"会阻塞"的出口都经
 * panfrost_map_busy_record 把原因与读数记在上下文的 map_busy 上（前端取去写进
 * "还在画"行）。 */
static bool
panfrost_map_would_block(struct panfrost_context *ctx,
                         struct pipe_resource *resource,
                         const struct pipe_box *box, unsigned usage)
{
   struct panfrost_resource *rsrc = pan_resource(resource);
   bool write = usage & PIPE_MAP_WRITE;

   if (usage & PIPE_MAP_UNSYNCHRONIZED)
      return false;
   if (!write && !(usage & PIPE_MAP_READ))
      return false;

   if (panfrost_map_uses_staging(rsrc)) {
      if (!(usage & PIPE_MAP_READ))
         return false;

      if (panfrost_any_batch_writes_rsrc(ctx, rsrc)) {
         panfrost_flush_writer(ctx, rsrc, "DONTBLOCK staged read map");
         return panfrost_map_busy_record(ctx, rsrc->bo,
                                         PAN_MAP_BUSY_WRITER_FLUSHED, false);
      }

      if (rsrc->bo)
         return !panfrost_bo_wait(rsrc->bo, 0, false) &&
                panfrost_map_busy_record(ctx, rsrc->bo, PAN_MAP_BUSY_SUBMITTED,
                                         false);

#ifdef _WIN32
      /* 只有 GPU 地址的资源不进批次的 BO 表、没有访问记录（pan_gpu_va_only.h）：
       * 待提交的批上面已按"可能写过"交出；已提交的按本上下文的提交栅栏判，栅栏
       * 到点即本上下文写它的批都已完成。 */
      return ctx->point != 0 &&
             !pan_bo_sync_point_reached(ctx->point,
                                        pan_wddm_fence_read(&ctx->fence)) &&
             panfrost_map_busy_record(ctx, NULL, PAN_MAP_BUSY_CTX_FENCE, false);
#else
      return false;
#endif
   }

   if (!(rsrc->bo->flags & PAN_BO_SHARED) &&
       ((usage & PIPE_MAP_DISCARD_WHOLE_RESOURCE) ||
        panfrost_can_discard(resource, box, usage)))
      return false;

   if (write) {
      if (panfrost_any_batch_reads_rsrc(ctx, rsrc)) {
         panfrost_flush_batches_accessing_rsrc(ctx, rsrc, "DONTBLOCK write map");
         return panfrost_map_busy_record(ctx, rsrc->bo,
                                         PAN_MAP_BUSY_USERS_FLUSHED, true);
      }
   } else if (panfrost_any_batch_writes_rsrc(ctx, rsrc)) {
      panfrost_flush_writer(ctx, rsrc, "DONTBLOCK read map");
      return panfrost_map_busy_record(ctx, rsrc->bo,
                                      PAN_MAP_BUSY_WRITER_FLUSHED, false);
   }

   return !panfrost_bo_wait(rsrc->bo, 0, write) &&
          panfrost_map_busy_record(ctx, rsrc->bo, PAN_MAP_BUSY_SUBMITTED, write);
}

/* 映射失败与拒绝的次数，每个原因一格，整个进程共用 */
static uint32_t panfrost_map_fail_counts[PAN_MAP_FAIL_REASON_COUNT];

/* 映射失败或拒绝时清理，返回 NULL 作为映射结果。
 *
 * 该原因第一次出现时写一行原因（对象、字节数、返回码、设备是否已被移除），之后
 * 仅计数。transfer 非空时释放暂存资源与资源引用，再释放 transfer（中转缓冲是它
 * 的 ralloc 子块，一并释放）。
 *
 * 调用方把 *out_transfer 视为映射成功时的 transfer。当它在失败后仍非空时：
 * u_transfer_helper 的失败路径会代为 unmap，对写映射，unmap 会把暂存资源中没有
 * 写过的内容写回原资源；d3d10umd 把它存入 transfers[]，再次映射同一子资源时断言
 * 它为空，销毁资源时还会 unmap 它。因此，这里把 *out_transfer 置空。 */
static void *
panfrost_ptr_map_fail(struct panfrost_context *ctx,
                      struct panfrost_resource *rsrc,
                      struct panfrost_transfer *transfer,
                      struct pipe_transfer **out_transfer, unsigned level,
                      const struct pipe_box *box,
                      enum pan_map_fail_reason reason, uint64_t bytes, int ret)
{
   if (pan_map_fail_note(panfrost_map_fail_counts, reason)) {
      struct pan_map_fail_info info = {
         .reason = reason,
         .rsrc = rsrc,
         .alloc = rsrc->bo ? panfrost_bo_handle(rsrc->bo) : 0,
         .format = util_format_short_name(rsrc->base.format),
         .modifier = rsrc->modifier,
         .level = level,
         .x = box->x,
         .y = box->y,
         .z = box->z,
         .width = box->width,
         .height = box->height,
         .depth = box->depth,
         .bytes = bytes,
         .ret = ret,
      };
      char line[PAN_MAP_FAIL_LINE_MAX];

#ifdef _WIN32
      struct panfrost_device *dev = pan_device(ctx->base.screen);

      if (rsrc->bo)
         info.owner = pan_wddm_kmod_bo_owner(dev->kmod.dev, rsrc->bo->kmod_bo);
      info.device_removed = pan_wddm_kmod_dev_is_removed(dev->kmod.dev);
#else
      (void)ctx;
#endif

      pan_map_fail_format(line, sizeof(line), &info);
      mesa_loge("%s", line);
   }

   if (transfer) {
      pipe_resource_reference(&transfer->staging.rsrc, NULL);
      pipe_resource_reference(&transfer->base.resource, NULL);
      ralloc_free(transfer);
   }
   *out_transfer = NULL;
   return NULL;
}

#ifdef _WIN32
/* 等待表（pan_server_wait.h）的 CPU 等待失败：映射不交出。细节行写剩下的点数、
 * 第一个未到的句柄与点、读到的值，同一原因只写第一次；标准原因行由
 * panfrost_ptr_map_fail 按 PAN_MAP_FAIL_SERVER_WAIT 写（同一原因，只写第一次） */
static void *
panfrost_ptr_map_server_wait_fail(struct panfrost_context *ctx,
                                  struct panfrost_resource *rsrc,
                                  struct pipe_transfer **out_transfer,
                                  unsigned level, const struct pipe_box *box,
                                  int ret)
{
   static uint32_t logged;

   if (p_atomic_inc_return(&logged) == 1) {
      const struct pan_server_wait_table *t = &ctx->server_wait;
      uint64_t value = 0;

      if (t->count != 0 && ctx->server_wait_refs[0]) {
         const struct pipe_fence_handle *e = ctx->server_wait_refs[0];

         value = pan_wddm_fence_read(&e->fence);
      }
      mesa_loge("panfrost: map waits on %u queued semaphore point(s), first "
                "hSyncObject=%u point=%llu value=%llu (ret=%d); map returns "
                "NULL",
                t->count, t->count ? (unsigned)t->entries[0].handle : 0u,
                t->count ? (unsigned long long)t->entries[0].point : 0ull,
                (unsigned long long)value, ret);
   }
   return panfrost_ptr_map_fail(ctx, rsrc, NULL, out_transfer, level, box,
                                PAN_MAP_FAIL_SERVER_WAIT, 0, ret);
}

/* 读回之前的等待。
 *
 * 等写这块 BO 的提交：panfrost_bo_wait 按 BO 的访问记录逐个上下文等（pan_bo_sync.h），
 * 本上下文与别的上下文写过的都在记录里。本上下文记过提交失败时结果不可读：失败
 * 的那一批没有记进访问记录，等待会当场返回而缓冲没有写入，所以直接返回 false，
 * 调用方按映射失败收尾，前端据此把事件报成 CL_OUT_OF_RESOURCES 或设备移除，不读
 * 未写入的缓冲。返回 false 时原因由这里与 panfrost_ptr_map_fail 写。
 *
 * 等待不设上限，按 2 s 分段（pan_map_wait_segmented）：段满接着等，第 1、2、4、
 * 8… 段等满写一行"还在等"（等的 BO、访问记录里没到点的第一项、本上下文已交出的
 * 点与栅栏读数、还用着这块 BO 的未交出批数），写过之后到点再写一行。开发板上录屏
 * 的进程停在一次读映射里 30 s、日志末尾没有任何说明；
 * 有了这几行，看得出停在哪个点、那个点交没交出去、栅栏有没有在走。 */
struct panfrost_readback_wait {
   struct panfrost_context *ctx;
   struct panfrost_resource *rsrc;
   struct panfrost_bo *bo;
};

static bool
panfrost_readback_wait_segment(void *p, uint64_t segment_ns)
{
   struct panfrost_readback_wait *w = p;

   return panfrost_bo_wait(w->bo, (int64_t)segment_ns, false);
}

static uint64_t
panfrost_readback_wait_now(void *p)
{
   (void)p;
   return (uint64_t)os_time_get_nano();
}

static void
panfrost_readback_wait_report(void *p, bool reached, uint32_t segment,
                              uint64_t waited_ns)
{
   struct panfrost_readback_wait *w = p;
   struct pan_map_wait_note n;
   char line[PAN_MAP_WAIT_LINE_MAX];
   void (*sink)(const char *) = p_atomic_read(&panfrost_map_wait_sink);

   panfrost_map_wait_note_fill(w->ctx, w->bo, PAN_MAP_BUSY_SUBMITTED, false, &n);
   pan_map_wait_line(line, sizeof(line), reached, segment,
                     waited_ns / 1000000u, w->rsrc,
                     (uint32_t)panfrost_bo_handle(w->bo),
                     (uint64_t)panfrost_bo_size(w->bo),
                     util_format_short_name(w->rsrc->base.format), &n);
   if (sink)
      sink(line);
   else
      mesa_loge("%s", line);
}

static const struct pan_map_wait_ops panfrost_readback_wait_ops = {
   .wait = panfrost_readback_wait_segment,
   .now_ns = panfrost_readback_wait_now,
   .report = panfrost_readback_wait_report,
};

static bool
panfrost_ptr_map_wait_readback(struct panfrost_context *ctx,
                               struct panfrost_resource *rsrc,
                               struct panfrost_bo *bo)
{
   if (ctx->csf.submit_failed) {
      /* 原因写对象与取值：资源、分配、字节数、本上下文等待点与同一栅栏的当前值 */
      static uint32_t logged;

      if (p_atomic_inc_return(&logged) <= 8)
         mesa_loge("panfrost: resource read-back refused (rsc=%p alloc=0x%x "
                   "size=%zu, context point %llu fence value %llu, submit "
                   "failed: %s); map returns NULL",
                   (void *)rsrc, (unsigned)panfrost_bo_handle(bo),
                   panfrost_bo_size(bo), (unsigned long long)ctx->point,
                   (unsigned long long)pan_wddm_fence_read(&ctx->fence),
                   ctx->csf.last_submit_failure ? ctx->csf.last_submit_failure
                                                : "?");
      return false;
   }

   struct panfrost_readback_wait w = {ctx, rsrc, bo};

   return pan_map_wait_segmented(&panfrost_readback_wait_ops, &w);
}
#endif

static void *
panfrost_ptr_map(struct pipe_context *pctx, struct pipe_resource *resource,
                 unsigned level,
                 unsigned usage, /* a combination of PIPE_MAP_x */
                 const struct pipe_box *box,
                 struct pipe_transfer **out_transfer)
{
   MESA_TRACE_FUNC();

   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);
   struct panfrost_resource *rsrc = pan_resource(resource);
   enum pipe_format format = rsrc->image.props.format;
   int bytes_per_block = util_format_get_blocksize(format);
   struct panfrost_bo *bo = rsrc->bo;

   /* Can't map tiled/compressed directly. 经暂存资源映射的资源（没有 CPU 映射）
    * 同样不能直接映射。 */
   if ((usage & PIPE_MAP_DIRECTLY) &&
       (rsrc->modifier != DRM_FORMAT_MOD_LINEAR ||
        panfrost_map_uses_staging(rsrc)))
      return NULL;

#ifdef _WIN32
   /* 报忙说明只留给这一次 DONTBLOCK 映射：返回 NULL 而不是报忙（映射失败）时前端
    * 取到的是"没有说明"，不是上一次的读数 */
   if (usage & PIPE_MAP_DONTBLOCK)
      ctx->map_busy.why = PAN_MAP_BUSY_NONE;

   /* fence_server_sync 排进 GPU 的等待只挡本上下文后面的提交，CPU 路径的命令
    * （clear_buffer 的 CPU 填充、读映射、写映射）不经过它们：映射前把还没到点的
    * 等待在 CPU 上等完（pan_server_wait.h 的判定）。表空时只有一次 count 判断：
    * fence_server_sync 由 rusticl 调用，D3D 前端不调用，D3D 上下文的表恒空，热
    * 路径不变。表只在上下文自己的线程上读写（rusticl 每条命令队列一个上下文，
    * fence_server_sync 与命令执行里的映射都在该队列的线程上），不加锁 */
   if (ctx->server_wait.count != 0) {
      uint64_t current[PAN_SERVER_WAIT_CAPACITY];
      bool saturated = false;

      /* 读各项当前值，去掉已到点的项并放掉引用；读到 TDR 饱和值的项按已到点
       * 去掉，交给 CPU 等待返回 -ENODEV 的同一分支处理 */
      for (uint32_t i = 0; i < ctx->server_wait.count; i++) {
         const struct pipe_fence_handle *e = ctx->server_wait_refs[i];

         current[i] = pan_wddm_fence_read(&e->fence);
      }
      panfrost_server_wait_prune(ctx, current, &saturated);

      if (!(usage & PIPE_MAP_UNSYNCHRONIZED)) {
         if (saturated)
            return panfrost_ptr_map_server_wait_fail(ctx, rsrc, out_transfer,
                                                     level, box, -ENODEV);

         if (ctx->server_wait.count != 0) {
            /* DONTBLOCK：与 panfrost_map_would_block 同一语义，会等就返回 NULL */
            if (usage & PIPE_MAP_DONTBLOCK) {
               panfrost_map_busy_record(ctx, NULL, PAN_MAP_BUSY_SERVER_WAIT,
                                        false);
               return NULL;
            }

            struct pan_wddm_fence fences[PAN_SERVER_WAIT_CAPACITY];
            uint64_t values[PAN_SERVER_WAIT_CAPACITY];
            const uint32_t n = ctx->server_wait.count;
            int ret;

            for (uint32_t i = 0; i < n; i++) {
               const struct pipe_fence_handle *e = ctx->server_wait_refs[i];

               fences[i] = e->fence;
               values[i] = ctx->server_wait.entries[i].point;
            }
            ret = pan_wddm_fence_wait_from_cpu(dev->kmod.dev, n, fences, values,
                                               false, OS_TIMEOUT_INFINITE);
            if (ret)
               return panfrost_ptr_map_server_wait_fail(ctx, rsrc,
                                                        out_transfer, level,
                                                        box, ret);
            /* 全部到点：清表放引用，照旧映射 */
            panfrost_server_wait_clear(ctx);
         }
      }
   }
#endif

   /* PIPE_MAP_DONTBLOCK，见上。在建 transfer 之前返回，没有要清的。 */
   if ((usage & PIPE_MAP_DONTBLOCK) &&
       panfrost_map_would_block(ctx, resource, box, usage))
      return NULL;

   struct panfrost_transfer *transfer = rzalloc(pctx, struct panfrost_transfer);
   if (!transfer)
      return panfrost_ptr_map_fail(ctx, rsrc, NULL, out_transfer, level, box,
                                   PAN_MAP_FAIL_TRANSFER_ALLOC,
                                   sizeof(*transfer), 0);
   transfer->base.level = level;
   transfer->base.usage = usage;
   transfer->base.box = *box;

   pipe_resource_reference(&transfer->base.resource, resource);
   *out_transfer = &transfer->base;

   if (usage & PIPE_MAP_WRITE)
      rsrc->constant_stencil = false;

   /* AFBC/AFRC 没有软件读写例程，因此经暂存纹理读写。
    * 平铺资源与 CPU 映射不了的导入分配同样没有 CPU 映射，一律经暂存资源读写：
    * 纹理用 blit，blit 不了的按块拷贝，缓冲用 GPU 缓冲拷贝（pan_blit_to_staging、
    * pan_blit_from_staging）。
    * 平铺缓冲的块落在平铺池的哪一块由页表决定，GPU 拷贝按页表走，映射到 NULL
    * 的块读到占位分配的内容。 */
   if (panfrost_map_uses_staging(rsrc)) {
      /* 暂存往返做不了（blit 与块拷贝都不支持这一格式与布局）时拒绝映射，原因
       * 行写资源、格式、修饰符、级与盒 */
      if (!panfrost_staging_roundtrip_ok(ctx, rsrc, box))
         return panfrost_ptr_map_fail(ctx, rsrc, transfer, out_transfer, level,
                                      box, PAN_MAP_FAIL_STAGING_COPY, 0, 0);

      struct panfrost_resource *staging =
         pan_alloc_staging(ctx, rsrc, level, box);
      /* 无法创建是运行期失败，不是编程错误：设备被移除后内核拒绝新建分配 */
      if (!staging)
         return panfrost_ptr_map_fail(ctx, rsrc, transfer, out_transfer, level,
                                      box, PAN_MAP_FAIL_STAGING_CREATE,
                                      pan_staging_bytes(pctx->screen, rsrc, box),
                                      0);

      /* Staging resources have one LOD: level 0. Query the strides
       * on this LOD.
       */
      transfer->base.stride =
         staging->plane.layout.slices[0].tiled_or_linear.row_stride_B;
      transfer->base.layer_stride =
         staging->image.props.dim == MALI_TEXTURE_DIMENSION_3D
            ? staging->plane.layout.slices[0].tiled_or_linear.surface_stride_B
            : staging->plane.layout.array_stride_B;

      transfer->staging.rsrc = &staging->base;

      transfer->staging.box = *box;
      transfer->staging.box.x = 0;
      transfer->staging.box.y = 0;
      transfer->staging.box.z = 0;

      assert(transfer->staging.rsrc != NULL);

      /* 缓冲没有按级的有效位：导入与平铺缓冲的内容可能由别的进程或块映射
       * 写入，读映射一律拷进来 */
      bool valid = resource->target == PIPE_BUFFER ||
                   BITSET_TEST(rsrc->valid.data, level);

      if ((usage & PIPE_MAP_READ) &&
          (valid || panfrost_any_batch_writes_rsrc(ctx, rsrc))) {
         pan_blit_to_staging(pctx, transfer);
         panfrost_flush_writer(ctx, staging, "staged read map copy");
#ifdef _WIN32
         /* 与直接映射的读回同一判定：本上下文记过提交失败（拷贝那一批没有交出）
          * 或等待失败时暂存资源里不是结果，不交出映射，按设备复位上报 */
         if (!panfrost_ptr_map_wait_readback(ctx, rsrc, staging->bo)) {
            if (ctx->csf.reset_status == PIPE_NO_RESET) {
               ctx->csf.reset_status = PIPE_UNKNOWN_CONTEXT_RESET;
               ctx->csf.reset_source = "read-back-refused";
            }
            return panfrost_ptr_map_fail(
               ctx, rsrc, transfer, out_transfer, level, box,
               PAN_MAP_FAIL_READBACK_WAIT, panfrost_bo_size(staging->bo), -1);
         }
#else
         panfrost_bo_wait(staging->bo, INT64_MAX, false);
#endif
      }

      int mmap_ret = panfrost_bo_mmap(staging->bo);
      if (mmap_ret)
         return panfrost_ptr_map_fail(ctx, rsrc, transfer, out_transfer, level,
                                      box, PAN_MAP_FAIL_STAGING_MMAP,
                                      panfrost_bo_size(staging->bo), mmap_ret);

      return staging->bo->ptr.cpu;
   }

   bool already_mapped = bo->ptr.cpu != NULL;

   /* If we haven't already mmaped, now's the time */
   int mmap_ret = panfrost_bo_mmap(bo);
   if (mmap_ret)
      return panfrost_ptr_map_fail(ctx, rsrc, transfer, out_transfer, level,
                                   box, PAN_MAP_FAIL_BO_MMAP,
                                   panfrost_bo_size(bo), mmap_ret);

   if (dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC)) {
      pandecode_inject_mmap(dev->decode_ctx, bo->ptr.gpu, bo->ptr.cpu,
                            panfrost_bo_size(bo), NULL);
   }

   /* Upgrade writes to uninitialized ranges to UNSYNCHRONIZED */
   if ((usage & PIPE_MAP_WRITE) && resource->target == PIPE_BUFFER &&
       !util_ranges_intersect(&rsrc->valid_buffer_range, box->x,
                              box->x + box->width)) {

      usage |= PIPE_MAP_UNSYNCHRONIZED;
   }

   /* Upgrade DISCARD_RANGE to WHOLE_RESOURCE if the whole resource is
    * being mapped.
    */
   if (panfrost_can_discard(resource, box, usage)) {
      usage |= PIPE_MAP_DISCARD_WHOLE_RESOURCE;
   }

   bool create_new_bo = usage & PIPE_MAP_DISCARD_WHOLE_RESOURCE;
   bool copy_resource = false;

   if (!(usage & PIPE_MAP_UNSYNCHRONIZED) &&
       !(resource->flags & PIPE_RESOURCE_FLAG_MAP_PERSISTENT) &&
       (usage & PIPE_MAP_WRITE) && panfrost_any_batch_reads_rsrc(ctx, rsrc)) {
      /* When a resource to be modified is already being used by a
       * pending batch, it is often faster to copy the whole BO than
       * to flush and split the frame in two.
       */

      panfrost_flush_writer(ctx, rsrc, "Shadow resource creation");
      panfrost_bo_wait(bo, INT64_MAX, false);

      create_new_bo = true;
      copy_resource = !(usage & PIPE_MAP_DISCARD_WHOLE_RESOURCE);
   }

   /* Shadowing with separate stencil may require additional accounting.
    * Bail in these exotic cases.
    */
   if (rsrc->separate_stencil || rsrc->shadow_image) {
      create_new_bo = false;
      copy_resource = false;
   }

   if (create_new_bo &&
       (!(resource->flags & PIPE_RESOURCE_FLAG_MAP_PERSISTENT) ||
        !already_mapped)) {
      /* Make sure we re-emit any descriptors using this resource */
      panfrost_dirty_state_all(ctx);

      /* If the BO is used by one of the pending batches or if it's
       * not ready yet (still accessed by one of the already flushed
       * batches), we try to allocate a new one to avoid waiting.
       */
      if (panfrost_any_batch_reads_rsrc(ctx, rsrc) ||
          !panfrost_bo_wait(bo, 0, true)) {
         /* We want the BO to be MMAPed. */
         uint32_t flags = bo->flags & ~PAN_BO_DELAY_MMAP;
         struct panfrost_bo *newbo = NULL;

         /* When the BO has been imported/exported, we can't
          * replace it by another one, otherwise the
          * importer/exporter wouldn't see the change we're
          * doing to it.
          */
         if (!(bo->flags & PAN_BO_SHARED)) {
            newbo =
               panfrost_bo_create(dev, panfrost_bo_size(bo), flags, bo->label);
         }

         if (newbo) {
            if (copy_resource) {
               memcpy(newbo->ptr.cpu, rsrc->bo->ptr.cpu, panfrost_bo_size(bo));
            }

#ifdef _WIN32
            /* 换 BO 就是分配日志里的"资源重命名"——旧映射打
             * 解除、新映射打建立并置 Renamed 位，所以新 BO 要继承旧 BO 的属主
             * （D3D 资源句柄；内部分配时是 0）。旧 BO 进缓存时标签换为缓存用途，
             * 属主一起清 0（pan_wddm_kmod.c 的 wddm_bo_set_label）。属主必须在
             * 放掉旧 BO 之前读：记录跟着旧 BO 一起没了。 */
            uint64_t owner =
               pan_wddm_kmod_bo_owner(rsrc->bo->dev->kmod.dev, rsrc->bo->kmod_bo);
#endif

            /* Swap the pointers, dropping a reference to
             * the old BO which is no long referenced from
             * the resource.
             */
            panfrost_bo_unreference(rsrc->bo);
            rsrc->bo = newbo;
            rsrc->plane.base = newbo->ptr.gpu;

#ifdef _WIN32
            pan_wddm_kmod_bo_set_owner(dev->kmod.dev, newbo->kmod_bo, owner, true);
#endif

            if (!copy_resource && drm_is_afbc(rsrc->modifier)) {
               /* 仅当新 BO 映射到 CPU 失败时返回非 0 */
               if (panfrost_resource_init_afbc_headers(rsrc))
                  return panfrost_ptr_map_fail(ctx, rsrc, transfer,
                                               out_transfer, level, box,
                                               PAN_MAP_FAIL_BO_MMAP,
                                               panfrost_bo_size(newbo), -1);
            }

            bo = newbo;
         } else {
            /* Allocation failed or was impossible, let's
             * fall back on a flush+wait.
             */
            panfrost_flush_batches_accessing_rsrc(
               ctx, rsrc, "Resource access with high memory pressure");
            panfrost_bo_wait(bo, INT64_MAX, true);
         }
      }
   } else if (!(usage & PIPE_MAP_UNSYNCHRONIZED)) {
      if (usage & PIPE_MAP_WRITE) {
         panfrost_flush_batches_accessing_rsrc(ctx, rsrc, "Synchronized write");
         panfrost_bo_wait(bo, INT64_MAX, true);
      } else if (usage & PIPE_MAP_READ) {
         panfrost_flush_writer(ctx, rsrc, "Synchronized read");
#ifdef _WIN32
         if (!panfrost_ptr_map_wait_readback(ctx, rsrc, bo)) {
            /* 结果不可读：按设备复位上报，不交出映射。D3D 前端按移除上报，
             * OpenCL 一侧的映射事件转 CL_OUT_OF_RESOURCES。来源记成读回被拒，
             * 内核没有复位；拒绝多半由本上下文先前的提交失败引起，那次的原因
             * 在 csf.last_submit_failure */
            if (ctx->csf.reset_status == PIPE_NO_RESET) {
               ctx->csf.reset_status = PIPE_UNKNOWN_CONTEXT_RESET;
               ctx->csf.reset_source = "read-back-refused";
            }
            return panfrost_ptr_map_fail(
               ctx, rsrc, transfer, out_transfer, level, box,
               PAN_MAP_FAIL_READBACK_WAIT, panfrost_bo_size(bo), -1);
         }
#else
         panfrost_bo_wait(bo, INT64_MAX, false);
#endif
      }
   }

   /* For access to compressed textures, we want the (x, y, w, h)
    * region-of-interest in blocks, not pixels. Then we compute the stride
    * between rows of blocks as the width in blocks times the width per
    * block, etc.
    */
   struct pipe_box box_blocks;
   u_box_pixels_to_blocks(&box_blocks, box, format);

   switch(rsrc->modifier) {
   case DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED:
   case DRM_FORMAT_MOD_MTK_16L_32S_TILE:
      transfer->base.stride = box_blocks.width * bytes_per_block;
      transfer->base.layer_stride = transfer->base.stride * box_blocks.height;
      transfer->map =
         ralloc_size(transfer, transfer->base.layer_stride * box->depth);
      if (!transfer->map)
         return panfrost_ptr_map_fail(
            ctx, rsrc, transfer, out_transfer, level, box,
            PAN_MAP_FAIL_TILED_BUFFER,
            (uint64_t)transfer->base.layer_stride * box->depth, 0);

      if (usage & PIPE_MAP_READ)
         panfrost_load_tiled_images(transfer, rsrc);

      return transfer->map;
   default:
      assert(rsrc->modifier == DRM_FORMAT_MOD_LINEAR);

      /* Direct, persistent writes create holes in time for
       * caching... I don't know if this is actually possible but we
       * should still get it right */

      unsigned dpw = PIPE_MAP_DIRECTLY | PIPE_MAP_WRITE | PIPE_MAP_PERSISTENT;

      if ((usage & dpw) == dpw && rsrc->index_cache)
         return panfrost_ptr_map_fail(ctx, rsrc, transfer, out_transfer, level,
                                      box, PAN_MAP_FAIL_INDEX_PERSISTENT_WRITE,
                                      (uint64_t)box->width, 0);

      transfer->base.stride =
         rsrc->plane.layout.slices[level].tiled_or_linear.row_stride_B;
      transfer->base.layer_stride =
         rsrc->image.props.dim == MALI_TEXTURE_DIMENSION_3D
            ? rsrc->plane.layout.slices[level].tiled_or_linear.surface_stride_B
            : rsrc->plane.layout.array_stride_B;

      /* By mapping direct-write, we're implicitly already
       * initialized (maybe), so be conservative */

      if (usage & PIPE_MAP_WRITE) {
         BITSET_SET(rsrc->valid.data, level);
         pan_minmax_cache_invalidate(
            rsrc->index_cache, util_format_get_blocksize(rsrc->base.format),
            transfer->base.box.x, transfer->base.box.width);
      }

#ifdef _WIN32
      if (usage & PIPE_MAP_READ) {
         static uint32_t traced;
         if (p_atomic_cmpxchg(&traced, 0, 1) == 0)
            mesa_logi("panfrost: read-back map trace (ctx=%p group=%u "
                      "fence=0x%x point=%llu current=%llu bo=%p alloc=0x%zx "
                      "va=0x%llx usage=0x%x x=%d width=%d)",
                      (void *)ctx, ctx->csf.group_handle, ctx->fence.handle,
                      (unsigned long long)ctx->point,
                      (unsigned long long)pan_wddm_fence_read(&ctx->fence),
                      (void *)bo, panfrost_bo_handle(bo),
                      (unsigned long long)bo->ptr.gpu, usage, box->x, box->width);
      }
#endif
      return bo->ptr.cpu + rsrc->plane.layout.slices[level].offset_B +
             box->z * transfer->base.layer_stride +
             box_blocks.y *
                rsrc->plane.layout.slices[level].tiled_or_linear.row_stride_B +
             box_blocks.x * bytes_per_block;
   }
}

void
pan_resource_modifier_convert(struct panfrost_context *ctx,
                              struct panfrost_resource *rsrc, uint64_t modifier,
                              bool copy_resource, const char *reason)
{
   MESA_TRACE_FUNC();

   bool need_shadow = rsrc->modifier_constant;

   assert(!rsrc->modifier_constant || copy_resource);

   struct pipe_resource templates[MAX_IMAGE_PLANES] = {0};
   unsigned plane_count;

   pan_resource_afbcp_stop(rsrc);

   templates[0] = rsrc->base;
   for (plane_count = 1;
        templates[plane_count - 1].next && plane_count < ARRAY_SIZE(templates);
        plane_count++)
      templates[plane_count] = *(templates[plane_count - 1].next);

   struct panfrost_resource *tmp_rsrc = NULL;

   for (int i = plane_count - 1; i >= 0; i--) {
      if (tmp_rsrc)
         templates[i].next = &tmp_rsrc->base;

      struct pipe_resource *new_prsrc =
         panfrost_resource_create_with_modifier(ctx->base.screen, &templates[i],
                                                modifier, i);

      /* 无法创建（显存不足或设备已移除）：放掉已建的后面几个平面（平面 i 持有
       * 平面 i+1 的唯一引用，链首放掉即整链放掉），原资源的布局与 BO 不动 */
      if (!new_prsrc) {
         static unsigned logged;
         const unsigned n = p_atomic_inc_return(&logged);

         if (n <= 4 || util_is_power_of_two_nonzero(n))
            mesa_loge("panfrost: resource modifier conversion failed: resource "
                      "%p %s %ux%ux%u, plane %d of %u, modifier 0x%" PRIx64
                      " -> 0x%" PRIx64 " (%s): plane resource not created; the "
                      "resource keeps its old layout (#%u of this kind)",
                      (void *)rsrc, util_format_short_name(rsrc->base.format),
                      rsrc->base.width0, rsrc->base.height0,
                      rsrc->base.depth0, i, plane_count, rsrc->modifier,
                      modifier, reason, n);
         if (tmp_rsrc) {
            struct pipe_resource *chain = &tmp_rsrc->base;

            pipe_resource_reference(&chain, NULL);
         }
         return;
      }

      tmp_rsrc = pan_resource(new_prsrc);
   }

   if (need_shadow && rsrc->shadow_image) {
      /* free the old shadow image */
      pipe_resource_reference(
         (struct pipe_resource **)&rsrc->shadow_image, NULL);
   }
   if (copy_resource) {
      struct pipe_blit_info blit = {
         .dst.resource = &tmp_rsrc->base,
         .dst.format = tmp_rsrc->base.format,
         .src.resource = &rsrc->base,
         .src.format = rsrc->base.format,
         .mask = util_format_get_mask(tmp_rsrc->base.format),
         .filter = PIPE_TEX_FILTER_NEAREST,
      };

      struct panfrost_screen *screen = pan_screen(ctx->base.screen);
      /* data_valid is not valid until flushed */
      panfrost_flush_writer(ctx, rsrc, "AFBC/AFRC decompressing blit");

      for (int i = 0; i <= rsrc->base.last_level; i++) {
         if (BITSET_TEST(rsrc->valid.data, i)) {
            blit.dst.level = blit.src.level = i;

            u_box_3d(0, 0, 0, u_minify(rsrc->base.width0, i),
                     u_minify(rsrc->base.height0, i),
                     util_num_layers(&rsrc->base, i), &blit.dst.box);
            blit.src.box = blit.dst.box;

            if (drm_is_mtk_tiled(rsrc->modifier))
               screen->vtbl.mtk_detile(ctx, &blit);
            else
               panfrost_blit_no_afbc_legalization(&ctx->base, &blit);
         }
      }

      /* we lose track of tmp_rsrc after this point, and the BO migration
       * (from tmp_rsrc to rsrc) doesn't transfer the last_writer to rsrc
       */
      panfrost_flush_writer(ctx, tmp_rsrc, "AFBC/AFRC decompressing blit");
   }

   if (need_shadow) {
      panfrost_resource_setup(ctx->base.screen, tmp_rsrc,
                              modifier, tmp_rsrc->base.format, 0);
      rsrc->shadow_image = tmp_rsrc;
   } else {
      if (rsrc->owns_label) {
         char *old_label = (char *)panfrost_bo_replace_label(rsrc->bo, "Disposed old modifier BO", false);
         free(old_label);
      }
#ifdef _WIN32
      /* 换 BO 就是分配日志里的"资源重命名"：新 BO 继承旧 BO 的属主。属主跟着
       * 旧 BO 一起没，所以要在放掉旧 BO 之前读，换上新 BO 之后再写 */
      struct panfrost_device *dev = pan_device(ctx->base.screen);
      uint64_t owner = pan_wddm_kmod_bo_owner(dev->kmod.dev, rsrc->bo->kmod_bo);
#endif

      panfrost_bo_unreference(rsrc->bo);

      rsrc->bo = tmp_rsrc->bo;
      rsrc->plane.base = rsrc->bo->ptr.gpu;
      panfrost_bo_reference(rsrc->bo);
#ifdef _WIN32
      pan_wddm_kmod_bo_set_owner(dev->kmod.dev, rsrc->bo->kmod_bo, owner, true);
#endif

      rsrc->owns_label = tmp_rsrc->owns_label;
      tmp_rsrc->owns_label = false;

      panfrost_resource_setup(ctx->base.screen, rsrc, modifier,
                              tmp_rsrc->base.format, 0);
      /* panfrost_resource_setup will force the modifier to stay constant when
       * called with a specific modifier. We don't want that here, we want to
       * be able to convert back to another modifier if needed */
      rsrc->modifier_constant = false;

      struct pipe_resource *tmp_prsrc = &tmp_rsrc->base;

      pipe_resource_reference(&tmp_prsrc, NULL);

      perf_debug(ctx, "resource_modifier_convert required due to: %s", reason);
   }
}

/* Validate that an AFBC/AFRC resource may be used as a particular format. If it
 * may not, decompress it on the fly. Failure to do so can produce wrong results
 * or invalid data faults when sampling or rendering to AFBC */

void
pan_legalize_format(struct panfrost_context *ctx,
                    struct panfrost_resource *rsrc, enum pipe_format format,
                    bool write, bool discard)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   enum pipe_format old_format = rsrc->base.format;
   enum pipe_format new_format = format;
   bool compatible = true;
   uint64_t dest_modifier = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED;

   if (!drm_is_afbc(rsrc->modifier) &&
       !drm_is_afrc(rsrc->modifier) &&
       !drm_is_mtk_tiled(rsrc->modifier))
      return;

   if (drm_is_afbc(rsrc->modifier)) {
      compatible = (pan_afbc_format(dev->arch, old_format, 0) ==
                    pan_afbc_format(dev->arch, new_format, 0));
   } else if (drm_is_afrc(rsrc->modifier)) {
      struct pan_afrc_format_info old_info =
         pan_afrc_get_format_info(old_format);
      struct pan_afrc_format_info new_info =
         pan_afrc_get_format_info(new_format);
      compatible = !memcmp(&old_info, &new_info, sizeof(old_info));
   } else if (drm_is_mtk_tiled(rsrc->modifier)) {
      compatible = false;
      dest_modifier = DRM_FORMAT_MOD_LINEAR;
   }

   if (!compatible) {
      pan_resource_modifier_convert(
         ctx, rsrc, dest_modifier, !discard,
         drm_is_afbc(rsrc->modifier)
            ? "Reinterpreting AFBC surface as incompatible format"
            : "Reinterpreting tiled surface as incompatible format");
      return;
   }

   /* Can't write to AFBC-P resources */
   if (write && drm_is_afbc(rsrc->modifier) &&
       (rsrc->modifier & AFBC_FORMAT_MOD_SPARSE) == 0) {
      pan_resource_modifier_convert(
         ctx, rsrc, rsrc->modifier | AFBC_FORMAT_MOD_SPARSE, !discard,
         "Legalizing resource to allow writing");
   }
}

static bool
panfrost_should_linear_convert(struct panfrost_context *ctx,
                               struct panfrost_resource *prsrc,
                               struct pipe_transfer *transfer)
{
   if (prsrc->modifier_constant)
      return false;

   /* Overwriting the entire resource indicates streaming, for which
    * linear layout is most efficient due to the lack of expensive
    * conversion.
    *
    * For now we just switch to linear after a number of complete
    * overwrites to keep things simple, but we could do better.
    *
    * This mechanism is only implemented for 2D resources. This suffices
    * for video players, its intended use case.
    */

   bool entire_overwrite = panfrost_is_2d(prsrc) &&
                           prsrc->base.last_level == 0 &&
                           transfer->box.width == prsrc->base.width0 &&
                           transfer->box.height == prsrc->base.height0 &&
                           transfer->box.x == 0 && transfer->box.y == 0;

   if (entire_overwrite)
      ++prsrc->modifier_updates;

   if (prsrc->modifier_updates >= LAYOUT_CONVERT_THRESHOLD) {
      perf_debug(ctx, "Transitioning to linear due to streaming usage");
      return true;
   } else {
      return false;
   }
}

/* Queue a CS modifier conversion job to calculate and store the payload sizes
 * of the current AFBC BO into a new AFBC-P payload layout BO. Returns true on
 * success. */
static bool
pan_resource_afbcp_get_payload_sizes(struct panfrost_context *ctx,
                                     struct panfrost_resource *prsrc)
{
   MESA_TRACE_FUNC();

   afbcp_debug(ctx,
               "AFBC-P prsrc=%p: Get payload sizes (reads=%u bo_size=%zu, gpu=%s)",
               prsrc, prsrc->afbcp->nr_consecutive_reads,
               panfrost_bo_size(prsrc->bo),
               pan_screen(ctx->base.screen)->afbcp_gpu_payload_sizes ?
               "true" : "false");

   struct panfrost_screen *screen = pan_screen(ctx->base.screen);
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   enum pipe_format format = prsrc->base.format;
   uint64_t modifier = prsrc->modifier;
   unsigned last_level = prsrc->base.last_level;
   unsigned layout_size = 0;

   for (unsigned level = 0; level <= last_level; ++level) {
      struct pan_image_slice_layout *slice =
         &prsrc->plane.layout.slices[level];
      unsigned nr_blocks =
         pan_afbc_stride_blocks(
            format, modifier, slice->afbc.header.row_stride_B) *
         pan_afbc_height_blocks(
            format, modifier, u_minify(prsrc->image.props.extent_px.height, level));
      prsrc->afbcp->layout_offsets[level] = layout_size;
      layout_size += nr_blocks * sizeof(struct pan_afbc_payload_extent);
   }

   prsrc->afbcp->layout_bo = panfrost_bo_create(
      dev, layout_size, 0, "AFBC-P payload layout");
   if (!prsrc->afbcp->layout_bo) {
      mesa_loge("pan_resource_afbcp_get_payload_sizes: failed to create "
                "AFBC-P payload layout BO");
      return false;
   }

   if (!pan_screen(ctx->base.screen)->afbcp_gpu_payload_sizes)
      return true;

   prsrc->afbcp->skip_access_updates = true;

   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   for (unsigned level = 0; level <= last_level; ++level)
      screen->vtbl.afbc_size(batch, prsrc, prsrc->afbcp->layout_bo,
                             prsrc->afbcp->layout_offsets[level], level);

   prsrc->afbcp->skip_access_updates = false;

   return true;
}

static uint32_t
pan_resource_afbcp_get_payload_layout(struct panfrost_context *ctx,
                                      struct panfrost_resource *prsrc,
                                      struct pan_afbc_payload_extent *layout,
                                      uint32_t nr_blocks_total,
                                      uint32_t header_offset)
{
   if (!pan_screen(ctx->base.screen)->afbcp_gpu_payload_sizes) {
      /* The CPU version sets both the payload sizes and offsets at once. */
      struct panfrost_device *dev = pan_device(ctx->base.screen);
      struct pan_afbc_headerblock *headers = (struct pan_afbc_headerblock *)
         ((uint8_t *)prsrc->bo->ptr.cpu + header_offset);
      return pan_afbc_payload_layout_packed(
         dev->arch, headers, layout, nr_blocks_total, prsrc->base.format,
         prsrc->modifier);
   }

   /* Stack allocated chunk used to copy the AFBC-P payload layout from
    * non-cacheable memory to cacheable memory. Each iteration of the offset
    * computation loop below otherwise forces a flush of the write combining
    * buffer because of the 32-bit read interleaved with the 32-bit write. A
    * tile is composed of 8x8 header blocks. A chunk is made of 16 tiles so
    * that at most 8 kB can be copied at each iteration (smaller values tend
    * to increase latency). */
   alignas(16) struct pan_afbc_payload_extent layout_chunk[64 * 16];
   unsigned nr_blocks_per_chunk = ARRAY_SIZE(layout_chunk);
   uint32_t body_size_B = 0;

   for (unsigned i = 0; i < nr_blocks_total; i += nr_blocks_per_chunk) {
      unsigned nr_blocks =  MIN2(nr_blocks_per_chunk, nr_blocks_total - i);

      util_streaming_load_memcpy(
         layout_chunk, &layout[i],
         nr_blocks * sizeof(struct pan_afbc_payload_extent));

      for (unsigned j = 0; j < nr_blocks; j++) {
         layout[i + j].offset = body_size_B;
         body_size_B += layout_chunk[j].size;
      }
   }

   return body_size_B;
}

/* Calculate and store the packed payload offsets into the AFBC-P payload
 * layout BO and store the total packed size. */
static void
pan_resource_afbcp_get_payload_offsets(struct panfrost_context *ctx,
                                       struct panfrost_resource *prsrc)
{
   MESA_TRACE_FUNC();

   afbcp_debug(ctx,
               "AFBC-P prsrc=%p: Get payload offsets (reads=%u bo_size=%zu)",
               prsrc, prsrc->afbcp->nr_consecutive_reads,
               panfrost_bo_size(prsrc->bo));

   struct panfrost_device *dev = pan_device(ctx->base.screen);
   uint64_t modifier = prsrc->modifier;
   enum pipe_format format = prsrc->base.format;
   unsigned last_level = prsrc->base.last_level;
   unsigned total_size = 0;

   for (unsigned level = 0; level <= last_level; ++level) {
      struct pan_image_slice_layout *src_slice =
         &prsrc->plane.layout.slices[level];
      struct pan_image_slice_layout *dst_slice =
         &prsrc->afbcp->plane.layout.slices[level];
      unsigned nr_blocks_total =
         pan_afbc_stride_blocks(
            format, modifier, src_slice->afbc.header.row_stride_B) *
         pan_afbc_height_blocks(
            format, modifier, u_minify(prsrc->image.props.extent_px.height, level));
      uint32_t body_offset_B = pan_afbc_body_offset(
         dev->arch, modifier, src_slice->afbc.header.surface_size_B);
      struct pan_afbc_payload_extent *layout =
         prsrc->afbcp->layout_bo->ptr.cpu +
         prsrc->afbcp->layout_offsets[level];
      uint32_t body_size_B = pan_resource_afbcp_get_payload_layout(
         ctx, prsrc, layout, nr_blocks_total, src_slice->offset_B);

      /* Header layout is exactly the same, only the body is shrunk. */
      unsigned size_B = body_offset_B + body_size_B;
      dst_slice->afbc.header = src_slice->afbc.header;
      dst_slice->afbc.surface_stride_B = size_B;
      dst_slice->size_B = size_B;
      dst_slice->offset_B = total_size;

      /* We can't write to AFBC-packed resource, so there is no reason to
       * keep CRC data around */
      dst_slice->crc.offset_B = 0;
      dst_slice->crc.size_B = 0;

      total_size = ALIGN_POT(total_size + size_B,
                             pan_afbc_header_align(dev->arch, modifier));
   }

   prsrc->afbcp->size = ALIGN_POT(total_size, 4096); // FIXME
}

/* Queue a CS modifier conversion job to pack the current sparse AFBC BO into
 * a new packed BO using the AFBC-P payload layout BO. Returns true on
 * success. */
static bool
pan_resource_afbcp_pack(struct panfrost_context *ctx,
                        struct panfrost_resource *prsrc)
{
   MESA_TRACE_FUNC();

   afbcp_debug(ctx, "AFBC-P prsrc=%p: Pack (reads=%u bo_size=%zu ratio=%.2f)",
               prsrc, prsrc->afbcp->nr_consecutive_reads,
               panfrost_bo_size(prsrc->bo), prsrc->afbcp->ratio);

   struct panfrost_screen *screen = pan_screen(ctx->base.screen);
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   uint64_t modifier = prsrc->modifier & ~AFBC_FORMAT_MOD_SPARSE;
   unsigned last_level = prsrc->base.last_level;

   const char *old_user_label = NULL;
   if (prsrc->bo->label) {
      old_user_label = strstr(prsrc->bo->label, "user_label=");
      if (old_user_label)
         old_user_label += strlen("user_label=");
   }
   char *new_label = panfrost_resource_new_label(
      prsrc, modifier, old_user_label);

   prsrc->afbcp->packed_bo = panfrost_bo_create(
      dev, prsrc->afbcp->size, 0, new_label);
   if (!prsrc->afbcp->packed_bo) {
      mesa_loge("pan_resource_afbcp_pack: failed to create AFBC-P BO");
      free(new_label);
      return false;
   }

   prsrc->afbcp->skip_access_updates = true;

   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   for (unsigned level = 0; level <= last_level; ++level)
      screen->vtbl.afbc_pack(batch, prsrc, prsrc->afbcp->packed_bo,
                             &prsrc->afbcp->plane.layout.slices[level],
                             prsrc->afbcp->layout_bo,
                             prsrc->afbcp->layout_offsets[level], level);

   prsrc->afbcp->skip_access_updates = false;

   return true;
}

/* Replace the current sparse BO by the newly packed BO. */
static void
pan_resource_afbcp_commit(struct panfrost_context *ctx,
                          struct panfrost_resource *prsrc)
{
   MESA_TRACE_FUNC();

   afbcp_debug(ctx,
               "AFBC-P prsrc=%p: Commit (reads=%u bo_size=%zu ratio=%.2f)",
               prsrc, prsrc->afbcp->nr_consecutive_reads,
               panfrost_bo_size(prsrc->bo), prsrc->afbcp->ratio);

   uint64_t modifier = prsrc->modifier & ~AFBC_FORMAT_MOD_SPARSE;
   assert(!panfrost_is_emulated_mod(modifier));
   prsrc->image.props.modifier = modifier;
   prsrc->modifier = modifier;

   prsrc->plane.layout.array_stride_B = prsrc->afbcp->size;
   prsrc->plane.layout.data_size_B = prsrc->afbcp->size;
   prsrc->plane.base = prsrc->afbcp->packed_bo->ptr.gpu;
   prsrc->image.props.crc = false;
   prsrc->valid.crc = false;

   for (unsigned level = 0; level <= prsrc->base.last_level; ++level)
      prsrc->plane.layout.slices[level] =
         prsrc->afbcp->plane.layout.slices[level];

   if (prsrc->owns_label)
      free((char *)panfrost_bo_replace_label(
              prsrc->bo, "Disposed pre AFBC-P BO", false));
   panfrost_bo_unreference(prsrc->bo);
   prsrc->bo = prsrc->afbcp->packed_bo;
   prsrc->afbcp->packed_bo = NULL;

   pan_resource_afbcp_stop(prsrc);
}

/* Progressively pack AFBC resources. */
void
pan_resource_afbcp_update(struct panfrost_context *ctx,
                          struct panfrost_resource *prsrc,
                          bool write)
{
   struct panfrost_screen *screen = pan_screen(ctx->base.screen);

   if (prsrc->afbcp->skip_access_updates)
      return;

   if (write) {
      pan_resource_afbcp_restart(prsrc);
      return;
   }

   if (++prsrc->afbcp->nr_consecutive_reads < screen->afbcp_reads_threshold)
      return;

   /* Don't bother if there's a write in the queue. */
   if (panfrost_any_batch_writes_rsrc(ctx, prsrc))
      return;

   /* 1st async AFBC-P step: get payload sizes. */
   if (!prsrc->afbcp->layout_bo) {
      if (!panfrost_bo_wait(prsrc->bo, 0, false))
         return;
      if (!pan_resource_afbcp_get_payload_sizes(ctx, prsrc))
         goto stop_packing;
      return;
   }

   /* 2nd async AFBC-P step: get payload offsets. */
   if (prsrc->afbcp->size == 0) {
      if (!panfrost_bo_wait(prsrc->afbcp->layout_bo, 0, false))
         return;
      pan_resource_afbcp_get_payload_offsets(ctx, prsrc);
      return;
   }

   /* Validate compression ratio. */
   if (prsrc->afbcp->ratio == 0.0f) {
      prsrc->afbcp->ratio =
         (float)panfrost_bo_size(prsrc->bo) / prsrc->afbcp->size;
      if (100.0f / prsrc->afbcp->ratio > screen->max_afbc_packing_ratio)
         goto stop_packing;
   }

   /* 3rd async AFBC-P step: pack. */
   if (!prsrc->afbcp->packed_bo) {
      if (!panfrost_bo_wait(prsrc->bo, 0, false) ||
          !panfrost_bo_wait(prsrc->afbcp->layout_bo, 0, false))
         return;
      if (!pan_resource_afbcp_pack(ctx, prsrc))
         goto stop_packing;
      return;
   }

   /* 4th async AFBC-P step: commit. */
   if (!panfrost_bo_wait(prsrc->afbcp->packed_bo, 0, false))
      return;
   pan_resource_afbcp_commit(ctx, prsrc);
   return;

 stop_packing:
   pan_resource_afbcp_stop(prsrc);
}

/* 按 modifier 给资源排布局要多少字节，只算不改资源（在一份副本上排）。多平面
 * 格式与排不出的布局返回 0。 */
static uint64_t
pan_layout_bytes_for_modifier(struct pipe_screen *screen,
                              const struct panfrost_resource *rsrc,
                              uint64_t modifier)
{
   struct panfrost_resource layout = {0};

   layout.base = rsrc->base;
   if (util_format_get_num_planes(layout.base.format) != 1)
      return 0;

   layout.base.next = NULL;
   if (!panfrost_resource_try_setup(screen, &layout, modifier,
                                    rsrc->image.props.format, 0))
      return 0;

   return layout.plane.layout.data_size_B;
}

/* 16x16 交错布局的资源整幅写入后转为线性布局：先备好线性布局要的存储，再切换布局。
 *
 * 线性布局并不总比交错布局小：每像素 1、2 字节且宽度较小时，线性布局按 64 字节
 * 对齐行距，比按整块 16x16 计算的交错布局更大。原 BO 放不下时先新建一块；新建
 * 失败（显存不足、设备已移除）时不转换，资源保留交错布局与原 BO，由调用方仍然
 * 写回交错布局，并写一行原因。成功时 *bo 换成要写入的 BO，新 BO 继承原 BO 的
 * 属主（分配日志按资源换 BO 记）。返回 true = 已转成线性布局。 */
static bool
panfrost_linear_convert_prepare(struct panfrost_context *ctx,
                                struct panfrost_resource *prsrc,
                                struct pipe_transfer *transfer,
                                struct panfrost_bo **bo)
{
   struct pipe_screen *screen = ctx->base.screen;
   struct panfrost_device *dev = pan_device(screen);
   const uint64_t linear_bytes =
      pan_layout_bytes_for_modifier(screen, prsrc, DRM_FORMAT_MOD_LINEAR);
   struct panfrost_bo *newbo = NULL;

   if (linear_bytes == 0)
      return false;

   if (linear_bytes > panfrost_bo_size(*bo)) {
      newbo = panfrost_bo_create(dev, linear_bytes, 0, (*bo)->label);
      if (!newbo) {
         if (pan_map_fail_note(panfrost_map_fail_counts,
                               PAN_MAP_FAIL_LINEAR_CONVERT_BO)) {
            struct pan_map_fail_info info = {
               .reason = PAN_MAP_FAIL_LINEAR_CONVERT_BO,
               .rsrc = prsrc,
               .alloc = panfrost_bo_handle(*bo),
               .format = util_format_short_name(prsrc->base.format),
               .modifier = prsrc->modifier,
               .level = transfer->level,
               .x = transfer->box.x,
               .y = transfer->box.y,
               .z = transfer->box.z,
               .width = transfer->box.width,
               .height = transfer->box.height,
               .depth = transfer->box.depth,
               .bytes = linear_bytes,
            };
            char line[PAN_MAP_FAIL_LINE_MAX];

#ifdef _WIN32
            info.owner = pan_wddm_kmod_bo_owner(dev->kmod.dev, (*bo)->kmod_bo);
            info.device_removed = pan_wddm_kmod_dev_is_removed(dev->kmod.dev);
#endif
            pan_map_fail_format(line, sizeof(line), &info);
            mesa_loge("%s", line);
         }
         return false;
      }
   }

   pan_resource_afbcp_stop(prsrc);
   panfrost_resource_setup(screen, prsrc, DRM_FORMAT_MOD_LINEAR,
                           prsrc->image.props.format, 0);

   if (newbo) {
#ifdef _WIN32
      uint64_t owner = pan_wddm_kmod_bo_owner(dev->kmod.dev, prsrc->bo->kmod_bo);
#endif

      panfrost_bo_unreference(prsrc->bo);
      prsrc->bo = newbo;
      prsrc->plane.base = newbo->ptr.gpu;
#ifdef _WIN32
      pan_wddm_kmod_bo_set_owner(dev->kmod.dev, newbo->kmod_bo, owner, true);
#endif
      *bo = newbo;
   }

   return true;
}

static void
panfrost_ptr_unmap(struct pipe_context *pctx, struct pipe_transfer *transfer)
{
   MESA_TRACE_FUNC();

   /* Gallium expects writeback here, so we tile */

   struct panfrost_context *ctx = pan_context(pctx);
   struct pipe_screen *screen = ctx->base.screen;
   struct panfrost_transfer *trans = pan_transfer(transfer);
   struct panfrost_resource *prsrc =
      (struct panfrost_resource *)transfer->resource;
   struct panfrost_device *dev = pan_device(pctx->screen);

   if (transfer->usage & PIPE_MAP_WRITE)
      prsrc->valid.crc = false;

   /* AFBC/AFRC will use a staging resource. `initialized` will be set when
    * the fragment job is created; this is deferred to prevent useless surface
    * reloads that can cascade into DATA_INVALID_FAULTs due to reading
    * malformed AFBC/AFRC data if uninitialized */

   if (trans->staging.rsrc) {
      if (transfer->usage & PIPE_MAP_WRITE) {
         if (panfrost_should_linear_convert(ctx, prsrc, transfer)) {

            if (prsrc->owns_label) {
               char *old_label = (char *)panfrost_bo_replace_label(prsrc->bo, "Discarded ptr-unmap BO", false);
               free(old_label);
            }
            panfrost_bo_unreference(prsrc->bo);
            pan_resource_afbcp_stop(prsrc);

            panfrost_resource_setup(screen, prsrc, DRM_FORMAT_MOD_LINEAR,
                                    prsrc->image.props.format, 0);

            prsrc->bo = pan_resource(trans->staging.rsrc)->bo;
            prsrc->plane.base = prsrc->bo->ptr.gpu;
            panfrost_bo_reference(prsrc->bo);

            prsrc->owns_label = pan_resource(trans->staging.rsrc)->owns_label;
            pan_resource(trans->staging.rsrc)->owns_label = false;
         } else {
            /* 缓冲没有布局可合法化，拷回走 GPU 缓冲拷贝 */
            if (prsrc->base.target != PIPE_BUFFER) {
               bool discard = panfrost_can_discard(&prsrc->base, &transfer->box,
                                                   transfer->usage);
               pan_legalize_format(ctx, prsrc, prsrc->image.props.format, true,
                                   discard);
            }
            pan_blit_from_staging(pctx, trans);
            panfrost_flush_batches_accessing_rsrc(
               ctx, pan_resource(trans->staging.rsrc),
               "staged write copy-back");

            if (pan_screen(pctx->screen)->force_afbc_packing) {
               if (panfrost_should_pack_afbc(dev, prsrc))
                  pan_resource_afbcp_restart(prsrc);
            }
         }
      }

      pipe_resource_reference(&trans->staging.rsrc, NULL);
   }

   /* Tiling will occur in software from a staging cpu buffer */
   if (trans->map) {
      struct panfrost_bo *bo = prsrc->bo;

      if (transfer->usage & PIPE_MAP_WRITE) {
         BITSET_SET(prsrc->valid.data, transfer->level);

         if (prsrc->modifier ==
             DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED) {
            if (panfrost_should_linear_convert(ctx, prsrc, transfer) &&
                panfrost_linear_convert_prepare(ctx, prsrc, transfer, &bo)) {
               util_copy_rect(
                  bo->ptr.cpu + prsrc->plane.layout.slices[0].offset_B,
                  prsrc->base.format,
                  prsrc->plane.layout.slices[0].tiled_or_linear.row_stride_B, 0,
                  0, transfer->box.width, transfer->box.height, trans->map,
                  transfer->stride, 0, 0);
            } else {
               panfrost_store_tiled_images(trans, prsrc);
            }
         }
      }
   }

   util_range_add(&prsrc->base, &prsrc->valid_buffer_range, transfer->box.x,
                  transfer->box.x + transfer->box.width);

   if (transfer->usage & PIPE_MAP_WRITE) {
      pan_minmax_cache_invalidate(prsrc->index_cache,
                                  util_format_get_blocksize(prsrc->base.format),
                                  transfer->box.x, transfer->box.width);
   }

   /* Derefence the resource */
   pipe_resource_reference(&transfer->resource, NULL);

   /* Transfer itself is RALLOCed at the moment */
   ralloc_free(transfer);
}

static void
panfrost_ptr_flush_region(struct pipe_context *pctx,
                          struct pipe_transfer *transfer,
                          const struct pipe_box *box)
{
   struct panfrost_resource *rsc = pan_resource(transfer->resource);

   if (transfer->resource->target == PIPE_BUFFER) {
      util_range_add(&rsc->base, &rsc->valid_buffer_range,
                     transfer->box.x + box->x,
                     transfer->box.x + box->x + box->width);
   } else {
      BITSET_SET(rsc->valid.data, transfer->level);
   }
}

static void
panfrost_invalidate_resource(struct pipe_context *pctx,
                             struct pipe_resource *prsrc)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   struct panfrost_resource *rsrc = pan_resource(prsrc);

   if (!batch) {
      mesa_loge("panfrost_invalidate_resource failed");
      return;
   }

   rsrc->constant_stencil = true;

   /* Handle the glInvalidateFramebuffer case */
   if (batch->key.zsbuf.texture == prsrc)
      batch->resolve &= ~PIPE_CLEAR_DEPTHSTENCIL;

   for (unsigned i = 0; i < batch->key.nr_cbufs; ++i) {
      struct pipe_surface *surf = &batch->key.cbufs[i];

      if (surf->texture == prsrc)
         batch->resolve &= ~(PIPE_CLEAR_COLOR0 << i);
   }
}

static enum pipe_format
panfrost_resource_get_internal_format(struct pipe_resource *rsrc)
{
   struct panfrost_resource *prsrc = (struct panfrost_resource *)rsrc;
   return prsrc->image.props.format;
}

void
panfrost_set_image_view_planes(struct pan_image_view *iview,
                               struct pipe_resource *texture)
{
   struct panfrost_resource *prsrc_plane = (struct panfrost_resource *)texture;
   unsigned view_nplanes = util_format_get_num_planes(iview->format);
   struct pan_image_plane_ref pref = {
      .image = &prsrc_plane->image,
      .plane_idx = pan_resource_plane_index(prsrc_plane),
   };

   if (view_nplanes > 1) {
      assert(pref.plane_idx == 0);
      assert(view_nplanes == util_format_get_num_planes(prsrc_plane->image.props.format));
      for (int i = 0; i < view_nplanes; i++) {
         iview->planes[i] = pref;
         pref.plane_idx++;
         prsrc_plane = (struct panfrost_resource *)prsrc_plane->base.next;
      }
   } else {
      assert(pref.plane_idx <
             util_format_get_num_planes(prsrc_plane->image.props.format));
      iview->planes[0] = pref;
   }
}

static bool
panfrost_generate_mipmap(struct pipe_context *pctx, struct pipe_resource *prsrc,
                         enum pipe_format format, unsigned base_level,
                         unsigned last_level, unsigned first_layer,
                         unsigned last_layer)
{
   struct panfrost_resource *rsrc = pan_resource(prsrc);

   perf_debug(pan_context(pctx), "Unoptimized mipmap generation");

   /* Generating a mipmap invalidates the written levels, so make that
    * explicit so we don't try to wallpaper them back and end up with
    * u_blitter recursion */

   assert(rsrc->bo);
   for (unsigned l = base_level + 1; l <= last_level; ++l)
      BITSET_CLEAR(rsrc->valid.data, l);

   /* Beyond that, we just delegate the hard stuff. */

   bool blit_res =
      util_gen_mipmap(pctx, prsrc, format, base_level, last_level, first_layer,
                      last_layer, PIPE_TEX_FILTER_LINEAR);

   return blit_res;
}

static void
panfrost_resource_set_stencil(struct pipe_resource *prsrc,
                              struct pipe_resource *stencil)
{
   pan_resource(prsrc)->separate_stencil = pan_resource(stencil);
}

static struct pipe_resource *
panfrost_resource_get_stencil(struct pipe_resource *prsrc)
{
   if (!pan_resource(prsrc)->separate_stencil)
      return NULL;

   return &pan_resource(prsrc)->separate_stencil->base;
}

static const struct u_transfer_vtbl transfer_vtbl = {
   .resource_create = panfrost_resource_create,
   .resource_destroy = panfrost_resource_destroy,
   .transfer_map = panfrost_ptr_map,
   .transfer_unmap = panfrost_ptr_unmap,
   .transfer_flush_region = panfrost_ptr_flush_region,
   .get_internal_format = panfrost_resource_get_internal_format,
   .set_stencil = panfrost_resource_set_stencil,
   .get_stencil = panfrost_resource_get_stencil,
};

void
panfrost_resource_screen_init(struct pipe_screen *pscreen)
{
   pscreen->can_create_resource = panfrost_can_create_resource;
   pscreen->resource_create_with_modifiers =
      panfrost_resource_create_with_modifiers;
   pscreen->resource_create = u_transfer_helper_resource_create;
   pscreen->resource_destroy = u_transfer_helper_resource_destroy;
   pscreen->resource_from_handle = panfrost_resource_from_handle;
   pscreen->resource_get_handle = panfrost_resource_get_handle;
   pscreen->set_resource_label = panfrost_set_resource_label;
   pscreen->resource_get_param = panfrost_resource_get_param;
   pscreen->transfer_helper = u_transfer_helper_create(
      &transfer_vtbl,
      U_TRANSFER_HELPER_SEPARATE_Z32S8 | U_TRANSFER_HELPER_MSAA_MAP);
}
void
panfrost_resource_screen_destroy(struct pipe_screen *pscreen)
{
   u_transfer_helper_destroy(pscreen->transfer_helper);
}

void
panfrost_resource_context_init(struct pipe_context *pctx)
{
   pctx->buffer_map = u_transfer_helper_transfer_map;
   pctx->buffer_unmap = u_transfer_helper_transfer_unmap;
   pctx->texture_map = u_transfer_helper_transfer_map;
   pctx->texture_unmap = u_transfer_helper_transfer_unmap;
   pctx->resource_copy_region = panfrost_resource_copy_region;
   pctx->blit = panfrost_blit;
   pctx->generate_mipmap = panfrost_generate_mipmap;
   pctx->flush_resource = panfrost_flush_resource;
   pctx->invalidate_resource = panfrost_invalidate_resource;
   pctx->transfer_flush_region = u_transfer_helper_transfer_flush_region;
   pctx->buffer_subdata = u_default_buffer_subdata;
   pctx->texture_subdata = u_default_texture_subdata;
   pctx->clear_buffer = u_default_clear_buffer;
   pctx->clear_render_target = panfrost_clear_render_target;
   pctx->clear_depth_stencil = panfrost_clear_depth_stencil;
}

#ifdef _WIN32
/* AFBC 主表面的 WSI 行距、头长、数据区偏移与总长都由 panfrost 自己
 * 的布局初始化算（arch 从 screen 取，G610 是 v10），前端只取值。修饰符只认
 * 16x16 | YTR | SPARSE 这一种（0x0800000000000051）：panfrost 自选修饰符时
 * 宽高不小于 128 会加 TILED 与 SC，那样的分配不能交给 VOP2 扫描，所以这里
 * 不把修饰符交给它自选。每个拒绝分支给出第一条不满足的条件与取值，调用方
 * 用它写带对象、字段与取值的日志（同一原因只在第一次写出，之后计数）。 */
#define PANFROST_AFBC_PRIMARY_MODIFIER                                          \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |                  \
                           AFBC_FORMAT_MOD_YTR | AFBC_FORMAT_MOD_SPARSE)

const char *
panfrost_afbc_primary_status_name(enum panfrost_afbc_primary_status status)
{
   switch (status) {
   case PANFROST_AFBC_PRIMARY_OK:
      return "ok";
   case PANFROST_AFBC_PRIMARY_REJECT_SCREEN:
      return "no panfrost screen";
   case PANFROST_AFBC_PRIMARY_REJECT_SIZE:
      return "width or height is zero";
   case PANFROST_AFBC_PRIMARY_REJECT_MODIFIER:
      return "modifier is not 0x0800000000000051";
   case PANFROST_AFBC_PRIMARY_REJECT_FORMAT:
      return "format is not AFBC-capable";
   case PANFROST_AFBC_PRIMARY_REJECT_LAYOUT:
      return "panfrost AFBC layout init failed";
   default:
      return "unknown status";
   }
}

enum panfrost_afbc_primary_status
panfrost_afbc_primary_layout(struct pipe_screen *screen,
                             enum pipe_format format,
                             unsigned width, unsigned height,
                             uint64_t modifier,
                             struct panfrost_afbc_primary_layout *out)
{
   if (!screen || !out)
      return PANFROST_AFBC_PRIMARY_REJECT_SCREEN;
   if (!width || !height)
      return PANFROST_AFBC_PRIMARY_REJECT_SIZE;
   if (modifier != PANFROST_AFBC_PRIMARY_MODIFIER)
      return PANFROST_AFBC_PRIMARY_REJECT_MODIFIER;

   struct panfrost_device *dev = pan_device(screen);
   if (!pan_afbc_supports_format(dev->arch, format))
      return PANFROST_AFBC_PRIMARY_REJECT_FORMAT;

   struct pan_image_plane plane = {0};
   struct pan_image img = {
      .props = {
         .modifier = modifier,
         .format = format,
         .extent_px = { .width = width, .height = height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = 1,
         .array_size = 1,
      },
      .mod_handler = pan_mod_get_handler(dev->arch, modifier),
   };
   img.planes[0] = &plane;

   if (!img.mod_handler ||
       !pan_image_layout_init(dev->arch, &img, 0, NULL))
      return PANFROST_AFBC_PRIMARY_REJECT_LAYOUT;

   const struct pan_image_slice_layout *slice = &plane.layout.slices[0];
   out->wsi_row_pitch_B = pan_image_get_wsi_row_pitch(&img, 0, 0);
   out->header_size_B = slice->afbc.header.surface_size_B;
   out->body_offset_B = pan_afbc_body_offset(dev->arch, modifier,
                                             out->header_size_B);
   out->total_size_B = slice->size_B;
   return PANFROST_AFBC_PRIMARY_OK;
}
#endif /* _WIN32 */
