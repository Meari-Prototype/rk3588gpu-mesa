/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PanfrostStubs.c --
 *    纯软件档（只有 softpipe）里 panfrost 与 kmod 入口的空实现。
 *
 *    前端各 .cpp 直接调 gallium panfrost（pan_resource.c、pan_context.c、
 *    pan_wddm_video.c）与 kmod（src/panfrost/lib/kmod）的一批入口。DLL 只在
 *    with_gallium_panfrost and with_panthor_win 时链 driver_panfrost
 *    （targets/d3d10umd/meson.build），kmod 库经它传递进来，所以两类入口的
 *    有无由同一个条件决定。meson.build 在这个条件不成立时把本文件编进
 *    libd3d10umd，成立时不编：panfrost 档里真入口改名、被条件剔除或所在的库
 *    没链进来，链接直接报未解析符号，不会悄悄换成下面的空实现。
 *
 *    函数名就是真入口的名字。原型不在这里照抄：本文件包含与真定义同一份原型头
 *    （pan_wddm_frontend.h、pan_wddm_kmod_frontend.h、pan_wddm_video.h、
 *    pan_wddm_sync.h、pan_wddm_umdetw.h，都只用标准类型与契约头，软件档也能包含），
 *    签名由编译器按真头核对；单测 d3d10umd_panfrost_stubs（PanfrostStubs_test.c）
 *    把真头、窄头与本文件放进一个 TU，并核对各空实现的返回口径。前端的空实现只在
 *    这一个文件里（平铺资源的四个入口原来在 Tiled.cpp 的非 panfrost 分支，已并进来）。
 *
 *    软件屏的 screen_cookie 恒空，调用方先按它挡住，正常走不到这些入口。空实现
 *    的口径与真入口失败时一致：指针回 NULL、计数回 0、布尔回 false、int 按真
 *    入口的约定回 -1 或 -ENOSYS，出参清零。
 * 文档：D3D-GAL-PANF
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/format/u_formats.h"

#include "rk3588gpu_wddm.h"   /* RKG_SURF_PRIV（Resource.cpp 同一来源） */

#include "gallium/drivers/panfrost/pan_wddm_frontend.h"
#include "gallium/drivers/panfrost/pan_wddm_sync.h"
#include "gallium/drivers/panfrost/pan_wddm_video.h"
#include "panfrost/lib/kmod/pan_wddm_umdetw.h"
#include "panfrost/lib/kmod/pan_wddm_kmod_frontend.h"

/* ======================================================================== */
/* gallium panfrost 的入口                                                   */
/* ======================================================================== */

/* 分配日志的属主（Resource.cpp、Rotate.cpp、VideoResource.cpp 调）。 */
void
panfrost_resource_set_owner(struct panfrost_resource *rsrc, uint64_t h_d3d)
{
   (void)rsrc;
   (void)h_d3d;
}

/* 轮换之后改 BO 的销毁句柄（Rotate.cpp）。软件档的槽不是共享槽。 */
bool
panfrost_resource_set_rt_resource(struct panfrost_resource *rsrc,
                                  void *h_rt_resource)
{
   (void)rsrc;
   (void)h_rt_resource;
   return false;
}

void *
panfrost_resource_get_rt_resource(struct panfrost_resource *rsrc)
{
   (void)rsrc;
   return NULL;
}

/* 回收运行时资源句柄之前改按句柄表销毁（Resource.cpp）。回改了的块数。 */
unsigned
panfrost_wddm_forget_rt_resource(struct pipe_screen *pscreen, void *h_rt_resource)
{
   (void)pscreen;
   (void)h_rt_resource;
   return 0;
}

/* 可显示分配的标记（Resource.cpp）。软件屏不经内核提交。 */
void
panfrost_wddm_mark_displayable(struct pipe_resource *pres)
{
   (void)pres;
}

/* SetResourceMinLOD 的资源值（Resource.cpp）。 */
void
panfrost_resource_set_min_lod(struct pipe_resource *pres, float min_lod)
{
   (void)pres;
   (void)min_lod;
}

/* 阻塞读映射分段等待行的去处（Device.cpp）。调用点只在
 * D3D10UMD_HAVE_PANFROST 档里编，那一档链 panfrost，用不到本空实现；
 * 写在这里是让本文件列全前端引用的 panfrost 入口。 */
void
panfrost_set_map_wait_sink(void (*sink)(const char *line))
{
   (void)sink;
}

/* DONOTWAIT 映射报忙的说明（Resource.cpp）：返回 0、空串。 */
unsigned
panfrost_map_busy_describe(struct pipe_context *pctx, char *buf, unsigned size)
{
   (void)pctx;
   if (buf && size)
      buf[0] = '\0';
   return 0;
}

/* 共享资源的线性布局（Resource.cpp）：回 false，建资源失败。 */
bool
panfrost_wddm_shared_linear_layout(struct pipe_screen *pscreen,
                                   enum pipe_format format, unsigned width,
                                   unsigned height, unsigned last_level,
                                   unsigned array_size, uint32_t row_pitch_align,
                                   uint32_t *out_row_stride0, uint64_t *out_size)
{
   (void)pscreen; (void)format; (void)width; (void)height;
   (void)last_level; (void)array_size; (void)row_pitch_align;
   (void)out_row_stride0; (void)out_size;
   return false;
}

/* AFBC 主表面的布局量（Resource.cpp）：回"没有 panfrost 屏"，调用方按线性建。 */
enum panfrost_afbc_primary_status
panfrost_afbc_primary_layout(struct pipe_screen *screen,
                             enum pipe_format format,
                             unsigned width, unsigned height,
                             uint64_t modifier,
                             struct panfrost_afbc_primary_layout *out)
{
   (void)screen; (void)format; (void)width; (void)height; (void)modifier;
   (void)out;
   return PANFROST_AFBC_PRIMARY_REJECT_SCREEN;
}

/* 渲染所用的运行时上下文 HANDLE（DxgiFns.cpp、D3D9Mpo.cpp、D3D9Resource.cpp、
 * DeviceFuncsWddm.cpp）。 */
void *
panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx)
{
   (void)pctx;
   return NULL;
}

/* 复位状态的来源（D3D9State.cpp）。 */
const char *
panfrost_wddm_context_reset_source(struct pipe_context *pctx,
                                   const char **last_submit_failure)
{
   (void)pctx;
   if (last_submit_failure)
      *last_submit_failure = NULL;
   return NULL;
}

/* 平铺资源的入口（Tiled.cpp；声明在 pan_wddm_frontend.h）。平铺资源在建立时就被
 * TiledCreateTextureResource 的非 panfrost 分支拒绝，这里只为链接，与那条回退同一口径：
 * 页表更新与空闲等待回 -ENOSYS（更新时 *out_done 清 0），预留段长回 0，采样平面距离
 * 回 false、不写出参。 */
int
panfrost_wddm_tile_update_va(struct pipe_context *pctx,
                             struct pipe_resource *tiled_res,
                             struct pipe_resource *pool_res,
                             const struct panfrost_tile_va_op *ops,
                             uint32_t op_count, bool no_overwrite,
                             uint64_t *out_done)
{
   (void)pctx; (void)tiled_res; (void)pool_res; (void)ops; (void)op_count;
   (void)no_overwrite;
   if (out_done != NULL)
      *out_done = 0;
   return -ENOSYS;
}

int
panfrost_wddm_tile_wait_idle(struct pipe_context *pctx)
{
   (void)pctx;
   return -ENOSYS;
}

uint64_t
panfrost_wddm_tile_reservation_size(struct pipe_resource *tiled_res)
{
   (void)tiled_res;
   return 0;
}

bool
panfrost_resource_gpu_va_sample_stride(struct pipe_resource *prsc,
                                       unsigned level, uint64_t *out_stride_B)
{
   (void)prsc; (void)level; (void)out_stride_B;
   return false;
}

/* 共享表面跨进程同步（SharedSync.cpp；声明在 pan_wddm_sync.h）：回 -ENOSYS，
 * info 整块清零。 */
int
panfrost_wddm_context_sync(struct pipe_context *pctx,
                           enum panfrost_wddm_sync_op op, uint64_t timeout_ns,
                           struct panfrost_wddm_sync_info *info)
{
   (void)pctx; (void)op; (void)timeout_ns;
   if (info)
      memset(info, 0, sizeof(*info));
   return -ENOSYS;
}

/* 视频取数与绘制前后的状态保存还原（VideoFuncs.cpp、DxgiFns.cpp、D3D9 视频；
 * 声明在 pan_wddm_video.h）：指针回 NULL，int 回 -ENOSYS，出参清零。 */
struct pan_kmod_dev *
panfrost_wddm_video_kmod_dev(struct pipe_screen *screen)
{
   (void)screen;
   return NULL;
}

int
panfrost_wddm_video_resource_alloc(struct pipe_resource *pres,
                                   uint32_t *out_alloc_handle,
                                   uint64_t *out_alloc_size,
                                   uint64_t *out_plane_offset)
{
   (void)pres;
   if (out_alloc_handle)
      *out_alloc_handle = 0;
   if (out_alloc_size)
      *out_alloc_size = 0;
   if (out_plane_offset)
      *out_plane_offset = 0;
   return -ENOSYS;
}

int
panfrost_wddm_video_context_sync(struct pipe_context *pctx,
                                 uint32_t *out_group_handle,
                                 struct pan_wddm_fence **out_vm_fence)
{
   (void)pctx;
   if (out_group_handle)
      *out_group_handle = 0;
   if (out_vm_fence)
      *out_vm_fence = NULL;
   return -ENOSYS;
}

int
panfrost_wddm_video_state_save(struct pipe_context *pctx)
{
   (void)pctx;
   return -ENOSYS;
}

int
panfrost_wddm_video_state_restore(struct pipe_context *pctx)
{
   (void)pctx;
   return -ENOSYS;
}

/* ======================================================================== */
/* kmod 的入口                                                               */
/* ======================================================================== */

/* 分配日志 provider 的注册与注销（Adapter.cpp；声明在 pan_wddm_umdetw.h）。 */
void
pan_wddm_umdetw_register(void)
{
}

void
pan_wddm_umdetw_unregister(void)
{
}

/* 多平面叠加要问的显示适配器（MpoKernel.cpp）：回 -1，枚举失败。 */
int
pan_wddm_kmod_find_display_adapter(uint64_t *luid, unsigned *num_sources)
{
   (void)luid;
   (void)num_sources;
   return -1;
}

/* 呈现时长查询（DxgiFns.cpp、D3D9Mpo.cpp）：回 -1，发不出去，出参清零。 */
int
pan_wddm_present_duration_query(struct pan_kmod_dev *dev,
                                uint32_t vidpn_source_id,
                                uint32_t desired_present_duration,
                                uint32_t *out_closest_smaller,
                                uint32_t *out_closest_larger,
                                uint32_t *out_reason, uint32_t *out_status,
                                uint32_t *out_nt)
{
   (void)dev;
   (void)vidpn_source_id;
   (void)desired_present_duration;
   if (out_closest_smaller)
      *out_closest_smaller = 0;
   if (out_closest_larger)
      *out_closest_larger = 0;
   if (out_reason)
      *out_reason = 0;
   if (out_status)
      *out_status = 0;
   if (out_nt)
      *out_nt = 0;
   return -1;
}

/* 驻留集修剪（DxgiFns.cpp、D3D9Resource.cpp）：出参清零。 */
void
pan_wddm_kmod_resid_trim(struct pan_kmod_dev *dev, uint32_t flags,
                         uint64_t num_bytes_to_trim, uint32_t *out_evicted,
                         uint64_t *out_evicted_bytes, uint32_t *out_failed)
{
   (void)dev;
   (void)flags;
   (void)num_bytes_to_trim;
   if (out_evicted)
      *out_evicted = 0;
   if (out_evicted_bytes)
      *out_evicted_bytes = 0;
   if (out_failed)
      *out_failed = 0;
}

/* 打开共享资源时的私有数据核对（Resource.cpp）：回 false，打开拒绝。 */
bool
pan_wddm_kmod_shared_priv_check_d3d_open(const RKG_SURF_PRIV *surf,
                                         uint32_t surf_size)
{
   (void)surf;
   (void)surf_size;
   return false;
}

/* 硬件队列呈现的两个入口（DxgiFns.cpp）：回 false，没有队列、不调 present。 */
bool
pan_wddm_xport_d3dddi_group_hw_queue(void *h_rt_context, uint64_t *out_hwqueue)
{
   (void)h_rt_context;
   (void)out_hwqueue;
   return false;
}

bool
pan_wddm_xport_d3dddi_group_hw_queue_present(
   void *h_rt_context,
   int32_t (*present)(void *arg, uint64_t hhwqueue, uint64_t progress),
   void *arg)
{
   (void)h_rt_context;
   (void)present;
   (void)arg;
   return false;
}
