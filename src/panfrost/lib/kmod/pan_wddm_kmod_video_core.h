/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-CORE

/*
 * kmod 的视频一层：由 pan_wddm_kmod_video.h 的单步入口组成的一层。内容是五组：
 *   · 视频节点上下文的建与拆：在指定节点上建上下文、命令缓冲与监视栅栏，失败
 *     按已建的部分逆序回退；
 *   · 分配的 32 位映射：映射到一个 32 位视频地址，映射结果为 0 也按失败；
 *   · 两个视频节点之间的栅栏接力：GPU 等前一个节点的栅栏，再在同一上下文上把
 *     后一个节点的栅栏信号到接在已提交最高值之后的值；
 *   · 写表提交：栅栏饱和判丢失、本帧的栅栏值接在已提交作业的最高值之后、提交
 *     失败的 NT 码分类；
 *   · CPU 等栅栏：不设上限的分段等待（段满写"还在等"一行、接着等），按调用点
 *     限频的拒绝与等待失败两类日志。
 *
 * 为什么单独成一层（不并进 pan_wddm_kmod_video.c）那一个文件是"经传输表的单步
 * 入口"，一次只做一次内核调用；本层是"几步合成一步、失败怎样回退、写哪一行日志"。
 * 分开之后各自的单测边界清楚：单步入口的单测传入判定与结构，本层的单测换掉单步
 * 入口、走每一条失败路径。
 *
 * 日志与设备丢失都经调用方给的回调（见下 struct pan_wddm_kmod_video_core_log）
 * 本层不认 D3D 的日志模块，也不认 D3D 设备。格式串与次序按 D3D 前端抽出之前逐字
 * 搬来，一个字都不改。作业槽环的记账不在这里（JobSlotRing 是前端公共层的 C++
 * 类型）本层回出本帧的栅栏值，由调用方记账。
 *
 * 只包含 kmod 的头（pan_wddm_kmod_video.h、pan_wddm_fence.h）、主仓库契约头
 * （rk3588gpu_wddm.h，经前者取到）与 util 的原子操作，不包含 gallium 与 D3D 前端
 * 头。前端的 C++ 文件直接包含本头（经 VideoKmod.h）调本层，与 C 定义共用一份声明，
 * C 链接来自下面的 extern "C" 守卫。
 */

#pragma once

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <stdbool.h>
#include <stdint.h>

#include "pan_wddm_fence.h"        /* 视频监视栅栏 pan_wddm_fence */
#include "pan_wddm_kmod_video.h"   /* 单步入口、命令缓冲句柄与映射结果 */

