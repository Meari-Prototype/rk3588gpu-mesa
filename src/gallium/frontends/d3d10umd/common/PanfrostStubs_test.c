/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PanfrostStubs_test.c --
 *    软件档空实现 PanfrostStubs.c 的两项核对，在带 panfrost 的测试档里跑
 *    （那一档 libd3d10umd 不编 PanfrostStubs.c，本测试单独编一份）。
 *
 *    1) 同一份声明：先包含 gallium panfrost 与 kmod 的真头（pan_context.h、
 *       pan_resource.h 经它们包含 pan_wddm_frontend.h，pan_wddm_kmod.h 包含
 *       pan_wddm_kmod_frontend.h），再把 PanfrostStubs.c 整个包含进来。空实现与
 *       真定义包含的是同一份原型头，这里证明真头、窄头与空实现放在一个 TU 里不冲突
 *       （重复包含由守卫吸收，没有第二份结构或枚举定义）。
 *    2) 口径：逐个调空实现，核返回值与出参清零（与真入口失败时一致）。
 *
 *    不链 driver_panfrost：同名真入口会重复定义。
 * 文档：D3D-GAL-PANF
 */

#include <stdio.h>
#include <string.h>

#include "pan_context.h"
#include "pan_resource.h"
#include "panfrost/lib/kmod/pan_wddm_kmod.h"
#include "panfrost/lib/kmod/pan_wddm_kmod_priv.h"
#include "panfrost/lib/kmod/pan_wddm_xport.h"

#include "PanfrostStubs.c"

static unsigned failures;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);               \
         failures++;                                                         \
      }                                                                      \
   } while (0)

static unsigned present_calls;

static int32_t
fake_present(void *arg, uint64_t hhwqueue, uint64_t progress)
{
   (void)arg;
   (void)hhwqueue;
   (void)progress;
   present_calls++;
   return 0;
}

static void
fake_sink(const char *line)
{
   (void)line;
}

int
main(void)
{
   /* gallium panfrost：资源 */
   panfrost_resource_set_owner(NULL, 0x1234u);
   CHECK(!panfrost_resource_set_rt_resource(NULL, (void *)0x10));
   CHECK(panfrost_resource_get_rt_resource(NULL) == NULL);
   CHECK(panfrost_wddm_forget_rt_resource(NULL, (void *)0x10) == 0);
   panfrost_wddm_mark_displayable(NULL);
   panfrost_resource_set_min_lod(NULL, 2.0f);
   panfrost_set_map_wait_sink(fake_sink);
   panfrost_set_map_wait_sink(NULL);

   char buf[8];
   memset(buf, 'x', sizeof(buf));
   CHECK(panfrost_map_busy_describe(NULL, buf, sizeof(buf)) == 0);
   CHECK(buf[0] == '\0');
   CHECK(panfrost_map_busy_describe(NULL, NULL, 0) == 0);

   uint32_t stride = 7;
   uint64_t size = 7;
   CHECK(!panfrost_wddm_shared_linear_layout(NULL, PIPE_FORMAT_B8G8R8A8_UNORM, 64, 64,
                                             0, 1, 256, &stride, &size));

   struct panfrost_afbc_primary_layout afbc;
   memset(&afbc, 0x5a, sizeof(afbc));
   CHECK(panfrost_afbc_primary_layout(NULL, PIPE_FORMAT_B8G8R8A8_UNORM, 64, 64, 0,
                                      &afbc) == PANFROST_AFBC_PRIMARY_REJECT_SCREEN);

   /* gallium panfrost：上下文 */
   CHECK(panfrost_wddm_context_runtime_hcontext(NULL) == NULL);
   const char *last = "stale";
   CHECK(panfrost_wddm_context_reset_source(NULL, &last) == NULL);
   CHECK(last == NULL);
   CHECK(panfrost_wddm_context_reset_source(NULL, NULL) == NULL);

   struct panfrost_wddm_sync_info info;
   memset(&info, 0xa5, sizeof(info));
   CHECK(panfrost_wddm_context_sync(NULL, PANFROST_WDDM_SYNC_BARRIER, 1000, &info) ==
         -ENOSYS);
   CHECK(info.group == 0 && info.fence_handle == 0 && info.submit_point == 0 &&
         info.completed == 0 && info.barrier_value == 0 && info.wait_ns == 0);
   CHECK(panfrost_wddm_context_sync(NULL, PANFROST_WDDM_SYNC_QUERY, 0, NULL) == -ENOSYS);

   /* gallium panfrost：视频取数 */
   CHECK(panfrost_wddm_video_kmod_dev(NULL) == NULL);
   uint32_t h = 9;
   uint64_t alloc_size = 9, plane_off = 9;
   CHECK(panfrost_wddm_video_resource_alloc(NULL, &h, &alloc_size, &plane_off) == -ENOSYS);
   CHECK(h == 0 && alloc_size == 0 && plane_off == 0);
   CHECK(panfrost_wddm_video_resource_alloc(NULL, NULL, NULL, NULL) == -ENOSYS);
   uint32_t group = 9;
   struct pan_wddm_fence *fence = (struct pan_wddm_fence *)&group;
   CHECK(panfrost_wddm_video_context_sync(NULL, &group, &fence) == -ENOSYS);
   CHECK(group == 0 && fence == NULL);
   CHECK(panfrost_wddm_video_state_save(NULL) == -ENOSYS);
   CHECK(panfrost_wddm_video_state_restore(NULL) == -ENOSYS);

   /* gallium panfrost：平铺资源（原在 Tiled.cpp 的非 panfrost 分支） */
   struct panfrost_tile_va_op op = { 0x10000, 0x1000, 0, 0, 1 };
   uint64_t done = 11;
   CHECK(panfrost_wddm_tile_update_va(NULL, NULL, NULL, &op, 1, true, &done) == -ENOSYS);
   CHECK(done == 0);
   CHECK(panfrost_wddm_tile_update_va(NULL, NULL, NULL, NULL, 0, false, NULL) == -ENOSYS);
   CHECK(panfrost_wddm_tile_wait_idle(NULL) == -ENOSYS);
   CHECK(panfrost_wddm_tile_reservation_size(NULL) == 0);
   uint64_t sample_stride = 13;
   CHECK(!panfrost_resource_gpu_va_sample_stride(NULL, 0, &sample_stride));
   CHECK(sample_stride == 13);

   /* kmod */
   pan_wddm_umdetw_register();
   pan_wddm_umdetw_unregister();
   uint64_t luid = 5;
   unsigned sources = 5;
   CHECK(pan_wddm_kmod_find_display_adapter(&luid, &sources) == -1);

   uint32_t smaller = 3, larger = 3, reason = 3, status = 3, nt = 3;
   CHECK(pan_wddm_present_duration_query(NULL, 0, 166666, &smaller, &larger, &reason,
                                         &status, &nt) == -1);
   CHECK(smaller == 0 && larger == 0 && reason == 0 && status == 0 && nt == 0);
   CHECK(pan_wddm_present_duration_query(NULL, 0, 0, NULL, NULL, NULL, NULL, NULL) == -1);

   uint32_t evicted = 4, failed = 4;
   uint64_t evicted_bytes = 4;
   pan_wddm_kmod_resid_trim(NULL, 0, 1u << 20, &evicted, &evicted_bytes, &failed);
   CHECK(evicted == 0 && evicted_bytes == 0 && failed == 0);
   pan_wddm_kmod_resid_trim(NULL, 0, 0, NULL, NULL, NULL);

   RKG_SURF_PRIV surf;
   memset(&surf, 0, sizeof(surf));
   CHECK(!pan_wddm_kmod_shared_priv_check_d3d_open(&surf, (uint32_t)sizeof(surf)));

   uint64_t hwq = 6;
   CHECK(!pan_wddm_xport_d3dddi_group_hw_queue((void *)0x10, &hwq));
   CHECK(!pan_wddm_xport_d3dddi_group_hw_queue_present((void *)0x10, fake_present, NULL));
   CHECK(present_calls == 0);

   if (failures) {
      printf("d3d10umd_panfrost_stubs: %u failure(s)\n", failures);
      return 1;
   }
   printf("d3d10umd_panfrost_stubs: PASS (30 stubs)\n");
   return 0;
}
