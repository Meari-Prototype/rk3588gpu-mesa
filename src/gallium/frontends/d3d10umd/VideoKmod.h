/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoKmod.h --
 *    D3D11 视频（Video*.cpp）与 D3D9 视频（D3D9Video*.cpp）调 kmod 与 panfrost 视频
 *    入口用的等大小镜像与全部原型。kmod 的头（pan_wddm_kmod_video.h、
 *    pan_wddm_fence.h、pan_wddm_kmod_video_core.h）要 WDK 的 D3DKMT 类型或主仓库的
 *    契约头，panfrost 的 pan_wddm_video.h 要 gallium 的驱动头，前端的 C++ 文件不
 *    包含它们，改用这里字段序与宽度逐字对应的镜像；kmod 与 panfrost 的 .c 按自己的
 *    定义读写同一块内存（x64 与 arm64 同为 LLP64，x86 的指针 4 字节另有
 *    static_assert 锁大小）。
 *
 *    原型只在本头写一份：前端各文件只包含本头，不就近另写声明。kmod 的栅栏在
 *    这里一律按镜像 vd_fence 声明（3D 上下文的 VM 栅栏与视频栅栏是同一种
 *    pan_wddm_fence），调用方传本层的 vd_fence，不做指针转换；C 链接的符号名不含
 *    参数类型，镜像与 kmod 的定义逐字段相同，调用约定一致。签名以 kmod 与 panfrost
 *    的头为准：pan_wddm_kmod_video.h、pan_wddm_fence.h、pan_wddm_kmod_video_core.h
 *    与 gallium/drivers/panfrost/pan_wddm_video.h。
 *
 *    每个视频节点（节点 1 VDPU381：H.264、HEVC、VP9；节点 2 VDPU981：AV1）在一台
 *    设备上各有一份上下文、一块命令缓冲与一条监视栅栏；公共层（VideoCore.h 的
 *    VideoNodeCtx）按 vd_node_ctx 的布局持有它，建与拆在 kmod 的 C 层
 *    （pan_wddm_kmod_video_core.c），本头只放镜像与原型。
 *
 *    本头不依赖 WDK 与 gallium 的头，C++ 文件包含。主仓库的契约头
 *    （rk3588gpu_wddm.h）是纯 C 的结构与常量，写表类型 RKG_VID_SUB_PRIV 在下面的
 *    原型里要用到，所以本头包含它；目录由构建选项 rk3588gpu-driver-dir 给。
 * 文档：VID-D11V-CORE
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "rk3588gpu_wddm.h"   /* RKG_VID_SUB_PRIV：写表提交的入参类型 */

struct pan_kmod_dev;                    /* 只当不透明句柄 */
struct pipe_screen;
struct pipe_context;
struct pipe_resource;

struct vd_cmdbuf
{                                        /* == pan_wddm_kmod_video_cmdbuf */
   uint32_t paging_queue;
   uint32_t sync_object;
   uint32_t allocation;
   uint32_t size;                        /* 字节数，提交时作 CommandLength */
   uint64_t gpu_va;
   void    *cpu;
};

struct vd_fence
{                                        /* == pan_wddm_fence */
   uint32_t           handle;
   volatile uint64_t *cpu_va;
   uint64_t           gpu_va;
   uint64_t          *queued_max;   /* 已排队信号值的记账，归 kmod 的栅栏原语 */
};

struct vd_map_result
{                                        /* == pan_wddm_kmod_video_map_result */
   uint64_t gpu_va;
};

struct vd_v121_counts
{                                        /* == pan_wddm_kmod_video_v121_counts */
   uint32_t ok;
   uint32_t start;
   uint32_t fail;
   uint32_t timeout;
   uint32_t fault;
   uint32_t reject;
   uint32_t last;
};

static_assert(sizeof(struct vd_v121_counts) == 28 &&
                 offsetof(struct vd_v121_counts, last) == 24,
              "vd_v121_counts mirrors pan_wddm_kmod_video_v121_counts");

/* 一块光栅表面在分配里的位置（== panfrost_wddm_raster，gallium 的
 * pan_wddm_video.h）：分配句柄、分配大小、第 0 层第 0 级的偏移、行距、层距、
 * 是否线性、这一次是否转过。 */
struct vd_raster
{                                        /* == panfrost_wddm_raster */
   uint32_t alloc_handle;
   uint64_t alloc_size;
   uint64_t offset;
   uint64_t layer_stride;
   uint32_t row_stride;
   bool     linear;
   bool     converted;
};