#ifdef __cplusplus
extern "C" {
#endif

struct pan_kmod_dev;   /* 只当不透明句柄 */

/* ---- 日志与设备丢失的回调 ---- */

/* 本层每一项日志与每次设备丢失上报都经这里。
 *
 * line 与 slot 用 ctx（前端写成 NULL），lost 用 lost_ctx（前端放上报口的对象），
 * 两项的对象分开：设备丢失的上报口跟前端的设备走，日志口是进程级的。
 *
 * lost 为 NULL 表示调用方没有上报口：发现设备丢失时什么都不做（与前端回调内判
 * "调用方有没有给上报口"同一口径）。
 *
 * verbose 排在最后：在它之前加进来的调用方按位置写的初始化（前五项）不用改，
 * 没写到的一项为 NULL，表示调用方没有详细档，本层不写详细行。 */
struct pan_wddm_kmod_video_core_log {
   /* 写一行：text 是已格式化的文字（含结尾换行）。调用方原样写出去（D3D 前端是
    * DebugPrintf("%s", text)），格式串由本层按调用点给出。 */
   void (*line)(void *ctx, const char *text);
   /* 限频：counter 是调用点的计数器，回非 0 表示这一次写。D3D 前端接
    * d3d10umd_log_slot（前 3 次写，之后按采样）。 */
   int (*slot)(void *ctx, unsigned *counter);
   /* 设备丢失上报：fence_value 是发现时的栅栏值，nt 是提交返回的 NT 码（不是从
    * 提交返回里发现时为 0），reason 写是哪一路发现的（"video-fence"、"submit"、
    * "vm-fence" 或 CPU 等待的 where）。同一个原因是否已经上报过由回调自己判。 */
   void (*lost)(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason);

   void *ctx;        /* line、slot 与 verbose 的对象 */
   void *lost_ctx;   /* lost 的对象 */

   /* 写一行详细行：text 同 line。调用方只在详细开关打开时写出去（D3D 前端是
    * DebugPrintfV("%s", text)）。本层每次要进入阻塞的 CPU 等待之前写一行，进程
    * 停在等待里时日志末尾就是停住的那个等待点。可为 NULL。 */
   void (*verbose)(void *ctx, const char *text);
};

/* ---- 视频节点的上下文 ---- */

/* 一个视频节点在一台设备上的上下文：kmod 上下文、命令缓冲与监视栅栏。建与拆都在
 * 本层。dev 在建设备时给出；hcontext 建成功后是上下文句柄，拆之后清 0；
 * fence_value 是本上下文已提交作业的最高栅栏值（0 = 还没提交过），由调用方经提交
 * 入口的 last_submitted 读写，本层只在建的时候清 0。
 *
 * 字段序与宽度是 C 与前端共用的一份：前端的 VideoNodeCtx（VideoCore.h）按同一
 * 布局定义（字段类型就是这里的真类型），并由那里的 static_assert 对本结构逐字段锁住。 */
struct pan_wddm_kmod_video_core_ctx {
   struct pan_kmod_dev              *dev;
   uint64_t                          hcontext;
   struct pan_wddm_kmod_video_cmdbuf cmdbuf;
   struct pan_wddm_fence             fence;
   uint64_t                          fence_value;
};

/* ---- 纯判定（静态内联，单测直接传入值） ---- */

/* 下一次提交的栅栏值从哪个值往上加一：取栅栏已完成值（completed）与已提交作业的
 * 最高值（last_submitted）中较大的一个。只按已完成值加一时，前一个作业还没完成就
 * 提交下一个，两个作业会得到同一个值；等这个值只等到前一个作业，后一个作业还在
 * 访问它的缓冲。调用前已排除饱和值。前端公共层的 VideoSubmitFenceBase
 * （VideoDecoderState.h）是同一算式，本层不包含那个 C++ 头，另写一份，单测逐值
 * 对照。 */
static inline uint64_t
pan_wddm_kmod_video_core_fence_base(uint64_t completed, uint64_t last_submitted)
{
   return completed > last_submitted ? completed : last_submitted;
}

/* 同一原因每个对象只写第一次：mask 是该对象的限频位，bit 是原因的一位。前端公共
 * 层的 VideoLogOnce（VideoCore.h）是同一口径；本层的写一行经回调，位由调用方给。 */
static inline bool
pan_wddm_kmod_video_core_log_once(uint32_t *mask, uint32_t bit)
{
   if (*mask & bit)
      return false;
   *mask |= bit;
   return true;
}

/* CPU 等栅栏分段的一段长度（毫秒）。见下面 pan_wddm_kmod_video_core_cpu_wait。 */
#define PAN_WDDM_VIDEO_CORE_CPU_WAIT_SEGMENT_MS 2000u

/* 同一次 CPU 等待里，第 segment 段（从 1 数）等满仍未到点时写不写"还在等"一行：
 * 只在第 1、2、4、8… 段写（segment 是 2 的幂）。一次等待挂住 30 s 写 4 行（2、4、
 * 8、16 s），挂住几分钟也只多几行，不重复行占满；第 0 段不存在，回 false。 */
static inline bool
pan_wddm_kmod_video_core_wait_log_due(uint32_t segment)
{
   return segment != 0u && (segment & (segment - 1u)) == 0u;
}

/* 一帧写表提交的结果：OK 已提交；FAILED 提交失败（原因已写，调用方按失败处理）
 * DEVICE_LOST 设备丢失（已上报，调用方不再上报）。 */
enum pan_wddm_kmod_video_core_outcome {
   PAN_WDDM_VIDEO_CORE_OK,
   PAN_WDDM_VIDEO_CORE_FAILED,
   PAN_WDDM_VIDEO_CORE_DEVICE_LOST,
};

/* ---- 五组入口（实现见 pan_wddm_kmod_video_core.c） ---- */

/* 在 node_ordinal 号节点上建 unit 号单元的视频上下文、命令缓冲与监视栅栏，填进
 * *ctx（ctx->dev 置为 dev，fence_value 清 0）。节点序由调用方按节点映射给出；内核
 * 只受理单元号与该节点在节点表里的单元一致的上下文。成功回 0；失败按已建的部分
 * 逆序回退（栅栏 → 命令缓冲 → 上下文）、写一行原因（带节点序与单元号）并回 -1，
 * *ctx 的上下文句柄清零。 */
int
pan_wddm_kmod_video_core_ctx_create(struct pan_kmod_dev *dev,
                                    uint32_t node_ordinal, uint32_t unit,
                                    struct pan_wddm_kmod_video_core_ctx *ctx,
                                    const struct pan_wddm_kmod_video_core_log *log);

/* 拆一份上下文：栅栏 → 命令缓冲 → 上下文（best-effort，各步的原因行在单步入口
 * 里写）。ctx 为 NULL 时什么都不做；拆完把上下文句柄清 0。 */
void
pan_wddm_kmod_video_core_ctx_destroy(struct pan_wddm_kmod_video_core_ctx *ctx);

/* 给分配映射一个 32 位视频地址（复用命令缓冲的分页队列；驻留由 3D 一侧发起，
 * 单步入口不再驻留）。映射与驻留的分页栅栏值不在这里等：映射的值与受管导入分配
 * 再驻留的值由单步入口记进待等表，3D 一侧驻留的值由持有进程 VM 的一方交给
 * pan_wddm_kmod_video_note_paging，此后的视频提交在视频上下文上等它们
 * （pan_wddm_kmod_video_paging.h）。成功回 0 并把
 * 地址写 *out_va；映射失败或映射结果的地址为 0 都回 -1，不写日志（单步入口自己
 * 写原因）。 */
int
pan_wddm_kmod_video_core_map32(struct pan_kmod_dev *dev,
                               const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
                               uint32_t alloc_handle, uint64_t size_in_bytes,
                               uint64_t *out_va);

/* 一帧写表的提交。
 *
 * 栅栏读到饱和值（UINT64_MAX）表示设备在上一次作业里丢失了，这时不再提交，上报
 * 一次并回 DEVICE_LOST。本帧的栅栏值接在"已提交作业的最高值"之后，不接在栅栏的
 * 已完成值之后：前一帧还在解码时两者不同，每个在途作业要有自己的值。
 *
 * fence 是视频栅栏（可为 NULL）last_submitted 指已完成作业的最高值（可为 NULL，
 * 成功时写回本帧的值）log_mask 与 log_bit 是调用方给"提交失败"一行的限频位；
 * frame、slot、tag 只进日志（tag 是格式标记，H.264 传空串）。成功时把本帧的栅栏值
 * 写 *out_fence（由调用方记作业槽）并回 OK。提交失败写一行（限频位同前），NT 码是
 * STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE（0xC01E0200）或 STATUS_DEVICE_REMOVED
 * （0xC00002B6）、提交回 -ENODEV、或提交之后栅栏读到饱和值时按设备丢失上报并回
 * DEVICE_LOST，其余回 FAILED。 */
enum pan_wddm_kmod_video_core_outcome
pan_wddm_kmod_video_core_submit(struct pan_kmod_dev *dev, uint64_t hcontext,
                                uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                                const RKG_VID_SUB_PRIV *table,
                                uint32_t table_bytes,
                                const struct pan_wddm_fence *fence,
                                uint64_t *last_submitted, uint32_t *log_mask,
                                uint32_t log_bit, uint32_t frame, uint32_t slot,
                                const char *tag, uint64_t *out_fence,
                                const struct pan_wddm_kmod_video_core_log *log);

/* 两个视频节点之间的栅栏接力：在 hcontext 的上下文上先 GPU 等 wait_fence 到
 * wait_value，再把 signal_fence 信号到接在它已提交的最高值之后的那个值。成功回
 * 接力的值并把 *last_submitted 写回它；失败回 0（写一行原因，限频位
 * log_mask/log_bit 由调用方给，tag 是日志行的格式标记），*out_lost 置 1 表示设备
 * 丢失（等待回 -ENODEV、信号回 -ENODEV，或读到的最高值已是饱和值）。 */
uint64_t
pan_wddm_kmod_video_core_chain_fence(struct pan_kmod_dev *dev, uint64_t hcontext,
                                     const struct pan_wddm_fence *wait_fence,
                                     uint64_t wait_value,
                                     const struct pan_wddm_fence *signal_fence,
                                     uint64_t *last_submitted, uint32_t *log_mask,
                                     uint32_t log_bit, uint32_t frame,
                                     const char *tag, int *out_lost,
                                     const struct pan_wddm_kmod_video_core_log *log);

/* CPU 等栅栏 fence 到 point，不设上限。
 *
 * 分段等：每段 PAN_WDDM_VIDEO_CORE_CPU_WAIT_SEGMENT_MS（2 s），段满仍未到点就再等
 * 一段，直到到点、设备丢失或等待失败，段满本身不回超时。进入阻塞之前写一行详细行
 * （log->verbose，"CPU wait begin"：调用点 where、栅栏句柄、等的点与当前值）第
 * 1、2、4、8… 段等满仍未到点时各写一行"CPU wait still pending"（log->line，不经
 * 限频口：调用点、栅栏句柄、等的点、当前值、第几段与已等毫秒数）写过这种行之后
 * 到点，再写一行"CPU wait reached"（同样几项，带等满的段数）。进程停在等待里时，
 * 日志末尾按这几行看得出停在哪个调用点、哪个栅栏的哪个点，以及栅栏有没有在走。
 *
 * 回 0：已到点（point 为 0 时不等）。回 -ENODEV：设备丢失（栅栏读到饱和值或等待回
 * -ENODEV），已经 lost 上报（reason 取 where）。回 -EINVAL：dev 或 fence 为空，写
 * 一行"refused"。其它非 0：等待失败，写一行"failed"（对象、栅栏值、当前值与返回
 * 值）。两类行都按调用点限频：where 是调用点的字符串常量，按指针区分，表留 32 格，
 * 表满之后的调用点共用最后一组计数；限频口由调用方给（前端是 d3d10umd_log_slot）。 */
int
pan_wddm_kmod_video_core_cpu_wait(struct pan_kmod_dev *dev,
                                  const struct pan_wddm_fence *fence,
                                  uint64_t point,
                                  const struct pan_wddm_kmod_video_core_log *log,
                                  const char *where);

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM */
