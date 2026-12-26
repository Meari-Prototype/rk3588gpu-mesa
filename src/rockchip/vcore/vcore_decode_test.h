/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_test.h --
 *    解码器公共层三个 PC 单测程序共用的部分：rkvcore_decode（vcore_decode_test.cpp）、
 *    rkvcore_decode_legacy（vcore_decode_legacy_test.cpp）与 rkvcore_decode_jpeg
 *    （vcore_decode_jpeg_test.cpp）。从 vcore_decode_test.cpp 原样搬来：包含次序（不含
 *    寄存器库的四份向量数据头，只有主程序用）、CHECK 与 CHECKV、日志行的名字、假的
 *    接点表、结束帧交还调用方的三项、decoder_init，以及旧格式一节里主程序也用到的
 *    legacy_decoder_init、table_reg、legacy_frame_buffers。
 *
 *    每个程序只有一个翻译单元包含本头：变量照旧是 static，函数写成 static inline
 *    （某个程序没用到的函数不报未使用告警）。
 * 文档：VID-D11V-CORE
 */
#pragma once

#include <windows.h>

#include "vcore_decode.h"
#include "VideoAv1State.h"
#include "VideoCaps.h"
#include "VideoDecoderState.h"
#include "VideoFormat.h"
#include "VideoFormatLayout.h"
#include "VideoJpegState.h"
#include "VideoLegacyState.h"

/* 寄存器库是纯 C：先让契约头按 C++ 处理，再把库的头包进 extern "C"。 */
#include "rk3588gpu_wddm.h"
extern "C" {
#include "vcodec_av1.h"
#include "vcodec_h264.h"
#include "vcodec_layout.h"
#include "vcodec_hevc.h"
#include "vcodec_vp9.h"
#include "vdpu381_regs.h"
#include "vdpu381_vp9_regs.h"
}

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace d3d10umd_viddec;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 与 CHECK 同一口径，另带一段原因（第一个参数起是格式串与它的参数；没有原因时
 * 只写条件本身）。 */
#define CHECKV(cond, ...) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
         fprintf(stderr, "" __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         ++g_failures; \
      } \
   } while (0)

/* 日志行里两个入口名与对象名照 D3D11 一侧（D3D9 只差这两个名字）。 */
static const VideoCoreDecNames k_names = {
   "CreateVideoDecoder", "DestroyVideoDecoder", "EndFrame", "video decoder"
};

/* ---- 假的接点表 ---- */

/* 主上下文与作业上下文的句柄：公共层不解释它们，用两个非空地址区分。换句柄的
 * 用例另有一套（同一台设备的另一条队列）。 */
static int g_node_home;
static int g_node_job;
static int g_node_home2;
static int g_node_job2;

/* 32 位地址从 0x10000000 起，每块间隔 0x10000（都在 4 GiB 以下）。 */
enum { FAKE_VA_BASE = 0x10000000u, FAKE_VA_STEP = 0x10000u };
/* 输出目标的假地址。 */
enum { TARGET_LUMA = 0x30000000u, TARGET_CHROMA = 0x30200000u };

/* 一次建块。host 是那块的主机内存（CPU 映射回它），va 是分配到的 32 位地址。 */
struct FakeBlock {
   void    *host;
   uint64_t bytes;
   uint32_t alloc;
   uint64_t va;
   void    *node;
};

enum { FAKE_MAX_BLOCKS = 64, FAKE_LOG_LINES = 8 };
enum { FAKE_LOG_CHARS = 1024 };
/* 一次 CPU 映射记一对（种类、用法），按调用次序；比建块与一帧用到的次数多留余量。 */
enum { FAKE_MAX_MAPS = 64 };

/* 结束帧各回调的调用次序（旧格式一帧、N-VOP 与 JPEG 一帧的用例核次序与参数）。 */
enum FakeOpKind {
   FAKE_OP_NONE = 0,
   FAKE_OP_TARGET,         /* arg 是 direct */
   FAKE_OP_CPU_WAIT,       /* arg 是等的点 */
   FAKE_OP_BINDINGS_WAIT,  /* arg 是等的点 */
   FAKE_OP_SYNC_BEFORE,
   FAKE_OP_SUBMIT,         /* arg 是提交回的栅栏值 */
   FAKE_OP_SYNC_AFTER,     /* arg 是栅栏值 */
   FAKE_OP_NATIVE_COPY,
   FAKE_OP_BLOCK_COPY,     /* arg 是字节数 */
   FAKE_OP_CHROMA_FILL,
   FAKE_OP_RECORD,         /* arg 是记下的栅栏值 */
};
enum { FAKE_MAX_OPS = 32 };
struct FakeOp {
   uint8_t  kind;
   uint64_t arg;
};

struct Fake
{
   struct FakeBlock blocks[FAKE_MAX_BLOCKS];
   unsigned         blockCount;
   unsigned         releaseCount;
   uint64_t         releasedVa[FAKE_MAX_BLOCKS];
   unsigned         mapCount;
   unsigned         unmapCount;
   uint32_t         mapKind[FAKE_MAX_MAPS];
   uint32_t         mapUsage[FAKE_MAX_MAPS];
   uint32_t         unmapKind[FAKE_MAX_MAPS];

   /* 读栅栏回的值与 CPU 等待的回值。 */
   uint64_t fence;
   int      waitResult;
   unsigned waitCount;

   /* 注入的失败（0 = 不注入）：第 N 次建块（1 起）、第 N 次映射（1 起）、
    * sync_after 不排 GPU 等待（回 0，逼出 CPU 等待一路）、convert 回错。 */
   int      failAllocAt;
   int      failMapAt;
   int      highVaAt;
   int      syncAfterFail;
   int      convertResult;

   /* 两向等待、提交与接力的次数与结果。 */
   unsigned syncBeforeCount;
   unsigned syncAfterCount;
   unsigned submitCount;
   int      submitResult;
   unsigned chainCount;

   /* 提交回调收到的写表。 */
   RKG_VID_SUB_PRIV table;
   uint64_t         submittedFence;
   int              varyingFence;  /* 真：每次提交的作业值加一（换句柄的用例用） */
   int              commitSlots;   /* 真：提交成功之后按真实接点记作业槽 */

   /* 旧格式的两个拷贝回调：次数、结果与最近一次的参数。 */
   unsigned nativeCopyCount;
   int      nativeCopyResult;
   unsigned blockCopyCount;
   int      blockCopyResult;
   void    *blockCopyDst;
   void    *blockCopySrc;
   uint64_t blockCopyBytes;

   /* JPEG 的色度填充回调：次数与结果。 */
   unsigned chromaFillCount;
   int      chromaFillResult;

   /* 日志与设备丢失上报。 */
   unsigned logCount;
   unsigned logSlotCount;
   char     logText[FAKE_LOG_CHARS];

   unsigned lostCount;
   char     lostReason[32];

   /* 输出目标（sink_target 回给公共层）：用例按需要改。 */
   uint32_t targetStride;
   uint32_t targetHeightAligned;
   int      targetCompact;
   uint32_t targetDxgi;

   /* 结束帧交还调用方的三项。 */
   unsigned convertCount;
   uint32_t convertBits;   /* 最近一次 convert 拿到的位深（紧凑面 → P010） */
   unsigned recordCount;
   uint64_t recordedFence;

   /* 回调的调用次序（FAKE_MAX_OPS 满后不再记，用例的序列都比它短）。 */
   struct FakeOp ops[FAKE_MAX_OPS];
   unsigned      opCount;

   /* VDPU121 0xE08 计数模拟（开发板实测的复位窗口延迟完成场景）：v121Enabled 为真时
    * 接上 v121_counts；v121NextHwFail 为真表示下一次执行作业在硬件侧报 0x4dc =
    * 0x00001001 并把 v121Resetting 置 1；v121Resetting 为非 0 时到达的提交走内核的
    * 延迟完成分支（不增 ok/start、不写原生块），栅栏等待完成时计数减一（模拟后台复位
    * 在报完延迟栅栏前收尾；置为大数可模拟持续处于复位态）。 */
   int                 v121Enabled;
   int                 v121NextHwFail;
   unsigned            v121Resetting;
   uint32_t            v121Executed;
   void               *v121WriteHost;
   uint8_t             v121WriteByte;
   VideoCoreV121Counts v121;
};

static inline void
fake_op(Fake *f, unsigned kind, uint64_t arg)
{
   if (f->opCount < (unsigned)FAKE_MAX_OPS) {
      f->ops[f->opCount].kind = (uint8_t)kind;
      f->ops[f->opCount].arg = arg;
   }
   ++f->opCount;
}

static inline void
fake_log_append(Fake *f, const char *line)
{
   const size_t used = strlen(f->logText);
   const size_t cap = sizeof f->logText;
   size_t n = strlen(line);

   ++f->logCount;
   if (used + 1 >= cap)
      return;
   if (n > cap - used - 1)
      n = cap - used - 1;
   memcpy(f->logText + used, line, n);
   f->logText[used + n] = '\0';
}

static inline int
fake_block_alloc(void *ctx, void *node, uint64_t bytes, void **out_res,
                 uint32_t *out_alloc, uint64_t *out_size, uint64_t *out_va)
{
   Fake *f = (Fake *)ctx;
   if (f->failAllocAt > 0 && (int)f->blockCount + 1 == f->failAllocAt)
      return -1;
   if (f->blockCount >= (unsigned)FAKE_MAX_BLOCKS)
      return -1;
   FakeBlock *b = &f->blocks[f->blockCount];
   b->host = calloc(1, (size_t)bytes);
   if (!b->host)
      return -1;
   b->bytes = bytes;
   b->alloc = 0x1000u + f->blockCount;
   b->va = FAKE_VA_BASE + (uint64_t)FAKE_VA_STEP * f->blockCount;
   b->node = node;
   if (f->highVaAt > 0 && (int)f->blockCount + 1 == f->highVaAt)
      b->va = 0x100000000ull;
   ++f->blockCount;
   *out_res = b->host;
   *out_alloc = b->alloc;
   *out_size = bytes;
   *out_va = b->va;
   return 0;
}

static inline void
fake_block_release(void *ctx, void *node, int keep_va, void **io_res, uint64_t *io_va,
                   uint64_t io_size)
{
   (void)node;
   (void)keep_va;
   (void)io_size;
   Fake *f = (Fake *)ctx;
   if (!*io_res)
      return;
   if (f->releaseCount < (unsigned)FAKE_MAX_BLOCKS)
      f->releasedVa[f->releaseCount] = *io_va;
   ++f->releaseCount;
   /* 主机内存按 io_res 找回：假建块只有主机内存这一份分配。 */
   for (unsigned i = 0; i < f->blockCount; ++i) {
      if (f->blocks[i].host == *io_res) {
         free(f->blocks[i].host);
         f->blocks[i].host = NULL;
         break;
      }
   }
   *io_res = NULL;
   *io_va = 0u;
}

/* CPU 映射回那块的主机内存（缓冲与纹理两类在假表里是同一份），并把这次收到的种类
 * 与用法按调用次序记下来（用例核 UNSYNCHRONIZED 的位序）。 */
static inline void *
fake_map(void *ctx, void *res, uint32_t kind, uint32_t usage, uint64_t bytes,
         void **out_transfer)
{
   (void)bytes;
   Fake *f = (Fake *)ctx;
   const unsigned attempt = f->mapCount + 1u;
   if (f->mapCount < (unsigned)FAKE_MAX_MAPS) {
      f->mapKind[f->mapCount] = kind;
      f->mapUsage[f->mapCount] = usage;
   }
   ++f->mapCount;
   if (f->failMapAt > 0 && attempt == (unsigned)f->failMapAt) {
      *out_transfer = NULL;
      return NULL;
   }
   *out_transfer = res;
   return res;
}

static inline void
fake_unmap(void *ctx, void *transfer, uint32_t kind)
{
   (void)transfer;
   Fake *f = (Fake *)ctx;
   if (f->unmapCount < (unsigned)FAKE_MAX_MAPS)
      f->unmapKind[f->unmapCount] = kind;
   ++f->unmapCount;
}

static inline uint64_t
fake_fence_read(void *ctx, void *node)
{
   (void)node;
   return ((Fake *)ctx)->fence;
}

static inline void
fake_node_bindings(void *ctx, void *node, void *out_ptr)
{
   (void)ctx;
   SubmitBindings *out = (SubmitBindings *)out_ptr;
   /* 与 D3D11、D3D9 一侧的填法同一口径：kmod 有关的那几项按节点取，本测试只需要
    * 它们是稳定的非零值（公共层只把它们原样传回回调）。 */
   out->kmod_dev = (struct pan_kmod_dev *)(void *)&g_node_home;
   out->hcontext = 0x4000u + (uint64_t)(node == (void *)&g_node_job);
   out->cmd_buf_va = 0x5000u;
   out->cmd_buf_bytes = 0x6000u;
   out->video_fence = (struct pan_wddm_fence *)(void *)&g_node_job;
   out->last_submitted = (uint64_t *)(void *)&g_node_home;
}

static inline int
fake_cpu_wait(void *ctx, void *node, uint64_t point, const VideoCoreLostSink *lost,
              const char *where)
{
   (void)node;
   Fake *f = (Fake *)ctx;
   ++f->waitCount;
   fake_op(f, FAKE_OP_CPU_WAIT, point);
   if (f->waitResult == -ENODEV && lost && lost->report)
      lost->report(lost->ctx, point, 0u, where);
   return f->waitResult;
}

static inline int
fake_bindings_wait(void *ctx, const void *b, uint64_t point,
                   const VideoCoreLostSink *lost, const char *where)
{
   (void)b;
   Fake *f = (Fake *)ctx;
   ++f->waitCount;
   fake_op(f, FAKE_OP_BINDINGS_WAIT, point);
   if (f->waitResult == 0 && f->v121Enabled && f->v121Resetting > 0u &&
       !f->v121NextHwFail) {
      /* 延迟完成的栅栏由复位收尾那一步推队列报出：此时后台复位计数递减一档。 */
      --f->v121Resetting;
   }
   if (f->waitResult == 0 && f->v121Enabled && f->v121NextHwFail) {
      /* 硬件报错先报本帧完成栅栏、随即置后台复位待处理。 */
      f->v121NextHwFail = 0;
      f->v121Resetting = 1u;
   }
   if (f->waitResult == -ENODEV && lost && lost->report)
      lost->report(lost->ctx, point, 0u, where);
   return f->waitResult;
}

static inline int
fake_sync_before(void *ctx, void *b, const VideoCoreLostSink *lost)
{
   (void)b;
   (void)lost;
   Fake *f = (Fake *)ctx;
   ++f->syncBeforeCount;
   fake_op(f, FAKE_OP_SYNC_BEFORE, 0u);
   return VIDEO_SUBMIT_OK;
}

static inline int
fake_sync_after(void *ctx, void *b, uint64_t fence, const VideoCoreLostSink *lost)
{
   (void)b;
   (void)lost;
   Fake *f = (Fake *)ctx;
   ++f->syncAfterCount;
   fake_op(f, FAKE_OP_SYNC_AFTER, fence);
   if (f->syncAfterFail)
      return 0;
   return 1;
}

static inline int
fake_submit(void *ctx, void *b, const RKG_VID_SUB_PRIV *table, uint32_t *log_mask,
            uint32_t log_bit, uint32_t frame, uint32_t slot, const char *tag,
            uint64_t *out_fence, const VideoCoreLostSink *lost)
{
   (void)b;
   (void)log_mask;
   (void)log_bit;
   (void)frame;
   (void)tag;
   (void)lost;
   Fake *f = (Fake *)ctx;
   ++f->submitCount;
   fake_op(f, FAKE_OP_SUBMIT, 0u);
   if (f->submitResult != VIDEO_SUBMIT_OK)
      return f->submitResult;
   memcpy(&f->table, table, sizeof f->table);
   /* 每次提交一个更大的作业值（与 kmod 的 signal_value_next 同一走向）：换句柄的
    * 用例据它核对"等的是最后提交的那一个"，其余用例保持固定值。 */
   f->submittedFence = f->varyingFence
                          ? 0x7000u + (uint64_t)(f->submitCount - 1u)
                          : 0x7000u;
   /* 真实的提交接点提交成功之后记作业槽（D3D11 的 VideoCoreSubmitFrameTable 同
    * 一步）；换句柄与拆解码器的用例靠它让环里有可等的栅栏。 */
   if (f->commitSlots) {
      SubmitBindings *bindings = (SubmitBindings *)b;
      if (bindings == NULL || bindings->ring == NULL ||
          !JobSlotCommit(*bindings->ring, slot, f->submittedFence))
         return VIDEO_SUBMIT_FAILED;
   }
   if (f->v121Enabled) {
      if (f->v121Resetting == 0u) {
         ++f->v121.ok;
         ++f->v121.start;
         ++f->v121Executed;
         if (f->v121NextHwFail) {
            ++f->v121.fail;
            f->v121.last = 0x00001001u;
         } else {
            f->v121.last = 0x00000011u;
            if (f->v121WriteHost != NULL)
               ((uint8_t *)f->v121WriteHost)[0] = f->v121WriteByte;
         }
      }
   }
   *out_fence = f->submittedFence;
   return VIDEO_SUBMIT_OK;
}

