/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-SUB

/*
 * 视频提交之前的分页同步（分页 → 视频）。
 *
 * 映射（MapGpuVirtualAddress）与驻留（MakeResident）都可能只把操作排进分页队列，
 * 回一个分页栅栏值（PagingFenceValue）分页队列的监视栅栏到这个值之前，页表项还
 * 没有写好。使用这些分配的作业必须在这个值到点之后才开始；WDK 的建议是在提交之前
 * 于执行作业的上下文上 GPU 等这个值
 * [参考: windows-driver-docs-pr/display/device-paging-queues.md]。
 * 3D 提交在 3D 上下文上等进程 VM 的分页点（pan_wddm_kmod_vm_paging_point）本头给
 * 视频提交的同一件事。
 *
 * 做法：一张进程级的"待等分页点"表，每条是（kmod 设备、分页栅栏、点）。同一设备、
 * 同一分页栅栏只留一条，点取较大值（同一分页队列的栅栏单调递增，等到较大的点即
 * 等到较小的点）不同的分页栅栏各占一条。记点的来源有三个：
 *   · kmod 视频映射（pan_wddm_kmod_video_map）映射回的分页栅栏值，栅栏是映射所
 *     用的命令缓冲分页队列；受管导入分配再驻留回的点，栅栏是进程 VM 的分页队列。
 *     溢出槽也记不下时映射失败。映射所用的命令缓冲分页队列没有登记（分页队列表
 *     满）时读不到它的已完成值，映射在返回之前 CPU 等这两个点，上限
 *     PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS；
 *   · kmod 建视频命令缓冲（pan_wddm_kmod_video_cmdbuf_create）命令缓冲自身映射
 *     回的分页栅栏值，栅栏是它自己的分页队列，在登记这个分页队列的同一段锁里
 *     记下。分页队列表满、没有登记时，建命令缓冲在返回之前 CPU 等这个点，上限
 *     同上，超时或失败时建命令缓冲失败；
 *   · 持有进程 VM 的一方（gallium 的 panfrost 驱动）VM 的分页点，经
 *     pan_wddm_kmod_video_note_paging 记入。kmod 设备不知道自己的 VM，所以由持有
 *     VM 的一方交进来。
 * kmod 的视频提交入口（pan_wddm_kmod_video_submit）在提交之前取本设备的全部记录：
 * 已完成的删掉，其余在本次提交的视频上下文上 GPU 等齐（每次至多 32 个对象，多出
 * 分几次排）GPU 等待排不上时 CPU 等，上限 PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS。
 * 分页点没有确认完成（CPU 等待超时或失败）时不提交，回负值，由调用方按提交失败
 * 上报；无从确认（见下文）或等待中发现设备丢失时回 -ENODEV，由调用方按设备丢失
 * 上报（pan_wddm_kmod_video_paging_status）页表项没有写好时作业访问
 * 这些地址会出页错误。记录在读到已完成时删除，不在等过一次之后删除：同一设备的
 * 另一个视频上下文（另一个视频节点）提交时同样要等它；本次不提交时没有确认完成
 * 记录留在表里，下一次提交再等。
 *
 * 任何一个交进来的分页点，在确认完成之前，本设备的视频提交都不发出；记点的一方
 * 不阻塞等待：
 *   · 表满时先删掉已完成的记录再记；仍然记不下（同时有 32 个不同的分页栅栏没有
 *     完成）时，把这个点作为"溢出点"（栅栏句柄、已完成值映射、点）挂在本设备登记
 *     分页队列项上：每一项有一个溢出槽，同一栅栏只留较大的点，槽里的点已完成
 *     时可以换成别的栅栏。提交之前溢出点与表里的记录同样处理：读到已完成就清掉，
 *     其余 GPU 等。本设备在表里有分页队列项才收点，所以至少有一个溢出槽。
 *   · 无从确认完成的点（栅栏句柄为 0、没有已完成值的映射，或本设备的溢出槽都
 *     被别的未完成栅栏占着）按设备丢失处理：本设备的分页队列项记"设备丢失"，此后
 *     本设备的视频提交回 -ENODEV，调用方按设备移除上报，应用重建设备。新登记的
 *     分页队列项带上本设备已有的这一记号；本设备最后一个分页队列拆除时记号随之
 *     清除（此时本设备没有视频命令缓冲，也就没有视频提交）。
 *   · 进程 VM 拆除时（pan_wddm_kmod_video_forget_paging_fence）删掉它的分页栅栏的
 *     记录与溢出点：拆除之后那个已完成值映射不再可读。
 *
 * 本头只依赖 pan_wddm_fence.h 与标准头，不包含主仓库的契约头：gallium 的 panfrost
 * 驱动没有契约头的包含目录，也要包含本头。纯判定写成静态内联，供电脑上的逐值单测
 * （pan_wddm_kmod_video_test.c）表的函数不加锁，由调用方串行化。
 */

