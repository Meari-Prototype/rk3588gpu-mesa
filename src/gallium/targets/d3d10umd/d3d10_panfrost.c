/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d10umd 的 panfrost 版建屏（每 D3D 设备一个
 * screen）与拆屏。建屏链：pan_wddm_kmod_dev_create_from_rt（xctx
 * 归 cookie；失败时内部已释放）→ driconf（缺它 driQueryOption*
 * 会 assert）→ panfrost_wddm_screen_create（kmod dev 传入即归
 * gallium，成败都由它毁）→（按需）打开盘上缓存 → debug_screen_wrap；
 * 拆屏顺序见 destroy 注释。
 * 只在 with_gallium_panfrost and with_panthor_win 时编（meson）。MIT。
 * 文档：D3D-GAL-PANF
 */
#include <stdbool.h>
#include <stdlib.h>
#include "pipe/p_screen.h"
#include "util/driconf.h"
#include "util/xmlconfig.h"
#include "target-helpers/inline_debug_helper.h"
#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/pan_wddm_xport.h"
#include "panfrost/drm/panfrost_drm_public.h"
#include "panfrost/pan_public.h"   /* panfrost_screen_open_disk_cache */
#include "Debug.h"   /* DebugPrintf：UMD 日志（C 侧可用） */

/* 照 drm_helper.h 的 pan_driconf（galsmoke 同款） */
static const driOptionDescription pan_driconf[] = {
#include "panfrost/driinfo_panfrost.h"
};

struct d3d10_panfrost_cookie {
   void *xctx;                    /* 回调传输上下文，kmod dev 之后释放 */
   driOptionCache driconf_info;   /* 选项描述（建屏只读） */
   driOptionCache driconf_cache;  /* 建屏里 driParseConfigFiles 填 */
};

struct pipe_screen *
d3d10_panfrost_create_device_screen(void *h_rt_adapter,
                                    const void *p_adapter_callbacks,
                                    void *h_rt_device,
                                    const void *p_kt_callbacks,
                                    bool open_disk_cache,
                                    void **cookie)
{
   struct d3d10_panfrost_cookie *ck = calloc(1, sizeof *ck);
   struct pipe_screen_config cfg = {0};
   struct pan_kmod_dev *kdev;
   struct pipe_screen *screen;
   uint32_t gpu_id;
   if (!ck)
      return NULL;
   *cookie = ck;
   kdev = pan_wddm_kmod_dev_create_from_rt(h_rt_adapter, h_rt_device,
                                           p_kt_callbacks,
                                           p_adapter_callbacks,
                                           &ck->xctx, 0, NULL);
   if (!kdev) {
      /* 细节在 kmod 层 stderr：PANTHOR_DEV_QUERY / 缺运行回调 */
      DebugPrintf("%s: pan_wddm_kmod_dev_create_from_rt failed\n", __func__);
      goto fail;
   }
   gpu_id = kdev->props.gpu_id;   /* 传入前取好：之后 kdev 归 gallium */
   driParseOptionInfo(&ck->driconf_info, pan_driconf, ARRAY_SIZE(pan_driconf));
   if (!ck->driconf_info.info) {
      pan_kmod_dev_destroy(kdev);                /* 还没交给 screen，自己毁 */
      pan_wddm_xport_d3dddi_ctx_free(ck->xctx);  /* xctx 归调用方 */
      goto fail;
   }
   cfg.options = &ck->driconf_cache;
   cfg.options_info = &ck->driconf_info;
   screen = panfrost_wddm_screen_create(kdev, &cfg);
   if (!screen) {
      pan_wddm_xport_d3dddi_ctx_free(ck->xctx);  /* kdev 已被 gallium 毁 */
      driDestroyOptionCache(&ck->driconf_cache);
      driDestroyOptionInfo(&ck->driconf_info);
      goto fail;
   }

   DebugPrintf("%s: panfrost screen ok (xctx=%p, gpu_id=0x%x)\n",
               __func__, ck->xctx, gpu_id);
   /* 只有 D3D9 的建设备要求打开：D3D9 没有运行时的着色器缓存接口，编译结果进
    * mesa 的盘上缓存；D3D10/11 用运行时的缓存，不打开。必须在 debug_screen_wrap
    * 之前：打开函数把参数当作 panfrost 屏本身，设了 GALLIUM_TRACE 等调试包装时
    * 包过的屏不是 panfrost 屏。打不开时不缓存，原因由打开函数写，建屏仍然成功。 */
   if (open_disk_cache)
      panfrost_screen_open_disk_cache(screen);
   return debug_screen_wrap(screen);
fail:
   free(ck);
   *cookie = NULL;
   return NULL;
}

/* 拆屏（前端已拆完全部 pipe_context 才进来）：screen（内含
 * pan_kmod_dev_destroy）→ xctx（必须晚于 kmod dev）→ driconf
 * （必须晚于 screen，galsmoke 同口径）→ cookie */
void
d3d10_panfrost_destroy_device_screen(struct pipe_screen *screen, void *cookie)
{
   struct d3d10_panfrost_cookie *ck = cookie;

   screen->destroy(screen);
   pan_wddm_xport_d3dddi_ctx_free(ck->xctx);
   driDestroyOptionCache(&ck->driconf_cache);
   driDestroyOptionInfo(&ck->driconf_info);
   free(ck);
}