static_assert(offsetof(struct vd_raster, alloc_size) == 8 &&
                 offsetof(struct vd_raster, offset) == 16 &&
                 offsetof(struct vd_raster, layer_stride) == 24 &&
                 offsetof(struct vd_raster, row_stride) == 32 &&
                 offsetof(struct vd_raster, linear) == 36 &&
                 offsetof(struct vd_raster, converted) == 37,
              "vd_raster field offsets mirror panfrost_wddm_raster");
static_assert(sizeof(struct vd_raster) == 40,
              "vd_raster mirrors panfrost_wddm_raster");

static_assert(sizeof(struct vd_cmdbuf) == 32, "vd_cmdbuf mirrors pan_wddm_kmod_video_cmdbuf");
static_assert(offsetof(struct vd_cmdbuf, size) == 12 &&
                 offsetof(struct vd_cmdbuf, gpu_va) == 16,
              "vd_cmdbuf field offsets mirror pan_wddm_kmod_video_cmdbuf");
/* vd_fence 是一个 32 位句柄与三个 64 位值（其中两个是指针）：64 位指针时
 * 32 字节，32 位指针时 24 字节（u64 按 8 对齐，句柄后补 4 字节）。两端同一份
 * 类型，布局仍逐字段相同。 */
static_assert(sizeof(struct vd_fence) == (sizeof(void *) == 8 ? 32u : 24u),
              "vd_fence mirrors pan_wddm_fence");
static_assert(sizeof(struct vd_map_result) == 8, "vd_map_result mirrors pan_wddm_kmod_video_map_result");

/* ---- kmod 视频一层的两个结构（pan_wddm_kmod_video_core.h） ---- */

/* 视频节点的上下文，字段序与宽度同 kmod C 层的 pan_wddm_kmod_video_core_ctx：
 * 公共层的 VideoNodeCtx 按同一布局定义（VideoCore.h 有锁住它与本结构相同的
 * static_assert），C 层按自己的定义读写同一块内存。 */
struct vd_node_ctx
{                                        /* == pan_wddm_kmod_video_core_ctx */
   struct pan_kmod_dev *dev;
   uint64_t             hcontext;
   struct vd_cmdbuf     cmdbuf;
   struct vd_fence      fence;
   uint64_t             fence_value;
};

/* 日志与设备丢失的回调表，字段序与宽度同 pan_wddm_kmod_video_core_log。line、
 * slot 与 verbose 用 ctx，lost 用 lost_ctx（公共层把 VideoCoreLostSink 的指针放在
 * 这里）；lost 为 NULL 表示这一次调用没有上报口。verbose 是详细行（CPU 等栅栏进入
 * 阻塞之前的一行），排在最后。 */
struct vd_core_log
{                                        /* == pan_wddm_kmod_video_core_log */
   void (*line)(void *ctx, const char *text);
   int  (*slot)(void *ctx, unsigned *counter);
   void (*lost)(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason);
   void *ctx;
   void *lost_ctx;
   void (*verbose)(void *ctx, const char *text);
};

/* 一帧写表提交的结果，取值与顺序同 pan_wddm_kmod_video_core_outcome。 */
enum vd_core_outcome {
   VD_CORE_OK,
   VD_CORE_FAILED,
   VD_CORE_DEVICE_LOST,
};

/* 64 位指针时 dev(8) + hcontext(8) + cmdbuf(32) + fence(32) + fence_value(8) = 88
 * 字节，32 位指针时 fence 是 24 字节（末尾补齐到 8 字节）、共 80 字节；两种架构上
 * 四个字段的偏移相同（hcontext 与 cmdbuf 都在 8 字节边界上，fence 紧随命令缓冲，
 * fence_value 紧随栅栏）。 */
static_assert(sizeof(struct vd_node_ctx) == (sizeof(void *) == 8 ? 88u : 80u),
              "vd_node_ctx mirrors pan_wddm_kmod_video_core_ctx");
static_assert(offsetof(struct vd_node_ctx, hcontext) == 8 &&
                 offsetof(struct vd_node_ctx, cmdbuf) == 16,
              "vd_node_ctx offsets mirror pan_wddm_kmod_video_core_ctx");
static_assert(offsetof(struct vd_node_ctx, fence) ==
                 offsetof(struct vd_node_ctx, cmdbuf) + sizeof(struct vd_cmdbuf) &&
                 offsetof(struct vd_node_ctx, fence_value) ==
                    offsetof(struct vd_node_ctx, fence) + sizeof(struct vd_fence),
              "vd_node_ctx fence and fence_value follow each other");
static_assert(sizeof(struct vd_core_log) == 6 * sizeof(void *),
              "vd_core_log mirrors pan_wddm_kmod_video_core_log");
static_assert(offsetof(struct vd_core_log, ctx) == 3 * sizeof(void *) &&
                 offsetof(struct vd_core_log, lost_ctx) == 4 * sizeof(void *),
              "vd_core_log objects follow the three callbacks");
static_assert(offsetof(struct vd_core_log, verbose) == 5 * sizeof(void *),
              "vd_core_log verbose follows the two objects");

extern "C" {

/* ---- kmod：视频上下文、命令缓冲、监视栅栏（pan_wddm_kmod_video.h） ---- */

int  pan_wddm_kmod_video_create_context_node(struct pan_kmod_dev *dev,
                                             uint32_t node_ordinal, uint32_t unit,
                                             uint64_t *out_hcontext);
void pan_wddm_kmod_video_destroy_context(struct pan_kmod_dev *dev, uint64_t hcontext);

int  pan_wddm_kmod_video_cmdbuf_create(struct pan_kmod_dev *dev,
                                       struct vd_cmdbuf *out);
void pan_wddm_kmod_video_cmdbuf_destroy(struct pan_kmod_dev *dev,
                                        struct vd_cmdbuf *cmdbuf);

int  pan_wddm_kmod_video_fence_create(struct pan_kmod_dev *dev, struct vd_fence *out);
void pan_wddm_kmod_video_fence_destroy(struct pan_kmod_dev *dev,
                                       const struct vd_fence *fence);

/* ---- kmod：32 位映射、提交与 CPU 等栅栏（pan_wddm_kmod_video.h） ---- */

/* kmod 不调 MakeResident：只映射已由 3D 一侧驻留的分配（panfrost 的 BO）。 */
int  pan_wddm_kmod_video_map(struct pan_kmod_dev *dev, uint32_t allocation_handle,
                             uint64_t size_in_bytes, uint32_t paging_queue,
                             uint32_t sync_object, struct vd_map_result *out);
void pan_wddm_kmod_video_unmap(struct pan_kmod_dev *dev, uint64_t gpu_va,
                               uint64_t size_in_bytes, uint32_t paging_queue);

int  pan_wddm_kmod_video_submit(struct pan_kmod_dev *dev, uint64_t hcontext,
                                uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                                const void *sub_priv, uint32_t sub_priv_size,
                                const struct vd_fence *fence,
                                uint64_t current_fence_value,
                                uint64_t *out_fence_value, int32_t *out_nt);

/* CPU 等栅栏到 point。成功返回 0；超时回 -ETIMEDOUT；设备移除回 -ENODEV。 */
int  pan_wddm_kmod_video_wait_fence(struct pan_kmod_dev *dev,
                                    const struct vd_fence *fence,
                                    uint64_t point, uint64_t abs_timeout_ns);

/* 读一次 0xE08 VIDEO_STATE 的 VDPU121 作业计数快照。0 成功，负值不可用。 */
int  pan_wddm_kmod_video_v121_counts_read(struct pan_kmod_dev *dev,
                                          struct vd_v121_counts *out);

/* ---- kmod 视频一层（pan_wddm_kmod_video_core.h）：五组入口 ----
 * 由上面这些单步入口组成的一层：建拆节点上下文、32 位映射、两个节点之间的接力、
 * 写表提交与 CPU 等栅栏。实现在 libpankmod_lib 的 C 文件里，只认单步入口与契约
 * 头；日志与设备丢失经 vd_core_log 的回调，本层不写日志。写表提交的 table_bytes
 * 是写表的字节数（解码单元 3088、编码单元 16408），C 定义按它核对表长：C 链接
 * 没有参数类型核对，本镜像与 kmod 的头错一参，调用帧就从那一参起整体错位——
 * 一致性由 pan_wddm_kmod_video_core_mirror_test 锁住。 */

int  pan_wddm_kmod_video_core_ctx_create(struct pan_kmod_dev *dev,
                                         uint32_t node_ordinal, uint32_t unit,
                                         struct vd_node_ctx *ctx,
                                         const struct vd_core_log *log);
void pan_wddm_kmod_video_core_ctx_destroy(struct vd_node_ctx *ctx);

int  pan_wddm_kmod_video_core_map32(struct pan_kmod_dev *dev,
                                    const struct vd_cmdbuf *cmdbuf,
                                    uint32_t alloc_handle, uint64_t size_in_bytes,
                                    uint64_t *out_va);

enum vd_core_outcome
pan_wddm_kmod_video_core_submit(struct pan_kmod_dev *dev, uint64_t hcontext,
                                uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                                const RKG_VID_SUB_PRIV *table,
                                uint32_t table_bytes,
                                const struct vd_fence *fence,
                                uint64_t *last_submitted, uint32_t *log_mask,
                                uint32_t log_bit, uint32_t frame, uint32_t slot,
                                const char *tag, uint64_t *out_fence,
                                const struct vd_core_log *log);

uint64_t
pan_wddm_kmod_video_core_chain_fence(struct pan_kmod_dev *dev, uint64_t hcontext,
                                     const struct vd_fence *wait_fence,
                                     uint64_t wait_value,
                                     const struct vd_fence *signal_fence,
                                     uint64_t *last_submitted, uint32_t *log_mask,
                                     uint32_t log_bit, uint32_t frame,
                                     const char *tag, int *out_lost,
                                     const struct vd_core_log *log);

int  pan_wddm_kmod_video_core_cpu_wait(struct pan_kmod_dev *dev,
                                       const struct vd_fence *fence, uint64_t point,
                                       const struct vd_core_log *log,
                                       const char *where);

/* ---- kmod：栅栏的读、GPU 等与 GPU 信号（pan_wddm_fence.h） ---- */

uint64_t pan_wddm_fence_read(const struct vd_fence *fence);
int  pan_wddm_fence_wait_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                                  uint32_t count, const struct vd_fence *fences,
                                  const uint64_t *values);