#pragma once

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include "pan_wddm_fence.h"   /* struct pan_wddm_fence */

#ifdef __cplusplus
extern "C" {
#endif

struct pan_kmod_dev;   /* 只当不透明句柄 */

/* 表的容量，也是一次 GPU 等待至多带的对象数（D3DDDI_MAX_OBJECT_WAITED_ON）。记录
 * 分页栅栏只有两类：每个进程 VM 一个，每个视频命令缓冲一个。表记不下的点挂在
 * 分页队列项的溢出槽上（见文件头），提交之前与表里的记录合在一起、按 32 个一批
 * 等待。 */
#define PAN_WDDM_VIDEO_PAGING_MAX 32u

/* GPU 等待排不上时 CPU 等的上限（毫秒）。超时不提交，按提交失败上报：分页操作通常
 * 在几毫秒内完成，无限等会让一次分页队列的故障卡住解码线程。 */
#define PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS 250u

struct pan_wddm_kmod_video_paging_rec {
   const void        *dev;      /* kmod 设备（只作键） */
   uint32_t           handle;   /* 分页队列的同步对象句柄 */
   volatile uint64_t *cpu_va;   /* 同一栅栏的已完成值的 CPU 只读映射 */
   uint64_t           point;    /* 待等的点 */
};

/* 清零的表是空表。 */
struct pan_wddm_kmod_video_paging_set {
   struct pan_wddm_kmod_video_paging_rec recs[PAN_WDDM_VIDEO_PAGING_MAX];
   uint32_t count;
};

enum pan_wddm_kmod_video_paging_note_result {
   PAN_WDDM_VIDEO_PAGING_NOTED = 0,   /* 已记（新的一条，或并进同一栅栏的那一条）点 0 不记也回它 */
   PAN_WDDM_VIDEO_PAGING_INVALID,     /* 栅栏句柄为 0 或没有已完成值的映射，不记 */
   PAN_WDDM_VIDEO_PAGING_FULL,        /* 表满，不记 */
};

/* ---- 纯判定（静态内联，单测直接传入值） ---- */

/* 一条记录在提交之前怎么处理。判定次序：取点失败（记录的栅栏不可用）→ 不等，计
 * 一次失败；没有待等的点（点 0）→ 不等；点已完成（已完成值不小于点，含设备丢失时
 * 饱和值 UINT64_MAX，提交自身会以设备丢失失败）→ 不等；其余 → GPU 等。 */
enum pan_wddm_kmod_video_paging_action {
   PAN_WDDM_VIDEO_PAGING_SKIP = 0,      /* 不等，记录可以删除 */
   /* 取点失败：不等、计一次失败，记录删除（它永远读不到已完成值）本设备按
    * 设备丢失处理，本次与此后的提交都回 -ENODEV（见文件头）。 */
   PAN_WDDM_VIDEO_PAGING_SKIP_FAILED,
   PAN_WDDM_VIDEO_PAGING_GPU_WAIT,      /* 在视频上下文上 GPU 等到点 */
};

static inline enum pan_wddm_kmod_video_paging_action
pan_wddm_kmod_video_paging_action(bool point_ok, uint64_t point,
                                  uint64_t completed)
{
   if (!point_ok)
      return PAN_WDDM_VIDEO_PAGING_SKIP_FAILED;
   if (point == 0u)
      return PAN_WDDM_VIDEO_PAGING_SKIP;
   if (completed >= point)
      return PAN_WDDM_VIDEO_PAGING_SKIP;
   return PAN_WDDM_VIDEO_PAGING_GPU_WAIT;
}

/* GPU 等待的结果怎么接。gpu_ret 是 pan_wddm_fence_wait_from_gpu 的返回值：0 已排上；
 * -ENODEV 设备丢失，不再等、不提交；其余（排队失败）退回 CPU 等。 */
enum pan_wddm_kmod_video_paging_next {
   PAN_WDDM_VIDEO_PAGING_GPU_QUEUED = 0,
   PAN_WDDM_VIDEO_PAGING_DEVICE_LOST,
   PAN_WDDM_VIDEO_PAGING_CPU_WAIT,
};

static inline enum pan_wddm_kmod_video_paging_next
pan_wddm_kmod_video_paging_after_gpu_wait(int gpu_ret)
{
   if (gpu_ret == 0)
      return PAN_WDDM_VIDEO_PAGING_GPU_QUEUED;
   if (gpu_ret == -ENODEV)
      return PAN_WDDM_VIDEO_PAGING_DEVICE_LOST;
   return PAN_WDDM_VIDEO_PAGING_CPU_WAIT;
}

/* 提交之前分页同步的结论：回 0 时可以提交；回负值时不提交，提交入口把它原样回给
 * 调用方。调用方已有的处理把 -ENODEV 当作设备丢失，其余负值当作提交失败。
 *   lost：本设备记着"设备丢失"（有无从确认完成的点，见文件头）
 *   unusable：本次取点失败的记录数（PAN_WDDM_VIDEO_PAGING_SKIP_FAILED）
 *   gpu_ret：GPU 等待的返回值，没有发 GPU 等待时为 0；
 *   cpu_ret：退回 CPU 等时它的返回值，没有退回时为 0。
 * 判定次序：本设备记着设备丢失、有取点失败的记录，或任一等待回 -ENODEV → -ENODEV
 * （设备丢失：无从判断分页操作是否完成，提交不发出，应用要重建设备）GPU 等待没有
 * 排上而 CPU 等待没有成功 → CPU 等待的返回值（超时为 -ETIMEDOUT，非负的意外值折成
 * -EIO；记录留在表里，下一次提交再等）其余 → 0。GPU 等待没有排上而 CPU 等到了
 * 点，分页操作已经完成，可以提交。 */
static inline int
pan_wddm_kmod_video_paging_status(bool lost, uint32_t unusable, int gpu_ret,
                                  int cpu_ret)
{
   if (lost || unusable != 0u || gpu_ret == -ENODEV || cpu_ret == -ENODEV)
      return -ENODEV;
   if (gpu_ret != 0 && cpu_ret != 0)
      return cpu_ret < 0 ? cpu_ret : -EIO;
   return 0;
}

/* 把一个溢出点放进一个溢出槽的判定（见文件头）。slot 是槽里现有的点（point 为 0
 * 表示空槽），slot_completed 是槽里那个栅栏当前的已完成值，handle 是要放的点的
 * 栅栏句柄。判定次序：同一栅栏 → 并入（取较大的点）空槽 → 占用；槽里的点已完成
 * → 换掉；其余 → 放不下。 */
enum pan_wddm_kmod_video_paging_slot_fit {
   PAN_WDDM_VIDEO_PAGING_SLOT_BUSY = 0,   /* 被别的未完成栅栏占着 */
   PAN_WDDM_VIDEO_PAGING_SLOT_MERGE,      /* 同一栅栏，并入 */
   PAN_WDDM_VIDEO_PAGING_SLOT_TAKE,       /* 空槽或槽里的点已完成，占用 */
};

static inline enum pan_wddm_kmod_video_paging_slot_fit
pan_wddm_kmod_video_paging_slot_fit(const struct pan_wddm_kmod_video_paging_rec *slot,
                                    uint64_t slot_completed, uint32_t handle)
{
   if (slot->point != 0u && slot->handle == handle)
      return PAN_WDDM_VIDEO_PAGING_SLOT_MERGE;
   if (slot->point == 0u || slot_completed >= slot->point)
      return PAN_WDDM_VIDEO_PAGING_SLOT_TAKE;
   return PAN_WDDM_VIDEO_PAGING_SLOT_BUSY;
}

/* 找（设备、栅栏句柄）的一条；没有回 -1。 */
static inline int
pan_wddm_kmod_video_paging_find(const struct pan_wddm_kmod_video_paging_set *s,
                                const void *dev, uint32_t handle)
{
   for (uint32_t i = 0; i < s->count; i++) {
      if (s->recs[i].dev == dev && s->recs[i].handle == handle)
         return (int)i;
   }
   return -1;
}

/* 记一个点。点 0 表示没有要等的，不记。同一设备、同一栅栏已有一条时取两点中较大的
 * 一个；否则新加一条，表满回 FULL。栅栏句柄为 0 或 cpu_va 为空时回 INVALID：没有
 * 已完成值就无从判断何时删除这一条。 */
static inline enum pan_wddm_kmod_video_paging_note_result
pan_wddm_kmod_video_paging_note(struct pan_wddm_kmod_video_paging_set *s,
                                const void *dev, uint32_t handle,
                                volatile uint64_t *cpu_va, uint64_t point)
{
   int i;

   if (handle == 0u || cpu_va == NULL)
      return PAN_WDDM_VIDEO_PAGING_INVALID;
   if (point == 0u)
      return PAN_WDDM_VIDEO_PAGING_NOTED;

   i = pan_wddm_kmod_video_paging_find(s, dev, handle);
   if (i >= 0) {
      if (point > s->recs[i].point)
         s->recs[i].point = point;
      return PAN_WDDM_VIDEO_PAGING_NOTED;
   }
   if (s->count == PAN_WDDM_VIDEO_PAGING_MAX)
      return PAN_WDDM_VIDEO_PAGING_FULL;
   s->recs[s->count].dev = dev;
   s->recs[s->count].handle = handle;
   s->recs[s->count].cpu_va = cpu_va;
   s->recs[s->count].point = point;
   s->count++;
   return PAN_WDDM_VIDEO_PAGING_NOTED;
}

/* 删第 i 条（末条移进来补位）。 */
static inline void
pan_wddm_kmod_video_paging_drop(struct pan_wddm_kmod_video_paging_set *s,
                                uint32_t i)
{
   if (i < s->count)
      s->recs[i] = s->recs[--s->count];
}

/* 删一台设备的记录：handle 非 0 时只删这个栅栏的一条，为 0 时删这台设备的全部。
 * 分页队列拆掉之前调用：拆掉之后它的已完成值映射不再可读。 */
static inline void
pan_wddm_kmod_video_paging_forget(struct pan_wddm_kmod_video_paging_set *s,
                                  const void *dev, uint32_t handle)
{
   uint32_t i = 0;

   while (i < s->count) {
      if (s->recs[i].dev == dev && (handle == 0u || s->recs[i].handle == handle))
         pan_wddm_kmod_video_paging_drop(s, i);
      else
         i++;
   }
}

/* ---- 入口（实现见 pan_wddm_kmod_video.c） ---- */

/* 把一个分页点交给本设备的视频提交：此后本设备的每一次视频提交，在这个点完成之前
 * 都先在视频上下文上 GPU 等它。持有进程 VM 的一方在视频提交之前调用，传
 * pan_wddm_kmod_vm_paging_point 取到的栅栏与点。dev、fence 为空或点为 0 时什么都
 * 不做；本设备还没有视频命令缓冲（没有视频上下文，也就没有视频提交）时不记。不
 * 等待、不阻塞（只取一把短锁），可以在调用方的提交锁里调用。表满时记为溢出点；
 * 栅栏无效或溢出槽都被占着时本设备按设备丢失处理（见文件头）。表满与按设备丢失
 * 处理各写一行原因。 */
void
pan_wddm_kmod_video_note_paging(struct pan_kmod_dev *dev,
                                const struct pan_wddm_fence *fence,
                                uint64_t point);

/* 进程 VM 拆除之前调用：删掉本设备待等表里这个分页栅栏的记录与溢出点。拆除之后
 * 它的已完成值映射不再可读，留着的记录会在提交或删已完成记录时被读到。dev 为空
 * 或 handle 为 0 时什么都不做。 */
void
pan_wddm_kmod_video_forget_paging_fence(struct pan_kmod_dev *dev,
                                        uint32_t handle);

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM */
