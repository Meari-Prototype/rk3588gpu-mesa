/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCoreDeint.h --
 *    D3D11 与 D3D9 共用的 IEP2 去隔行执行层：每设备一份的执行状态、每路输入一份的
 *    会话、一次作业的判定次序、提交与两向等待，以及会话缓冲的寿命。
 *
 *    分工：
 *      · 判定（哪一路交 IEP2、场序、取哪一帧输出、参考帧取哪一项）在公共层的
 *        VideoProcessorState.h（ResolveDeinterlaceHw），结果装在 DeinterlaceHwPlan
 *        里由入口传进本层；
 *      · 写表与会话的纯逻辑在 src/rockchip/iep2（iep2_wtab.h、iep2_session.h）；
 *      · 一次运行的编排（复用、反馈、备作业与写表、用户序号、提交后记账与失败
 *        作废）在 vcore 的 vcore_iep2_runner（src/rockchip/vcore，与 D3D12 共用），
 *        本层做它的四个回调与前后两段；
 *      · 本层做硬件一侧的事：建会话的四块缓冲与两帧输出、映射 32 位地址、按写序
 *        提交一次作业、作业前后两个方向的等待、结果的非阻塞取回，失败时退返回 bob。
 *
 *    本层不认 D3D 设备，也不认入口的视图：入口把 pipe、kmod 设备、单元 8 的上下文
 *    （按 Video.h / D3D9Video.h 的取上下文入口取来）、会话槽与该路的三帧输入换成
 *    VideoCoreDeintArgs。会话槽由入口持有（D3D11 在处理器私有区，D3D9 在视频处理
 *    对象私有区），本层只填其中的指针。
 *
 *    平台调用（建映射、放缓冲、提交、两向等待、CPU 等、结果读回、外部写标记）经
 *    VideoCoreDeintOps 一张表进来，缺省用本层内置的一份（即本文件同名函数的直接
 *    调用）；单测传一张只记账的表，不必有硬件。表里的结果读回口（K5，Escape
 *    0xE0C）没有内置实现：那个 Escape 走运行时通道，句柄在入口一侧，由入口填；
 *    为 NULL 或取不到结果时按"结果未完成"处理，会话沿用上一份运动矢量表。
 *
 *    约束：只有 C++ 文件包含本头；同一份 VideoCoreDeintDev 的写入方按设备串行
 *    （D3D11 在设备锁内，D3D9 在设备锁内），本层不另加锁。
 * 文档：VID-D11V-VP
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "VideoCore.h"        /* VideoNodeCtx、两向等待、CPU 等、kmod 入口的镜像 */
#include "VideoCoreVp.h"      /* VideoCoreVpInput、VideoVpHwUse、分量视图 */
#include "VideoFormat.h"      /* VfmtLayout */
#include "iep2_session.h"     /* iep2_session、iep2_result */
#include "iep2_wtab.h"        /* iep2_job、写表库 */
#include "vcore_iep2_runner.h" /* vcore_iep2_runner：一次运行的编排 */

/* ---- 每设备一份的执行状态 ---- */

/* 退返回 bob 的原因。同一原因在每个 VideoCoreDeintDev 上只写第一行，此后只计数；
 * 合计行按它逐项写出次数（短词见 VideoCoreDeintReasonText）。 */
enum VideoCoreDeintReason {
   VIDEO_DEINT_NO_CONTEXT = 0,   /* 单元 8 的上下文没有建起来 */
   VIDEO_DEINT_INPUT_VA,         /* 三帧输入里有一帧没有 32 位地址或不是线性 */
   VIDEO_DEINT_INPUT_SIZE,       /* 三帧的尺寸或行距与当前帧不同 */
   VIDEO_DEINT_INPUT_ALIGN,      /* 一帧的对齐高度小于按 4 行对齐之后的高度 */
   VIDEO_DEINT_ALLOC,            /* 会话的四块缓冲或两帧输出的分配没建起来 */
   VIDEO_DEINT_IMPORT,           /* 两帧输出的平面别名导入失败 */
   VIDEO_DEINT_CHANNELS,         /* 两帧输出的分量视图无法创建 */
   VIDEO_DEINT_BUILD,            /* 写表核对不通过 */
   VIDEO_DEINT_SYNC_BEFORE,      /* 3D → IEP2 的等待没有成立 */
   VIDEO_DEINT_SUBMIT,           /* 提交失败（不是设备丢失） */
   VIDEO_DEINT_SYNC_AFTER,       /* IEP2 → 3D 的等待与 CPU 等都没有成立 */
   VIDEO_DEINT_REASON_COUNT,
};

/* 每台设备一份。D3D11 放在 VideoDevice；D3D9 的设备结构里没有这个字段，按设备指针
 * 登记在进程级的一张链表里，拆设备时写合计并释放条目（D3D9Video.h 的
 * D3D9VideoDeintDevice*）。两边的会话都从这一份取用户序号，因此同一个单元 8
 * 上下文上的多路输入不会用同一个序号——0xE0C 按
 * （上下文，用户序号）取结果，重号会取到另一路的结果。 */
struct VideoCoreDeintDev
{
   /* 下一个作业的用户序号（从 1 起；0 表示"不取结果"，本层不用）。 */
   uint64_t next_user_seq;

   unsigned runs;    /* 提交的作业数 */
   unsigned reuse;   /* 复用上一次作业输出的次数 */
   unsigned bob;     /* 退返回 bob 的次数 */
   unsigned lost;    /* 设备丢失的次数 */

   struct {
      unsigned n;
      bool     logged;
   } reason[VIDEO_DEINT_REASON_COUNT];
};

/* 清零并把用户序号置回起点。入口建设备时调一次。 */
static inline void
VideoCoreDeintDevInit(struct VideoCoreDeintDev *d)
{
   memset(d, 0, sizeof *d);
   d->next_user_seq = 1u;
}

/* 原因的短词（日志行与合计行用）。 */
static inline const char *
VideoCoreDeintReasonText(uint32_t kind)
{
   switch (kind) {
   case VIDEO_DEINT_NO_CONTEXT:  return "iep2-context";
   case VIDEO_DEINT_INPUT_VA:    return "input-va";
   case VIDEO_DEINT_INPUT_SIZE:  return "input-size";
   case VIDEO_DEINT_INPUT_ALIGN: return "input-align";
   case VIDEO_DEINT_ALLOC:       return "alloc";
   case VIDEO_DEINT_IMPORT:      return "import";
   case VIDEO_DEINT_CHANNELS:    return "channels";
   case VIDEO_DEINT_BUILD:       return "build";
   case VIDEO_DEINT_SYNC_BEFORE: return "3D->iep2";
   case VIDEO_DEINT_SUBMIT:      return "submit";
   case VIDEO_DEINT_SYNC_AFTER:  return "iep2->3D";
   default:                      return "?";
   }
}

/* ---- 每路输入一份的会话 ---- */

/* 一路 IEP2 输入的缓冲、序号与寿命。四块缓冲都由本层分配并映射成 32 位地址：
 *   · 运动检测（MD，1920 × 1088 字节）与运动矢量（MV，120 × 480 字节）跨帧保留，
 *     同一地址既是源也是目标，记的是这一路的运动历史；
 *   · ROI（120 × 272 字节）建后清零一次，此后每作业由硬件改写；
 *   · 两帧 NV12 输出放在同一块分配里，两帧各导入亮度、色度两个平面别名，并各建
 *     三张分量视图给 3D 采样（一层分配、两帧布局，层距由布局给）。
 *
 * 两帧输出共用一个跟踪槽 use：RGA3 读这两帧时按它记作业，本层销毁会话时也按它等
 * 最后一个读输出的作业。改写的保证来自两向等待（每次作业前后各一次），所以两帧
 * 不做双缓冲。
 *
 * 会话的尺寸固定为建会话时的宽、高与源行距；变了时由入口重建（本层在 Run 里发现
 * 不匹配也会重建）。 */
struct VideoCoreDeintSession
{
   /* 一次运行的编排状态（vcore_iep2_runner）：会话（尺寸、行距、作业序号、真运动
    * 矢量表与复用判定）与最后一个已提交作业的会话序号、用户序号。由 vcore 的编排
    * 改写，本层只在建会话时初始化、在换会话时比尺寸。 */
   struct vcore_iep2_runner runner;

   uint32_t width;
   uint32_t height;

   /* 三块自管缓冲：分配、32 位地址与解映射用的字节数。 */
   struct pipe_resource *md_res;
   struct pipe_resource *mv_res;
   struct pipe_resource *roi_res;
   uint32_t              md_alloc;
   uint32_t              mv_alloc;
   uint32_t              roi_alloc;
   uint64_t              md_va;
   uint64_t              mv_va;
   uint64_t              roi_va;
   uint64_t              md_bytes;
   uint64_t              mv_bytes;
   uint64_t              roi_bytes;

   /* 两帧输出：一块分配、一份 NV12 布局（层数 2），两帧的别名与分量视图。 */
   struct pipe_resource *out_res;
   uint32_t              out_alloc;
   uint64_t              out_va;
   uint64_t              out_size;
   struct VfmtLayout     out_layout;
   struct pipe_resource *out_alias[2][2];   /* [帧][0 亮度 / 1 色度] */
   struct VideoCoreVpChannels  out_channels[2];
   struct VideoCoreVpHwSurface out_hw[2];

   /* 最后一个作业：提交在哪份上下文与栅栏值（没提交过时为 0）。它的会话序号与
    * 写进私有数据的用户序号在 runner 里。 */
   struct VideoNodeCtx *ctx;
   uint64_t              last_fence;

   /* 两帧输出共用的跟踪槽。 */
   struct VideoVpHwUse use;
};

/* ---- 平台调用表 ---- */

/* 本层用到的平台入口。除最后一项外都直接对应同名的公共入口（VideoCore.h、
 * VideoKmod.h、pan_wddm_video.h）；单测传一张替身表把调用次序与参数记下来。
 *
 * result_read 是按用户序号取一项 IEP2 结果（K5，Escape 0xE0C）的口：成功且结果
 * 已经完成时返回 true 并填 out，取不到（还没封装、还没完成、序号不在环里）时返回 false。
 * result_ctx 是调用方给的闭包。 */
struct VideoCoreDeintOps
{
   int (*alloc_map)(struct pipe_screen *screen, struct pan_kmod_dev *dev,
                    const struct pan_wddm_kmod_video_cmdbuf *cmdbuf, uint64_t bytes,
                    struct pipe_resource **io_res, uint32_t *io_alloc,
                    uint64_t *io_size, uint64_t *io_va);
   void (*release)(struct pan_kmod_dev *dev, const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
                   int keep_va, struct pipe_resource **io_res, uint64_t *io_va,
                   uint64_t io_size);
   void (*written)(struct pipe_resource *res, unsigned level);
   VideoSubmitOutcome (*sync_before)(struct pipe_context *pipe,
                                     d3d10umd_viddec::SubmitBindings *b,
                                     const VideoCoreLostSink *lost);
   uint64_t (*fence_read)(const struct pan_wddm_fence *fence);
   int (*submit)(struct pan_kmod_dev *dev, uint64_t hcontext,
                 uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                 const void *sub_priv, uint32_t sub_priv_size,
                 const struct pan_wddm_fence *fence, uint64_t current_fence_value,
                 uint64_t *out_fence_value, int32_t *out_nt);
   bool (*sync_after)(struct pipe_context *pipe,
                      d3d10umd_viddec::SubmitBindings *b, uint64_t fence_value,
                      const VideoCoreLostSink *lost);
   int (*cpu_wait)(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence,
                   uint64_t point, const VideoCoreLostSink *lost,
                   const char *where);
   bool (*result_read)(void *ctx, uint64_t user_seq, struct iep2_result *out);
   void *result_ctx;
};

/* ---- 一次运行 ---- */

/* 一次运行的入参。ctx 是单元 8 的上下文（入口按 VideoVpHwCtx / D3D9VideoVpHwCtx
 * 取，可为空：为空时本次退返回 bob）。plan 是判定结果（use_iep2 为假时入口不该调本层
 * 的 Run）；cur / past / future 是三帧输入（带入口按资源填的 hw，R4）；output_index
 * 是本次的输出帧号；stream 是流号，只写日志。
 *
 * ops 为 NULL 时用本层内置的一份（真入口）；lost 可为 NULL（不上报设备丢失）。 */