/* 接力：公共层把两份上下文都交过来（主上下文在前，作业上下文在后）。 */
static inline uint64_t
fake_chain_fence(void *ctx, void *node_home, void *node_job, uint64_t wait_value,
                 uint64_t *last_submitted, uint32_t *log_mask, uint32_t log_bit,
                 uint32_t frame, const char *tag, int *out_lost)
{
   (void)node_home;
   (void)node_job;
   (void)wait_value;
   (void)last_submitted;
   (void)log_mask;
   (void)log_bit;
   (void)frame;
   (void)tag;
   Fake *f = (Fake *)ctx;
   ++f->chainCount;
   *out_lost = 0;
   return 0u;
}

static inline void
fake_log(void *ctx, const char *line)
{
   fake_log_append((Fake *)ctx, line);
}

static inline int
fake_log_slot(void *ctx, unsigned *counter)
{
   (void)ctx;
   /* 与 d3d10umd_log_slot 同一口径的最简单形式：这个调用点第一次写。 */
   if (*counter != 0u) {
      ++*counter;
      return 0;
   }
   *counter = 1u;
   return 1;
}

static inline struct VideoCoreOps
fake_ops(void)
{
   struct VideoCoreOps ops;
   memset(&ops, 0, sizeof ops);
   ops.block_alloc = fake_block_alloc;
   ops.block_release = fake_block_release;
   ops.map = fake_map;
   ops.unmap = fake_unmap;
   ops.fence_read = fake_fence_read;
   ops.node_bindings = fake_node_bindings;
   ops.cpu_wait = fake_cpu_wait;
   ops.bindings_wait = fake_bindings_wait;
   ops.sync_before = fake_sync_before;
   ops.sync_after = fake_sync_after;
   ops.submit = fake_submit;
   ops.chain_fence = fake_chain_fence;
   ops.log = fake_log;
   ops.log_slot = fake_log_slot;
   return ops;
}

/* ---- 结束帧交还调用方的三项 ---- */

static inline int
sink_target(void *ctx, int direct, uint32_t *log_mask, uint32_t log_bit,
            const char *tag, struct VideoCoreTarget *out)
{
   Fake *f = (Fake *)ctx;
   (void)log_mask;
   (void)log_bit;
   (void)tag;
   fake_op(f, FAKE_OP_TARGET, (uint64_t)direct);
   memset(out, 0, sizeof *out);
   out->luma = TARGET_LUMA;
   out->chroma = TARGET_CHROMA;
   /* 行距与对齐高度取输出表面的布局：库要求行距是 16 的倍数、对齐高度是 64 的
    * 倍数（320×240 取 320 与 256，与向量数据的 stride / output_height 一致）。
    * H.264 之外的用例按输出格式改 Fake 的这几项。 */
   out->stride = f->targetStride;
   out->alignedHeight = f->targetHeightAligned;
   out->compact = f->targetCompact;
   out->dxgi = f->targetDxgi;
   return 0;
}

static inline int
sink_convert(void *ctx, uint32_t src_bits)
{
   Fake *f = (Fake *)ctx;
   ++f->convertCount;
   f->convertBits = src_bits;
   return f->convertResult;
}

static inline void
sink_record(void *ctx, uint64_t fence)
{
   Fake *f = (Fake *)ctx;
   ++f->recordCount;
   f->recordedFence = fence;
   fake_op(f, FAKE_OP_RECORD, fence);
}

static inline int
fake_v121_counts(void *ctx, const void *b, struct VideoCoreV121Counts *out)
{
   (void)b;
   Fake *f = (Fake *)ctx;
   if (!f->v121Enabled || !out)
      return -1;
   *out = f->v121;
   return 0;
}

/* 旧格式的两个拷贝回调：结果可由用例注入，源与目标的块指针、字节数记下来。 */
static inline int
sink_native_copy(void *ctx, const struct VideoCoreNativeSrc *src)
{
   Fake *f = (Fake *)ctx;
   ++f->nativeCopyCount;
   fake_op(f, FAKE_OP_NATIVE_COPY, src ? src->size : 0u);
   return f->nativeCopyResult;
}

static inline int
sink_block_copy(void *ctx, const struct VideoCoreBlock *dst,
                const struct VideoCoreBlock *src, uint64_t bytes)
{
   Fake *f = (Fake *)ctx;
   ++f->blockCopyCount;
   f->blockCopyDst = dst ? dst->res : NULL;
   f->blockCopySrc = src ? src->res : NULL;
   f->blockCopyBytes = bytes;
   fake_op(f, FAKE_OP_BLOCK_COPY, bytes);
   return f->blockCopyResult;
}

/* JPEG 的色度填充回调：次数与结果可由用例注入，调用次序记进 ops。 */
static inline int
sink_chroma_fill(void *ctx)
{
   Fake *f = (Fake *)ctx;
   ++f->chromaFillCount;
   fake_op(f, FAKE_OP_CHROMA_FILL, 0u);
   return f->chromaFillResult;
}

static inline void
sink_lost(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason)
{
   (void)fence_value;
   (void)nt;
   Fake *f = (Fake *)ctx;
   ++f->lostCount;
   snprintf(f->lostReason, sizeof f->lostReason, "%s", reason);
}

static inline struct VideoCoreFrameSink
fake_sink(Fake *f)
{
   struct VideoCoreFrameSink sink;
   memset(&sink, 0, sizeof sink);
   sink.ctx = f;
   sink.target = sink_target;
   sink.convert = sink_convert;
   sink.record = sink_record;
   sink.lost.report = sink_lost;
   sink.lost.ctx = f;
   return sink;
}

/* 旧格式的结束帧要求回调表带两个拷贝回调（四种已上板格式不调用；它们的用例
 * 继续用不带两项的 fake_sink，顺带证明缺两项不影响）。 */
static inline struct VideoCoreFrameSink
fake_sink_legacy(Fake *f)
{
   struct VideoCoreFrameSink sink = fake_sink(f);
   sink.native_copy = sink_native_copy;
   sink.block_copy = sink_block_copy;
   return sink;
}

/* JPEG 类格式的结束帧要求色度填充回调（其余格式不调用，fake_sink 不带这一项）。 */
static inline struct VideoCoreFrameSink
fake_sink_jpeg(Fake *f)
{
   struct VideoCoreFrameSink sink = fake_sink(f);
   sink.chroma_fill = sink_chroma_fill;
   return sink;
}

/* ---- 公共层的解码器 ---- */

/* 一个解码器按给定格式与样本尺寸建好。ops 与两个节点句柄都由本文件填。 */
static inline void
decoder_init(Fake *f, struct VideoCoreDecoder *core, uint32_t codec, uint32_t width,
             uint32_t height, uint32_t dxgi)
{
   /* f 由调用方先清零；H.264 用例的输出目标是 320×240 的 NV12（向量数据同值）。 */
   f->targetStride = 320u;
   f->targetHeightAligned = 256u;
   f->targetCompact = 0;
   f->targetDxgi = (uint32_t)DXGIF_NV12;
   memset(core, 0, sizeof *core);
   core->ops = fake_ops();
   core->ops.ctx = f;
   core->node_home = &g_node_home;
   core->node_job = &g_node_job;
   core->codec = codec;
   core->width = width;
   core->height = height;
   core->output_dxgi = dxgi;
   core->names = &k_names;
   core->lost.report = sink_lost;
   core->lost.ctx = f;
}


/* 旧格式的作业就落在主上下文上：两份节点句柄指同一处。 */
static inline void
legacy_decoder_init(Fake *f, struct VideoCoreDecoder *core, uint32_t codec,
                    uint32_t width, uint32_t height)
{
   decoder_init(f, core, codec, width, height, (uint32_t)DXGIF_NV12);
   core->node_job = core->node_home;
}

/* 从写表取一个寄存器的值（Entry[i].Reg 是寄存器号 × 4 的字节偏移；没有为 0）。 */
static inline uint32_t
table_reg(const RKG_VID_SUB_PRIV *p, uint32_t reg)
{
   for (uint32_t i = 0; i < p->Count; ++i)
      if ((uint32_t)p->Entry[i].Reg == reg * 4u)
         return p->Entry[i].Value;
   return 0u;
}

/* 旧格式一帧的缓冲记账：图像参数、量化矩阵（可缺）、片控制与码流。 */
static inline void
legacy_frame_buffers(VideoCoreFrameIn *in, uint32_t picBytes, bool qm,
                     uint32_t sliceUnit, uint32_t sliceCount, uint32_t streamBytes)
{
   FrameBuffersInit(in->buffers);
   FrameBuffersRecord(in->buffers, BUFFER_PICTURE_PARAMETERS, picBytes);
   if (qm)
      FrameBuffersRecord(in->buffers, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                         (uint32_t)sizeof(DXVA_QmatrixData));
   FrameBuffersRecord(in->buffers, BUFFER_SLICE_CONTROL, sliceUnit * sliceCount);
   FrameBuffersRecord(in->buffers, BUFFER_BITSTREAM, streamBytes);
}