int  pan_wddm_fence_signal_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                                    const struct vd_fence *fence, uint64_t value);

/* ---- panfrost 的视频取数口（gallium/drivers/panfrost/pan_wddm_video.h） ----
 * 前端经 /alternatename 弱链接：panfrost 构建落到 pan_wddm_video.c 的实现，纯软件
 * 构建落到 VideoFuncs.cpp 的空实现（返回 NULL / -ENOSYS）。 */

/* 由屏取 kmod 设备（作 kmod 视频入口第一参）。非 CSF / 未建返回 NULL。 */
struct pan_kmod_dev *
panfrost_wddm_video_kmod_dev(struct pipe_screen *screen);

/* 由平面别名取 KMT 分配句柄、分配大小与平面在分配内的偏移。0 成功；别名没有
 * 后备 BO 回 -EINVAL，三个出参清零。 */
int
panfrost_wddm_video_resource_alloc(struct pipe_resource *pres,
                                   uint32_t *out_alloc_handle,
                                   uint64_t *out_alloc_size,
                                   uint64_t *out_plane_offset);

/* 一块光栅表面在分配里的位置（第 2b 项）。make_linear 为真且 panfrost 控制着
 * 布局时把它转成线性；不是线性、不能转或没有后备 BO 时回 -EINVAL。 */
int
panfrost_wddm_video_resource_raster(struct pipe_context *pctx,
                                    struct pipe_resource *pres,
                                    bool make_linear,
                                    struct vd_raster *out);

/* 视频处理硬件写过这一级之后置有效位、清校验和有效位（第 2c 项）。 */
void
panfrost_wddm_video_resource_written(struct pipe_resource *pres, unsigned level);

/* 取本 pipe 上下文的 3D 上下文 kmod 组句柄与 VM 栅栏（指向上下文内活跃对象，
 * 用完即弃）。0 成功；非 CSF / 组未建回 -ENOSYS，出参清零。 */
int
panfrost_wddm_video_context_sync(struct pipe_context *pctx,
                                 uint32_t *out_group_handle,
                                 struct vd_fence **out_vm_fence);

/* 视频处理与 10 位转换绘制前后的 pipe 状态保存与还原。0 成功；-ENOSYS 表示这条
 * 路不可用，调用方不绘制。 */
int
panfrost_wddm_video_state_save(struct pipe_context *pctx);

int
panfrost_wddm_video_state_restore(struct pipe_context *pctx);

} /* extern "C" */