struct VideoCoreDeintArgs
{
   struct pipe_context      *pipe;
   struct pan_kmod_dev      *dev;
   struct VideoNodeCtx      *ctx;
   struct VideoCoreDeintDev *d;
   struct VideoCoreDeintSession **slot;
   const d3d10umd_vidvp::DeinterlaceHwPlan *plan;
   const struct VideoCoreVpInput *cur;
   const struct VideoCoreVpInput *past;
   const struct VideoCoreVpInput *future;
   uint32_t                  output_index;
   uint32_t                  stream;
   const VideoCoreLostSink  *lost;
   const struct VideoCoreDeintOps *ops;
};

/* 一次运行的结果。DONE：*io_in 已换成 IEP2 输出的那一帧，调用方按逐行、输出帧号 0、
 * 参考帧 0 调逐层准备。BOB：本次没有作业（或作业的结果不用），原因已写，调用方按
 * plan->base 在 GPU 上画 bob。LOST：设备已丢失（已经上报口报过），调用方按起点的
 * 失败处理回错。 */
enum VideoCoreDeintResult {
   VIDEO_DEINT_DONE = 0,
   VIDEO_DEINT_BOB,
   VIDEO_DEINT_LOST,
};

/* 判定次序（每一步失败都退返回 bob 并写一行原因，不改变 *slot 以外的调用方状态）：
 *   1. 单元 8 的上下文为空 → bob；
 *   2. 会话槽为空，或会话与本次的尺寸、源行距不匹配 → 先销毁旧会话，再建新的
 *      （四块缓冲、两帧输出与别名、分量视图、会话初始化）；
 *   3. 复用判定：三帧亮度地址、场序与输出帧号的组合能复用上一次作业的输出时，
 *      直接把 *io_in 换成那一帧，不再提交、不再等待；
 *   4. 三帧输入都有 32 位地址、都是线性、尺寸与行距与当前帧相同、对齐高度够；
 *   5. 按上一个作业的用户序号非阻塞地取一次结果，交给会话算真运动矢量表；
 *   6. 备作业、核写表、分配用户序号、填提交私有数据；
 *   7. 3D → IEP2 的等待；
 *   8. 提交（栅栏基值与设备丢失的判法同 RGA3 执行层）；
 *   9. 三帧输入各记一次跟踪；
 *  10. IEP2 → 3D 的等待（排不上时 CPU 等）；
 *  11. *io_in 换成输出 use_dst 那一帧（NV12、宽高同输入、分量视图指向该帧、hw 按 R4
 *      填成 valid/linear 且 use 指向会话的跟踪槽）→ DONE。
 *
 * 第 3、5、6 步、第 4 步结论的采纳与第 8 步之后的记账（已提交作业的会话序号与用户
 * 序号）由 vcore 的 vcore_iep2_runner 做；第 7～10 步是它的提交回调，第 4 步的核对、
 * 第 1、2、11 步与日志、计数在本层。任何一步退回 bob 都由编排作废会话的复用状态，
 * 设备丢失时不动。
 *
 * 复用判定排在输入检查之前：复用不读输入，第二场不因为三帧地址没变而重复检查。
 * 返回 LOST 之外的任何失败都不让入口回错：一次作业出错只让这一帧在 GPU 上按 bob
 * 画。 */
enum VideoCoreDeintResult
VideoCoreDeintRun(const struct VideoCoreDeintArgs *a,
                  struct VideoCoreVpInput *io_in);

/* 拆一路会话：先 CPU 等该会话最后一个 IEP2 作业的栅栏值，再按跟踪槽等最后一个读
 * 输出的作业（VideoVpHwWaitNeeded 为真时按槽里的上下文与栅栏值等），然后放分量
 * 视图与平面别名、解映射并放四块缓冲，最后清零并置空 *io。
 *
 * pipe、lost、ops 的口径同 VideoCoreDeintRun；*io 为 NULL 时什么都不做。 */
void
VideoCoreDeintSessionDestroy(struct pipe_context *pipe,
                             const VideoCoreLostSink *lost,
                             const struct VideoCoreDeintOps *ops,
                             struct VideoCoreDeintSession **io);

/* 一台设备的合计行（video: deint totals …）：作业数、复用数、退返回 bob 的次数、设备
 * 丢失的次数与每个非 0 原因的次数。各项全为 0 时也写（一行）。 */
void
VideoCoreDeintLogTotals(const struct VideoCoreDeintDev *d);
