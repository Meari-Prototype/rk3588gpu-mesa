/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_csf.c 的钩子调用的、搬到 pan_csf_wddm.c 的入口，以及两边共用的拆解 cookie 与
 * 拆解前等待上限。两边都按架构编（v10/v12/v13 进同一个 DLL），导出名经 GENX 带架构
 * 后缀；调用点照旧写原名，由本头的别名宏改写（搬来的代码一个字不用改，gw code 按原名
 * 照样查得到定义）。pan_csf.c 无条件包含（只有声明与别名，PAN_ARCH 守卫照旧）；
 * pan_csf_wddm.c 本身只在 with_panthor_win 档编。
 *
 * 参数里的结构前向声明；csf_wddm_group_priority 的参数与返回值是枚举（C 里不能前向
 * 声明），所以包含 drm-uapi/panthor_drm.h 与 kmod/pan_kmod.h（与 pan_device.h 同一写法，
 * 两者本来就在 pan_csf.c 的包含链里）。
 */
// 文档：D3D-GAL-PANF、D3D-GAL-LOST

#ifndef PAN_CSF_WDDM_H
#define PAN_CSF_WDDM_H

#ifndef PAN_ARCH
#error "pan_csf_wddm.h is per-arch: include it from a PAN_ARCH translation unit"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "drm-uapi/panthor_drm.h"
#include "genxml/gen_macros.h"
#include "kmod/pan_kmod.h"

/* 导出名带架构后缀（csf_ctx_is_lost -> csf_ctx_is_lost_v10 等） */
#define csf_wddm_group_create GENX(csf_wddm_group_create)
#define csf_wddm_group_destroy GENX(csf_wddm_group_destroy)
#define csf_wddm_group_get_state GENX(csf_wddm_group_get_state)
#define csf_wddm_group_submit GENX(csf_wddm_group_submit)
#define csf_log_submit_failure GENX(csf_log_submit_failure)
#define csf_wddm_submit_finish GENX(csf_wddm_submit_finish)
#define csf_wddm_tiler_heap_create GENX(csf_wddm_tiler_heap_create)
#define csf_ctx_is_lost GENX(csf_ctx_is_lost)
#define csf_test_fail_reinit_fire GENX(csf_test_fail_reinit_fire)
#define csf_batch_log_enabled GENX(csf_batch_log_enabled)
#define csf_log_batch GENX(csf_log_batch)
#define csf_submit_collect_wait_ops GENX(csf_submit_collect_wait_ops)
#define csf_collect_written_primaries GENX(csf_collect_written_primaries)
#define csf_submit_record_resid_refs GENX(csf_submit_record_resid_refs)
#define csf_submit_resolve_resid_refs GENX(csf_submit_resolve_resid_refs)
#define csf_attach_sync_points GENX(csf_attach_sync_points)
#define csf_submit_gpu_wait GENX(csf_submit_gpu_wait)
#define csf_wddm_group_priority GENX(csf_wddm_group_priority)
#define csf_teardown_ops GENX(csf_teardown_ops)

/* GENX(csf_init_context) 的钩子函数与给它们用的 pan_csf.c 上游 static 垫片（W3-10 第二期） */
#define csf_init_context_wddm_fence GENX(csf_init_context_wddm_fence)
#define csf_init_context_wddm_group_create GENX(csf_init_context_wddm_group_create)
#define csf_init_context_wddm_tiler_heap GENX(csf_init_context_wddm_tiler_heap)
#define csf_init_context_wddm_submit GENX(csf_init_context_wddm_submit)
#define csf_init_context_wddm_submit_failed GENX(csf_init_context_wddm_submit_failed)
#define csf_init_context_wddm_wait_init GENX(csf_init_context_wddm_wait_init)
#define csf_init_context_wddm_teardown GENX(csf_init_context_wddm_teardown)
#define csf_init_context_wddm_group_destroy GENX(csf_init_context_wddm_group_destroy)
#define csf_prepare_qsubmit_shim GENX(csf_prepare_qsubmit_shim)
#define csf_prepare_gsubmit_shim GENX(csf_prepare_gsubmit_shim)
#define csf_submit_gsubmit_shim GENX(csf_submit_gsubmit_shim)

struct drm_panthor_queue_submit;
struct pan_csf_teardown_ops;
struct pan_submit_account;
struct pan_wddm_fence;
struct pan_wddm_group_params;
struct pan_wddm_tiler_heap_info;
struct pan_wddm_tiler_heap_params;
struct panfrost_batch;
struct panfrost_context;
struct panfrost_device;
struct util_dynarray;

/* 拆上下文时销毁组与 tiler heap 两步的 cookie：pan_csf.c 拆上下文时填好，经
 * pan_sync_account.h 的 pan_csf_teardown_run 交给 csf_teardown_ops 的两个回调 */
struct csf_teardown {
   struct panfrost_device *dev;
   uint32_t group_handle;
   uint32_t heap_handle;
};

/* 记过提交失败的上下文在拆之前等在途批的上限（纳秒）。组故障而栅栏不再前进时
 * 不至于永远挂住；取值大于 dxgkrnl 缺省的 TDR 判定时间（TdrDelay 2 秒），让 TDR
 * 来得及把栅栏置成饱和值 [网页: https://learn.microsoft.com/windows-hardware/drivers/display/tdr-registry-keys] */
