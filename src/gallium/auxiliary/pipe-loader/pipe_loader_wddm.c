/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pipe-loader 的 WDDM 后端。
 *
 * 只在 Windows + panthor-win + gallium panfrost 都开时编（pipe-loader/meson.build）。
 * 设备来源是 pan_wddm_kmod_enumerate_adapters：它按 QueryAdapterInfo 的应答头
 * magic 只报本驱动的适配器，每个适配器一个 pipe_loader_device（driver_name
 * "panfrost"、type PLATFORM）。建屏次序照 galsmoke 与 d3d10_panfrost：
 * kmod 设备 → driconf → panfrost_wddm_screen_create → debug_screen_wrap
 *（src/gallium/targets/galsmoke/galsmoke.c 的 run、
 * src/gallium/targets/d3d10umd/d3d10_panfrost.c 的 d3d10_panfrost_create_device_screen）。
 *
 * kmod 设备一经传进 panfrost_wddm_screen_create 就归屏所有，之后无论成败都不再碰
 * 它；屏没建过（kmod 设备建出来之后、传进屏之前失败）才由本文件销毁
 *（src/gallium/drivers/panfrost/pan_public.h 的 panfrost_create_screen、
 * panfrost_drm_public.h 的 panfrost_wddm_screen_create）。
 */
// 文档：CMP-RCL-PROBE

#include "pipe_loader_priv.h"
#include "pipe_loader_wddm.h"

#include "pipe/p_screen.h"
#include "util/driconf.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/u_memory.h"

#include "target-helpers/inline_debug_helper.h"

#include "lib/kmod/pan_kmod.h"
#include "lib/kmod/pan_wddm_kmod.h"
#include "panfrost/drm/panfrost_drm_public.h"
#include "panfrost/pan_public.h"

struct pipe_loader_wddm_device {
   struct pipe_loader_device base;
   struct pan_kmod_dev *kdev; /* NULL = 已交给屏，或还没建出来 */
   uint64_t luid;
};

#define pipe_loader_wddm_device(dev) ((struct pipe_loader_wddm_device *)(dev))

/* 照 drm_helper.h 的 pan_driconf（galsmoke 与 d3d10_panfrost 同款）。pipe_loader
 * 用它在调 create_screen 之前把选项描述解析进 dev->option_info，再把结果经 config
 * 传下来；缺它 driQueryOption* 会 assert（panfrost_drm_public.h 的
 * panfrost_wddm_screen_create、d3d10_panfrost.c 的 pan_driconf）。 */
static const driOptionDescription pan_driconf[] = {
#include "panfrost/driinfo_panfrost.h"
};

/*
 * 每个步骤失败过几次。同一原因只写第一次日志、之后只加计数，探测结束再汇总一次：
 * 适配器是逐个枚举的，多适配器、重复探测、面板上反复调 clGetPlatformIDs 都会刷
 * 出同样的行（tasks/process.md 第 4 节的"拒绝要写原因"）。
 */
static unsigned wddm_fail_count[PIPE_LOADER_WDDM_STEP_COUNT];

static void
log_failure(uint64_t luid, enum pipe_loader_wddm_step step, int rc)
{
   char line[224];

   wddm_fail_count[step]++;
   if (wddm_fail_count[step] > 1)
      return;
   if (pipe_loader_wddm_format_failure(line, sizeof line, luid, step, rc) > 0)
      mesa_loge("%s", line);
}

static void
log_failure_summary(void)
{
   for (unsigned s = 0; s < PIPE_LOADER_WDDM_STEP_COUNT; s++) {
      if (wddm_fail_count[s] > 1) {
         mesa_loge("pipe_loader_wddm: step=%s failed %u times, details only for "
                   "the first", pipe_loader_wddm_step_name(s), wddm_fail_count[s]);
      }
   }
}

static struct pipe_screen *
wddm_create_screen(struct pipe_loader_device *dev,
                   const struct pipe_screen_config *config, bool sw_vk)
{
   struct pipe_loader_wddm_device *wdev = pipe_loader_wddm_device(dev);
   struct pan_kmod_dev *kdev = wdev->kdev;
   struct pipe_screen *screen;

   (void)sw_vk;

   /* 选项信息由 pipe_loader 在调本回调之前解析（get_driconf 给的是 pan_driconf）。
    * 为空说明选项描述没解析出来，缺它建屏里的 driQueryOption* 会 assert，所以
    * 按 driconf 这一步失败处理，kmod 设备还没交出去，自己毁。
    *（pipe_loader.c 的 pipe_loader_load_options、d3d10_panfrost.c 的
    * d3d10_panfrost_create_device_screen） */
   if (!config->options_info->info) {
      log_failure(wdev->luid, PIPE_LOADER_WDDM_STEP_DRICONF, 0);
      pan_kmod_dev_destroy(kdev);
      wdev->kdev = NULL;
      return NULL;
   }

   /* 进来就交接：kdev 归 gallium，成败都由它处理，之后不再碰 */
   wdev->kdev = NULL;

   screen = panfrost_wddm_screen_create(kdev, config);
   if (!screen) {
      log_failure(wdev->luid, PIPE_LOADER_WDDM_STEP_SCREEN_CREATE, -1);
      return NULL;
   }

   /* Windows 上 gallium panfrost 建屏时不打开磁盘着色器缓存，由前端在屏建好之后
    * 打开（pan_public.h 的 panfrost_screen_open_disk_cache）。本后端只有 rusticl 用，
    * OpenCL 没有运行时的着色器缓存接口，因此在这里打开，rusticl 经
    * get_disk_shader_cache 取到它。必须在 debug_screen_wrap 之前：打开函数把参数
    * 当作 panfrost 屏本身。打不开时不缓存，原因由打开函数写，建屏仍然成功。 */
   panfrost_screen_open_disk_cache(screen);

   return debug_screen_wrap(screen);
}

static const struct driOptionDescription *
wddm_get_driconf(struct pipe_loader_device *dev, unsigned *count)
{
   (void)dev;

   *count = ARRAY_SIZE(pan_driconf);
   return pan_driconf;
}

static void
wddm_release(struct pipe_loader_device **dev)
{
   struct pipe_loader_wddm_device *wdev = pipe_loader_wddm_device(*dev);

   /* 屏建过的话 kmod 设备已经归屏，屏拆的时候一起毁；只有没交出去的那一份在这里毁 */
   if (wdev->kdev)
      pan_kmod_dev_destroy(wdev->kdev);

   pipe_loader_base_release(dev);
}

static const struct pipe_loader_ops wddm_ops = {
   .create_screen = wddm_create_screen,
   .get_driconf = wddm_get_driconf,
   .release = wddm_release,
};

struct wddm_probe_ctx {
   struct pipe_loader_device **devs; /* NULL = 只数个数，不建设备 */
   int ndev;                         /* 可填的槽数 */
   int n;                            /* 已填的槽数 */
   int adapters;                     /* 见到的本驱动适配器个数 */
};

static int
probe_adapter(uint64_t luid, void *priv)
{
   struct wddm_probe_ctx *ctx = priv;
   struct pipe_loader_wddm_device *wdev;

   ctx->adapters++;

   /* 只数这一趟不建设备：pipe_loader_probe 的第一次调用（devs == NULL、ndev == 0）
    * 只问个数，这里再开一遍适配器纯属浪费时间——一次 D3DKMTCreateDevice 加 4 次
    * Escape。所以数出来的个数是上限（无法创建的适配器也算在内），调用方按空槽位
    * 跳过。 */
   if (ctx->devs == NULL || ctx->n >= ctx->ndev)
      return 0;

   wdev = CALLOC_STRUCT(pipe_loader_wddm_device);
   if (!wdev)
      return 1; /* 非 0 = 提前终止枚举（pan_wddm_kmod_enumerate_adapters 的约定） */

   wdev->luid = luid;
   wdev->base.type = PIPE_LOADER_DEVICE_PLATFORM;
   wdev->base.driver_name = (char *)PIPE_LOADER_WDDM_DRIVER_NAME;
   wdev->base.ops = &wddm_ops;

   /* 0 = 不指定分配器，走缺省（同 galsmoke:244） */
   wdev->kdev = pan_wddm_kmod_dev_create(luid, 0, NULL);
   if (!wdev->kdev) {
      /* 细节（DEV_QUERY 失败、kmod 引擎没起）在 pan_wddm_kmod.c 自己的日志里 */
      log_failure(luid, PIPE_LOADER_WDDM_STEP_KMOD_DEV, -1);
      FREE(wdev);
      return 0;
   }

   ctx->devs[ctx->n++] = &wdev->base;
   return 0;
}

int
pipe_loader_wddm_probe(struct pipe_loader_device **devs, int ndev)
{
   struct wddm_probe_ctx ctx = { .devs = devs, .ndev = ndev };

   if (!pipe_loader_wddm_driver_supported(PIPE_LOADER_WDDM_DRIVER_NAME))
      return 0;

   if (pan_wddm_kmod_enumerate_adapters(probe_adapter, &ctx) < 0) {
      mesa_loge("pipe_loader_wddm: D3DKMT adapter enumeration failed");
      return 0;
   }

   log_failure_summary();

   return devs != NULL ? ctx.n : ctx.adapters;
}
