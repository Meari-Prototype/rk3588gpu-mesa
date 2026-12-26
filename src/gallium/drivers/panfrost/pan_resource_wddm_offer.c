/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 资源级让出与收回（pfnOfferResources / pfnReclaimResources 经 d3d10umd 前端调到
 * 这里），从 pan_resource.c 里文件作用域的 _WIN32 代码原样搬来（第一期）。
 *
 * 与 pan_resource_wddm.c 分开放：它调 pan_job.c（panfrost_flush_batches_accessing_rsrc），
 * 而 pan_resource.c 的钩子调 pan_resource_wddm.c；放在一起会把那个文件卷进 gallium
 * 的调用环（pan_resource.c -> 新文件 -> pan_job.c -> pan_resource.c）。
 *
 * 本文件只由 meson 在 with_panthor_win 档编入（本目录 meson.build），所以不写平台
 * 条件；include 段照抄 pan_resource.c。三个入口的声明在 pan_wddm_frontend.h。
 */
// 文档：D3D-RES-OFFER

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
/* 分配日志的属主与重命名位（WDDM 分配句柄 = BO 的 handle） */
#include "lib/kmod/pan_wddm_kmod.h"
/* 按 NT 句柄打开共享资源拿回的核对过的表面描述 */
#include "lib/kmod/pan_wddm_shared_import.h"
/* 两个前端共用的 WDDM 共享布局函数（打开 D3D12 建的资源时按它重算，与
 * 创建方同一份）。 */
#include "lib/pan_wddm_shared_layout.h"
/* panfrost_wait_context_fence 的无限超时取 OS_TIMEOUT_INFINITE */
#include "util/os_time.h"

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