#define CSF_CLEANUP_FAILED_WAIT_NS (5ull * 1000 * 1000 * 1000)

int
csf_wddm_group_create(struct panfrost_device *dev,
                      const struct pan_wddm_group_params *params,
                      uint32_t *group_handle);

void
csf_wddm_group_destroy(struct panfrost_device *dev, uint32_t group_handle);

int
csf_wddm_group_get_state(struct panfrost_device *dev, uint32_t group_handle,
                         uint32_t *state, uint32_t *fatal_queues);

int
csf_wddm_group_submit(struct panfrost_device *dev, uint32_t group_handle,
                      uint32_t qsubmit_count,
                      const struct drm_panthor_queue_submit *qsubmits,
                      const uint32_t *primaries, uint32_t primary_count);

void
csf_log_submit_failure(const struct panfrost_context *ctx, const char *what,
                       int ret);

int
csf_wddm_submit_finish(struct panfrost_context *ctx, int submit_ret,
                       const struct pan_wddm_fence *vm_fence,
                       uint64_t vm_sync_cur_point,
                       uint64_t vm_sync_signal_point,
                       struct pan_submit_account *acc);

int
csf_wddm_tiler_heap_create(struct panfrost_device *dev,
                           const struct pan_wddm_tiler_heap_params *params,
                           struct pan_wddm_tiler_heap_info *info);

bool
csf_ctx_is_lost(const struct panfrost_context *ctx);

bool
csf_test_fail_reinit_fire(void);

bool
csf_batch_log_enabled(void);

void
csf_log_batch(const struct panfrost_batch *batch, uint32_t cs_size,
              uint64_t ctx_waits, uint64_t paging_wait, uint64_t paging_cur);

int
csf_submit_collect_wait_ops(struct panfrost_batch *batch,
                            struct util_dynarray *waits);

uint32_t
csf_collect_written_primaries(struct panfrost_batch *batch, uint32_t *handles);

int
csf_submit_record_resid_refs(struct panfrost_batch *batch, uint64_t signal_point);

int
csf_submit_resolve_resid_refs(struct panfrost_batch *batch);

int
csf_attach_sync_points(struct panfrost_batch *batch, uint32_t vm_sync_handle,
                       uint64_t vm_sync_signal_point);

int
csf_submit_gpu_wait(struct panfrost_context *ctx,
                    const struct util_dynarray *waits,
                    const struct pan_wddm_fence *paging_fence,
                    uint64_t paging_point);

enum pan_kmod_group_allow_priority_flags
csf_wddm_group_priority(enum drm_panthor_group_priority priority);

/* 拆解两步（先组、后 tiler heap），pan_csf.c 拆上下文时交给 pan_csf_teardown_run */
extern const struct pan_csf_teardown_ops csf_teardown_ops;

/* GENX(csf_init_context) 的钩子（pan_csf_wddm.c；返回 bool 的 true = 宿主照原出口走） */
bool
csf_init_context_wddm_fence(struct panfrost_context *ctx,
                            struct panfrost_device *dev);

int
csf_init_context_wddm_group_create(struct panfrost_device *dev,
                                   struct drm_panthor_group_create *gc,
                                   struct drm_panthor_queue_create (*qc)[1]);

bool
csf_init_context_wddm_tiler_heap(struct panfrost_device *dev,
                                 struct drm_panthor_tiler_heap_create *thc,
                                 int *ret);

bool
csf_init_context_wddm_submit(struct panfrost_context *ctx,
                             struct panfrost_device *dev, uint64_t cs_start,
                             uint32_t cs_size,
                             struct drm_panthor_queue_submit *qsubmit,
                             struct drm_panthor_group_submit *gsubmit,
                             struct pan_submit_account *acc, int *ret);

bool
csf_init_context_wddm_submit_failed(struct panfrost_context *ctx, int ret,
                                    const struct pan_submit_account *acc,
                                    bool *init_submitted);

bool
csf_init_context_wddm_wait_init(struct panfrost_context *ctx,
                                struct panfrost_device *dev, int *ret);

bool
csf_init_context_wddm_teardown(struct panfrost_context *ctx,
                               struct panfrost_device *dev,
                               const struct drm_panthor_tiler_heap_destroy *thd);

void
csf_init_context_wddm_group_destroy(struct panfrost_context *ctx,
                                    struct panfrost_device *dev,
                                    struct drm_panthor_group_destroy *gd);

/* pan_csf.c 末尾的上游 static 垫片（上游函数不去 static、不改名） */
void
csf_prepare_qsubmit_shim(struct panfrost_context *ctx,
                         struct drm_panthor_queue_submit *submit, uint8_t queue,
                         uint64_t cs_start, uint32_t cs_size,
                         struct drm_panthor_sync_op *syncs, uint32_t sync_count);

void
csf_prepare_gsubmit_shim(struct panfrost_context *ctx,
                         struct drm_panthor_group_submit *gsubmit,
                         struct drm_panthor_queue_submit *qsubmits,
                         uint32_t qsubmit_count);

int
csf_submit_gsubmit_shim(struct panfrost_context *ctx,
                        struct drm_panthor_group_submit *gsubmit,
                        const uint32_t *primaries, uint32_t primary_count);

#endif /* PAN_CSF_WDDM_H */
