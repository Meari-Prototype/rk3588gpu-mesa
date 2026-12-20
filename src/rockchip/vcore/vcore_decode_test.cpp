/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_test.cpp --
 *    解码器公共层（vcore_decode.cpp）的 PC 单测。接点表（vcore_decode.h 的
 *    VideoCoreOps）由本文件填成假的：建块回主机内存、CPU 映射回那块内存、32 位地址
 *    递增，其余回调把种类、字节数、节点句柄与栅栏值记进一张按调用次序的表。
 *
 *      1. H.264 建与拆：1920×1088、NV12。建块的种类、次数与每块的字节数与公共层
 *         抽出的次序相同（行缓冲一块，四个作业槽各一块码流与一份私有表，最后是
 *         灰色错误参考面的亮度块与 colmv 块）；字节数按寄存器库的 vcodec_layout
 *         与 VideoFormat.h 的布局公式现算，不写死。拆时放块的次数等于建块次数，
 *         次序相反。
 *      2. H.264 一帧：真实输入是寄存器库的向量数据（h264-main 首帧：320×240、
 *         一片、298 字节码流），输出目标给固定的假地址。提交回调收到的写表与测试
 *         直接对同一输入调 vcodec_h264_build 的结果逐字节相同（两侧都带公共层建
 *         的灰色错误参考面）；提交成功后表面号表写回（当前帧记已提交）并记栅栏值
 *         回调收到提交回的值；两次 CPU 映射收到的用法里 UNSYNCHRONIZED 落在
 *         gallium 的 1u<<5 位。
 *      3. 提交失败：同一帧，提交回调回失败。结果 VIDEO_DEC_FAILED、stage 为
 *         "Submit"；表面号表不写回；一行日志，格式串与起点相同。
 *      4. 设备丢失：读栅栏回调回 UINT64_MAX 时选作业槽。回 -ENODEV，上报一次。
 *      5. HEVC 参考缺失：hevc-main10 向量段的首帧按开发板实测值改 RefPicList 与
 *         CurrPic（两个号不在表面号表里、位图 0xC）；没有可用参考，错误参考是
 *         解码器自有的灰色表面（日志 error_ref=gray，reg132 是灰面的地址）。
 *      6. AV1 建块：1920×1080、NV12。四个作业槽各一块码流，另加解码器级块与每
 *         作业块，次数与字节数按 vcodec_av1_layout 现算。
 *      7. 旧格式（VDPU121）建与拆：MPEG-2、VP8 与 MPEG-4 各一组尺寸，四个作业槽
 *         各一块码流与一块 4,096 字节辅助块（没有静态首写），VP8 另一块分段图、
 *         MPEG-4 另一块直接模式缓冲，字节数取参考实现的布局值；1936×1088 与
 *         node_job 不符的拒绝；堆大小按"辅助块 × 4 + 码流块 × 4 + 解码器级块 +
 *         128 × FrameSize"核对；按表面号懒建两块原生缓冲后拆（放块次数等于建块
 *         次数）；按号清项与按亮度地址清项对旧格式解码器不改表。
 *      8. JPEG（rkjpegd）建与拆：六个 profile 的四个作业槽各一块码流（缓冲信息的
 *         上界加补 EOI 的 16 字节）与一块 4,096 字节辅助块，尺寸界与 node_job 的
 *         核对，堆大小的算式；一帧 testorig.jpg 的次序（target、sync_before、
 *         submit、sync_after、record）、写表单元 5 与格式 0x300、与直接调库逐字节
 *         相同、码流缺 EOI 的补写与 D 级日志、灰度图的 chroma_fill 次序与失败、
 *         YUY2 的输出描述、库拒绝与回调表缺 chroma_fill 的拒绝。
 *      9. VP9 的跨堆参考：把另一个堆的表面号 5（960×540）导入本堆的表并取回六项，
 *         再解一帧（本帧 1280×720、参考 5）：写表里参考 0 的地址、行距与亮度平面
 *         大小是导入值，参考缩放按 960 与 1280 两种宽度算出；H.264 解码器上导入与
 *         查询回非 0、不写表。
 *
 *    构建：src/rockchip/vcore/meson.build 的 rkvcore_decode（仅 x64 host）。链
 *    idep_rkvcore（公共层的实体与寄存器库）。dxva.h 需要 <windows.h> 的基本类型，
 *    故先包含 <windows.h>；寄存器库是纯 C，头包进 extern "C"。
 * 文档：VID-D11V-CORE
 */
#include <windows.h>

#include "vcore_decode.h"
#include "VideoAv1State.h"
#include "VideoCaps.h"
#include "VideoDecoderState.h"
#include "VideoFormat.h"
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

/* 真实输入：h264-main 段的逐帧图像参数、片表、码流字节数与假地址（生成物）。 */
#include "vcodec_h264_vectors_data.h"
/* 真实输入：hevc-main10 段的逐帧图像参数、片表与码流（生成物），见 HEVC 用例。 */
#include "vcodec_hevc_vectors_data.h"
/* 真实输入：av1-1-b8-01 段第 0 帧（关键帧）的图像参数、tile 表与码流（生成物），
 * 见换上下文句柄的 AV1 用例。 */
#include "vcodec_av1_vectors_data.h"
/* 真实输入：vp9-conf-lf-deltas 段（352×240）的逐帧图像参数、片控制与码流，见跨堆
 * 参考的用例。 */
#include "vcodec_vp9_vectors_data.h"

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

static void
fake_op(Fake *f, unsigned kind, uint64_t arg)
{
   if (f->opCount < (unsigned)FAKE_MAX_OPS) {
      f->ops[f->opCount].kind = (uint8_t)kind;
      f->ops[f->opCount].arg = arg;
   }
   ++f->opCount;
}

static void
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

static int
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

static void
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
static void *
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

static void
fake_unmap(void *ctx, void *transfer, uint32_t kind)
{
   (void)transfer;
   Fake *f = (Fake *)ctx;
   if (f->unmapCount < (unsigned)FAKE_MAX_MAPS)
      f->unmapKind[f->unmapCount] = kind;
   ++f->unmapCount;
}

static uint64_t
fake_fence_read(void *ctx, void *node)
{
   (void)node;
   return ((Fake *)ctx)->fence;
}

static void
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
   out->video_fence = (struct vd_fence *)(void *)&g_node_job;
   out->last_submitted = (uint64_t *)(void *)&g_node_home;
}

static int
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

static int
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

static int
fake_sync_before(void *ctx, void *b, const VideoCoreLostSink *lost)
{
   (void)b;
   (void)lost;
   Fake *f = (Fake *)ctx;
   ++f->syncBeforeCount;
   fake_op(f, FAKE_OP_SYNC_BEFORE, 0u);
   return VIDEO_SUBMIT_OK;
}

static int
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

static int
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
static uint64_t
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

static void
fake_log(void *ctx, const char *line)
{
   fake_log_append((Fake *)ctx, line);
}

static int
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

static struct VideoCoreOps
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

static int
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

static int
sink_convert(void *ctx, uint32_t src_bits)
{
   Fake *f = (Fake *)ctx;
   ++f->convertCount;
   f->convertBits = src_bits;
   return f->convertResult;
}

static void
sink_record(void *ctx, uint64_t fence)
{
   Fake *f = (Fake *)ctx;
   ++f->recordCount;
   f->recordedFence = fence;
   fake_op(f, FAKE_OP_RECORD, fence);
}

static int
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
static int
sink_native_copy(void *ctx, const struct VideoCoreNativeSrc *src)
{
   Fake *f = (Fake *)ctx;
   ++f->nativeCopyCount;
   fake_op(f, FAKE_OP_NATIVE_COPY, src ? src->size : 0u);
   return f->nativeCopyResult;
}

static int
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
static int
sink_chroma_fill(void *ctx)
{
   Fake *f = (Fake *)ctx;
   ++f->chromaFillCount;
   fake_op(f, FAKE_OP_CHROMA_FILL, 0u);
   return f->chromaFillResult;
}

static void
sink_lost(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason)
{
   (void)fence_value;
   (void)nt;
   Fake *f = (Fake *)ctx;
   ++f->lostCount;
   snprintf(f->lostReason, sizeof f->lostReason, "%s", reason);
}

static struct VideoCoreFrameSink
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
static struct VideoCoreFrameSink
fake_sink_legacy(Fake *f)
{
   struct VideoCoreFrameSink sink = fake_sink(f);
   sink.native_copy = sink_native_copy;
   sink.block_copy = sink_block_copy;
   return sink;
}

/* JPEG 类格式的结束帧要求色度填充回调（其余格式不调用，fake_sink 不带这一项）。 */
static struct VideoCoreFrameSink
fake_sink_jpeg(Fake *f)
{
   struct VideoCoreFrameSink sink = fake_sink(f);
   sink.chroma_fill = sink_chroma_fill;
   return sink;
}

/* ---- 公共层的解码器 ---- */

/* 一个解码器按给定格式与样本尺寸建好。ops 与两个节点句柄都由本文件填。 */
static void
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

/* h264-main 首帧的码流缓冲按向量数据的排法重建：切片的偏移处放起始码与 NAL 头
 * （首帧首片是 IDR）。首片另放真实的片头（向量里那一片 NAL 头之后的 8 个字节），
 * 其后到片尾填 0xAB。返回 malloc 的缓冲，调用方 free。 */
static uint8_t *
h264_main_frame0_stream(void)
{
   const uint32_t bytes = k_dump_h264_main_stream_bytes[0];
   const uint32_t slices = k_dump_h264_main_slice_count[0];
   uint8_t *stream = (uint8_t *)calloc(1, bytes);

   if (!stream)
      return NULL;
   /* 向量数据的片表按 [帧][片][sizeof (DXVA_Slice_H264_Short) 字节] 排成字节数组，
    * 整段一起取出再按片下标取（同 VideoDecoderState_test.cpp 的取法）。 */
   const DXVA_Slice_H264_Short *table =
      (const DXVA_Slice_H264_Short *)k_dump_h264_main_slices[0];
   for (uint32_t i = 0; i < slices; ++i) {
      const DXVA_Slice_H264_Short *s = &table[i];
      const uint32_t off = s->BSNALunitDataLocation;
      if (off + 4u > bytes)
         continue;
      stream[off] = 0u;
      stream[off + 1u] = 0u;
      stream[off + 2u] = 1u;
      stream[off + 3u] = (i == 0u) ? 0x65u : 0x41u;
      if (i == 0u && off + 12u <= bytes) {
         static const uint8_t head[8] = { 0x88u, 0x80u, 0x4Bu, 0xFFu,
                                          0xB8u, 0xF7u, 0x78u, 0x8Cu };
         memset(stream + off + 4u, 0xAB, s->SliceBytesInBuffer - 4u);
         memcpy(stream + off + 4u, head, sizeof head);
      }
   }
   return stream;
}

/* ---- 1. H.264 建与拆 ---- */

static void
test_h264_build_destroy(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.fence = 0u;
   f.submitResult = VIDEO_SUBMIT_OK;

   const uint32_t width = 1920u, height = 1088u;
   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, width, height,
                (uint32_t)DXGIF_NV12);

   /* 期望的块与字节数按寄存器库现算（与公共层建块同一组入口）。 */
   VCODEC_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   const uint32_t stride = (width + 15u) & ~15u;
   const uint32_t streamLen = d3d10umd_vidcaps::BitstreamBufferSize(width, height);
   CHECK(vcodec_layout(width, height, stride, 1u, streamLen, &layout, &lerr) ==
         VCODEC_LAYOUT_OK);

   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(core.built == 1);

   /* 次序：行缓冲，之后每个作业槽一块码流与一份私有表（四槽），最后是灰色
    * 错误参考面的亮度块与 colmv 块（H.264 只有 8 位，按 NV12 建）。 */
   struct VfmtLayout grayLayout;
   memset(&grayLayout, 0, sizeof grayLayout);
   vfmtComputeLayout(vfmtGetInfo(DXGIF_NV12), width, height, 1, 1, &grayLayout);
   const uint64_t grayLumaBytes =
      vfmtAlignUp(grayLayout.row_pitch * (uint64_t)grayLayout.aligned_height *
                     3u / 2u, 4096);
   const uint64_t grayColmvBytes =
      vfmtAlignUp(d3d10umd_viddec::H264ColmvBlockBytes(
                     layout.ColmvSize,
                     vcodec_layout_colmv_size(width, height, 16u, 0u)), 4096);
   CHECK(f.blockCount == 1u + 2u * (unsigned)JOB_SLOT_COUNT + 2u);
   if (f.blockCount == 1u + 2u * (unsigned)JOB_SLOT_COUNT + 2u) {
      CHECK(f.blocks[0].bytes == layout.RcbSize);
      CHECK(f.blocks[0].node == &g_node_home);
      for (unsigned i = 0; i < (unsigned)JOB_SLOT_COUNT; ++i) {
         CHECK(f.blocks[1u + 2u * i].bytes == layout.StreamSize);
         CHECK(f.blocks[2u + 2u * i].bytes == layout.Priv.Size);
         CHECK(f.blocks[1u + 2u * i].node == &g_node_home);
         CHECK(f.blocks[2u + 2u * i].node == &g_node_home);
      }
      /* 私有表的静态段由库的首写填过（CABAC 表非零）。 */
      bool nonzero = false;
      const uint8_t *priv = (const uint8_t *)f.blocks[2].host;
      for (uint64_t i = 0; i < f.blocks[2].bytes; ++i)
         nonzero = nonzero || priv[i] != 0u;
      CHECK(nonzero);
      /* 灰面块：亮度与色度在一块里，建时填过灰（8 位 NV12 每字节 128）。 */
      CHECK(f.blocks[9].bytes == grayLumaBytes);
      CHECK(f.blocks[9].node == &g_node_home);
      CHECK(f.blocks[10].bytes == grayColmvBytes);
      const uint8_t *gray = (const uint8_t *)f.blocks[9].host;
      if (gray != NULL) {
         bool allGray = true;
         for (uint64_t i = 0; i < f.blocks[9].bytes; ++i)
            allGray = allGray && gray[i] == 128u;
         CHECK(allGray);
      }
   }
   /* 建块之后作业槽环是初值。 */
   CHECK(core.ring.slot[0].busy == 0);

   VideoCoreDecDestroy(&core);
   /* 放块的次数等于建的次数；次序：先逆序放四个作业槽的块（第一个放的是最后
    * 一槽的私有表），行缓冲随后，灰面两块最后（colmv 在前、亮度在后）。 */
   CHECK(f.releaseCount == f.blockCount);
   if (f.releaseCount == f.blockCount) {
      CHECK(f.releasedVa[0] == f.blocks[2u * (unsigned)JOB_SLOT_COUNT].va);
      CHECK(f.releasedVa[f.releaseCount - 2u] == f.blocks[10].va);
      CHECK(f.releasedVa[f.releaseCount - 1u] == f.blocks[9].va);
   }
   CHECK(core.built == 0);
}

/* ---- 2. H.264 一帧：写表与库逐字节相同 ---- */

/* 一帧的输入按向量数据的首帧填。pic、qm 与片表都是本帧的副本（公共层按解码器的
 * 格式解释它们，H.264 的片表就地改排）。 */
static void
h264_frame0_input(VideoCoreFrameIn *in, DXVA_PicParams_H264 *pic, DXVA_Qmatrix_H264 *qm,
                  DXVA_Slice_H264_Short *slices)
{
   memcpy(pic, k_dump_h264_main_pic[0], sizeof *pic);
   memcpy(qm, k_dump_h264_main_qm[0], sizeof *qm);
   memcpy(slices, k_dump_h264_main_slices[0],
          (size_t)k_dump_h264_main_slice_count[0] * sizeof *slices);

   memset(in, 0, sizeof *in);
   in->slot = 0u;
   in->frame = 0u;
   in->stream_bytes = k_dump_h264_main_stream_bytes[0];
   in->slice_cap = k_dump_h264_main_slice_count[0];
   in->pic = pic;
   in->qm = qm;
   in->slices = slices;
   FrameBuffersInit(in->buffers);
   FrameBuffersRecord(in->buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_H264));
   FrameBuffersRecord(in->buffers, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                      (uint32_t)sizeof(DXVA_Qmatrix_H264));
   FrameBuffersRecord(in->buffers, BUFFER_SLICE_CONTROL,
                      k_dump_h264_main_slice_count[0] *
                         (uint32_t)sizeof(DXVA_Slice_H264_Short));
   FrameBuffersRecord(in->buffers, BUFFER_BITSTREAM, in->stream_bytes);
}

/* 把首帧的码流写进第 slot 个作业槽的码流块（建块的次序：行缓冲之后每槽两块）。 */
static void
h264_write_stream(Fake *f, uint32_t slot, const uint8_t *stream, uint32_t bytes)
{
   const unsigned idx = 1u + 2u * slot;
   CHECK(idx < f->blockCount);
   CHECK(f->blocks[idx].bytes >= bytes);
   if (idx < f->blockCount && f->blocks[idx].host && f->blocks[idx].bytes >= bytes)
      memcpy(f->blocks[idx].host, stream, bytes);
}

static void
test_h264_one_frame(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.fence = 0u;
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (!stream) {
      VideoCoreDecDestroy(&core);
      return;
   }
   h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);

   /* 建解码器时四个作业槽各写过一次私有表的静态段（四次映射）；本帧只映射码流块
    * 与私有表，故按差值核。结束帧按片表就地改排码流与片表，直接调库的那一路另用
    * 一份未改排的片表副本（码流缓冲 stream 本身没被改：写进块的是它的副本）。 */
   const unsigned mapsBefore = f.mapCount;
   const unsigned unmapsBefore = f.unmapCount;
   DXVA_Slice_H264_Short slices0[4];
   memcpy(slices0, slices, sizeof slices0);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);

   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(o.stage != NULL && strcmp(o.stage, "EndFrame") == 0);
   /* 好帧没有片头错误。 */
   CHECK(o.slice_errors == 0u);
   CHECK(o.slice_severe == 0u);
   CHECK(o.missing_mbs == 0u);
   CHECK(f.submitCount == 1u);
   CHECK(f.syncBeforeCount == 1u);
   CHECK(f.syncAfterCount == 1u);
   CHECK(f.mapCount - mapsBefore == 2u);   /* 码流块与私有表各一次 */
   CHECK(f.unmapCount - unmapsBefore == 2u);
   /* 映射用法：码流块是"读+写+UNSYNCHRONIZED"，私有表是"写+UNSYNCHRONIZED"，两类都
    * 走缓冲映射。UNSYNCHRONIZED 必须落在 gallium 的 1u<<5 位（1u<<2 在 gallium 里是
    * DIRECTLY）：公共层不包含 gallium 的头，位序对齐之后回调才能把值原样交给
    * pipe->buffer_map，否则丢的是"不等待也不换 BO"，建块时登记的 32 位地址会失效。 */
   if (f.mapCount - mapsBefore == 2u) {
      CHECK(f.mapKind[mapsBefore] == (uint32_t)VCORE_MAP_BUFFER);
      CHECK(f.mapUsage[mapsBefore] ==
            (uint32_t)(VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED));
      CHECK((f.mapUsage[mapsBefore] & (1u << 5)) != 0u);
      CHECK(f.mapKind[mapsBefore + 1u] == (uint32_t)VCORE_MAP_BUFFER);
      CHECK(f.mapUsage[mapsBefore + 1u] ==
            (uint32_t)(VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED));
      CHECK((f.mapUsage[mapsBefore + 1u] & (1u << 5)) != 0u);
   }
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == f.submittedFence);
   CHECK(f.convertCount == 0u);  /* NV12 不是紧凑区，不转换 */

   /* 表面号表写回：当前帧记已提交。 */
   const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
   CHECK(core.h264_table.entry[cur].used);
   CHECK(core.h264_table.entry[cur].committed);

   /* 写表与库对同一输入的结果逐字节相同。组库输入的每一项按公共层同一口径取：
    * 表面号表在空表上记入当前帧（地址取输出目标与公共层建的那一块 colmv）、布局
    * 项取输出目标的行距与对齐高度、码流按片表改排。改排与表面表是纯逻辑头
    * （VideoDecoderState.h），本测试核的是公共层把这些值接到库的接点上。 */
   SurfaceTable table;
   SurfaceTableInit(table);
   const uint32_t colmv_va = (uint32_t)core.colmv[cur].va;
   CHECK(colmv_va != 0u);

   /* 码流的可映射字节数：按 16 向上对齐，不超过码流块，不小于本帧字节数。 */
   uint64_t stream_map_bytes = ((uint64_t)in.stream_bytes + 15u) & ~15ull;
   if (stream_map_bytes > f.blocks[1].bytes)
      stream_map_bytes = f.blocks[1].bytes;
   if (stream_map_bytes < in.stream_bytes)
      stream_map_bytes = in.stream_bytes;

   const H264FrameBuild fb = BuildH264FrameInput(
      pic, slices0, k_dump_h264_main_slice_count[0], stream, in.stream_bytes,
      stream_map_bytes, TARGET_LUMA, colmv_va, table, 320u, 256u);
   CHECK(fb.verdict == H264_BUILD_OK);

   /* 私有表按建块时的做法先写一次静态段（与本帧写进去的那一块同长度）。 */
   uint8_t *priv = (uint8_t *)calloc(1, (size_t)f.blocks[2].bytes);
   CHECK(priv != NULL);
   if (priv) {
      VCODEC_H264_ERROR perr;
      memset(&perr, 0, sizeof perr);
      CHECK(vcodec_h264_priv_init(priv, (uint32_t)f.blocks[2].bytes, &perr) ==
            VCODEC_H264_OK);
   }

   VCODEC_H264_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pic = &pic;
   lin.Qm = &qm;
   lin.Slices = slices0;
   lin.SliceCount = k_dump_h264_main_slice_count[0];
   lin.StreamGpu = (uint32_t)f.blocks[1].va;
   lin.StreamCpu = (const uint8_t *)stream;
   lin.StreamLength = fb.pack.bytes;
   lin.StreamCapacity = (uint32_t)stream_map_bytes;
   lin.Surfaces = (const VCODEC_H264_SURFACE *)&fb.entries[0];
   lin.OutputStride = fb.layout.output_stride;
   lin.OutputHeight = fb.layout.output_height;
   lin.PrivGpu = (uint32_t)f.blocks[2].va;
   lin.PrivCpu = priv;
   lin.RcbGpu = (uint32_t)f.blocks[0].va;
   lin.ResvStart = fb.layout.resv_start;
   lin.ResvSize = fb.layout.resv_size;
   lin.TimeoutThreshold = 0u;
   /* 灰色错误参考面与公共层同一口径（块的地址取公共层建的那一块）。 */
   VCODEC_H264_SURFACE gray_in;
   memset(&gray_in, 0, sizeof gray_in);
   gray_in.LumaGpu = (uint32_t)core.gray_luma.va;
   gray_in.ColmvGpu = (uint32_t)core.gray_colmv.va;
   gray_in.ColmvValid = 1u;
   lin.GrayErrorSurface = &gray_in;

   RKG_VID_SUB_PRIV want;
   VCODEC_H264_ERROR err;
   memset(&want, 0, sizeof want);
   memset(&err, 0, sizeof err);
   const uint32_t br = vcodec_h264_build(&lin, &want, NULL, &err);
   CHECK(br == VCODEC_H264_OK);
   if (br == VCODEC_H264_OK) {
      const bool same = memcmp(&f.table, &want, sizeof want) == 0;
      CHECK(same);
      if (!same) {
         const uint8_t *a = (const uint8_t *)&f.table;
         const uint8_t *b = (const uint8_t *)&want;
         unsigned shown = 0;
         for (uint32_t i = 0; i < (uint32_t)sizeof want && shown < 8u; ++i) {
            if (a[i] != b[i]) {
               fprintf(stderr, "  offset %u: submitted 0x%02X direct 0x%02X\n", i,
                       a[i], b[i]);
               ++shown;
            }
         }
      }
   }

   free(priv);
   free(stream);
   VideoCoreDecDestroy(&core);
}

/* 片头核对与码流尾部的清零：好帧、slice_type 改成 10 的坏帧、片表多报字节的坏帧、场图
 * 与 MBAFF 各走一遍结束帧。坏帧正常提交，写进单元的表与好帧逐字节相同，只多一行原因；
 * reg016 为 304（298 按 16 对齐）。码流块预填 0xEE：对齐补零的 [298, 304) 被清 0，
 * 304 起不动（作业槽的尾部不留本帧的数据）。 */
static void
test_h264_slice_errors(void)
{
   enum { CASE_GOOD, CASE_TYPE, CASE_CUT, CASE_FIELD, CASE_MBAFF, CASE_COUNT };
   RKG_VID_SUB_PRIV good;
   memset(&good, 0, sizeof good);
   for (unsigned c = 0; c < CASE_COUNT; ++c) {
      Fake f;
      memset(&f, 0, sizeof f);
      f.fence = 0u;
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      uint8_t *stream = h264_main_frame0_stream();
      uint8_t *host = (uint8_t *)f.blocks[1].host;
      CHECK(stream != NULL && host != NULL);
      if (!stream || !host) {
         free(stream);
         VideoCoreDecDestroy(&core);
         return;
      }
      if (c == CASE_TYPE)
         stream[4] = 0x8Bu;   /* slice_type 10 */
      memset(host, 0xEE, 1024u);
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);

      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      VideoCoreFrameIn in;
      h264_frame0_input(&in, &pic, &qm, slices);
      if (c == CASE_CUT)
         slices[0].SliceBytesInBuffer += 100u;
      if (c == CASE_FIELD || c == CASE_MBAFF) {
         /* 帧高改成 16 个宏块行（场图要求偶数行），不超过输出目标的 256 行 */
         pic.frame_mbs_only_flag = 0u;
         pic.wFrameHeightInMbsMinus1 = 15u;
         pic.field_pic_flag = c == CASE_FIELD ? 1u : 0u;
         pic.MbaffFrameFlag = c == CASE_MBAFF ? 1u : 0u;
      }
      const VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);

      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(f.submitCount == 1u);
      CHECK(o.missing_mbs == 0u);
      if (c == CASE_GOOD)
         good = f.table;
      if (c == CASE_TYPE || c == CASE_CUT) {
         CHECK(memcmp(&f.table, &good, sizeof good) == 0);
         CHECK(o.slice_errors == (c == CASE_TYPE ? VCODEC_H264_SLICE_ERR_TYPE
                                                 : VCODEC_H264_SLICE_ERR_CUT));
         CHECK(o.slice_severe == (c == CASE_TYPE ? 1u : 0u));
      } else {
         CHECK(o.slice_errors == 0u);
         CHECK(o.slice_severe == 0u);
      }
      uint32_t length = 0u;
      for (uint32_t i = 0; i < f.table.Count; ++i)
         if (f.table.Entry[i].Reg == 0x040u)
            length = f.table.Entry[i].Value;
      CHECK(length == 304u);
      bool zero = true;
      for (uint32_t i = 298u; i < 304u; ++i)
         zero = zero && host[i] == 0u;
      CHECK(zero);
      CHECK(host[297] == 0xABu);
      /* 对齐处之后不动：作业槽的尾部保持预填值，正常帧的作业槽内容与改前相同 */
      CHECK(host[304] == 0xEEu);
      CHECK(host[368] == 0xEEu);

      free(stream);
      VideoCoreDecDestroy(&core);
   }
}

/* ---- 3. 提交失败 ---- */

static void
test_h264_submit_failure(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_FAILED;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (!stream) {
      VideoCoreDecDestroy(&core);
      return;
   }
   h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);

   CHECK(o.result == VIDEO_DEC_FAILED);
   CHECK(o.stage != NULL && strcmp(o.stage, "Submit") == 0);
   CHECK(f.submitCount == 1u);
   CHECK(f.recordCount == 0u);   /* 没提交成功，不记栅栏值 */

   /* 表面号表不写回。 */
   const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
   CHECK(!core.h264_table.entry[cur].used);
   CHECK(!core.h264_table.entry[cur].committed);

   /* 一行日志：格式串与公共层抽出之前相同（置"等 IDR 帧"那一行）。 */
   CHECK(f.logCount == 1u);
   CHECK(strcmp(f.logText,
                "video: EndFrame h264 waits for an IDR frame (object=video decoder "
                "field=recovery value=wait reason=submit)\n") == 0);

   free(stream);
   VideoCoreDecDestroy(&core);
}

/* ---- 4. 设备丢失 ---- */

static void
test_device_lost(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   /* 栅栏读到饱和值：开始帧选槽按设备丢失返回。 */
   f.fence = UINT64_MAX;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   uint32_t slot = 0u;
   uint64_t waitFence = 0u;
   const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
   CHECK(r == -ENODEV);
   CHECK(waitFence == UINT64_MAX);
   CHECK(f.lostCount == 1u);
   CHECK(strcmp(f.lostReason, "video-fence") == 0);

   /* 拆时的 CPU 等待也按设备丢失回（饱和值不拿来等，这里环里没有在途作业）。 */
   VideoCoreDecDestroy(&core);
   CHECK(f.waitCount == 0u);
}

/* ---- 5. HEVC 参考缺失：错误参考是解码器自有的灰色表面 ----
 *
 * 开发板实测（VLC 播 HEVC Main10、拖动进度条后）：
 * EndFrame hevc 的首帧行是 "slot=0 frame=43 ... missing=0x0 surface=4
 * bits=10 compact=1"，随后两行 "references not in the surface table
 * (field=RefPicList count=2 first=25 frame=43)" 与 "missing references
 * replaced by the error reference (field=MissingRefs value=0xC frame=43)"。
 * 本用例以 hevc-main10 向量段的首帧（320×240 的 IDR）为底，按这些实测值改
 * RefPicList（两个号不在表面号表里，位图 0xC）与 CurrPic（号 4）：没有可用
 * 参考，错误参考应是灰面（error_ref=gray，reg132 是灰面的地址）。
 */
static void
test_hevc_missing_gray(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.fence = 0u;
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10, 320u,
                240u, (uint32_t)DXGIF_P010);
   /* Main10 的输出是 P010 的紧凑区（10 位码流）：行距与对齐高度取该布局。
    * decoder_init 给的是 H.264 的默认目标，这里改掉。紧凑行距 =
    * align(ceil(320 × 10 / 8), 256) = 512。 */
   f.targetDxgi = (uint32_t)DXGIF_P010;
   f.targetCompact = 1;
   f.targetStride = 512u;
   f.targetHeightAligned = 256u;
   CHECK(VideoCoreDecBuild(&core) == 0);

   /* 灰面按 10 位建：RK 紧凑 10 位一行是低位在前的位串，值 512 的第 9 位
    * 周期出现，首 5 字节是 00 02 08 20 80。亮度块在四槽的码流与私有表之后。 */
   const unsigned grayLumaIdx = 1u + 2u * (unsigned)JOB_SLOT_COUNT;
   CHECK(f.blockCount > grayLumaIdx);
   const uint8_t *gray = (const uint8_t *)f.blocks[grayLumaIdx].host;
   const uint64_t grayVa = f.blocks[grayLumaIdx].va;
   if (gray != NULL) {
      static const uint8_t gray10[5] = { 0x00u, 0x02u, 0x08u, 0x20u, 0x80u };
      CHECK(memcmp(gray, gray10, 5) == 0);
   }

   /* 首帧（IDR）：码流与片表照向量数据，RefPicList 按开发板实测改成两个不在
    * 表里的号（25、26），CurrPic 的号改成 4。 */
   DXVA_PicParams_HEVC pic;
   memcpy(&pic, k_dump_hevc_main10_320x240_pic[0], sizeof pic);
   for (uint32_t i = 0u; i < 15u; ++i)
      pic.RefPicList[i].bPicEntry = 0xFFu;
   pic.RefPicList[2].bPicEntry = 25u;
   pic.RefPicList[3].bPicEntry = 26u;
   pic.CurrPic.bPicEntry = 4u;

   DXVA_Slice_HEVC_Short slice;
   memcpy(&slice, k_dump_hevc_main10_320x240_slices[0][0], sizeof slice);
   const uint32_t bytes = k_dump_hevc_main10_320x240_stream_bytes[0];

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 43u;
   in.stream_bytes = bytes;
   in.slice_cap = 1u;
   in.pic = &pic;
   in.qm = NULL;
   in.slices = &slice;
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_HEVC));
   FrameBuffersRecord(in.buffers, BUFFER_SLICE_CONTROL,
                      (uint32_t)sizeof(DXVA_Slice_HEVC_Short));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, bytes);

   /* 码流写进第 0 槽的码流块（建块的次序：行缓冲之后每槽两块）。 */
   const unsigned streamIdx = 1u;
   CHECK(f.blocks[streamIdx].bytes >= bytes);
   if (f.blocks[streamIdx].host && f.blocks[streamIdx].bytes >= bytes)
      memcpy(f.blocks[streamIdx].host,
             k_dump_hevc_main10_320x240_stream_data +
                k_dump_hevc_main10_320x240_stream_off[0], bytes);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);

   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);

   /* 两行参考缺失的日志：组表面表时发现两个号不在表里；库把缺失槽换成错误
    * 参考，选中的是灰面（error_ref=gray）。 */
   CHECK(strstr(f.logText, "hevc references not in the surface table "
                           "(object=video decoder field=RefPicList count=2 "
                           "first=25 frame=43") != NULL);
   CHECK(strstr(f.logText, "hevc missing references replaced by the error "
                           "reference (object=video decoder field=MissingRefs "
                           "value=0xC frame=43; error_ref=gray)") != NULL);

   /* 提交回调收到的写表：reg132 是灰面的地址。 */
   const RKG_VID_REG_ENTRY *errRef = NULL;
   for (uint32_t i = 0u; i < f.table.Count; ++i) {
      if (f.table.Entry[i].Reg == VDPU381_REG_ERROR_REF_BASE) {
         errRef = &f.table.Entry[i];
         break;
      }
   }
   CHECK(errRef != NULL);
   if (errRef)
      CHECK(errRef->Value == grayVa);

   /* 表面号表写回：HEVC 的表面号表在 fmt 里（本测试不访问它），以提交成功与
    * 上面两行日志为准。 */
   CHECK(f.recordCount == 1u);

   VideoCoreDecDestroy(&core);
}

/* ---- 6. AV1 建块 ---- */

static void
test_av1_build(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   const uint32_t width = 1920u, height = 1080u;
   const uint32_t dxgi = (uint32_t)DXGIF_NV12;
   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, width, height,
                dxgi);

   /* 期望的字节数按寄存器库与 VideoAv1State.h 的同一组入口算。 */
   const uint32_t streamLen = d3d10umd_vidcaps::BitstreamBufferSize(width, height);
   struct VfmtLayout surf;
   memset(&surf, 0, sizeof surf);
   vfmtComputeLayout(vfmtGetInfo(dxgi), width, height, 1, 1, &surf);
   VCODEC_AV1_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   const uint32_t lr = vcodec_av1_layout(
      width, height, d3d10umd_vidav1::BitDepthForOutput(dxgi),
      d3d10umd_vidav1::MaxTileCols(width), d3d10umd_vidav1::PpFormatForOutput(dxgi),
      (uint32_t)surf.row_pitch, surf.aligned_height, streamLen, &layout, &lerr);
   CHECK(lr == VCODEC_AV1_LAYOUT_OK);

   CHECK(VideoCoreDecBuild(&core) == 0);
   /* 四个作业槽只有码流块，另有解码器级块与每作业块。 */
   CHECK(f.blockCount == (unsigned)JOB_SLOT_COUNT + 2u);
   if (f.blockCount == (unsigned)JOB_SLOT_COUNT + 2u) {
      for (unsigned i = 0; i < (unsigned)JOB_SLOT_COUNT; ++i) {
         CHECK(f.blocks[i].bytes == streamLen);
         CHECK(f.blocks[i].bytes == layout.StreamSize);
      }
      CHECK(f.blocks[JOB_SLOT_COUNT].bytes == layout.Dec.Size);
      CHECK(f.blocks[JOB_SLOT_COUNT + 1u].bytes == layout.Job.Size);
   }
   /* 建解码器时写一行 AV1 的布局（对象、宽高、位深与各块字节数）。 */
   CHECK(f.logCount == 1u);
   CHECK(strstr(f.logText, "video: CreateVideoDecoder AV1 1920x1080 bitDepth=8") !=
         NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* ---- 6. 旧格式（VDPU121）建与拆 ---- */

/* 旧格式的作业就落在主上下文上：两份节点句柄指同一处。 */
static void
legacy_decoder_init(Fake *f, struct VideoCoreDecoder *core, uint32_t codec,
                    uint32_t width, uint32_t height)
{
   decoder_init(f, core, codec, width, height, (uint32_t)DXGIF_NV12);
   core->node_job = core->node_home;
}

/* 一组旧格式的建块期望：四个作业槽各一块码流（H.264 的公式）与一块辅助块，
 * segmapBytes、directMvBytes 非 0 时另有一块解码器级的。 */
static void
legacy_expect_blocks(Fake *f, uint32_t width, uint32_t height,
                     uint32_t segmapBytes, uint32_t directMvBytes)
{
   const uint32_t streamLen = d3d10umd_vidcaps::BitstreamBufferSize(width, height);
   CHECK(f->blockCount == 2u * (unsigned)JOB_SLOT_COUNT +
                             (segmapBytes ? 1u : 0u) + (directMvBytes ? 1u : 0u));
   if (f->blockCount == 2u * (unsigned)JOB_SLOT_COUNT +
                            (segmapBytes ? 1u : 0u) + (directMvBytes ? 1u : 0u)) {
      for (unsigned i = 0; i < (unsigned)JOB_SLOT_COUNT; ++i) {
         CHECK(f->blocks[2u * i].bytes == streamLen);
         CHECK(f->blocks[2u * i + 1u].bytes == d3d10umd_vidlegacy::LEGACY_AUX_SIZE);
         CHECK(f->blocks[2u * i].node == &g_node_home);
      }
      /* 辅助块没有静态首写：建块之后没有一次 CPU 映射，内容保持清 0。 */
      CHECK(f->mapCount == 0u);
      if (segmapBytes)
         CHECK(f->blocks[2u * (unsigned)JOB_SLOT_COUNT].bytes == segmapBytes);
      if (directMvBytes)
         CHECK(f->blocks[2u * (unsigned)JOB_SLOT_COUNT +
                         (segmapBytes ? 1u : 0u)].bytes == directMvBytes);
   }
   /* 建解码器时写一行布局（格式标记、宽高与各块字节数）。 */
   CHECK(f->logCount == 1u);
   if (f->logCount == 1u) {
      /* 原生块的大小取参考实现第 1 节的布局值。 */
      CHECK(strstr(f->logText, "video: CreateVideoDecoder") == f->logText);
      char want[128];
      snprintf(want, sizeof want, "%ux%u native=", width, height);
      CHECK(strstr(f->logText, want) != NULL);
   }
}

static void
test_legacy_build_mpeg2(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* MPEG-2 1920×1080：四个作业槽各有码流块与辅助块，没有原生块、分段图与直接
    * 模式缓冲（布局值取参考实现第 1 节：FrameSize 3,133,440）。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1920u,
                       1080u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(core.built == 1);
   legacy_expect_blocks(&f, 1920u, 1080u, 0u, 0u);
   CHECK(strstr(f.logText, "native=3133440 segmap=0 directMv=0 aux=4096") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
   CHECK(core.built == 0);
}

static void
test_legacy_build_vp8(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* VP8 176×144：另有一块分段图（脚本：SegmapSize 64，FrameSize 40,960）。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP8, 176u, 144u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   legacy_expect_blocks(&f, 176u, 144u, 64u, 0u);
   CHECK(strstr(f.logText, "native=40960 segmap=64 directMv=0 aux=4096") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

static void
test_legacy_build_mpeg4(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* MPEG-4 720×576：另有一块直接模式缓冲（脚本：DirectMvSize 25,920，FrameSize
    * 622,592）。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 720u,
                       576u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   legacy_expect_blocks(&f, 720u, 576u, 0u, 25920u);
   CHECK(strstr(f.logText, "native=622592 segmap=0 directMv=25920 aux=4096") !=
         NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

static void
test_legacy_build_oversize(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* 1936×1088 越出布局的宽上界：建立失败，一行原因（字段 size、原因码 SIZE），
    * 此时还没有建任何块。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1936u,
                       1088u);
   CHECK(VideoCoreDecBuild(&core) != 0);
   CHECK(core.built == 0);
   CHECK(f.blockCount == 0u);
   CHECK(f.releaseCount == 0u);
   CHECK(f.logCount == 1u);
   if (f.logCount == 1u) {
      CHECK(strstr(f.logText, "vcodec_vdpu121_layout rejected") != NULL);
      CHECK(strstr(f.logText, "field=size value=1936x1088 code=SIZE") != NULL);
   }
}

static void
test_legacy_node_check(void)
{
   /* 旧格式要求作业上下文与主上下文是同一份：不同时拒绝（字段 node_job）。 */
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1920u, 1080u,
                (uint32_t)DXGIF_NV12);   /* node_job 是另一份 */
   CHECK(VideoCoreDecBuild(&core) != 0);
   CHECK(core.built == 0);
   CHECK(f.logCount == 1u);
   if (f.logCount == 1u)
      CHECK(strstr(f.logText, "field=node_job") != NULL);

   /* AV1 相反：两份相同的时候拒绝（字段 node2，原有判定不变）。 */
   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, 1920u,
                1080u, (uint32_t)DXGIF_NV12);
   core2.node_job = core2.node_home;
   CHECK(VideoCoreDecBuild(&core2) != 0);
   CHECK(core2.built == 0);
   CHECK(f2.logCount == 1u);
   if (f2.logCount == 1u)
      CHECK(strstr(f2.logText, "field=node2") != NULL);
}

static void
test_legacy_heap_bytes(void)
{
   /* 六种旧格式不再回 -1：值等于"辅助块 × 4 + 码流块 × 4 + 解码器级块 +
    * 128 × FrameSize"。原生块的大小、分段图与直接模式缓冲按 LegacyBlockSizes
    * 现算（与建解码器同一入口），其中 176×144 的分段图 64、720×576 的直接模式
    * 缓冲 25,920 与 1920×1080 的 FrameSize 3,133,440 是参考实现第 1 节的值。 */
   const uint32_t codecs[6] = {
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2,
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG1,
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2AND1,
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP,
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_ASP,
      (uint32_t)d3d10umd_vidcaps::CODEC_VP8,
   };
   for (unsigned c = 0; c < 6u; ++c) {
      const uint32_t width = 1920u, height = 1080u;
      const d3d10umd_vidlegacy::LegacyBlocksResult bs =
         d3d10umd_vidlegacy::LegacyBlockSizes((d3d10umd_vidcaps::Codec)codecs[c],
                                              width, height);
      CHECK(bs.status == d3d10umd_vidlegacy::LEGACY_BLOCKS_OK);
      const uint32_t streamLen = d3d10umd_vidcaps::BitstreamBufferSize(width, height);
      const uint64_t want =
         ((uint64_t)streamLen + bs.sizes.auxSize) * JOB_SLOT_COUNT +
         bs.sizes.segmapSize + bs.sizes.directMvSize +
         (uint64_t)VCODEC_VDPU121_MAX_SURFACES * bs.sizes.frameSize;

      uint64_t bytes = 0u;
      CHECK(VideoCoreDecHeapBytes(codecs[c], width, height, (uint32_t)DXGIF_NV12, 3u,
                                  &bytes) == 0);
      CHECK(bytes == want);

      /* 原生缓冲不按 max_dpb（按 128 个号取上界），输出格式不进算式。 */
      uint64_t bytes2 = 0u;
      CHECK(VideoCoreDecHeapBytes(codecs[c], width, height, (uint32_t)DXGIF_NV12, 127u,
                                  &bytes2) == 0);
      CHECK(bytes2 == bytes);
      CHECK(VideoCoreDecHeapBytes(codecs[c], width, height, (uint32_t)DXGIF_P010, 3u,
                                  &bytes2) == 0);
      CHECK(bytes2 == bytes);
   }

   /* 脚本值的抽查：VP8 176×144 含 64 字节分段图，MPEG-4 720×576 含 25,920 字节
    * 直接模式缓冲。 */
   uint64_t bytes = 0u;
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_VP8, 176u, 144u,
                               (uint32_t)DXGIF_NV12, 3u, &bytes) == 0);
   CHECK(bytes ==
         ((uint64_t)d3d10umd_vidcaps::BitstreamBufferSize(176u, 144u) + 4096u) *
            JOB_SLOT_COUNT +
            64u + (uint64_t)VCODEC_VDPU121_MAX_SURFACES * 40960u);
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 720u,
                               576u, (uint32_t)DXGIF_NV12, 3u, &bytes) == 0);
   CHECK(bytes ==
         ((uint64_t)d3d10umd_vidcaps::BitstreamBufferSize(720u, 576u) + 4096u) *
            JOB_SLOT_COUNT +
            25920u + (uint64_t)VCODEC_VDPU121_MAX_SURFACES * 622592u);

   /* 越界回非 0；四种已上板格式照旧回块清单的大小。 */
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1936u, 1088u,
                               (uint32_t)DXGIF_NV12, 3u, &bytes) != 0);
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                               (uint32_t)DXGIF_NV12, 3u, &bytes) == 0);
   CHECK(bytes != 0u);
}

static void
test_legacy_native_release(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* VP8 176×144（脚本：FrameSize 40,960）：按表面号懒建两块原生缓冲，重复的号
    * 重用已建的块，越界号拒绝；拆时放块的次数等于建的次数。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP8, 176u, 144u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;   /* 8 个作业槽块 + 1 块分段图 */

   CHECK(VideoCoreDecLegacyNativeFor(&core, 5u) == 0);
   CHECK(f.blockCount == base + 1u);
   CHECK(f.blocks[base].bytes == 40960u);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 9u) == 0);
   CHECK(f.blockCount == base + 2u);
   CHECK(f.blocks[base + 1u].bytes == 40960u);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 5u) == 0);
   CHECK(f.blockCount == base + 2u);     /* 同一号重用已建的块 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 128u) != 0);
   CHECK(f.blockCount == base + 2u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   /* 不是旧格式解码器：拒绝，不建块。 */
   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core2) == 0);
   const unsigned base2 = f2.blockCount;
   CHECK(VideoCoreDecLegacyNativeFor(&core2, 3u) != 0);
   CHECK(f2.blockCount == base2);
   VideoCoreDecDestroy(&core2);
   CHECK(f2.releaseCount == f2.blockCount);
}

static void
test_legacy_surface_forget(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1920u,
                       1080u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;

   /* 懒建 7 号的原生缓冲：块的 32 位地址记进表面表（提交之前库要按表项核对）。 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 7u) == 0);
   CHECK(f.blockCount == base + 1u);
   const uint64_t nativeVa = f.blocks[base].va;

   /* 按号清项：清掉的项不再有表项，再清一次没有可清的；原生块保留（同一号再作
    * 当前帧时重用已建的块，并重记表项）。 */
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 1);
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 0);
   CHECK(f.blockCount == base + 1u);     /* 原生块没有放 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 7u) == 0);
   CHECK(f.blockCount == base + 1u);     /* 重用，没有新块 */
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 1);

   /* 按亮度地址清项对旧格式解码器不改表：先重记表项（7 号再作当前帧一次），给了
    * 原生块的地址也清不到（清了的话，下面的按号清项就找不到这一项）。 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 7u) == 0);
   VideoCoreDecSurfaceClearLuma(&core, nativeVa, "test");
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 1);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 7u) == 0);
   VideoCoreDecSurfaceClearLuma(&core, 0x30000000u, "test");
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 1);

   /* 没有表项的号、越界的号与非旧格式解码器：没有可清的。 */
   CHECK(VideoCoreDecLegacyForget(&core, 3u) == 0);
   CHECK(VideoCoreDecLegacyForget(&core, 128u) == 0);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core2) == 0);
   CHECK(VideoCoreDecLegacyForget(&core2, 3u) == 0);
   VideoCoreDecDestroy(&core2);
   CHECK(f2.releaseCount == f2.blockCount);
}

/* ---- 7. 旧格式（VDPU121）的结束帧 ---- */

/* tcela-6.bits 第一个序列头的两张矩阵（码流次序 = Z 字形次序；与 vcodec_mpeg2_test.c
 * 的 Q1 输入同源），脚本生成，不手改。 */
static const uint16_t tcela6_intra_zz[64] = { 8, 16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27, 27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29, 29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34, 35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83 };
static const uint16_t tcela6_inter_zz[64] = { 16, 17, 17, 19, 18, 19, 20, 20, 20, 20, 22, 21, 22, 21, 22, 23, 23, 24, 23, 24, 23, 25, 25, 26, 25, 26, 24, 25, 26, 26, 27, 27, 28, 27, 27, 26, 28, 29, 29, 30, 29, 29, 28, 31, 31, 32, 31, 32, 30, 33, 34, 33, 34, 33, 36, 35, 36, 35, 38, 39, 38, 41, 40, 43 };

/* vp80-00-comprehensive-001.ivf 第 0 帧（关键帧）与第 1 帧，原样取自 IVF 帧载荷，
 * 脚本生成，不手改（与 vcodec_vp8_test.c 的同名数组同源）。 */
static const uint8_t vp8_001_f0[664] = {
   0x50, 0x1D, 0x00, 0x9D, 0x01, 0x2A, 0xB0, 0x00, 0x90, 0x00, 0x00, 0x07, 0x08, 0x85, 0x85, 0x88,
   0x85, 0x84, 0x88, 0x02, 0x02, 0x03, 0x55, 0xD2, 0x82, 0xF1, 0x8E, 0xD1, 0x00, 0x13, 0xEE, 0x83,
   0x17, 0x70, 0xD0, 0xF8, 0x34, 0xDC, 0x9E, 0x9A, 0x6F, 0x7A, 0x6B, 0xB0, 0x26, 0x33, 0xF7, 0xE1,
   0xBA, 0x59, 0xEF, 0x1E, 0x97, 0xE6, 0xC4, 0x4E, 0x49, 0x72, 0x22, 0x6D, 0x72, 0x1A, 0xEB, 0x53,
   0x48, 0x32, 0x3A, 0x22, 0x44, 0x5A, 0x61, 0xC5, 0x1F, 0xD8, 0xB2, 0xF3, 0x3C, 0xB6, 0x40, 0x7B,
   0x7B, 0x83, 0x74, 0xB8, 0x56, 0xFB, 0xDC, 0xAC, 0x00, 0x01, 0x55, 0xFC, 0x9D, 0xDA, 0x9C, 0x5F,
   0xF0, 0xFE, 0x7A, 0xF1, 0xC4, 0x9A, 0xA9, 0x04, 0x0A, 0xFD, 0x51, 0xE2, 0xCA, 0x64, 0x57, 0xDA,
   0x5C, 0x0C, 0x16, 0x95, 0x54, 0x79, 0x48, 0xDC, 0x2C, 0x26, 0xF9, 0x27, 0x52, 0x1F, 0xC2, 0xD6,
   0x6E, 0xDC, 0xA6, 0xAE, 0x95, 0x02, 0xFF, 0xAF, 0xA7, 0xDD, 0xA1, 0xB1, 0x7E, 0x03, 0x8D, 0x98,
   0x14, 0x6C, 0x80, 0x39, 0x86, 0x65, 0x13, 0x33, 0xAD, 0xDC, 0x2E, 0x84, 0xAA, 0xA8, 0xAA, 0xE4,
   0x93, 0x10, 0x18, 0xCA, 0x31, 0xE8, 0xA2, 0x1B, 0x49, 0x9E, 0xC0, 0xE2, 0x94, 0xC6, 0x80, 0x70,
   0xE0, 0xF8, 0x41, 0x91, 0x92, 0xC4, 0xAB, 0xF1, 0x46, 0xDE, 0x8B, 0xFE, 0x3C, 0x3E, 0x2D, 0xC0,
   0xB4, 0x90, 0xC3, 0x62, 0xEF, 0xC7, 0xFB, 0x8F, 0xE0, 0x13, 0x79, 0x0F, 0x52, 0x64, 0xFB, 0x2B,
   0x65, 0x17, 0x6F, 0x25, 0x2A, 0x9C, 0xFB, 0x98, 0x86, 0xB4, 0x09, 0x8B, 0x37, 0x67, 0x54, 0x32,
   0x7E, 0xCC, 0x07, 0xFF, 0xB4, 0x15, 0xD0, 0x11, 0x30, 0x2E, 0x0F, 0x12, 0xC9, 0xFF, 0xFD, 0x9B,
   0x69, 0x44, 0x65, 0x60, 0xFE, 0xFF, 0xAB, 0x52, 0x8A, 0x9A, 0x31, 0xBD, 0xCC, 0x8D, 0x1E, 0x31,
   0x35, 0x8A, 0x27, 0x32, 0x9D, 0xD2, 0xCA, 0xC8, 0x26, 0x0A, 0xE2, 0x4A, 0x12, 0xBA, 0x3B, 0x8B,
   0x89, 0xA1, 0x3B, 0x05, 0x54, 0x96, 0xCC, 0xE6, 0x6A, 0x56, 0x3E, 0xCD, 0xD6, 0x13, 0x46, 0x40,
   0x21, 0x64, 0x0B, 0xA3, 0xF9, 0x0A, 0x9A, 0xB4, 0x66, 0xE3, 0x5B, 0x36, 0xEA, 0x0A, 0x56, 0xBF,
   0xF3, 0xAC, 0x42, 0xCD, 0x7A, 0x36, 0xCE, 0xC3, 0x4B, 0x15, 0x6B, 0xDB, 0x6E, 0x23, 0x94, 0x69,
   0x44, 0xD4, 0x42, 0x51, 0x8F, 0x21, 0x41, 0x4A, 0x24, 0x15, 0x0D, 0xEA, 0x3B, 0x5F, 0xDD, 0xC2,
   0xF1, 0x0F, 0x9B, 0x73, 0x49, 0x3E, 0x82, 0x16, 0x44, 0x77, 0x0F, 0x80, 0x35, 0x04, 0x1A, 0x7F,
   0xB3, 0x17, 0xAC, 0xF9, 0x38, 0xC9, 0x57, 0x74, 0xCD, 0x03, 0x95, 0xBB, 0xEC, 0xE4, 0x53, 0x2A,
   0x6F, 0xF1, 0x51, 0x12, 0xD7, 0x78, 0xAF, 0x3A, 0x77, 0x86, 0x21, 0xFA, 0xA8, 0x05, 0x99, 0x9A,
   0xC8, 0x9B, 0x4E, 0x72, 0xC9, 0xD5, 0x75, 0x7E, 0x7F, 0x09, 0xDF, 0x02, 0x70, 0x59, 0xC4, 0x28,
   0x04, 0x88, 0x4F, 0x59, 0xE8, 0x30, 0xC9, 0x66, 0xA2, 0x51, 0xEF, 0x40, 0xC5, 0xBC, 0xAC, 0x74,
   0x03, 0xFF, 0x6A, 0xB2, 0xD4, 0x1A, 0x3B, 0x2C, 0x4A, 0x66, 0xA8, 0xED, 0x18, 0x62, 0x93, 0x4A,
   0xCB, 0x07, 0x86, 0x7B, 0x70, 0x0F, 0xB0, 0x5E, 0xA6, 0xDD, 0xE1, 0x1A, 0x99, 0xD3, 0x2A, 0xF7,
   0x98, 0x06, 0x93, 0xBF, 0xA7, 0x8E, 0x13, 0x50, 0x44, 0xBC, 0xCE, 0x36, 0x17, 0x1B, 0x1F, 0x15,
   0xB3, 0x22, 0x3E, 0xD9, 0x88, 0xE3, 0xA4, 0xA1, 0x60, 0xDE, 0x37, 0x53, 0x0B, 0xBE, 0x0C, 0xE8,
   0xD0, 0xFA, 0xDD, 0x1F, 0xA6, 0xDA, 0xF7, 0xB3, 0x97, 0x44, 0xF1, 0x23, 0x29, 0xEE, 0xBF, 0xF6,
   0xF2, 0x1D, 0xD8, 0x58, 0x20, 0xD7, 0x77, 0xA6, 0xF9, 0xB0, 0x6B, 0xCD, 0xDA, 0x06, 0xC0, 0x2F,
   0x50, 0x95, 0xC6, 0x07, 0x2A, 0xBF, 0x46, 0x27, 0x59, 0x52, 0xC3, 0xC7, 0xE6, 0xD7, 0xCB, 0x00,
   0x53, 0x76, 0x3E, 0x44, 0x4F, 0xAB, 0x4D, 0xBD, 0xFF, 0x5D, 0xEA, 0xF3, 0xA9, 0x14, 0x0E, 0x4D,
   0xB9, 0xE4, 0xDE, 0x9E, 0xB0, 0xA7, 0xF1, 0x41, 0x79, 0x30, 0xA4, 0xA8, 0x2E, 0xB5, 0x42, 0x40,
   0x08, 0xF8, 0x00, 0xBF, 0xDC, 0xE4, 0xE0, 0xFF, 0x54, 0x1B, 0x34, 0xE2, 0xED, 0x2C, 0x03, 0x96,
   0x9E, 0xB9, 0xEA, 0x6D, 0x46, 0xA9, 0x51, 0x6C, 0xFF, 0xA2, 0xD1, 0x84, 0x0B, 0xA9, 0xD5, 0xD2,
   0xB5, 0x08, 0x62, 0x17, 0x7F, 0x5C, 0xCC, 0xDB, 0x5C, 0x2B, 0xE1, 0x2A, 0x6D, 0x45, 0xF8, 0xF0,
   0x32, 0x58, 0xB4, 0xC8, 0x36, 0x2C, 0xA6, 0x1B, 0xC4, 0x87, 0x4D, 0x29, 0xE6, 0x2F, 0x3B, 0x2E,
   0xD2, 0x80, 0x75, 0xF9, 0x81, 0x22, 0x2E, 0x5E, 0x61, 0xF7, 0xAC, 0xB0, 0xB6, 0x35, 0xD8, 0x38,
   0xA8, 0xF4, 0xEF, 0xAC, 0xE7, 0x3A, 0x87, 0xFF, 0x0D, 0x84, 0x94, 0x4C, 0x6D, 0x81, 0x01, 0xD0,
   0x83, 0x65, 0x16, 0x57, 0xB4, 0x6C, 0x8E, 0x00,
};
static const uint8_t vp8_001_f1[554] = {
   0x51, 0x0C, 0x00, 0x00, 0x10, 0x10, 0x00, 0x1E, 0xCB, 0x03, 0xDC, 0xC3, 0xED, 0xEF, 0x1D, 0x30,
   0xE3, 0x45, 0xC8, 0x86, 0xA6, 0xA4, 0x9C, 0x8E, 0x72, 0xEE, 0xAE, 0x46, 0x79, 0x53, 0x58, 0x0B,
   0x01, 0xB1, 0xF4, 0x06, 0x5C, 0xC0, 0x18, 0xB8, 0x2B, 0xA0, 0x00, 0x3F, 0x06, 0x9A, 0x28, 0x55,
   0x3B, 0x5F, 0x2B, 0x02, 0x14, 0x03, 0x93, 0xDF, 0x09, 0xE3, 0x22, 0x23, 0x53, 0xD3, 0xA8, 0x84,
   0x34, 0x05, 0x0D, 0xEC, 0xA9, 0x49, 0x72, 0xEE, 0x9F, 0x4A, 0x0E, 0xBE, 0x98, 0xBC, 0x01, 0x08,
   0x9E, 0xD5, 0x6A, 0xB2, 0x47, 0x0C, 0x19, 0xE0, 0x60, 0x3E, 0x3C, 0x75, 0xEF, 0x65, 0xC6, 0x6C,
   0x4F, 0xDB, 0x05, 0x38, 0x40, 0xFD, 0xE0, 0x05, 0x6B, 0xB5, 0x02, 0xC3, 0xEB, 0x8E, 0x18, 0x64,
   0xF9, 0xE7, 0x7C, 0x98, 0x43, 0x2A, 0x5A, 0x80, 0xFB, 0xEA, 0x20, 0x08, 0x98, 0x56, 0x73, 0x16,
   0x26, 0x38, 0x5F, 0x3A, 0x7B, 0x7E, 0xF3, 0x0F, 0xE3, 0xBB, 0xA8, 0x76, 0x58, 0xBC, 0xB6, 0xFD,
   0xA2, 0x66, 0xDB, 0xFF, 0x84, 0x61, 0x29, 0xF4, 0x93, 0x23, 0x7E, 0x78, 0x4C, 0x1C, 0x31, 0x45,
   0xB4, 0x1A, 0xA7, 0x0E, 0x1C, 0xAA, 0x7A, 0xDD, 0x85, 0xDA, 0xE5, 0xA8, 0x92, 0xCA, 0x81, 0xAC,
   0x72, 0x5D, 0xA1, 0x12, 0x18, 0xF9, 0xEE, 0xFD, 0x31, 0xF3, 0xDF, 0x4B, 0x87, 0x75, 0x80, 0x2C,
   0x12, 0x03, 0xB6, 0x1F, 0x08, 0x3C, 0x7B, 0x32, 0x89, 0xE1, 0xAE, 0xA6, 0x41, 0x43, 0x4D, 0xD6,
   0xBB, 0x0D, 0x9C, 0x9D, 0x36, 0x35, 0xC5, 0xA7, 0xF8, 0xEC, 0x18, 0xD2, 0x12, 0x9B, 0x90, 0x84,
   0x9C, 0xD8, 0x92, 0x7E, 0xE9, 0xBA, 0x97, 0x53, 0x53, 0xCB, 0x07, 0xDA, 0x81, 0xD0, 0x5F, 0xD6,
   0x87, 0x94, 0x64, 0xB9, 0xCA, 0x33, 0x2C, 0xB8, 0x14, 0x04, 0x13, 0xE4, 0x1B, 0xE3, 0xB5, 0x1F,
   0xCB, 0xFC, 0xF1, 0x79, 0xC6, 0xC6, 0x32, 0xCF, 0x28, 0x2E, 0x05, 0x8A, 0xE4, 0x57, 0x08, 0x23,
   0xD7, 0x31, 0xEF, 0x81, 0x8A, 0x0A, 0xAB, 0x2E, 0x80, 0x1E, 0x4A, 0x95, 0x78, 0x69, 0xED, 0xF6,
   0x00, 0x55, 0x5C, 0x38, 0x1F, 0x8C, 0xD9, 0x6E, 0x6C, 0x1E, 0xCE, 0x1C, 0xA4, 0xF9, 0x1D, 0xFF,
   0xE6, 0xCD, 0x66, 0xC3, 0x35, 0xE8, 0x84, 0xD7, 0xE4, 0xAC, 0xBF, 0x5B, 0x6F, 0x32, 0x7E, 0x55,
   0x66, 0xB2, 0xA8, 0x1E, 0x8B, 0xCB, 0x70, 0xCF, 0xA1, 0x63, 0xD4, 0xA8, 0xB1, 0xC0, 0x1F, 0xA6,
   0xBF, 0xCF, 0x6B, 0xAF, 0xB4, 0xBC, 0x38, 0x12, 0xBC, 0x1E, 0x72, 0x48, 0x7D, 0xC9, 0xC9, 0xE9,
   0x28, 0xD0, 0xCD, 0xE3, 0xF5, 0x45, 0x91, 0xAD, 0x7B, 0xBA, 0x5B, 0x10, 0xD3, 0x85, 0xAD, 0x49,
   0x15, 0xF6, 0x89, 0x3E, 0x50, 0x21, 0x18, 0xDC, 0x4E, 0xCE, 0xBD, 0x6C, 0xE9, 0xA9, 0x40, 0xF3,
   0x78, 0x97, 0xF9, 0x71, 0xE0, 0x18, 0x32, 0xAD, 0xAC, 0xF8, 0x3F, 0x42, 0xA7, 0x43, 0x2B, 0x32,
   0xBD, 0xAD, 0x77, 0xB5, 0x87, 0xF8, 0xE0, 0xFE, 0x7E, 0x93, 0xB7, 0xFE, 0x40, 0x19, 0x29, 0x4E,
   0x4B, 0x80, 0x77, 0x0F, 0xA8, 0xC0, 0x17, 0xA1, 0xF1, 0xB8, 0x4F, 0x6C, 0xEE, 0x08, 0xE6, 0x78,
   0x98, 0x45, 0x71, 0xBF, 0xEA, 0xE9, 0x34, 0x3A, 0x49, 0x44, 0xC8, 0xB1, 0x79, 0x5C, 0x14, 0x37,
   0xF4, 0x77, 0xF8, 0x8F, 0xDA, 0xE6, 0x8E, 0x6C, 0x20, 0xF7, 0x75, 0x35, 0x8C, 0x43, 0x49, 0x21,
   0x34, 0xB0, 0x19, 0x16, 0x2F, 0x2B, 0x9A, 0x64, 0x8F, 0x39, 0x45, 0x9B, 0x7A, 0x27, 0x96, 0xC6,
   0x4D, 0x95, 0xDC, 0x03, 0x6C, 0xEA, 0xEA, 0x60, 0xA8, 0x16, 0xB4, 0x24, 0xA6, 0x9A, 0x68, 0x49,
   0xCB, 0xF2, 0x22, 0xB5, 0xDA, 0x2D, 0xD2, 0x0C, 0xAD, 0x57, 0xBA, 0x5A, 0x8D, 0xA0, 0x0A, 0x98,
   0x31, 0x64, 0xAD, 0x9A, 0xA0, 0x6B, 0x40, 0xCD, 0x90, 0xBA, 0x16, 0xC5, 0x22, 0x92, 0x70, 0x00,
   0x0E, 0xFD, 0x70, 0x4A, 0x48, 0x58, 0xA7, 0xE6, 0x1C, 0x4A, 0xC3, 0x07, 0xE9, 0xE0, 0x39, 0x1E,
   0x96, 0x38, 0x8C, 0x5E, 0xC1, 0x5B, 0x26, 0x43, 0xD9, 0xC0,
};

/* 从写表取一个寄存器的值（Entry[i].Reg 是寄存器号 × 4 的字节偏移；没有为 0）。 */
static uint32_t
table_reg(const RKG_VID_SUB_PRIV *p, uint32_t reg)
{
   for (uint32_t i = 0; i < p->Count; ++i)
      if ((uint32_t)p->Entry[i].Reg == reg * 4u)
         return p->Entry[i].Value;
   return 0u;
}

/* 旧格式一帧的缓冲记账：图像参数、量化矩阵（可缺）、片控制与码流。 */
static void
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

/* MPEG-2 用例 A 的输入（vcodec_mpeg2_test.c：tcela-6 的 P 帧图 720x480，当前端 2、
 * 前向 1，三片，片位置不在缓冲起点）。 */
static void
mpeg2_frame_a_input(VideoCoreFrameIn *in, DXVA_PictureParameters *pp,
                    DXVA_SliceInfo *slices)
{
   memset(pp, 0, sizeof *pp);
   pp->wDecodedPictureIndex = 2u;
   pp->wForwardRefPictureIndex = 1u;
   pp->wBackwardRefPictureIndex = 0xFFFFu;
   pp->wPicWidthInMBminus1 = 44u;
   pp->wPicHeightInMBminus1 = 29u;
   pp->bPicStructure = 3u;
   pp->bChromaFormat = 1u;
   pp->wBitstreamFcodes = 0x22FFu;
   pp->wBitstreamPCEelements = 0x7D90u;
   static const struct { uint32_t loc, bits; } k_slices[3] = {
      { 13u, 8000u }, { 1013u, 7200u }, { 1913u, 9600u },
   };
   for (unsigned i = 0; i < 3u; ++i) {
      memset(&slices[i], 0, sizeof slices[i]);
      slices[i].dwSliceDataLocation = k_slices[i].loc;
      slices[i].dwSliceBitsInBuffer = k_slices[i].bits;
   }
   memset(in, 0, sizeof *in);
   in->slot = 0u;
   in->frame = 0u;
   in->stream_bytes = 3113u;
   in->slice_cap = 544u;
   in->pic = pp;
   in->slices = slices;
   in->qm = NULL;
   legacy_frame_buffers(in, (uint32_t)sizeof(DXVA_PictureParameters), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 3u, in->stream_bytes);
}

/* MPEG-2 720x480 一帧（tcela-6 的输入）：调用次序 sync_before、submit、sync_after、
 * native_copy、record；提交的写表与库对同一输入的结果逐字节相同（表面表的当前
 * 号 Luma 即结束帧建的原生块地址）。 */
static void
test_legacy_mpeg2_frame(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                       480u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;   /* 四个作业槽各两块 */
   CHECK(base == 8u);

   /* 前向参考 1 号的原生块预建（真实序列里它由更早的帧建）。 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);
   CHECK(f.blockCount == base + 1u);
   const uint32_t vaFwd = (uint32_t)f.blocks[base].va;

   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   DXVA_QmatrixData qm;
   VideoCoreFrameIn in;
   mpeg2_frame_a_input(&in, &pp, slices);
   memset(&qm, 0, sizeof qm);
   qm.bNewQmatrix[0] = 1u;
   qm.bNewQmatrix[1] = 1u;
   memcpy(qm.Qmatrix[0], tcela6_intra_zz, sizeof tcela6_intra_zz);
   memcpy(qm.Qmatrix[1], tcela6_inter_zz, sizeof tcela6_inter_zz);
   in.qm = &qm;
   FrameBuffersRecord(in.buffers, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                      (uint32_t)sizeof(DXVA_QmatrixData));

   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.syncBeforeCount == 1u);
   CHECK(f.submitCount == 1u);
   /* 旧格式的拷贝不走 GPU 等待（sync_after 只给四种已上板格式的 P010 转换用），
    * 改 CPU 等视频栅栏到本帧的值。 */
   CHECK(f.syncAfterCount == 0u);
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == f.submittedFence);
   CHECK(f.blockCount == base + 2u);   /* 当前号 2 的原生块在结束帧建 */
   CHECK(f.mapCount == 1u);            /* 只有辅助块要 CPU 映射（码流不映射） */
   CHECK(f.unmapCount == 1u);

   /* 调用次序：sync_before、submit、bindings_wait（CPU 等本帧栅栏）、native_copy、
    * record；拷贝的源大小是布局的 FrameSize（720×480 = 520,192，脚本）。 */
   CHECK(f.opCount == 5u);
   if (f.opCount == 5u) {
      CHECK(f.ops[0].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[1].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[2].kind == FAKE_OP_BINDINGS_WAIT);
      CHECK(f.ops[2].arg == f.submittedFence);
      CHECK(f.ops[3].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[3].arg == 520192u);
      CHECK(f.ops[4].kind == FAKE_OP_RECORD);
      CHECK(f.ops[4].arg == f.submittedFence);
   }

   /* 写表与库对同一输入的结果逐字节相同：表面表副本取当时的表项（前向 1 与
    * 当前 2 的原生块地址、VopType 全 0），码流与量化表地址取本作业槽的块。 */
   VCODEC_VDPU121_SURFACE surf[VCODEC_VDPU121_MAX_SURFACES];
   memset(surf, 0, sizeof surf);
   surf[1].Luma = vaFwd;
   surf[2].Luma = (uint32_t)f.blocks[base + 1u].va;
   VCODEC_MPEG2_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &pp;
   lin.Qm = &qm;
   lin.Slices = slices;
   lin.SliceCount = 3u;
   lin.Mode = VCODEC_MPEG2_MODE_MPEG2;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamLength = in.stream_bytes;
   lin.Surfaces = surf;
   lin.QtableGpu = (uint32_t)f.blocks[1].va;
   lin.QtableCpu = (uint8_t *)f.blocks[1].host;
   RKG_VID_SUB_PRIV want;
   VCODEC_MPEG2_STATE st;
   VCODEC_MPEG2_ERROR err;
   vcodec_mpeg2_state_init(&st);
   memset(&want, 0, sizeof want);
   memset(&err, 0, sizeof err);
   CHECK(vcodec_mpeg2_build(&lin, &st, &want, &err) == VCODEC_MPEG2_OK);
   if (err.Code != VCODEC_MPEG2_OK)
      fprintf(stderr, "  direct mpeg2 build: %s %s value=%u\n",
              vcodec_mpeg2_reason_name(err.Code),
              err.Field ? err.Field : "?", err.Value);
   const bool same = memcmp(&f.table, &want, sizeof want) == 0;
   CHECK(same);
   if (!same) {
      const uint8_t *a = (const uint8_t *)&f.table;
      const uint8_t *b2 = (const uint8_t *)&want;
      unsigned shown = 0;
      for (uint32_t i = 0; i < (uint32_t)sizeof want && shown < 8u; ++i) {
         if (a[i] != b2[i]) {
            fprintf(stderr, "  offset %u: submitted 0x%02X direct 0x%02X\n", i,
                    a[i], b2[i]);
            ++shown;
         }
      }
   }

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-2 提交失败：FAILED、stage Submit；置"等关键帧"，下一帧非关键帧被拒
 * （字段 wait-key），关键帧到来恢复。 */
static void
test_legacy_mpeg2_submit_failure(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_FAILED;
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                       480u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);

   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   VideoCoreFrameIn in;
   mpeg2_frame_a_input(&in, &pp, slices);
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_FAILED);
   CHECK(o.stage != NULL && strcmp(o.stage, "Submit") == 0);
   CHECK(f.submitCount == 1u);
   CHECK(f.recordCount == 0u);
   CHECK(f.logCount >= 1u);
   CHECK(strstr(f.logText, "legacy waits for a keyframe") != NULL);

   /* 提交失败之后等关键帧：同一输入（P 帧）被拒，字段 wait-key、取值 bPicIntra
    * 的 0。 */
   f.submitResult = VIDEO_SUBMIT_OK;
   f.logText[0] = '\0';
   f.logCount = 0u;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 1u);      /* 没有新的提交 */
   CHECK(strstr(f.logText, "field=wait-key value=0") != NULL);

   /* 关键帧（I 帧图，bPicIntra = 1）恢复并提交成功。 */
   DXVA_PictureParameters ppI;
   DXVA_SliceInfo slicesI[3];
   VideoCoreFrameIn inI;
   mpeg2_frame_a_input(&inI, &ppI, slicesI);
   ppI.bPicIntra = 1u;
   ppI.wForwardRefPictureIndex = 0xFFFFu;
   const VideoCoreDecOutcome o3 = VideoCoreDecEndFrame(&core, &inI, &sink);
   CHECK(o3.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-2 库拒绝（wBadSliceChopping = 1，片被切开）：REJECTED，日志行含库原因
 * 短名与字段；置"等关键帧"，下一帧非关键帧被拒，关键帧恢复。 */
static void
test_legacy_mpeg2_lib_reject(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                       480u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);

   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   VideoCoreFrameIn in;
   mpeg2_frame_a_input(&in, &pp, slices);
   slices[0].wBadSliceChopping = 1u;
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 0u);
   CHECK(strstr(f.logText, "field=slice.bad_slice_chopping value=1") != NULL);
   CHECK(strstr(f.logText, "code=8 (SLICE_CHOP)") != NULL);
   CHECK(strstr(f.logText, "legacy waits for a keyframe") != NULL);

   /* 等待中非关键帧被拒。 */
   f.logText[0] = '\0';
   f.logCount = 0u;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_REJECTED);
   CHECK(strstr(f.logText, "field=wait-key value=0") != NULL);

   /* 关键帧恢复。 */
   DXVA_PictureParameters ppI;
   DXVA_SliceInfo slicesI[3];
   VideoCoreFrameIn inI;
   mpeg2_frame_a_input(&inI, &ppI, slicesI);
   ppI.bPicIntra = 1u;
   ppI.wForwardRefPictureIndex = 0xFFFFu;
   const VideoCoreDecOutcome o3 = VideoCoreDecEndFrame(&core, &inI, &sink);
   CHECK(o3.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-2 的 bChromaFormat 0/2/3 与 wBadSliceChopping 1/2/3、MPEG-4 的
 * wBadSliceChopping 1/2/3：SDK 头里"未定/未指定"一类的取值各经结束帧的真实
 * 库入口输一遍，核库的拒绝（原因码、字段与取值）。 */
static void
test_legacy_undocumented_values(void)
{
   /* MPEG-2：bChromaFormat 不是 1 的三组都按 CHROMA 拒（字段 pp.chroma_format，
    * 取值即交来的值）。 */
   for (unsigned chroma = 0u; chroma <= 3u; ++chroma) {
      if (chroma == 1u)
         continue;
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                          480u);
      CHECK(VideoCoreDecBuild(&core) == 0);
      DXVA_PictureParameters pp;
      DXVA_SliceInfo slices[3];
      VideoCoreFrameIn in;
      mpeg2_frame_a_input(&in, &pp, slices);
      pp.bPicIntra = 1u;               /* 关键帧：每次迭代都过等关键帧判定 */
      pp.wForwardRefPictureIndex = 0xFFFFu;
      pp.bChromaFormat = (BYTE)chroma;
      const VideoCoreFrameSink sink = fake_sink_legacy(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      char want[96];
      snprintf(want, sizeof want, "field=pp.chroma_format value=%u", chroma);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(f.submitCount == 0u);
      CHECK(strstr(f.logText, want) != NULL);
      CHECK(strstr(f.logText, "(CHROMA)") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* MPEG-2：wBadSliceChopping 1/2/3 都按 SLICE_CHOP 拒。 */
   for (unsigned chop = 1u; chop <= 3u; ++chop) {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                          480u);
      CHECK(VideoCoreDecBuild(&core) == 0);
      DXVA_PictureParameters pp;
      DXVA_SliceInfo slices[3];
      VideoCoreFrameIn in;
      mpeg2_frame_a_input(&in, &pp, slices);
      pp.bPicIntra = 1u;
      pp.wForwardRefPictureIndex = 0xFFFFu;
      slices[0].wBadSliceChopping = (WORD)chop;
      const VideoCoreFrameSink sink = fake_sink_legacy(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      char want[96];
      snprintf(want, sizeof want, "field=slice.bad_slice_chopping value=%u", chop);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(strstr(f.logText, want) != NULL);
      CHECK(strstr(f.logText, "(SLICE_CHOP)") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* MPEG-4：wBadSliceChopping 1/2/3 都按 SLICE_CHOP 拒（I-VOP，量化矩阵不用）。 */
   for (unsigned chop = 1u; chop <= 3u; ++chop) {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP,
                          544u, 352u);
      CHECK(VideoCoreDecBuild(&core) == 0);
      DXVA_PicParams_MPEG4_PART2 pp;
      DXVA_SliceInfo slice;
      VideoCoreFrameIn in;
      memset(&pp, 0, sizeof pp);
      pp.vop_coded = 1u;
      pp.vop_coding_type = 0u;
      pp.vop_width = 544u;
      pp.vop_height = 352u;
      pp.vop_quant = 4u;
      pp.wDecodedPictureIndex = 2u;
      pp.wForwardRefPictureIndex = 0xFFFFu;
      pp.wBackwardRefPictureIndex = 0xFFFFu;
      memset(&slice, 0, sizeof slice);
      slice.dwSliceDataLocation = 0u;
      slice.wMBbitOffset = 50u;
      slice.wBadSliceChopping = (WORD)chop;
      memset(&in, 0, sizeof in);
      in.slot = 0u;
      in.stream_bytes = 4096u;
      in.slice_cap = 544u;
      in.pic = &pp;
      in.slices = &slice;
      legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                           (uint32_t)sizeof(DXVA_SliceInfo), 1u, in.stream_bytes);
      const VideoCoreFrameSink sink = fake_sink_legacy(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      char want[96];
      snprintf(want, sizeof want, "field=slice.bad_slice_chopping value=%u", chop);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(strstr(f.logText, want) != NULL);
      CHECK(strstr(f.logText, "(SLICE_CHOP)") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }
}

/* MPEG-4 544x352：P-VOP 解进 1 号（预建 0、1 两块原生块），随后 B-VOP 解进 2 号。
 * B 帧提交的写表与库对同一输入的结果逐字节相同——副本里 1 号的 VopType 是 1
 * （P 成功之后结束帧记入的），寄存器 136 的 prev_pic_type 由它来，若结束帧没记
 * VopType 这一比对不成立。 */
static void
test_legacy_mpeg4_pvop_bvop(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u,
                       352u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;   /* 8 块 + 1 块直接模式缓冲 */
   CHECK(base == 9u);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 0u) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);
   CHECK(f.blockCount == base + 2u);
   const uint32_t va0 = (uint32_t)f.blocks[base].va;
   const uint32_t va1 = (uint32_t)f.blocks[base + 1u].va;
   const uint32_t vaDirectMv = (uint32_t)f.blocks[8].va;

   /* P-VOP：vcodec_mpeg4_test.c 用例 M2 的字段（320x240 的字段宽高换成 544x352），
    * 当前 1、前向 0，一片。 */
   DXVA_PicParams_MPEG4_PART2 ppP;
   DXVA_SliceInfo sliceP;
   VideoCoreFrameIn inP;
   memset(&ppP, 0, sizeof ppP);
   ppP.vop_coded = 1u;
   ppP.vop_coding_type = 1u;
   ppP.vop_width = 544u;
   ppP.vop_height = 352u;
   ppP.vop_quant = 6u;
   ppP.vop_time_increment_resolution = 5u;
   ppP.wDecodedPictureIndex = 1u;
   ppP.wForwardRefPictureIndex = 0u;
   ppP.wBackwardRefPictureIndex = 0xFFFFu;
   ppP.vop_rounding_type = 1u;
   ppP.vop_fcode_forward = 2u;
   memset(&sliceP, 0, sizeof sliceP);
   sliceP.dwSliceDataLocation = 0u;
   sliceP.wMBbitOffset = 45u;
   memset(&inP, 0, sizeof inP);
   inP.slot = 0u;
   inP.stream_bytes = 2048u;
   inP.slice_cap = 544u;
   inP.pic = &ppP;
   inP.slices = &sliceP;
   legacy_frame_buffers(&inP, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inP.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome oP = VideoCoreDecEndFrame(&core, &inP, &sink);
   CHECK(oP.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);

   /* B-VOP：端到端用例 M3 的输入（quant_type 1，量化矩阵帧内第 i 项 = i + 1、
    * 帧间 = 100 + i；TRB 1 TRD 2），当前 2、前向 0、后向 1。 */
   DXVA_PicParams_MPEG4_PART2 ppB;
   DXVA_SliceInfo sliceB;
   DXVA_QmatrixData qmB;
   VideoCoreFrameIn inB;
   memset(&ppB, 0, sizeof ppB);
   ppB.vop_coded = 1u;
   ppB.vop_coding_type = 2u;
   ppB.vop_width = 544u;
   ppB.vop_height = 352u;
   ppB.vop_quant = 8u;
   ppB.vop_time_increment_resolution = 30000u;
   ppB.wDecodedPictureIndex = 2u;
   ppB.wForwardRefPictureIndex = 0u;
   ppB.wBackwardRefPictureIndex = 1u;
   ppB.vop_fcode_forward = 1u;
   ppB.vop_fcode_backward = 2u;
   ppB.quant_type = 1u;
   ppB.quarter_sample = 1u;
   ppB.alternate_vertical_scan_flag = 1u;
   ppB.TRB[0] = 1u;
   ppB.TRD[0] = 2u;
   memset(&sliceB, 0, sizeof sliceB);
   sliceB.dwSliceDataLocation = 0u;
   sliceB.wMBbitOffset = 71u;
   memset(&qmB, 0, sizeof qmB);
   qmB.bNewQmatrix[0] = 1u;
   qmB.bNewQmatrix[1] = 1u;
   for (uint32_t i = 0; i < 64u; ++i) {
      qmB.Qmatrix[0][i] = (WORD)(i + 1u);
      qmB.Qmatrix[1][i] = (WORD)(100u + i);
   }
   memset(&inB, 0, sizeof inB);
   inB.slot = 0u;
   inB.stream_bytes = 9000u;
   inB.slice_cap = 544u;
   inB.pic = &ppB;
   inB.slices = &sliceB;
   inB.qm = &qmB;
   legacy_frame_buffers(&inB, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), true,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inB.stream_bytes);

   const VideoCoreDecOutcome oB = VideoCoreDecEndFrame(&core, &inB, &sink);
   CHECK(oB.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);
   CHECK(f.blockCount == base + 3u);   /* 当前号 2 的原生块在结束帧建 */
   const uint32_t va2 = (uint32_t)f.blocks[base + 2u].va;

   /* 写表与库对同一输入的结果逐字节相同：副本里 1 号的 VopType 是 1。 */
   VCODEC_VDPU121_SURFACE surf[VCODEC_VDPU121_MAX_SURFACES];
   memset(surf, 0, sizeof surf);
   surf[0].Luma = va0;
   surf[1].Luma = va1;
   surf[1].VopType = 1u;
   surf[2].Luma = va2;
   VCODEC_MPEG4_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &ppB;
   lin.Qm = &qmB;
   lin.Slices = &sliceB;
   lin.SliceCount = 1u;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamLength = inB.stream_bytes;
   lin.Surfaces = surf;
   lin.QtableGpu = (uint32_t)f.blocks[1].va;
   lin.QtableCpu = (uint8_t *)f.blocks[1].host;
   lin.DirectMvGpu = vaDirectMv;
   RKG_VID_SUB_PRIV want;
   VCODEC_MPEG4_ERROR err;
   memset(&want, 0, sizeof want);
   memset(&err, 0, sizeof err);
   CHECK(vcodec_mpeg4_build(&lin, &want, NULL, &err) == VCODEC_MPEG4_OK);
   if (err.Code != VCODEC_MPEG4_OK)
      fprintf(stderr, "  direct mpeg4 build: %s %s value=%u\n",
              vcodec_mpeg4_reason_name(err.Code), err.Field ? err.Field : "?",
              err.Value);
   const bool same = memcmp(&f.table, &want, sizeof want) == 0;
   CHECK(same);
   if (!same) {
      fprintf(stderr, "  reg136 submitted 0x%08X direct 0x%08X\n",
              table_reg(&f.table, 136), table_reg(&want, 136));
   }

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-4 的 N-VOP（vop_coded = 0）：不调库、不提交；调 block_copy（源是前向
 * 参考的原生块、目标是当前号的原生块、字节数是布局的 FrameSize）、native_copy
 * 与 record（0 = 已完成）；当前号的 VopType 记前向参考的值。 */
static void
test_legacy_mpeg4_nvop(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u,
                       352u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);   /* 前向参考 */
   CHECK(f.blockCount == base + 1u);

   DXVA_PicParams_MPEG4_PART2 pp;
   DXVA_SliceInfo slice;
   VideoCoreFrameIn in;
   memset(&pp, 0, sizeof pp);
   pp.vop_coded = 0u;                  /* N-VOP */
   pp.vop_coding_type = 1u;
   pp.vop_width = 544u;
   pp.vop_height = 352u;
   pp.wDecodedPictureIndex = 3u;
   pp.wForwardRefPictureIndex = 1u;
   pp.wBackwardRefPictureIndex = 0xFFFFu;
   memset(&slice, 0, sizeof slice);
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.stream_bytes = 512u;
   in.slice_cap = 544u;
   in.pic = &pp;
   in.slices = &slice;
   legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 0u);         /* 不提交 */
   CHECK(f.syncBeforeCount == 0u);
   CHECK(f.blockCopyCount == 1u);
   CHECK(f.blockCopyBytes == 290816u); /* 544×352 的 FrameSize（vcodec_vdpu121_layout） */
   CHECK(f.blockCopyDst == f.blocks[base + 1u].host); /* 当前号 3 新建的原生块 */
   CHECK(f.blockCopySrc == f.blocks[base].host);      /* 前向参考 1 号的原生块 */
   CHECK(f.nativeCopyCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == 0u);       /* 没有作业，输出资源不用等 */
   CHECK(f.opCount == 3u);
   if (f.opCount == 3u) {
      CHECK(f.ops[0].kind == FAKE_OP_BLOCK_COPY);
      CHECK(f.ops[0].arg == 290816u);
      CHECK(f.ops[1].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[2].kind == FAKE_OP_RECORD);
      CHECK(f.ops[2].arg == 0u);
   }

   /* N-VOP 的前向参考没有原生块：REJECTED，字段 wForwardRefPictureIndex、
    * 取值 4（4 号从未作当前帧）。 */
   f.logText[0] = '\0';
   f.logCount = 0u;
   f.blockCopyCount = 0u;
   pp.wDecodedPictureIndex = 3u;
   pp.wForwardRefPictureIndex = 4u;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_REJECTED);
   CHECK(f.blockCopyCount == 0u);
   CHECK(strstr(f.logText, "field=wForwardRefPictureIndex value=4") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* N-VOP 的 native_copy 失败：FAILED、stage native-copy，不置"等关键帧"——
 * 随后的 P-VOP（非关键帧）不被 wait-key 拒，照 P010 转换失败的口径：原生块
 * 与表面表是对的，只报这一帧的拷贝失败。 */
static void
test_legacy_mpeg4_nvop_native_copy_fail(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.nativeCopyResult = -1;
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u,
                       352u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);   /* 前向参考 1 号 */

   /* N-VOP：vop_coded = 0，当前 3、前向 1；块拷贝已做、应用表面的拷贝失败。 */
   DXVA_PicParams_MPEG4_PART2 ppN;
   DXVA_SliceInfo sliceN;
   VideoCoreFrameIn inN;
   memset(&ppN, 0, sizeof ppN);
   ppN.vop_coded = 0u;
   ppN.vop_coding_type = 1u;
   ppN.vop_width = 544u;
   ppN.vop_height = 352u;
   ppN.wDecodedPictureIndex = 3u;
   ppN.wForwardRefPictureIndex = 1u;
   ppN.wBackwardRefPictureIndex = 0xFFFFu;
   memset(&sliceN, 0, sizeof sliceN);
   memset(&inN, 0, sizeof inN);
   inN.slot = 0u;
   inN.stream_bytes = 512u;
   inN.slice_cap = 544u;
   inN.pic = &ppN;
   inN.slices = &sliceN;
   legacy_frame_buffers(&inN, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inN.stream_bytes);
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &inN, &sink);
   CHECK(o.result == VIDEO_DEC_FAILED);
   CHECK(o.stage != NULL && strcmp(o.stage, "native-copy") == 0);
   CHECK(f.submitCount == 0u);
   CHECK(f.blockCopyCount == 1u);      /* 原生块的拷贝已做 */
   CHECK(f.recordCount == 1u);
   CHECK(f.opCount == 3u);             /* block_copy、native_copy、record */
   if (f.opCount == 3u) {
      CHECK(f.ops[0].kind == FAKE_OP_BLOCK_COPY);
      CHECK(f.ops[1].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[2].kind == FAKE_OP_RECORD);
   }

   /* 随后的 P-VOP（非关键帧）不被 wait-key 拒：正常提交（解进 4 号、前向 1）。 */
   f.nativeCopyResult = 0;
   DXVA_PicParams_MPEG4_PART2 ppP;
   DXVA_SliceInfo sliceP;
   VideoCoreFrameIn inP;
   memset(&ppP, 0, sizeof ppP);
   ppP.vop_coded = 1u;
   ppP.vop_coding_type = 1u;
   ppP.vop_width = 544u;
   ppP.vop_height = 352u;
   ppP.vop_quant = 6u;
   ppP.wDecodedPictureIndex = 4u;
   ppP.wForwardRefPictureIndex = 1u;
   ppP.wBackwardRefPictureIndex = 0xFFFFu;
   ppP.vop_fcode_forward = 2u;
   memset(&sliceP, 0, sizeof sliceP);
   sliceP.dwSliceDataLocation = 0u;
   sliceP.wMBbitOffset = 45u;
   memset(&inP, 0, sizeof inP);
   inP.slot = 0u;
   inP.stream_bytes = 2048u;
   inP.slice_cap = 544u;
   inP.pic = &ppP;
   inP.slices = &sliceP;
   legacy_frame_buffers(&inP, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inP.stream_bytes);
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &inP, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);         /* 未被等关键帧拒绝 */
   CHECK(strstr(f.logText, "waits for a keyframe") == NULL);
   CHECK(strstr(f.logText, "field=wait-key") == NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-4：native_copy 失败报 FAILED、stage native-copy；提交已成功，表面表
 * 正常写回（1 号的 VopType 已记，后续 B 帧的写表带着它），且不置"等关键帧"。 */
static void
test_legacy_mpeg4_native_copy_fail(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.nativeCopyResult = -1;
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u,
                       352u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;
   CHECK(VideoCoreDecLegacyNativeFor(&core, 0u) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);
   const uint32_t va0 = (uint32_t)f.blocks[base].va;
   const uint32_t va1 = (uint32_t)f.blocks[base + 1u].va;
   const uint32_t vaDirectMv = (uint32_t)f.blocks[8].va;

   DXVA_PicParams_MPEG4_PART2 ppP;
   DXVA_SliceInfo sliceP;
   VideoCoreFrameIn inP;
   memset(&ppP, 0, sizeof ppP);
   ppP.vop_coded = 1u;
   ppP.vop_coding_type = 1u;
   ppP.vop_width = 544u;
   ppP.vop_height = 352u;
   ppP.vop_quant = 6u;
   ppP.wDecodedPictureIndex = 1u;
   ppP.wForwardRefPictureIndex = 0u;
   ppP.wBackwardRefPictureIndex = 0xFFFFu;
   ppP.vop_fcode_forward = 2u;
   memset(&sliceP, 0, sizeof sliceP);
   sliceP.dwSliceDataLocation = 0u;
   sliceP.wMBbitOffset = 45u;
   memset(&inP, 0, sizeof inP);
   inP.slot = 0u;
   inP.stream_bytes = 2048u;
   inP.slice_cap = 544u;
   inP.pic = &ppP;
   inP.slices = &sliceP;
   legacy_frame_buffers(&inP, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inP.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &inP, &sink);
   CHECK(o.result == VIDEO_DEC_FAILED);
   CHECK(o.stage != NULL && strcmp(o.stage, "native-copy") == 0);
   CHECK(f.submitCount == 1u);         /* 提交已成功 */
   CHECK(f.recordCount == 1u);
   CHECK(f.nativeCopyCount == 1u);

   /* 之后的帧恢复正常：拷贝回调回 0。 */
   f.nativeCopyResult = 0;

   /* 不置等待：随后的 B 帧（后向参考 1 号）不被等关键帧拒绝；它的写表里寄存器
    * 136 带着前向参考记入的 VopType = 1（表面表已写回）。 */
   DXVA_PicParams_MPEG4_PART2 ppB;
   DXVA_SliceInfo sliceB;
   DXVA_QmatrixData qmB;
   VideoCoreFrameIn inB;
   memset(&ppB, 0, sizeof ppB);
   ppB.vop_coded = 1u;
   ppB.vop_coding_type = 2u;
   ppB.vop_width = 544u;
   ppB.vop_height = 352u;
   ppB.vop_quant = 8u;
   ppB.wDecodedPictureIndex = 2u;
   ppB.wForwardRefPictureIndex = 0u;
   ppB.wBackwardRefPictureIndex = 1u;
   ppB.vop_fcode_forward = 1u;
   ppB.vop_fcode_backward = 2u;
   ppB.quant_type = 1u;
   ppB.TRB[0] = 1u;
   ppB.TRD[0] = 2u;
   memset(&sliceB, 0, sizeof sliceB);
   sliceB.dwSliceDataLocation = 0u;
   sliceB.wMBbitOffset = 71u;
   memset(&qmB, 0, sizeof qmB);
   qmB.bNewQmatrix[0] = 1u;
   qmB.bNewQmatrix[1] = 1u;
   for (uint32_t i = 0; i < 64u; ++i) {
      qmB.Qmatrix[0][i] = (WORD)(i + 1u);
      qmB.Qmatrix[1][i] = (WORD)(100u + i);
   }
   memset(&inB, 0, sizeof inB);
   inB.slot = 0u;
   inB.stream_bytes = 9000u;
   inB.slice_cap = 544u;
   inB.pic = &ppB;
   inB.slices = &sliceB;
   inB.qm = &qmB;
   legacy_frame_buffers(&inB, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), true,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inB.stream_bytes);
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &inB, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);

   /* 寄存器 136 与库对"1 号 VopType = 1"的直接构造相同（写回的比对）。 */
   VCODEC_VDPU121_SURFACE surf[VCODEC_VDPU121_MAX_SURFACES];
   memset(surf, 0, sizeof surf);
   surf[0].Luma = va0;
   surf[1].Luma = va1;
   surf[1].VopType = 1u;
   surf[2].Luma = (uint32_t)f.blocks[base + 2u].va;
   VCODEC_MPEG4_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &ppB;
   lin.Qm = &qmB;
   lin.Slices = &sliceB;
   lin.SliceCount = 1u;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamLength = inB.stream_bytes;
   lin.Surfaces = surf;
   lin.QtableGpu = (uint32_t)f.blocks[1].va;
   lin.QtableCpu = (uint8_t *)f.blocks[1].host;
   lin.DirectMvGpu = vaDirectMv;
   RKG_VID_SUB_PRIV want;
   VCODEC_MPEG4_ERROR err;
   memset(&want, 0, sizeof want);
   memset(&err, 0, sizeof err);
   CHECK(vcodec_mpeg4_build(&lin, &want, NULL, &err) == VCODEC_MPEG4_OK);
   CHECK(table_reg(&f.table, 136) == table_reg(&want, 136));

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* VP8 176x144（vp80-00-comprehensive-001 的两帧）：帧间帧不调 cpu_wait；关键帧
 * 调一次、等的是上一次提交的栅栏值且在提交之前；等待失败在调库之前失败（分段
 * 图未被库清 0、没有提交）；关键帧时库把分段图整块清 0，帧间帧不清。 */
static void
test_legacy_vp8_frames(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP8, 176u,
                       144u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;   /* 8 块 + 1 块分段图 */
   CHECK(base == 9u);
   /* 001 的填法：当前 1、上一帧 0、替代 2，三个号预建原生块。 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 0u) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 2u) == 0);
   CHECK(f.blockCount == base + 3u);

   DXVA_PicParams_VP8 pp;
   DXVA_Slice_VPx_Short slice;
   VideoCoreFrameIn in;
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);

   /* 帧间帧（001 第 1 帧）：还没有提交过作业，没有可等的栅栏，不调 cpu_wait。 */
   VCODEC_VP8_HDR hdr1;
   memset(&hdr1, 0, sizeof hdr1);
   CHECK(vcodec_vp8_hdr_parse(vp8_001_f1, sizeof vp8_001_f1, &hdr1, NULL) ==
         VCODEC_VP8_OK);
   memset(&pp, 0, sizeof pp);
   pp.frame_type = 1u;
   pp.version = hdr1.Version;
   pp.show_frame = hdr1.ShowFrame;
   pp.first_part_size = hdr1.FirstPartSize;
   pp.width = 176u;
   pp.height = 144u;
   pp.log2_nbr_of_dct_partitions = hdr1.Log2Parts;
   pp.filter_type = hdr1.FilterType;
   pp.filter_level = hdr1.FilterLevel;
   pp.sharpness_level = hdr1.Sharpness;
   pp.mb_no_coeff_skip = hdr1.MbNoCoeffSkip;
   pp.base_qindex = hdr1.YAcQi;
   pp.ref_frame_sign_bias_altref = 1u;
   pp.CurrPic.Index7Bits = 1u;
   pp.lst_fb_idx.Index7Bits = 0u;
   pp.gld_fb_idx.Index7Bits = 0x7Fu;
   pp.alt_fb_idx.Index7Bits = 2u;
   memset(&slice, 0, sizeof slice);
   slice.BSNALunitDataLocation = 0u;
   slice.SliceBytesInBuffer = sizeof vp8_001_f1;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 0u;
   in.stream_bytes = (uint32_t)sizeof vp8_001_f1;
   in.slice_cap = 1u;
   in.pic = &pp;
   in.slices = &slice;
   legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_VP8), false,
                        (uint32_t)sizeof(DXVA_Slice_VPx_Short), 1u, in.stream_bytes);
   memcpy(f.blocks[0].host, vp8_001_f1, sizeof vp8_001_f1);
   memset(f.blocks[8].host, 0xA5, 64);

   const VideoCoreDecOutcome o1 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o1.result == VIDEO_DEC_OK);
   /* 没有 vp8-key-wait 的 cpu_wait；拷贝前 CPU 等本帧栅栏一次（bindings_wait）。 */
   CHECK(f.waitCount == 1u);
   CHECK(f.submitCount == 1u);
   CHECK(((const uint8_t *)f.blocks[8].host)[0] == 0xA5u);  /* 帧间帧不清分段图 */
   CHECK(f.opCount == 5u);
   if (f.opCount == 5u) {
      CHECK(f.ops[0].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[1].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[2].kind == FAKE_OP_BINDINGS_WAIT);   /* 拷贝前 CPU 等本帧栅栏 */
      CHECK(f.ops[3].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[3].arg == 40960u);    /* 176×144 的 FrameSize（脚本） */
      CHECK(f.ops[4].kind == FAKE_OP_RECORD);
   }

   /* 关键帧（001 第 0 帧）：cpu_wait 一次，等上一次提交的栅栏值，在提交之前。 */
   VCODEC_VP8_HDR hdr0;
   memset(&hdr0, 0, sizeof hdr0);
   CHECK(vcodec_vp8_hdr_parse(vp8_001_f0, sizeof vp8_001_f0, &hdr0, NULL) ==
         VCODEC_VP8_OK);
   memset(&pp, 0, sizeof pp);
   pp.frame_type = 0u;
   pp.version = hdr0.Version;
   pp.show_frame = hdr0.ShowFrame;
   pp.first_part_size = hdr0.FirstPartSize;
   pp.width = hdr0.Width;
   pp.height = hdr0.Height;
   pp.log2_nbr_of_dct_partitions = hdr0.Log2Parts;
   pp.filter_type = hdr0.FilterType;
   pp.filter_level = hdr0.FilterLevel;
   pp.sharpness_level = hdr0.Sharpness;
   pp.mb_no_coeff_skip = hdr0.MbNoCoeffSkip;
   pp.base_qindex = hdr0.YAcQi;
   pp.CurrPic.Index7Bits = 1u;
   pp.lst_fb_idx.Index7Bits = 0u;
   pp.gld_fb_idx.Index7Bits = 0x7Fu;
   pp.alt_fb_idx.Index7Bits = 2u;
   memset(&slice, 0, sizeof slice);
   slice.BSNALunitDataLocation = 0u;
   slice.SliceBytesInBuffer = sizeof vp8_001_f0;
   in.frame = 1u;
   in.stream_bytes = (uint32_t)sizeof vp8_001_f0;
   legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_VP8), false,
                        (uint32_t)sizeof(DXVA_Slice_VPx_Short), 1u, in.stream_bytes);
   memcpy(f.blocks[0].host, vp8_001_f0, sizeof vp8_001_f0);
   memset(f.blocks[8].host, 0xA5, 64);

   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.waitCount == 3u);   /* 关键帧的 cpu_wait 一次 + 两帧各一次拷贝前的 bindings_wait */
   CHECK(f.submitCount == 2u);
   CHECK(f.opCount == 11u);
   if (f.opCount == 11u) {
      CHECK(f.ops[5].kind == FAKE_OP_CPU_WAIT);
      CHECK(f.ops[5].arg == f.submittedFence);   /* 上一次提交的栅栏值 */
      CHECK(f.ops[6].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[10].kind == FAKE_OP_RECORD);
   }
   /* 关键帧时库在 CPU 上把分段图整块清 0。 */
   bool segmap_clear = true;
   const uint8_t *seg = (const uint8_t *)f.blocks[8].host;
   for (unsigned i = 0; i < 64u; ++i)
      segmap_clear = segmap_clear && seg[i] == 0u;
   CHECK(segmap_clear);

   /* 等待失败：FAILED、stage vp8-key-wait，且发生在调库之前（分段图未被清、
    * 没有提交）。 */
   f.waitResult = -EIO;
   memset(f.blocks[8].host, 0xA5, 64);
   const VideoCoreDecOutcome o3 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o3.result == VIDEO_DEC_FAILED);
   CHECK(o3.stage != NULL && strcmp(o3.stage, "vp8-key-wait") == 0);
   CHECK(f.submitCount == 2u);
   CHECK(((const uint8_t *)f.blocks[8].host)[0] == 0xA5u);
   CHECK(strstr(f.logText, "field=keyframe.waitFence") != NULL);
   f.waitResult = 0;

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 回调表缺两个新项：旧格式的帧拒绝并写原因（native_copy 缺写 native_copy，
 * block_copy 缺写 block_copy），不置等待；四种已上板格式的用例继续用不带两项
 * 的 sink（test_h264_one_frame 等），不受影响。 */
static void
test_legacy_sink_callbacks_missing(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                       480u);
   CHECK(VideoCoreDecBuild(&core) == 0);

   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   VideoCoreFrameIn in;
   mpeg2_frame_a_input(&in, &pp, slices);

   /* 两项都不填：帧在进作业槽之前就拒绝。 */
   struct VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 0u);
   CHECK(strstr(f.logText, "field=native_copy value=NULL") != NULL);

   /* 只缺 block_copy：N-VOP 需要 block_copy，日志写 block_copy。 */
   sink.native_copy = sink_native_copy;
   DXVA_PicParams_MPEG4_PART2 ppN;
   DXVA_SliceInfo sliceN;
   VideoCoreFrameIn inN;
   memset(&ppN, 0, sizeof ppN);
   ppN.vop_coded = 0u;
   ppN.vop_coding_type = 1u;
   ppN.vop_width = 544u;
   ppN.vop_height = 352u;
   ppN.wDecodedPictureIndex = 3u;
   ppN.wForwardRefPictureIndex = 1u;
   /* 换 MPEG-4 解码器：上面的 720x480 解码器不是 MPEG-4。 */
   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   legacy_decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP,
                       544u, 352u);
   CHECK(VideoCoreDecBuild(&core2) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core2, 1u) == 0);
   memset(&sliceN, 0, sizeof sliceN);
   memset(&inN, 0, sizeof inN);
   inN.slot = 0u;
   inN.stream_bytes = 512u;
   inN.slice_cap = 544u;
   inN.pic = &ppN;
   inN.slices = &sliceN;
   legacy_frame_buffers(&inN, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inN.stream_bytes);
   struct VideoCoreFrameSink sink2 = fake_sink(&f2);
   sink2.native_copy = sink_native_copy;
   f2.logText[0] = '\0';
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core2, &inN, &sink2);
   CHECK(o2.result == VIDEO_DEC_REJECTED);
   CHECK(f2.blockCopyCount == 0u);
   CHECK(strstr(f2.logText, "field=block_copy value=NULL") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
   VideoCoreDecDestroy(&core2);
   CHECK(f2.releaseCount == f2.blockCount);
}

/* 开发板实测的跨解码器坏码流复位竞态（matrixbench 716×236 末帧报错 0x4dc =
 * 0x00001001 → 拆旧解码器 → 新建 sony-ct3 720×480 解码器提首帧）：
 *   1. 旧解码器末帧提交执行后硬件报 0x00001001（LegOk 5->6、LegStart 5->6、
 *      LegFail 4->5），内核先报完该帧栅栏、再在后台做单元复位（v121Resetting=1）；
 *      拆旧解码器时末帧栅栏已到点，后台复位仍在进行；
 *   2. 新解码器首帧第一次提交落在复位窗口内：内核按延迟完成收下但不执行（LegOk
 *      6->6、LegStart 6->6，原生块未被硬件写入），等复位收尾后补报栅栏；公共层
 *      比对前后 0xE08 读数判出 DEFERRED，原位补提同一写表；第二次提交在复位完
 *      成后真正执行（LegOk 6->7、LegStart 6->7，原生块写出解码像素），随后才排
 *      native_copy 与 record（记第二次的栅栏值）；
 *   3. 若单元持续处于复位态，重提达到上界后按提交失败返回、不排拷贝、置等关键帧。 */
static void
test_legacy_reset_defer_resubmit(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.varyingFence = 1;
   f.commitSlots = 1;
   f.v121Enabled = 1;
   f.v121.ok = 5u;
   f.v121.start = 5u;
   f.v121.fail = 4u;
   f.v121.last = 0x00000011u;

   /* 第一段：716×236 MPEG-2（开发板实测 matrixbench 尺寸），末帧硬件报 0x00001001。 */
   struct VideoCoreDecoder decBad;
   legacy_decoder_init(&f, &decBad, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2,
                       716u, 236u);
   decBad.ops.v121_counts = fake_v121_counts;
   CHECK(VideoCoreDecBuild(&decBad) == 0);

   DXVA_PictureParameters ppBad;
   DXVA_SliceInfo slicesBad[3];
   VideoCoreFrameIn inBad;
   mpeg2_frame_a_input(&inBad, &ppBad, slicesBad);
   ppBad.bPicIntra = 1u;
   ppBad.bPicStructure = 3u;
   ppBad.wPicWidthInMBminus1 = 44u;   /* 45 × 16 = 720 */
   ppBad.wPicHeightInMBminus1 = 14u;  /* 15 × 16 = 240 */
   ppBad.wDecodedPictureIndex = 2u;
   ppBad.wForwardRefPictureIndex = 0xFFFFu;
   ppBad.wBackwardRefPictureIndex = 0xFFFFu;

   f.v121NextHwFail = 1;
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome oBad = VideoCoreDecEndFrame(&decBad, &inBad, &sink);
   CHECK(oBad.result == VIDEO_DEC_OK);
   CHECK(f.v121.fail == 5u);
   CHECK(f.v121Resetting == 1u);
   CHECK(strstr(f.logText, "field=0x4dc value=0x00001001 fail=4->5") != NULL);

   /* 拆第一段解码器：末帧栅栏已报完，后台复位（v121Resetting=1）仍未结束。 */
   VideoCoreDecDestroy(&decBad);
   CHECK(f.v121Resetting == 1u);

   /* 第二段：720×480 MPEG-2（开发板实测 sony-ct3 尺寸），首帧 I 场落进表面 0。 */
   f.opCount = 0u;
   f.submitCount = 0u;
   f.waitCount = 0u;
   f.nativeCopyCount = 0u;
   f.recordCount = 0u;
   f.logText[0] = '\0';

   struct VideoCoreDecoder decNext;
   legacy_decoder_init(&f, &decNext, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2,
                       720u, 480u);
   decNext.ops.v121_counts = fake_v121_counts;
   CHECK(VideoCoreDecBuild(&decNext) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&decNext, 0u) == 0);
   const unsigned nativeIdx = f.blockCount - 1u;
   memset(f.blocks[nativeIdx].host, 0, 64u);
   f.v121WriteHost = f.blocks[nativeIdx].host;
   f.v121WriteByte = 0x5Au;

   DXVA_PictureParameters ppNext;
   DXVA_SliceInfo slicesNext[3];
   VideoCoreFrameIn inNext;
   mpeg2_frame_a_input(&inNext, &ppNext, slicesNext);
   ppNext.bPicIntra = 1u;
   ppNext.bPicStructure = 1u;  /* 顶场（场图高 240，按整帧 480 算布局） */
   ppNext.wPicHeightInMBminus1 = 14u;
   ppNext.wDecodedPictureIndex = 0u;
   ppNext.wForwardRefPictureIndex = 0xFFFFu;
   ppNext.wBackwardRefPictureIndex = 0xFFFFu;

   const VideoCoreDecOutcome oNext =
      VideoCoreDecEndFrame(&decNext, &inNext, &sink);
   CHECK(oNext.result == VIDEO_DEC_OK);
   /* 第一次提交（0x7000）被后台复位延迟跳过，第二次提交（0x7001）真正执行。 */
   CHECK(f.submitCount == 2u);
   CHECK(f.waitCount == 2u);
   CHECK(f.v121.ok == 7u && f.v121.start == 7u && f.v121.fail == 5u);
   CHECK(((const uint8_t *)f.blocks[nativeIdx].host)[0] == 0x5Au);
   CHECK(f.nativeCopyCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == 0x7001u);
   CHECK(decNext.ring.slot[0].fence == 0x7001u);
   CHECK(strstr(f.logText, "field=reset-defer value=1") != NULL);

   /* 次序：sync_before → submit#1 → wait#1（判出未执行）→ submit#2 → wait#2 →
    * native_copy → record（记第二次栅栏）。 */
   CHECK(f.opCount == 7u);
   if (f.opCount == 7u) {
      CHECK(f.ops[0].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[1].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[2].kind == FAKE_OP_BINDINGS_WAIT && f.ops[2].arg == 0x7000u);
      CHECK(f.ops[3].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[4].kind == FAKE_OP_BINDINGS_WAIT && f.ops[4].arg == 0x7001u);
      CHECK(f.ops[5].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[6].kind == FAKE_OP_RECORD && f.ops[6].arg == 0x7001u);
   }

   /* 持续处于复位态（超过重试上界）：报 FAILED、不排 native_copy、置等关键帧。 */
   f.v121Resetting = 100u;
   f.nativeCopyCount = 0u;
   f.logText[0] = '\0';
   inNext.frame = 2u;
   const VideoCoreDecOutcome oStuck =
      VideoCoreDecEndFrame(&decNext, &inNext, &sink);
   CHECK(oStuck.result == VIDEO_DEC_FAILED);
   CHECK(oStuck.stage != NULL && strcmp(oStuck.stage, "Submit") == 0);
   CHECK(f.nativeCopyCount == 0u);
   CHECK(strstr(f.logText, "FAIL object=video decoder field=reset-defer value=5") !=
         NULL);
   CHECK(strstr(f.logText, "waits for a keyframe") != NULL);

   VideoCoreDecDestroy(&decNext);
   CHECK(f.releaseCount == f.blockCount);
}

/* ---- 8. JPEG（rkjpegd） ---- */

/* 真实输入：testorig.jpg 的两张 DQT（Z 字形次序，表号 0、1；与寄存器库单测、JPEG
 * 状态单测同一份数据）。 */
static const uint16_t jpg_testorig_q0[64] = { 8, 6, 6, 7, 6, 5, 8, 7, 7, 7, 9, 9, 8, 10, 12, 20, 13, 12, 11, 11, 12, 25, 18, 19, 15, 20, 29, 26, 31, 30, 29, 26, 28, 28, 32, 36, 46, 39, 32, 34, 44, 35, 28, 28, 40, 55, 41, 44, 48, 49, 52, 52, 52, 31, 39, 57, 61, 56, 50, 60, 46, 51, 52, 50 };
static const uint16_t jpg_testorig_q1[64] = { 9, 9, 9, 12, 11, 12, 24, 13, 13, 24, 50, 33, 28, 33, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50 };

/* 真实输入：testorig.jpg 的前 623 字节（SOI 到 SOS 段末，熵编码段之前）。 */
static const uint8_t jpg_testorig_head[623] = {
   0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
   0x00, 0x01, 0x00, 0x00, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x08, 0x06, 0x06, 0x07, 0x06, 0x05, 0x08,
   0x07, 0x07, 0x07, 0x09, 0x09, 0x08, 0x0A, 0x0C, 0x14, 0x0D, 0x0C, 0x0B, 0x0B, 0x0C, 0x19, 0x12,
   0x13, 0x0F, 0x14, 0x1D, 0x1A, 0x1F, 0x1E, 0x1D, 0x1A, 0x1C, 0x1C, 0x20, 0x24, 0x2E, 0x27, 0x20,
   0x22, 0x2C, 0x23, 0x1C, 0x1C, 0x28, 0x37, 0x29, 0x2C, 0x30, 0x31, 0x34, 0x34, 0x34, 0x1F, 0x27,
   0x39, 0x3D, 0x38, 0x32, 0x3C, 0x2E, 0x33, 0x34, 0x32, 0xFF, 0xDB, 0x00, 0x43, 0x01, 0x09, 0x09,
   0x09, 0x0C, 0x0B, 0x0C, 0x18, 0x0D, 0x0D, 0x18, 0x32, 0x21, 0x1C, 0x21, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0xFF, 0xC0,
   0x00, 0x11, 0x08, 0x00, 0x95, 0x00, 0xE3, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11,
   0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
   0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05,
   0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
   0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23,
   0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17,
   0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A,
   0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A,
   0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
   0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
   0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
   0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5,
   0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1,
   0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xC4, 0x00, 0x1F, 0x01, 0x00, 0x03,
   0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
   0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00,
   0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00,
   0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13,
   0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15,
   0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27,
   0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
   0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
   0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
   0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,
   0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4,
   0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2,
   0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
   0xFA, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00,
};

/* testorig.jpg 的全长 5,770 字节，SOS 标记在 609，熵编码段从 623 起。 */
enum {
   JPEG_TESTORIG_LEN = 5770u,
   JPEG_TESTORIG_SOS = 609u,
   JPEG_TESTORIG_CAP = 5800u,
};

/* 一帧的 JPEG 输入：DXVA 的三个结构（霍夫曼表本组不交，库用附录 K 的缺省表）与
 * 码流块的内容。 */
struct JpegFixture {
   DXVA_PicParams_MJPEG    pp;
   DXVA_QMatrix_MJPEG      qm;
   DXVA_HuffmanTable_MJPEG huff;
   uint8_t                 stream[JPEG_TESTORIG_CAP];
};

/* testorig.jpg 的一帧：227×149、4:2:0、基线 8 位、两张 DQT；qm 为假时不交量化矩阵。
 * 码流从 SOI 起交整份文件（[J] 第 5.3 节：库只依赖 scanOffset[0] 起的数据）。 */
static void
jpeg_testorig_input(JpegFixture *x, VideoCoreFrameIn *in, uint32_t slot, bool qm)
{
   memset(x, 0, sizeof *x);
   memcpy(x->stream, jpg_testorig_head, sizeof jpg_testorig_head);
   x->stream[JPEG_TESTORIG_LEN - 2u] = 0xFFu;
   x->stream[JPEG_TESTORIG_LEN - 1u] = 0xD9u;
   x->pp.width = 227u;
   x->pp.height = 149u;
   x->pp.numComponents = 3u;
   x->pp.bitDepth = 8u;
   x->pp.quantizationTableSelector[0] = 0u;
   x->pp.quantizationTableSelector[1] = 1u;
   x->pp.quantizationTableSelector[2] = 1u;
   x->pp.scanOffset[0] = JPEG_TESTORIG_SOS;
   x->pp.scanSize[0] = JPEG_TESTORIG_LEN - JPEG_TESTORIG_SOS;
   x->pp.componentIdentifier[0] = 1u;
   x->pp.componentIdentifier[1] = 2u;
   x->pp.componentIdentifier[2] = 3u;
   memcpy(x->qm.quantvals[0], jpg_testorig_q0, sizeof jpg_testorig_q0);
   memcpy(x->qm.quantvals[1], jpg_testorig_q1, sizeof jpg_testorig_q1);

   memset(in, 0, sizeof *in);
   in->slot = slot;
   in->frame = 0u;
   in->stream_bytes = JPEG_TESTORIG_LEN;
   in->pic = &x->pp;
   in->qm = qm ? &x->qm : NULL;
   in->huff = NULL;
   FrameBuffersInit(in->buffers);
   FrameBuffersRecord(in->buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_MJPEG));
   if (qm)
      FrameBuffersRecord(in->buffers, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                         (uint32_t)sizeof(DXVA_QMatrix_MJPEG));
   FrameBuffersRecord(in->buffers, BUFFER_BITSTREAM, JPEG_TESTORIG_LEN);
}

/* JPEG 的作业落在主上下文上：两份节点句柄指同一处。输出目标取 227×149 的 NV12
 * 布局（行距 256、对齐高 192，参考实现）；YUY2 与灰度图的用例另改。 */
static void
jpeg_decoder_init(Fake *f, struct VideoCoreDecoder *core, uint32_t codec,
                  uint32_t width, uint32_t height, uint32_t dxgi)
{
   decoder_init(f, core, codec, width, height, dxgi);
   core->node_job = core->node_home;
   f->targetStride = 256u;
   f->targetHeightAligned = 192u;
   f->targetDxgi = dxgi;
}

/* 一组 JPEG 建块期望：四个作业槽各一块码流（缓冲信息的上界加补 EOI 的 16 字节）与
 * 一块 4,096 字节辅助块；JPEG 建块没有静态首写（没有一次 CPU 映射）。 */
static void
jpeg_expect_blocks(Fake *f, uint32_t codec, uint32_t width, uint32_t height)
{
   const uint32_t streamLen =
      d3d10umd_vidcaps::DecoderBufferSize((d3d10umd_vidcaps::Codec)codec,
                                          d3d10umd_vidcaps::BUFFER_BITSTREAM,
                                          width, height) + 16u;

   CHECK(f->blockCount == 2u * (unsigned)JOB_SLOT_COUNT);
   if (f->blockCount == 2u * (unsigned)JOB_SLOT_COUNT) {
      for (unsigned i = 0; i < (unsigned)JOB_SLOT_COUNT; ++i) {
         CHECK(f->blocks[2u * i].bytes == streamLen);
         CHECK(f->blocks[2u * i + 1u].bytes == 4096u);
         CHECK(f->blocks[2u * i].node == &g_node_home);
         CHECK(f->blocks[2u * i + 1u].node == &g_node_home);
      }
   }
   CHECK(f->mapCount == 0u);
   CHECK(f->logCount == 1u);
}

/* 227×149 的 NV12 输出：行距 256、色度地址减亮度地址 0x200000（参考实现的布局）。 */
static void
test_jpeg_build(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(core.built == 1);
   jpeg_expect_blocks(&f, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u, 149u);
   CHECK(strstr(f.logText, "video: CreateVideoDecoder jpeg 227x149 sampling=0") !=
         NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
   CHECK(core.built == 0);
}

/* 六个 JPEG 类格式都建得成；尺寸 16×16 与 4096×4096 在界内，15×16 与 4097×16 拒绝；
 * 作业上下文不是主上下文时拒绝（字段 node_job）。 */
static void
test_jpeg_build_limits(void)
{
   const uint32_t codecs[6] = {
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420,
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_422,
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_444,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_420,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_422,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_444,
   };
   static const uint32_t k_sampling[6] = { 0u, 1u, 2u, 0u, 1u, 2u };

   for (unsigned c = 0; c < 6u; ++c) {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      jpeg_decoder_init(&f, &core, codecs[c], 16u, 16u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      jpeg_expect_blocks(&f, codecs[c], 16u, 16u);
      char want[64];
      snprintf(want, sizeof want, "sampling=%u", k_sampling[c]);
      CHECK(strstr(f.logText, want) != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420,
                        4096u, 4096u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   for (unsigned k = 0; k < 2u; ++k) {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420,
                        k == 0u ? 15u : 4097u, 16u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) != 0);
      CHECK(core.built == 0);
      CHECK(f.blockCount == 0u);
      CHECK(f.logCount == 1u);
      char want[64];
      snprintf(want, sizeof want, "field=size value=%ux16",
               k == 0u ? 15u : 4097u);
      CHECK(strstr(f.logText, want) != NULL);
      CHECK(strstr(f.logText, "jpeg size rejected") != NULL);
   }

   {
      /* 作业上下文不是主上下文：拒绝，字段 node_job（与旧格式同一要求）。 */
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                   149u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) != 0);
      CHECK(f.blockCount == 0u);
      CHECK(strstr(f.logText, "field=node_job") != NULL);
      CHECK(strstr(f.logText, "jpeg formats decode on the home context") != NULL);
   }
}

/* 堆大小：四个作业槽各一块码流与一块辅助块，六行都回一个值（不回 -1）；尺寸越界
 * 回 -1（与建解码器同一口径）。 */
static void
test_jpeg_heap_bytes(void)
{
   const uint32_t codecs[6] = {
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420,
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_422,
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_444,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_420,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_422,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_444,
   };
   for (unsigned c = 0; c < 6u; ++c) {
      const uint32_t width = 227u, height = 149u;
      const uint64_t want =
         ((uint64_t)d3d10umd_vidcaps::DecoderBufferSize(
             (d3d10umd_vidcaps::Codec)codecs[c],
             d3d10umd_vidcaps::BUFFER_BITSTREAM, width, height) +
          16u + 4096u) * JOB_SLOT_COUNT;
      uint64_t bytes = 0u;
      CHECK(VideoCoreDecHeapBytes(codecs[c], width, height, (uint32_t)DXGIF_NV12, 3u,
                                  &bytes) == 0);
      CHECK(bytes == want);
   }
   uint64_t bytes = 0u;
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 15u, 16u,
                               (uint32_t)DXGIF_NV12, 3u, &bytes) != 0);
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 4096u,
                               4097u, (uint32_t)DXGIF_NV12, 3u, &bytes) != 0);
}

/* testorig.jpg 一帧（4:2:0、NV12 目标 256 行距）：次序 target、sync_before、submit、
 * sync_after、record，不调 chroma_fill；写表的单元 5、格式 0x300，内容与直接对同一
 * 输入调 vcodec_jpeg_build 的结果逐字节相同。 */
static void
test_jpeg_frame_testorig(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   VideoCoreFrameIn in;
   jpeg_testorig_input(&x, &in, 0u, true);
   memcpy(f.blocks[0].host, x.stream, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.chromaFillCount == 0u);
   CHECK(f.syncBeforeCount == 1u);
   CHECK(f.submitCount == 1u);
   CHECK(f.syncAfterCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == f.submittedFence);

   /* 写表：单元 5（rkjpegd）、格式 0x300、17 个寄存器。 */
   CHECK(f.table.Unit == 5u);
   CHECK(f.table.Format == 0x300u);
   CHECK(f.table.Count == 17u);

   /* 次序：target（direct = 1）、sync_before、submit、sync_after、record。 */
   CHECK(f.opCount == 5u);
   if (f.opCount == 5u) {
      CHECK(f.ops[0].kind == FAKE_OP_TARGET);
      CHECK(f.ops[0].arg == 1u);
      CHECK(f.ops[1].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[2].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[3].kind == FAKE_OP_SYNC_AFTER);
      CHECK(f.ops[4].kind == FAKE_OP_RECORD);
      CHECK(f.ops[4].arg == f.submittedFence);
   }

   /* 码流块（可读可写）与辅助块（可写）各一次映射，都是 UNSYNCHRONIZED。 */
   CHECK(f.mapCount == 2u);
   CHECK(f.unmapCount == 2u);
   if (f.mapCount == 2u) {
      CHECK(f.mapUsage[0] == (VCORE_MAP_READ | VCORE_MAP_WRITE |
                              VCORE_MAP_UNSYNCHRONIZED));
      CHECK(f.mapUsage[1] == (VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED));
   }

   /* 写表与直接调库逐字节相同（组库输入与输出描述同值）。 */
   VCODEC_JPEG_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &x.pp;
   lin.Qm = &x.qm;
   lin.Huff = NULL;
   lin.Sampling = VCODEC_JPEG_SAMP_420;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamCpu = (uint8_t *)f.blocks[0].host;
   lin.StreamLength = in.stream_bytes;
   lin.StreamCapacity = (uint32_t)f.blocks[0].bytes;
   lin.TableGpu = (uint32_t)f.blocks[1].va;
   lin.TableCpu = (uint8_t *)f.blocks[1].host;
   lin.OutputGpu = TARGET_LUMA;
   lin.OutputPitch = 256u;
   lin.OutputChromaOffset = TARGET_CHROMA - TARGET_LUMA;
   lin.OutputFormat = VCODEC_JPEG_OUT_NV12;
   RKG_VID_SUB_PRIV want;
   VCODEC_JPEG_BUILD_OUT dout;
   VCODEC_JPEG_ERROR derr;
   memset(&want, 0, sizeof want);
   memset(&dout, 0, sizeof dout);
   memset(&derr, 0, sizeof derr);
   CHECK(vcodec_jpeg_build(&lin, &want, &dout, &derr) == VCODEC_JPEG_OK);
   CHECK(dout.Gray == 0u);
   const bool same = memcmp(&f.table, &want, sizeof want) == 0;
   CHECK(same);
   if (!same) {
      const uint8_t *a = (const uint8_t *)&f.table;
      const uint8_t *b2 = (const uint8_t *)&want;
      unsigned shown = 0;
      for (uint32_t i = 0; i < (uint32_t)sizeof want && shown < 8u; ++i) {
         if (a[i] != b2[i]) {
            fprintf(stderr, "  offset %u: submitted 0x%02X direct 0x%02X\n", i,
                    a[i], b2[i]);
            ++shown;
         }
      }
   }

   /* 不交量化矩阵的帧：库用附录 K 的缺省表，正常提交（份数规则允许缺）。 */
   f.mapCount = 0u;
   f.unmapCount = 0u;
   f.opCount = 0u;
   JpegFixture x2;
   VideoCoreFrameIn in2;
   jpeg_testorig_input(&x2, &in2, 1u, false);
   memcpy(f.blocks[2].host, x2.stream, in2.stream_bytes);
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in2, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 码流缺 EOI（截掉末尾 FF D9）：库在余量里补 FF D9，成功并写一行 D 级日志（每解码
 * 器只有第一次），第二帧不再写。 */
static void
test_jpeg_append_eoi(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   VideoCoreFrameIn in;
   jpeg_testorig_input(&x, &in, 0u, true);
   /* 截掉末尾的 FF D9，scanSize 置 0（库按码流长度定补 EOI 的位置）。 */
   x.stream[JPEG_TESTORIG_LEN - 2u] = 0u;
   x.stream[JPEG_TESTORIG_LEN - 1u] = 0u;
   in.stream_bytes = JPEG_TESTORIG_LEN - 2u;
   x.pp.scanSize[0] = 0u;
   in.buffers.size[FRAME_BUF_BITSTREAM] = in.stream_bytes;
   memcpy(f.blocks[0].host, x.stream, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);
   CHECK(strstr(f.logText, "field=stream.eoi value=1") != NULL);
   const uint8_t *host = (const uint8_t *)f.blocks[0].host;
   CHECK(host[JPEG_TESTORIG_LEN - 2u] == 0xFFu);
   CHECK(host[JPEG_TESTORIG_LEN - 1u] == 0xD9u);

   /* 第二帧：同一输入，补 EOI 的日志不再写。 */
   f.logText[0] = '\0';
   f.logCount = 0u;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);
   CHECK(strstr(f.logText, "stream.eoi") == NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 灰度图（4:0:0）：numComponents 1，尺寸取库单测的单分量用例（64×48）。码流是
 * SOI、SOS（Ns = 1）与熵编码段，SOS 在偏移 2，逐段走读不到 SOF（库因此不核采样
 * 因子）。chroma_fill 在 sync_before 之前调用一次；填充失败时 FAILED、stage
 * "chroma-fill"、不提交。 */
static void
test_jpeg_gray(void)
{
   enum { GRAY_LEN = 64u, GRAY_CAP = 80u };

   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 64u,
                     48u, (uint32_t)DXGIF_NV12);
   f.targetHeightAligned = 64u;
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   memset(&x, 0, sizeof x);
   x.stream[0] = 0xFFu;
   x.stream[1] = 0xD8u;
   x.stream[2] = 0xFFu;
   x.stream[3] = 0xDAu;
   x.stream[4] = 0x00u;
   x.stream[5] = 0x08u;
   x.stream[6] = 0x01u;
   x.stream[7] = 0x01u;
   x.stream[8] = 0x00u;
   x.stream[9] = 0x00u;
   x.stream[10] = 0x3Fu;
   x.stream[11] = 0x00u;
   x.stream[GRAY_LEN - 2u] = 0xFFu;
   x.stream[GRAY_LEN - 1u] = 0xD9u;
   x.pp.width = 64u;
   x.pp.height = 48u;
   x.pp.numComponents = 1u;
   x.pp.bitDepth = 8u;
   x.pp.quantizationTableSelector[0] = 0u;
   x.pp.scanOffset[0] = 2u;
   x.pp.scanSize[0] = GRAY_LEN - 2u;
   x.pp.componentIdentifier[0] = 1u;

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.stream_bytes = GRAY_LEN;
   in.pic = &x.pp;
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_MJPEG));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, GRAY_LEN);
   memcpy(f.blocks[0].host, x.stream, GRAY_LEN);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.chromaFillCount == 1u);
   CHECK(f.submitCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(f.opCount == 6u);
   if (f.opCount == 6u) {
      CHECK(f.ops[0].kind == FAKE_OP_TARGET);
      CHECK(f.ops[1].kind == FAKE_OP_CHROMA_FILL);
      CHECK(f.ops[2].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[3].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[4].kind == FAKE_OP_SYNC_AFTER);
      CHECK(f.ops[5].kind == FAKE_OP_RECORD);
   }

   /* 填充失败：FAILED、stage chroma-fill，不提交、不记输出栅栏。 */
   f.chromaFillResult = 1;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_FAILED);
   CHECK(o2.stage != NULL && strcmp(o2.stage, "chroma-fill") == 0);
   CHECK(f.chromaFillCount == 2u);
   CHECK(f.submitCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(strstr(f.logText, "field=chromaFill value=failed") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* YUY2 目标（4:2:2 的两行）：输出描述是 107、色度偏移 0，写表与直接调库的结果
 * 逐字节相同。码流是 SOI、SOS（Ns = 3）与熵编码段（SOS 在偏移 2，没有可核的
 * SOF；本机没有 4:2:2 的样本文件）。 */
static void
test_jpeg_yuy2(void)
{
   enum { LEN = 96u };

   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_422, 227u,
                     149u, (uint32_t)DXGIF_YUY2);
   f.targetStride = 512u;          /* align(227 × 2, 256) */
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   memset(&x, 0, sizeof x);
   x.stream[0] = 0xFFu;
   x.stream[1] = 0xD8u;
   x.stream[2] = 0xFFu;
   x.stream[3] = 0xDAu;
   x.stream[4] = 0x00u;
   x.stream[5] = 0x0Cu;
   x.stream[6] = 0x03u;
   x.stream[7] = 0x01u;
   x.stream[8] = 0x00u;
   x.stream[9] = 0x02u;
   x.stream[10] = 0x11u;
   x.stream[11] = 0x03u;
   x.stream[12] = 0x11u;
   x.stream[13] = 0x00u;
   x.stream[14] = 0x3Fu;
   x.stream[15] = 0x00u;
   x.stream[LEN - 2u] = 0xFFu;
   x.stream[LEN - 1u] = 0xD9u;
   x.pp.width = 227u;
   x.pp.height = 149u;
   x.pp.numComponents = 3u;
   x.pp.bitDepth = 8u;
   x.pp.quantizationTableSelector[0] = 0u;
   x.pp.quantizationTableSelector[1] = 1u;
   x.pp.quantizationTableSelector[2] = 1u;
   x.pp.scanOffset[0] = 2u;
   x.pp.scanSize[0] = LEN - 2u;
   x.pp.componentIdentifier[0] = 1u;
   x.pp.componentIdentifier[1] = 2u;
   x.pp.componentIdentifier[2] = 3u;

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.stream_bytes = LEN;
   in.pic = &x.pp;
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_MJPEG));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, LEN);
   memcpy(f.blocks[0].host, x.stream, LEN);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.chromaFillCount == 0u);
   CHECK(f.submitCount == 1u);

   VCODEC_JPEG_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &x.pp;
   lin.Qm = NULL;
   lin.Huff = NULL;
   lin.Sampling = VCODEC_JPEG_SAMP_422;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamCpu = (uint8_t *)f.blocks[0].host;
   lin.StreamLength = LEN;
   lin.StreamCapacity = (uint32_t)f.blocks[0].bytes;
   lin.TableGpu = (uint32_t)f.blocks[1].va;
   lin.TableCpu = (uint8_t *)f.blocks[1].host;
   lin.OutputGpu = TARGET_LUMA;
   lin.OutputPitch = 512u;
   lin.OutputChromaOffset = 0u;
   lin.OutputFormat = VCODEC_JPEG_OUT_YUY2;
   RKG_VID_SUB_PRIV want;
   VCODEC_JPEG_BUILD_OUT dout;
   VCODEC_JPEG_ERROR derr;
   memset(&want, 0, sizeof want);
   memset(&dout, 0, sizeof dout);
   memset(&derr, 0, sizeof derr);
   CHECK(vcodec_jpeg_build(&lin, &want, &dout, &derr) == VCODEC_JPEG_OK);
   CHECK(memcmp(&f.table, &want, sizeof want) == 0);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 库拒绝（bitDepth 12）：REJECTED，日志含库原因短名 BIT_DEPTH 与字段、取值，不提交。 */
static void
test_jpeg_lib_reject(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   VideoCoreFrameIn in;
   jpeg_testorig_input(&x, &in, 0u, true);
   x.pp.bitDepth = 12u;
   memcpy(f.blocks[0].host, x.stream, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 0u);
   CHECK(strstr(f.logText, "field=pp.bit_depth value=12") != NULL);
   CHECK(strstr(f.logText, "(BIT_DEPTH)") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 回调表缺 chroma_fill：JPEG 的帧拒绝并写原因；H.264 不受影响（它不调用这一项，
 * 本文件其余 H.264 用例用同一份不带这一项的回调表）。 */
static void
test_jpeg_sink_callbacks_missing(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   VideoCoreFrameIn in;
   jpeg_testorig_input(&x, &in, 0u, true);
   memcpy(f.blocks[0].host, x.stream, in.stream_bytes);

   struct VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 0u);
   CHECK(strstr(f.logText, "field=chroma_fill value=NULL") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core2) == 0);
   VideoCoreDecDestroy(&core2);
   CHECK(f2.releaseCount == f2.blockCount);
}

/* ---- 换上下文句柄（另一条队列）与解绑 ---- */

/* 最近一次 CPU 等待的栅栏值（没有时回 0）。 */
static uint64_t
fake_last_wait(const Fake *f)
{
   for (unsigned i = f->opCount; i > 0u; --i)
      if (f->ops[i - 1u].kind == FAKE_OP_CPU_WAIT)
         return f->ops[i - 1u].arg;
   return 0u;
}

/* 建一个 H.264 解码器并提交两帧（槽 0 与槽 1）：作业槽环里两槽都忙、栅栏值是两次
 * 提交的值。 */
static bool
rebind_two_frames(Fake *f, struct VideoCoreDecoder *core)
{
   decoder_init(f, core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   f->submitResult = VIDEO_SUBMIT_OK;
   f->varyingFence = 1;
   f->commitSlots = 1;
   CHECK(VideoCoreDecBuild(core) == 0);

   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (stream == NULL)
      return false;
   h264_write_stream(f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
   h264_write_stream(f, 1u, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);
   const VideoCoreFrameSink sink = fake_sink(f);
   for (uint32_t i = 0; i < 2u; ++i) {
      in.slot = i;
      in.frame = i;
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_OK);
   }
   free(stream);
   CHECK(f->submitCount == 2u);
   return f->submitCount == 2u;
}

/* 1. 提交两帧之后换到另一条队列的句柄：CPU 等一次、等的是第二帧的栅栏；作业槽环
 * 全空闲；句柄换了；块与块的地址不动。2. 等待失败：回等待的返回值、句柄不换。 */
static void
test_rebind(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   if (!rebind_two_frames(&f, &core)) {
      VideoCoreDecDestroy(&core);
      return;
   }

   const unsigned waitsBefore = f.waitCount;
   const uint64_t slot0Va = f.blocks[1].va;
   const unsigned blocksBefore = f.blockCount;
   const uint64_t lastFence = f.submittedFence;

   CHECK(core.ring.slot[0].busy && core.ring.slot[1].busy);
   CHECK(VideoCoreDecRebind(&core, &g_node_home2, &g_node_job2) == 0);
   CHECK(f.waitCount == waitsBefore + 1u);
   CHECK(fake_last_wait(&f) == lastFence);
   CHECK(!core.ring.slot[0].busy && !core.ring.slot[1].busy);
   CHECK(core.node_home == &g_node_home2 && core.node_job == &g_node_job2);
   CHECK(f.blockCount == blocksBefore);
   CHECK(f.blocks[1].va == slot0Va);
   CHECK(core.slot[0].bitstream.va == slot0Va);
   CHECK(f.releaseCount == 0u);

   /* 再解一帧（新句柄上），等待失败时换句柄失败、环与句柄都不动。 */
   {
      uint8_t *stream = h264_main_frame0_stream();
      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      VideoCoreFrameIn in;
      CHECK(stream != NULL);
      if (stream != NULL) {
         h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
         h264_frame0_input(&in, &pic, &qm, slices);
         const VideoCoreFrameSink sink = fake_sink(&f);
         CHECK(VideoCoreDecEndFrame(&core, &in, &sink).result == VIDEO_DEC_OK);
         free(stream);
      }
   }
   CHECK(core.ring.slot[0].busy);
   f.waitResult = -EIO;
   CHECK(VideoCoreDecRebind(&core, &g_node_home, &g_node_job) == -EIO);
   CHECK(core.node_home == &g_node_home2 && core.node_job == &g_node_job2);
   CHECK(core.ring.slot[0].busy);
   f.waitResult = 0;

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 4. 解绑（两个句柄都为空）之后再拆解码器：解绑时等最后一个作业，拆的时候没有要
 * 等的栅栏，放块次数等于建块次数。 */
static void
test_rebind_unbind(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   if (!rebind_two_frames(&f, &core)) {
      VideoCoreDecDestroy(&core);
      return;
   }

   const unsigned waitsBefore = f.waitCount;
   CHECK(VideoCoreDecRebind(&core, NULL, NULL) == 0);
   CHECK(f.waitCount == waitsBefore + 1u);
   CHECK(core.node_home == NULL && core.node_job == NULL);
   CHECK(!core.ring.slot[0].busy && !core.ring.slot[1].busy);

   VideoCoreDecDestroy(&core);
   CHECK(f.waitCount == waitsBefore + 1u);
   CHECK(f.releaseCount == f.blockCount);
   CHECK(core.built == 0);
}

/* 3. AV1 有在途作业时换句柄：先等作业上下文的在途栅栏，在途记录清掉（再换一次
 * 不再等）。输入取 av1-1-b8-01 段第 0 帧（关键帧，66×66，8 位，NV12）。
 *
 * 作业值不进主环：AV1 的提交在单元 2 上，接点表不把它记进主上下文的环（D3D12 一侧
 * 的提交接点对 AV1 不记账），接力也回 0（没有主上下文的值可记）。主环里这一帧的值
 * 因此是 0，拆堆与解绑不会拿单元 2 的值去等 node_home。 */
static void
test_rebind_av1_pending(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;
   f.varyingFence = 1;
   /* 与 D3D12 的提交接点同一形态：AV1 的提交不记作业槽（记了就是单元 2 的值进了
    * 主上下文的环）。 */
   f.commitSlots = 0;
   f.targetStride = k_dump_av1_1_b8_01_size_66x66_stride;
   f.targetHeightAligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
   f.targetDxgi = (uint32_t)DXGIF_NV12;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, 66u, 66u,
                (uint32_t)DXGIF_NV12);
   f.targetStride = k_dump_av1_1_b8_01_size_66x66_stride;
   f.targetHeightAligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
   f.targetDxgi = (uint32_t)DXGIF_NV12;
   CHECK(VideoCoreDecBuild(&core) == 0);

   /* 本帧的码流写进槽 0 的码流块（建块的次序：AV1 每槽只有一块码流）。 */
   const uint32_t bytes = k_dump_av1_1_b8_01_size_66x66_stream_bytes[0];
   CHECK(1u < f.blockCount);
   if (1u < f.blockCount && f.blocks[0].host != NULL &&
       f.blocks[0].bytes >= bytes) {
      memcpy(f.blocks[0].host,
             k_dump_av1_1_b8_01_size_66x66_stream_data +
                k_dump_av1_1_b8_01_size_66x66_stream_off[0],
             bytes);
   }

   const DXVA_PicParams_AV1 *pp =
      (const DXVA_PicParams_AV1 *)k_dump_av1_1_b8_01_size_66x66_pic[0];
   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 0u;
   in.stream_bytes = bytes;
   in.slice_cap = k_dump_av1_1_b8_01_size_66x66_tile_count[0];
   in.pic = pp;
   in.slices = (void *)k_dump_av1_1_b8_01_size_66x66_tiles[0];
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_AV1));
   FrameBuffersRecord(in.buffers, BUFFER_SLICE_CONTROL,
                      k_dump_av1_1_b8_01_size_66x66_tile_count[0] *
                         (uint32_t)sizeof(DXVA_Tile_AV1));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, bytes);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);
   if (f.submitCount != 1u) {
      fprintf(stderr, "  av1 frame: %s\n", f.logText);
      VideoCoreDecDestroy(&core);
      return;
   }
   const uint64_t jobFence = f.submittedFence;

   /* 接力回 0：公共层走"CPU 等本帧作业"的一支，在作业上下文上等一次（假接点立即
    * 回），主环里这一帧记的值是 0、没有忙槽。 */
   CHECK(f.waitCount == 1u);
   CHECK(fake_last_wait(&f) == jobFence);
   CHECK(!core.ring.slot[0].busy && core.ring.slot[0].fence == 0u);

   /* 换句柄：在途作业还没有取回，先等作业上下文上那一个栅栏。 */
   const unsigned waitsBefore = f.waitCount;
   CHECK(VideoCoreDecRebind(&core, &g_node_home2, &g_node_job2) == 0);
   CHECK(f.waitCount == waitsBefore + 1u);
   CHECK(fake_last_wait(&f) == jobFence);
   CHECK(core.node_home == &g_node_home2 && core.node_job == &g_node_job2);

   /* 在途记录与作业槽环都清过：再换一次不再等。 */
   const unsigned waits2 = f.waitCount;
   CHECK(VideoCoreDecRebind(&core, &g_node_home, &g_node_job) == 0);
   CHECK(f.waitCount == waits2);

   /* 拆解码器：没有要等的栅栏（在途记录已清、主环是空的），不会因等主上下文而卡住。 */
   VideoCoreDecDestroy(&core);
   CHECK(f.waitCount == waits2);
   CHECK(f.releaseCount == f.blockCount);
}

/* ---- 表面号的亮度地址改记（参考帧换成应用另给的一张纹理） ---- */

/* 解一帧：当前帧用 index 号，第一个参考用 ref0 号（0xFF 表示没有参考）。码流取
 * h264-main 的首帧。成功回真。 */
static bool
h264_decode_with_surfaces(Fake *f, struct VideoCoreDecoder *core, uint32_t slot,
                          uint32_t frame, uint32_t index, uint32_t ref0)
{
   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (stream == NULL)
      return false;
   h264_write_stream(f, slot, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);
   pic.CurrPic.bPicEntry = (uint8_t)(index & 0x7Fu);
   memset(pic.RefFrameList, 0xFF, sizeof pic.RefFrameList);
   if (ref0 != 0xFFu)
      pic.RefFrameList[0].bPicEntry = (uint8_t)(ref0 & 0x7Fu);
   in.slot = slot;
   in.frame = frame;

   const VideoCoreFrameSink sink = fake_sink(f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(core, &in, &sink);
   free(stream);
   return o.result == VIDEO_DEC_OK;
}

/* 1. 表面号 3 解过一帧之后把它的亮度地址改记成 0x12340000，再解一帧以 3 为参考：
 * 库组表时第 3 项就是改记的地址（与结束帧调的是同一个 BuildLibrarySurfaces）。
 * 2. 没有记入的号回非 0、表不变。3. AV1 回 0（参考读堆里的内部面，表不改）。 */
static void
test_surface_set_luma(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   CHECK(h264_decode_with_surfaces(&f, &core, 0u, 0u, 3u, 0xFFu));
   CHECK(core.h264_table.entry[3].used);
   CHECK(f.submitCount == 1u);

   /* 没有记入的号：回非 0、不造项。 */
   SurfaceEntry before9 = core.h264_table.entry[9];
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 9u, 0x12340000u) != 0);
   CHECK(memcmp(&before9, &core.h264_table.entry[9], sizeof before9) == 0);

   /* 记入的号：改记成功。 */
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0x12340000u) == 0);
   CHECK(core.h264_table.entry[3].lumaGpu == 0x12340000u);

   /* 第二帧以 3 为参考：库输入的第 3 项是改记的地址（组表与结束帧同一路）。 */
   {
      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      VideoCoreFrameIn in;
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.CurrPic.bPicEntry = 1u;
      memset(pic.RefFrameList, 0xFF, sizeof pic.RefFrameList);
      pic.RefFrameList[0].bPicEntry = 3u;

      SurfaceTable table = core.h264_table;
      const uint32_t colmv =
         (uint32_t)core.colmv[PicEntryIndex(pic.CurrPic.bPicEntry)].va;
      (void)SurfaceUpdateCurrent(table, pic, TARGET_LUMA, colmv);
      const LibSurfaceBuild sb = BuildLibrarySurfaces(table, pic);
      CHECK(sb.ok);
      CHECK(sb.surfaces[3].lumaGpu == 0x12340000u);
   }
   CHECK(h264_decode_with_surfaces(&f, &core, 1u, 1u, 1u, 3u));
   CHECK(f.submitCount == 2u);
   /* 这一帧没有改参考 3 的地址。 */
   CHECK(core.h264_table.entry[3].lumaGpu == 0x12340000u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   /* AV1：参考读堆里的内部参考面，改记回 0、不改表。 */
   {
      Fake a;
      memset(&a, 0, sizeof a);
      struct VideoCoreDecoder av1;
      decoder_init(&a, &av1, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, 66u, 66u,
                   (uint32_t)DXGIF_NV12);
      a.targetStride = k_dump_av1_1_b8_01_size_66x66_stride;
      a.targetHeightAligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
      CHECK(VideoCoreDecBuild(&av1) == 0);
      CHECK(VideoCoreDecSurfaceSetLuma(&av1, 5u, 0x12340000u) == 0);
      VideoCoreDecDestroy(&av1);
      CHECK(a.releaseCount == a.blockCount);
   }
}

/* ---- 跨堆参考（VP9） -------------------------------------------------------- */

/* 写表里 reg 号那一项的值；没有这一项回 0。 */
static int
vp9_table_value(const RKG_VID_SUB_PRIV &t, uint32_t reg, uint32_t *out)
{
   for (uint32_t i = 0; i < t.Count; ++i) {
      if (t.Entry[i].Reg == reg) {
         *out = t.Entry[i].Value;
         return 1;
      }
   }
   return 0;
}

/* 按 VP9 解压缩头的位序（高位在前）改一段位串。 */
static void
set_bits_msb(uint8_t *buf, uint32_t pos, uint32_t count, uint32_t value)
{
   for (uint32_t i = 0u; i < count; ++i) {
      const uint32_t bit = pos + i;
      const uint32_t shift = 7u - (bit & 7u);

      if ((value >> (count - 1u - i)) & 1u)
         buf[bit >> 3] |= (uint8_t)(1u << shift);
      else
         buf[bit >> 3] &= (uint8_t)~(1u << shift);
   }
}

/* 3. VP9 解码器上把另一个堆的表面号 5（960×540，行距 1024，对齐高 576）导入本堆的
 * 表，再解一帧：本帧 1280×720（码流的 found_ref 取第 0 槽的编码尺寸，第 1 槽记
 * 参考 5 的 960×540），参考 5 用导入的亮度地址、行距与对齐高，参考缩放按 960 与
 * 1280 两种宽度算出 (960 << 14) / 1280。4. H.264 解码器上导入与查询回非 0。 */
static void
test_vp9_import(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE0, 1280u,
                720u, (uint32_t)DXGIF_NV12);
   f.targetStride = 1280u;
   f.targetHeightAligned = 768u;
   f.targetDxgi = (uint32_t)DXGIF_NV12;
   CHECK(VideoCoreDecBuild(&core) == 0);

   /* 导入与查询：导入的六项原样取回；没有记入的号回非 0。 */
   CHECK(VideoCoreDecVp9Import(&core, 5u, 0x20000000u, 960u, 540u, 1024u, 576u,
                               8u) == 0);
   {
      uint64_t luma = 0;
      uint32_t width = 0, height = 0, stride = 0, aligned = 0, bits = 0;

      CHECK(VideoCoreDecVp9Query(&core, 5u, &luma, &width, &height, &stride,
                                 &aligned, &bits) == 0);
      CHECK(luma == 0x20000000u && width == 960u && height == 540u &&
            stride == 1024u && aligned == 576u && bits == 8u);
      CHECK(VideoCoreDecVp9Query(&core, 4u, &luma, &width, &height, &stride,
                                 &aligned, &bits) != 0);
   }

   /* 本帧的码流写进槽 0 的码流块（VP9 每槽只有一块码流：行缓冲之后）。 */
   {
      const uint32_t bytes = k_dump_vp9_conf_lf_deltas_stream_bytes[1];

      CHECK(1u < f.blockCount && f.blocks[1].host != NULL &&
            f.blocks[1].bytes >= bytes);
      if (1u < f.blockCount && f.blocks[1].host != NULL &&
          f.blocks[1].bytes >= bytes) {
         uint8_t *host = (uint8_t *)f.blocks[1].host;

         memcpy(host,
                k_dump_vp9_conf_lf_deltas_stream_data +
                   k_dump_vp9_conf_lf_deltas_stream_off[1],
                bytes);
         /* 68960ceb4 起库按 frame_refs[name].Index7Bits 的实际表面号到
          * ref_frame_map 里查编码尺寸；本帧 LAST 的 frame_refs[0] 指向导入的
          * 表面 5（960×540），而本帧尺寸是 1280×720，码流的 found_ref（LAST）
          * 会要求参考尺寸等于本帧。把第 1 帧非压缩头里的 found_ref 三位清 0
          * （位 31～33），改成显式帧尺寸：位 34～49 写宽 − 1，位 50～65 写高
          * − 1。压缩头在非压缩头之后不动，用例仍按 960×540 参考与 1280×720
          * 本帧算缩放。 */
         set_bits_msb(host, 31u, 3u, 0u);
         set_bits_msb(host, 34u, 16u, 1280u - 1u);
         set_bits_msb(host, 50u, 16u, 720u - 1u);
      }
   }

   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   memcpy(&pic, k_dump_vp9_conf_lf_deltas_pic[1], sizeof pic);
   memcpy(&slice, k_dump_vp9_conf_lf_deltas_slice[1], sizeof slice);
   pic.CurrPic.Index7Bits = 4u;
   pic.width = 1280u;
   pic.height = 720u;
   for (uint32_t i = 0; i < 8u; ++i) {
      pic.ref_frame_map[i].Index7Bits = 127u;
      pic.ref_frame_coded_width[i] = 0u;
      pic.ref_frame_coded_height[i] = 0u;
   }
   /* 第 0 槽是码流 found_ref 取的尺寸来源（本帧的 1280×720）；第 1 槽记参考 5。 */
   pic.ref_frame_map[0].Index7Bits = 3u;
   pic.ref_frame_coded_width[0] = 1280u;
   pic.ref_frame_coded_height[0] = 720u;
   pic.ref_frame_map[1].Index7Bits = 5u;
   pic.ref_frame_coded_width[1] = 960u;
   pic.ref_frame_coded_height[1] = 540u;
   for (uint32_t i = 0; i < 3u; ++i)
      pic.frame_refs[i].Index7Bits = 127u;
   pic.frame_refs[0].Index7Bits = 5u;

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 1u;
   in.stream_bytes = k_dump_vp9_conf_lf_deltas_stream_bytes[1];
   in.slice_cap = 1u;
   in.pic = &pic;
   in.slices = &slice;
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_VP9));
   FrameBuffersRecord(in.buffers, BUFFER_SLICE_CONTROL,
                      (uint32_t)sizeof(DXVA_Slice_VPx_Short));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   if (o.result != VIDEO_DEC_OK)
      fprintf(stderr, "  vp9 cross-heap frame: %s\n", f.logText);
   CHECK(f.submitCount == 1u);
   {
      uint32_t value = 0;

      /* 参考 0 的地址、行距与亮度平面大小都是导入的那一块。 */
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_ADDR_REG(0), &value) &&
            value == 0x20000000u);
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_STRIDE_Y_REG(0), &value) &&
            value == 1024u / 16u);
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_Y_SIZE_REG(0), &value) &&
            value == 1024u * 576u / 16u);
      /* 参考缩放按 960 与 1280 两种宽度：(960 << 14) / 1280；高度相同。 */
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_SCALE_HOR_REG(0), &value) &&
            value == (uint32_t)((960u << 14) / 1280u));
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_SCALE_VER_REG(0), &value) &&
            value == (uint32_t)((540u << 14) / 720u));
   }

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   /* 4. H.264 解码器：导入与查询都回非 0，表不变。 */
   {
      Fake h;
      memset(&h, 0, sizeof h);
      h.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder h264;
      decoder_init(&h, &h264, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&h264) == 0);
      CHECK(VideoCoreDecVp9Import(&h264, 5u, 0x20000000u, 960u, 540u, 1024u,
                                  576u, 8u) != 0);
      {
         uint64_t luma = 1;
         uint32_t width = 1, height = 1, stride = 1, aligned = 1, bits = 1;

         CHECK(VideoCoreDecVp9Query(&h264, 5u, &luma, &width, &height, &stride,
                                    &aligned, &bits) != 0);
         CHECK(luma == 1u && width == 1u && height == 1u && stride == 1u &&
               aligned == 1u && bits == 1u);
      }
      VideoCoreDecDestroy(&h264);
      CHECK(h.releaseCount == h.blockCount);
   }
}

/* 单色（4:0:0）与 10 位：三种情形各走一遍结束帧。
 *
 *   1. 单色 + NV12：交上去，色度填充回调调一次，且排在 3D → 视频的等待之前（填充在
 *      3D 上下文上提交，先于解码作业）。
 *   2. 单色而调用方没给色度填充回调：这一帧不交（REJECT、field=chroma_fill），不进
 *      内核、不置"等 IDR 帧"。
 *   3. 10 位码流配 NV12：不交（输出格式与位深不符），也不置等待；配 P010 时交上去，
 *      解码单元写紧凑 10 位、结束帧之后按位深 10 转成 P010。
 */
static void
test_h264_mono_and_ten_bit(void)
{
   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (!stream)
      return;

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;

   /* 1. 单色 + NV12。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.chroma_format_idc = 0u;

      struct VideoCoreFrameSink sink = fake_sink(&f);
      sink.chroma_fill = sink_chroma_fill;
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(f.submitCount == 1u);
      CHECK(f.chromaFillCount == 1u);
      /* 填充在 3D → 视频的等待之前：ops 里 CHROMA_FILL 排在 SYNC_BEFORE 之前。 */
      {
         unsigned fill = (unsigned)-1, before = (unsigned)-1;
         for (unsigned i = 0; i < f.opCount; ++i) {
            if (f.ops[i].kind == FAKE_OP_CHROMA_FILL && fill == (unsigned)-1)
               fill = i;
            if (f.ops[i].kind == FAKE_OP_SYNC_BEFORE && before == (unsigned)-1)
               before = i;
         }
         CHECK(fill != (unsigned)-1 && before != (unsigned)-1 && fill < before);
      }
      VideoCoreDecDestroy(&core);
   }

   /* 2. 单色而回调表里没有色度填充：不交，也不置等待。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.chroma_format_idc = 0u;

      const struct VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(f.submitCount == 0u);
      CHECK(f.chromaFillCount == 0u);
      CHECK(core.h264_rejected == 0u);
      VideoCoreDecDestroy(&core);
   }

   /* 3a. 10 位码流配 NV12：不交，也不置等待。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.bit_depth_luma_minus8 = 2u;
      pic.bit_depth_chroma_minus8 = 2u;

      const struct VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(f.submitCount == 0u);
      CHECK(core.h264_rejected == 0u);
      VideoCoreDecDestroy(&core);
   }

   /* 3b. 10 位码流配 P010：交上去，紧凑面按位深 10 转成 P010。目标行距取紧凑 10 位
    * 的一行（320 × 10 / 8 = 400，按 64 对齐到 448）。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_P010);
      CHECK(VideoCoreDecBuild(&core) == 0);
      f.targetCompact = 1;
      f.targetDxgi = (uint32_t)DXGIF_P010;
      f.targetStride = 448u;
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.bit_depth_luma_minus8 = 2u;
      pic.bit_depth_chroma_minus8 = 2u;

      const struct VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(f.submitCount == 1u);
      CHECK(f.convertCount == 1u);
      CHECK(f.convertBits == 10u);
      CHECK(f.chromaFillCount == 0u);
      /* 10 位 H.264 的参考是紧凑面：SetLuma 不得把表里的项覆写成应用 P010 的地址。 */
      {
         const DXVA_PicParams_H264 *vec =
            (const DXVA_PicParams_H264 *)k_dump_h264_main_pic[0];
         const uint32_t idx = (uint32_t)vec->CurrPic.bPicEntry & 0x7fu;
         const SurfaceEntry before = core.h264_table.entry[idx];

         CHECK(core.h264_table.entry[idx].used);
         CHECK(VideoCoreDecSurfaceSetLuma(&core, idx, 0x12340000u) == 0);
         CHECK(memcmp(&before, &core.h264_table.entry[idx], sizeof before) == 0);
         CHECK(core.h264_table.entry[idx].lumaGpu != 0x12340000u);
      }
      VideoCoreDecDestroy(&core);
   }

   free(stream);
}

/* ---- 选作业槽：轮转、等待、设备丢失传播 ---- */

static void
test_pick_slot(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   /* 四槽轮转 0→1→2→3→0→1：前四步选空闲槽；四槽全忙后选最早完成的一槽、
    * CPU 等它的栅栏并回收，成功时 wait_fence 保持 0、槽号是回收后的槽。 */
   f.fence = 0u;
   static const uint64_t fences[6] = { 10u, 20u, 30u, 40u, 50u, 60u };
   for (uint32_t step = 0u; step < 6u; ++step) {
      const unsigned waitsBefore = f.waitCount;
      const unsigned opsBefore = f.opCount;
      uint32_t slot = 99u;
      uint64_t waitFence = 99u;
      const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
      const uint32_t expectedSlot = step < 4u ? step : step - 4u;
      CHECK(r == 0);
      CHECK(slot == expectedSlot);
      if (step < 4u) {
         CHECK(f.waitCount == waitsBefore);
         CHECK(waitFence == 0u);
      } else {
         const uint64_t expectedWait = fences[step - 4u];
         bool sawWait = false;
         CHECK(f.waitCount == waitsBefore + 1u);
         CHECK(waitFence == 0u);
         for (unsigned i = opsBefore;
              i < f.opCount && i < (unsigned)FAKE_MAX_OPS; ++i)
            sawWait = sawWait || (f.ops[i].kind == FAKE_OP_CPU_WAIT &&
                                  f.ops[i].arg == expectedWait);
         CHECK(sawWait);
      }
      CHECK(JobSlotCommit(core.ring, slot, fences[step]));
   }

   /* 四槽全忙且等待失败：返回值原样传播、*out_wait_fence 是等的那一槽。 */
   JobSlotRingInit(core.ring);
   CHECK(JobSlotCommit(core.ring, 0u, 0x111u));
   CHECK(JobSlotCommit(core.ring, 1u, 0x222u));
   CHECK(JobSlotCommit(core.ring, 2u, 0x333u));
   CHECK(JobSlotCommit(core.ring, 3u, 0x444u));
   f.waitResult = -EIO;
   {
      const unsigned waitsBefore = f.waitCount;
      const unsigned lostBefore = f.lostCount;
      uint32_t slot = 0xAAu;
      uint64_t waitFence = 0xBBu;
      const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
      CHECK(r == -EIO);
      CHECK(waitFence == 0x111u);
      CHECK(f.waitCount == waitsBefore + 1u);
      CHECK(f.lostCount == lostBefore);
   }

   /* 等待回 -ENODEV：返回 -ENODEV、wait_fence 是等的那一槽，设备丢失经
    * core->lost 上报一次（原因取等待的调用点 "job-slot"）。 */
   f.waitResult = -ENODEV;
   {
      const unsigned waitsBefore = f.waitCount;
      const unsigned lostBefore = f.lostCount;
      uint32_t slot = 0xAAu;
      uint64_t waitFence = 0xBBu;
      f.lostReason[0] = '\0';
      const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
      CHECK(r == -ENODEV);
      CHECK(waitFence == 0x111u);
      CHECK(f.waitCount == waitsBefore + 1u);
      CHECK(f.lostCount == lostBefore + 1u);
      CHECK(strcmp(f.lostReason, "job-slot") == 0);
   }
   f.waitResult = 0u;

   /* 栅栏读到饱和值：不选槽、wait_fence 是饱和值、回 -ENODEV 并上报
    * "video-fence"。 */
   f.fence = UINT64_MAX;
   {
      const unsigned lostBefore = f.lostCount;
      uint32_t slot = 0xAAu;
      uint64_t waitFence = 0u;
      const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
      CHECK(r == -ENODEV);
      CHECK(waitFence == UINT64_MAX);
      CHECK(f.lostCount == lostBefore + 1u);
      CHECK(strcmp(f.lostReason, "video-fence") == 0);
   }

   f.fence = 0u;
   JobSlotRingInit(core.ring);
   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 选作业槽的空指针负测：必选出参为空时回 -EINVAL，不解引用、不改写其它出参、
 * 不碰设备（不等栅栏、不读栅栏、不上报丢失）。 */
static void
test_pick_slot_null_args(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   uint32_t slot = 0xAAu;
   uint64_t waitFence = 0xBBu;
   const unsigned opsBefore = f.opCount;
   const unsigned waitsBefore = f.waitCount;
   const unsigned lostBefore = f.lostCount;

   CHECK(VideoCoreDecPickSlot(&core, NULL, &waitFence) == -EINVAL);
   CHECK(waitFence == 0xBBu);
   CHECK(VideoCoreDecPickSlot(&core, &slot, NULL) == -EINVAL);
   CHECK(slot == 0xAAu);
   CHECK(VideoCoreDecPickSlot(&core, NULL, NULL) == -EINVAL);
   CHECK(VideoCoreDecPickSlot(NULL, &slot, &waitFence) == -EINVAL);
   CHECK(slot == 0xAAu);
   CHECK(waitFence == 0xBBu);
   CHECK(f.opCount == opsBefore);
   CHECK(f.waitCount == waitsBefore);
   CHECK(f.lostCount == lostBefore);

   /* 两个出参都有效时照常选槽，出参在入口先清 0。 */
   slot = 0xAAu;
   waitFence = 0xBBu;
   CHECK(VideoCoreDecPickSlot(&core, &slot, &waitFence) == 0);
   CHECK(slot < (uint32_t)JOB_SLOT_COUNT);
   CHECK(waitFence == 0u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* ---- 灰色错误参考面（core_gray_build）：字节内容、布局与失败安全 ---- */

static void
check_gray_bytes_8(const uint8_t *host, uint64_t bytes)
{
   CHECK(host != NULL);
   if (!host)
      return;
   for (uint64_t i = 0u; i < bytes; ++i) {
      if (host[i] != 0x80u) {
         CHECK(host[i] == 0x80u);
         return;
      }
   }
}

/* 10 位紧凑灰面：每个样本 512（位 9 置 1），按低位在前的位串排：亮度 height 行、
 * 色度 height/2 行，每行 width 个样本；行尾到 stride 的填充与有效区之后的尾部为 0。 */
static void
check_gray_bytes_10(const uint8_t *host, uint64_t bytes, uint32_t width,
                    uint32_t stride, uint32_t height)
{
   CHECK(host != NULL);
   if (!host)
      return;
   uint8_t *expected = (uint8_t *)calloc(1u, (size_t)stride);
   CHECK(expected != NULL);
   if (!expected)
      return;
   for (uint32_t x = 0u; x < width; ++x) {
      const uint32_t bit = x * 10u + 9u;
      expected[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
   }
   uint32_t badRows = 0u;
   for (uint32_t plane = 0u; plane < 2u; ++plane) {
      const uint32_t rows = plane == 0u ? height : height / 2u;
      const uint8_t *base = host + (uint64_t)stride * (uint64_t)height * plane;
      for (uint32_t y = 0u; y < rows; ++y) {
         const uint8_t *row = base + (uint64_t)stride * y;
         if (memcmp(row, expected, (size_t)stride) != 0)
            ++badRows;
      }
   }
   CHECK(badRows == 0u);
   const uint64_t used = (uint64_t)stride * height +
                         (uint64_t)stride * (height / 2u);
   bool tailZero = true;
   for (uint64_t i = used; i < bytes; ++i)
      tailZero = tailZero && host[i] == 0u;
   CHECK(tailZero);
   free(expected);
}

static void
test_gray_build(void)
{
   const unsigned grayLumaIdx = 1u + 2u * (unsigned)JOB_SLOT_COUNT;

   /* 1. H.264 8 位 NV12：建解码器时建灰面，两个平面与对齐余量全写 0x80。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      const uint32_t width = 320u, height = 240u;
      struct VfmtLayout surf;
      memset(&surf, 0, sizeof surf);
      vfmtComputeLayout(vfmtGetInfo((uint32_t)DXGIF_NV12), width, height, 1, 1,
                        &surf);
      const uint64_t stride = surf.row_pitch;
      const uint32_t aligned = surf.aligned_height;
      const uint64_t bytes =
         vfmtAlignUp(stride * (uint64_t)aligned * 3u / 2u, 4096);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, width,
                   height, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.gray_bit_depth == 8u);
      CHECK(core.gray_stride == (uint32_t)stride);
      CHECK(core.gray_height == aligned);
      CHECK(f.blockCount == grayLumaIdx + 2u);
      CHECK(f.blocks[grayLumaIdx].bytes == bytes);
      CHECK(f.blocks[grayLumaIdx].node == &g_node_home);
      CHECK(core.gray_luma.size == bytes);
      CHECK(core.gray_luma.va == f.blocks[grayLumaIdx].va);
      CHECK(core.gray_luma.res == f.blocks[grayLumaIdx].host);
      CHECK(core.gray_colmv.size == vfmtAlignUp(core.colmv_size, 4096));
      CHECK(core.gray_colmv.va == f.blocks[grayLumaIdx + 1u].va);
      CHECK(f.blocks[grayLumaIdx + 1u].node == &g_node_home);
      check_gray_bytes_8((const uint8_t *)f.blocks[grayLumaIdx].host, bytes);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 2. HEVC Main10 10 位 P010 紧凑布局：Y 与 UV 都按样本 512 的位串写，尺寸与
    * 对齐取 vfmtComputeLayout(P010) 的 compact_pitch / aligned_height。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      const uint32_t width = 320u, height = 240u;
      struct VfmtLayout surf;
      memset(&surf, 0, sizeof surf);
      vfmtComputeLayout(vfmtGetInfo((uint32_t)DXGIF_P010), width, height, 1, 1,
                        &surf);
      const uint64_t stride = surf.compact_pitch;
      const uint32_t aligned = surf.aligned_height;
      const uint64_t bytes =
         vfmtAlignUp(stride * (uint64_t)aligned * 3u / 2u, 4096);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10,
                   width, height, (uint32_t)DXGIF_P010);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.gray_bit_depth == 10u);
      CHECK(core.gray_stride == (uint32_t)stride);
      CHECK(core.gray_height == aligned);
      CHECK(f.blockCount == grayLumaIdx + 2u);
      CHECK(f.blocks[grayLumaIdx].bytes == bytes);
      CHECK(core.gray_luma.size == bytes);
      CHECK(core.gray_luma.va == f.blocks[grayLumaIdx].va);
      CHECK(core.gray_colmv.size == vfmtAlignUp(core.colmv_size, 4096));
      CHECK(core.gray_colmv.va == f.blocks[grayLumaIdx + 1u].va);
      check_gray_bytes_10((const uint8_t *)f.blocks[grayLumaIdx].host, bytes,
                          width, (uint32_t)stride, aligned);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3a. 灰面亮度块分配失败：建解码器仍成功（灰面不建），安全回退到"无灰面"，
    * 不遗留块也不影响其余块。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.failAllocAt = (int)grayLumaIdx + 1; /* 第 10 次建块 = 灰面亮度块 */
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.built == 1);
      CHECK(core.gray_bit_depth == 0u);
      CHECK(core.gray_luma.res == NULL && core.gray_luma.va == 0u);
      CHECK(core.gray_colmv.res == NULL && core.gray_colmv.va == 0u);
      CHECK(f.blockCount == grayLumaIdx);
      CHECK(strstr(f.logText, "gray error reference build failed") != NULL);
      CHECK(strstr(f.logText, "field=bytes") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3b. 灰面 colmv 分配失败：已建的亮度块被放掉，灰面整体记为没建成。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.failAllocAt = (int)grayLumaIdx + 2; /* 第 11 次建块 = 灰面 colmv 块 */
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.built == 1);
      CHECK(core.gray_bit_depth == 0u);
      CHECK(core.gray_luma.res == NULL && core.gray_luma.va == 0u);
      CHECK(core.gray_colmv.res == NULL && core.gray_colmv.va == 0u);
      CHECK(f.blockCount == grayLumaIdx + 1u);
      CHECK(f.releaseCount == 1u);
      CHECK(strstr(f.logText, "gray error reference colmv build failed") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3c. 灰面亮度块地址超过 4 GiB：按失败处理并放掉这一块。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.highVaAt = (int)grayLumaIdx + 1;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.gray_bit_depth == 0u);
      CHECK(core.gray_luma.res == NULL && core.gray_luma.va == 0u);
      CHECK(core.gray_colmv.res == NULL && core.gray_colmv.va == 0u);
      CHECK(f.blockCount == grayLumaIdx + 1u);
      CHECK(f.releaseCount == 1u);
      CHECK(f.releasedVa[0] == 0x100000000ull);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3d. 灰面映射失败：两块都放掉、灰面记为没建成（建解码器仍成功）。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.failMapAt = 5; /* 四个私有表各映射一次，第 5 次是灰面亮度块 */
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.built == 1);
      CHECK(core.gray_bit_depth == 0u);
      CHECK(core.gray_luma.res == NULL && core.gray_luma.va == 0u);
      CHECK(core.gray_colmv.res == NULL && core.gray_colmv.va == 0u);
      CHECK(f.blockCount == grayLumaIdx + 2u);
      CHECK(f.releaseCount == 2u);
      CHECK(strstr(f.logText, "gray error reference map failed") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }
}

/* ---- 一帧的收尾（core_after_decode / outcome_of_post）：五种结局 ---- */

static VideoCoreDecOutcome
h264_end_frame_once(Fake *f, struct VideoCoreDecoder *core, uint32_t depth_minus8)
{
   VideoCoreDecOutcome o;
   memset(&o, 0, sizeof o);
   o.result = VIDEO_DEC_REJECTED;
   o.stage = "EndFrame";
   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (!stream)
      return o;
   h264_write_stream(f, 0u, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);
   pic.bit_depth_luma_minus8 = (UCHAR)depth_minus8;
   pic.bit_depth_chroma_minus8 = (UCHAR)depth_minus8;
   const VideoCoreFrameSink sink = fake_sink(f);
   o = VideoCoreDecEndFrame(core, &in, &sink);
   free(stream);
   return o;
}

static void
test_post_outcomes(void)
{
   /* 1. 正常完成：OK / "EndFrame"，记栅栏值。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      const VideoCoreDecOutcome o = h264_end_frame_once(&f, &core, 0u);
      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(o.stage != NULL && strcmp(o.stage, "EndFrame") == 0);
      CHECK(f.submitCount == 1u);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.recordCount == 1u);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 2. 3D 同步等待失败（sync_after 没排上、CPU/bindings 等到失败回 -EIO）：
    * FAILED / "video->3D"，提交已成功并记栅栏值。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.syncAfterFail = 1;
      f.waitResult = -EIO;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      const VideoCoreDecOutcome o = h264_end_frame_once(&f, &core, 0u);
      CHECK(o.result == VIDEO_DEC_FAILED);
      CHECK(o.stage != NULL && strcmp(o.stage, "video->3D") == 0);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.submitCount == 1u);
      CHECK(f.syncAfterCount == 1u);
      CHECK(f.waitCount == 1u);
      CHECK(f.recordCount == 1u);
      CHECK(f.lostCount == 0u);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3. 设备丢失（等待回 -ENODEV）：DEVICE_LOST / "video->3D"，经 sink->lost 上报。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.syncAfterFail = 1;
      f.waitResult = -ENODEV;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      const VideoCoreDecOutcome o = h264_end_frame_once(&f, &core, 0u);
      CHECK(o.result == VIDEO_DEC_DEVICE_LOST);
      CHECK(o.stage != NULL && strcmp(o.stage, "video->3D") == 0);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.submitCount == 1u);
      CHECK(f.recordCount == 1u);
      CHECK(f.lostCount == 1u);
      CHECK(strcmp(f.lostReason, "video->3D") == 0);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 4. 10 位紧凑区转 P010 失败（sink->convert 回非 0）：FAILED / "P010"。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_P010);
      CHECK(VideoCoreDecBuild(&core) == 0);
      f.targetCompact = 1;
      f.targetDxgi = (uint32_t)DXGIF_P010;
      f.targetStride = 448u;
      f.targetHeightAligned = 256u;
      f.convertResult = -1;
      const VideoCoreDecOutcome o = h264_end_frame_once(&f, &core, 2u);
      CHECK(o.result == VIDEO_DEC_FAILED);
      CHECK(o.stage != NULL && strcmp(o.stage, "P010") == 0);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.submitCount == 1u);
      CHECK(f.convertCount == 1u);
      CHECK(f.convertBits == 10u);
      CHECK(f.recordCount == 1u);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 5. 旧格式 native_copy 失败：FAILED / "native-copy"。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.nativeCopyResult = -1;
      struct VideoCoreDecoder core;
      legacy_decoder_init(&f, &core,
                          (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u, 352u);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(VideoCoreDecLegacyNativeFor(&core, 0u) == 0);
      CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);

      DXVA_PicParams_MPEG4_PART2 pp;
      DXVA_SliceInfo slice;
      VideoCoreFrameIn in;
      memset(&pp, 0, sizeof pp);
      pp.vop_coded = 1u;
      pp.vop_coding_type = 1u;
      pp.vop_width = 544u;
      pp.vop_height = 352u;
      pp.vop_quant = 6u;
      pp.wDecodedPictureIndex = 1u;
      pp.wForwardRefPictureIndex = 0u;
      pp.wBackwardRefPictureIndex = 0xFFFFu;
      pp.vop_fcode_forward = 2u;
      memset(&slice, 0, sizeof slice);
      slice.dwSliceDataLocation = 0u;
      slice.wMBbitOffset = 45u;
      memset(&in, 0, sizeof in);
      in.slot = 0u;
      in.stream_bytes = 2048u;
      in.slice_cap = 544u;
      in.pic = &pp;
      in.slices = &slice;
      legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2),
                           false, (uint32_t)sizeof(DXVA_SliceInfo), 1u,
                           in.stream_bytes);
      const VideoCoreFrameSink sink = fake_sink_legacy(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_FAILED);
      CHECK(o.stage != NULL && strcmp(o.stage, "native-copy") == 0);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.submitCount == 1u);
      CHECK(f.nativeCopyCount == 1u);
      CHECK(f.recordCount == 1u);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }
}

/* ---- 表面改记（VideoCoreDecSurfaceSetLuma）：拒收与真实提交的写表寄存器 ---- */

static void
test_surface_set_luma_submit(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   /* 空对象与没建成/没初始化的解码器：回 -EINVAL。 */
   CHECK(VideoCoreDecSurfaceSetLuma(NULL, 3u, 0x12340000u) == -EINVAL);
   {
      struct VideoCoreDecoder unbuilt;
      memset(&unbuilt, 0, sizeof unbuilt);
      CHECK(VideoCoreDecSurfaceSetLuma(&unbuilt, 3u, 0x12340000u) == -EINVAL);
   }

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(h264_decode_with_surfaces(&f, &core, 0u, 0u, 3u, 0xFFu));
   CHECK(f.submitCount == 1u);
   CHECK(core.h264_table.entry[3].used);

   /* luma 为 0、超过 32 位、越界号、没有记入的槽位都拒收且表不变。 */
   const SurfaceEntry before = core.h264_table.entry[3];
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0u) == -EINVAL);
   CHECK(memcmp(&before, &core.h264_table.entry[3], sizeof before) == 0);
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0x100000000ull) == -EINVAL);
   CHECK(memcmp(&before, &core.h264_table.entry[3], sizeof before) == 0);
   CHECK(VideoCoreDecSurfaceSetLuma(
            &core, (uint32_t)d3d10umd_viddec::SURFACE_COUNT, 0x12340000u) ==
         -EINVAL);
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 9u, 0x12340000u) == -EINVAL);
   CHECK(!core.h264_table.entry[9].used);
   CHECK(memcmp(&before, &core.h264_table.entry[3], sizeof before) == 0);

   /* 32 位上界可记，再改记成后面提交要核的地址。 */
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0xFFFFFFFFu) == 0);
   CHECK(core.h264_table.entry[3].lumaGpu == 0xFFFFFFFFu);
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0x12340000u) == 0);
   CHECK(core.h264_table.entry[3].lumaGpu == 0x12340000u);

   /* 下一帧以 3 为参考：真实提交的写表里 reg164（参考 0 亮度地址）是改记后的
    * 0x12340000，不是旧的 TARGET_LUMA 或上一步的 0xFFFFFFFF。 */
   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (stream) {
      h264_write_stream(&f, 1u, stream, k_dump_h264_main_stream_bytes[0]);
      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      VideoCoreFrameIn in;
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.CurrPic.bPicEntry = 1u;
      memset(pic.RefFrameList, 0xFF, sizeof pic.RefFrameList);
      pic.RefFrameList[0].bPicEntry = 3u;
      in.slot = 1u;
      in.frame = 1u;
      const VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(o.stage != NULL && strcmp(o.stage, "EndFrame") == 0);
      CHECK(f.submitCount == 2u);
      CHECK(table_reg(&f.table, VDPU381_REG_REF_BASE / 4u) == 0x12340000u);
      CHECK(core.h264_table.entry[3].lumaGpu == 0x12340000u);
      free(stream);
   }

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* ------------------------------------------------------------------ */
/* 私有表与 VP9 上下文块的静态首写、提交绑定的 node_bindings            */
/* ------------------------------------------------------------------ */

static unsigned
fake_count_op(const Fake *f, uint8_t kind, uint64_t arg)
{
   unsigned count = 0u;

   for (unsigned i = 0u; i < f->opCount; ++i) {
      if (f->ops[i].kind == kind && f->ops[i].arg == arg)
         ++count;
   }
   return count;
}

/* HEVC 的每槽私有表首次写成 vcodec_hevc_priv_init 的同一份字节（CABAC 表），四份；
 * VP9 的上下文块首次写成 vcodec_vp9_ctx_init 的缺省表。两次写都经纹理映射，解映射
 * 的种类必须是 VCORE_MAP_TEXTURE（core_priv_write 与 core_vp9_ctx_init 的配对）。
 * 同时核 VideoCoreDecBindings 的 node_bindings：公共层先填的槽、环与宽高保留，kmod
 * 有关的六项由接点按节点填。 */
static void
test_priv_init_and_vp9_ctx(void)
{
   /* ---- HEVC Main10 320×240 ---- */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10, 320u,
                   240u, (uint32_t)DXGIF_P010);
      CHECKV(VideoCoreDecBuild(&core) == 0);
      CHECKV(core.built == 1);

      unsigned textureUnmaps = 0u;
      for (unsigned i = 0u; i < f.unmapCount && i < (unsigned)FAKE_MAX_MAPS; ++i) {
         if (f.unmapKind[i] == (uint32_t)VCORE_MAP_TEXTURE)
            ++textureUnmaps;
      }
      CHECKV(textureUnmaps == (unsigned)JOB_SLOT_COUNT,
            "%u texture unmaps after the HEVC build, want %u (one per private "
            "table write)", textureUnmaps, (unsigned)JOB_SLOT_COUNT);

      for (unsigned slot = 0u; slot < (unsigned)JOB_SLOT_COUNT; ++slot) {
         const unsigned idx = 1u + 2u * slot + 1u;
         CHECKV(idx < f.blockCount, "HEVC block %u missing", idx);
         if (idx >= f.blockCount || f.blocks[idx].host == NULL)
            continue;
         CHECKV(f.blocks[idx].bytes == VCODEC_HEVC_PRIV_SIZE,
               "HEVC priv block %u is %llu bytes, want %u", idx,
               (unsigned long long)f.blocks[idx].bytes,
               (unsigned)VCODEC_HEVC_PRIV_SIZE);
         uint8_t *want =
            (uint8_t *)malloc((size_t)f.blocks[idx].bytes);
         if (want == NULL)
            continue;
         memset(want, 0xA5, (size_t)f.blocks[idx].bytes);
         CHECKV(vcodec_hevc_priv_init(want, (uint32_t)f.blocks[idx].bytes, NULL) ==
                  VCODEC_HEVC_OK,
               "the HEVC priv_init baseline is rejected");
         CHECKV(memcmp(f.blocks[idx].host, want, (size_t)f.blocks[idx].bytes) == 0,
               "HEVC priv block %u does not hold the priv_init tables", idx);
         free(want);
      }

      /* 提交绑定：公共层填的环、槽号与节点项都在。 */
      SubmitBindings b;
      CHECKV(VideoCoreDecBindings(&core, &b),
            "VideoCoreDecBindings refused a built decoder");
      CHECKV(b.ring == &core.ring && b.slot_count == (uint32_t)JOB_SLOT_COUNT,
            "the bindings lost the public fields (ring %p slots %u), want %p and %u",
            (void *)b.ring, (unsigned)b.slot_count, (void *)&core.ring,
            (unsigned)JOB_SLOT_COUNT);
      CHECKV(b.kmod_dev == (struct pan_kmod_dev *)(void *)&g_node_home &&
               b.hcontext == 0x4000u && b.cmd_buf_va == 0x5000u &&
               b.cmd_buf_bytes == 0x6000u,
            "node_bindings was not applied to the bindings (dev %p hcontext 0x%llx "
            "va 0x%llx bytes 0x%llx)",
            (void *)b.kmod_dev, (unsigned long long)b.hcontext,
            (unsigned long long)b.cmd_buf_va, (unsigned long long)b.cmd_buf_bytes);

      VideoCoreDecDestroy(&core);
      CHECKV(f.releaseCount == f.blockCount);
   }

   /* ---- VP9 profile 0 1280×720 ---- */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE0, 1280u,
                   720u, (uint32_t)DXGIF_NV12);
      CHECKV(VideoCoreDecBuild(&core) == 0);
      CHECKV(core.built == 1);

      unsigned textureUnmaps = 0u;
      for (unsigned i = 0u; i < f.unmapCount && i < (unsigned)FAKE_MAX_MAPS; ++i) {
         if (f.unmapKind[i] == (uint32_t)VCORE_MAP_TEXTURE)
            ++textureUnmaps;
      }
      CHECKV(textureUnmaps == 1u,
            "%u texture unmaps after the VP9 build, want 1 (the context block)",
            textureUnmaps);

      unsigned ctxIdx = 0u, found = 0u;
      for (unsigned i = 0u; i < f.blockCount; ++i) {
         if (f.blocks[i].bytes == (uint64_t)VCODEC_VP9_CTX_SIZE) {
            ctxIdx = i;
            ++found;
         }
      }
      CHECKV(found == 1u, "%u VP9 context blocks of %u bytes, want 1", found,
            (unsigned)VCODEC_VP9_CTX_SIZE);
      if (found == 1u && f.blocks[ctxIdx].host != NULL) {
         uint8_t *want = (uint8_t *)malloc((size_t)VCODEC_VP9_CTX_SIZE);
         if (want != NULL) {
            VCODEC_LAYOUT_ERROR err;
            memset(&err, 0, sizeof err);
            memset(want, 0xA5, (size_t)VCODEC_VP9_CTX_SIZE);
            CHECKV(vcodec_vp9_ctx_init(want, (uint32_t)VCODEC_VP9_CTX_SIZE, &err) ==
                     VCODEC_VP9_CTX_OK,
                  "the VP9 ctx_init baseline is rejected");
            CHECKV(memcmp(f.blocks[ctxIdx].host, want,
                         (size_t)VCODEC_VP9_CTX_SIZE) == 0,
                  "the VP9 context block does not hold the default tables");
            free(want);
         }
      }

      VideoCoreDecDestroy(&core);
      CHECKV(f.releaseCount == f.blockCount);
   }
}

/* ------------------------------------------------------------------ */
/* 表面号表按亮度地址清项（VideoCoreDecSurfaceClearLuma 的 H.264 一支） */
/* ------------------------------------------------------------------ */

static void
test_surface_clear_luma(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECKV(VideoCoreDecBuild(&core) == 0);

   /* 3 号作当前帧解一帧：表面表记入它的亮度地址。 */
   CHECKV(h264_decode_with_surfaces(&f, &core, 0u, 0u, 3u, 0xFFu));
   CHECKV(core.h264_table.entry[3].used);
   const uint64_t luma3 = core.h264_table.entry[3].lumaGpu;

   VideoCoreDecSurfaceClearLuma(&core, luma3, "test");
   CHECKV(!core.h264_table.entry[3].used && core.h264_table.entry[3].lumaGpu == 0u,
         "the entry of CurrPic 3 is still in the table after clearing luma 0x%llx",
         (unsigned long long)luma3);

   /* 亮度地址 0 不清项（调用方没给地址）。 */
   const SurfaceEntry before9 = core.h264_table.entry[9];
   VideoCoreDecSurfaceClearLuma(&core, 0u, "test");
   CHECKV(memcmp(&before9, &core.h264_table.entry[9], sizeof before9) == 0,
         "clearing luma 0 changed the surface table");

   VideoCoreDecDestroy(&core);
   CHECKV(f.releaseCount == f.blockCount);
}

/* ------------------------------------------------------------------ */
/* AV1 第二帧先取回在途作业的 CDF（av1_drain）                          */
/* ------------------------------------------------------------------ */

/* 第一帧提交之后在途记录挂着（pending.active、fence = 1）。第二帧在组装之前先
 * av1_drain：CPU 等作业上下文到 pending 的栅栏（同一段点的又一次等待），再从作业块
 * 的 CDF 输出区取回副本；少了这一次等与映射，副本永远是旧的。 */
static void
test_av1_pending_drain(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;
   f.varyingFence = 1;
   f.commitSlots = 0;
   f.targetStride = k_dump_av1_1_b8_01_size_66x66_stride;
   f.targetHeightAligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
   f.targetDxgi = (uint32_t)DXGIF_NV12;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, 66u, 66u,
                (uint32_t)DXGIF_NV12);
   CHECKV(VideoCoreDecBuild(&core) == 0);

   const uint32_t bytes = k_dump_av1_1_b8_01_size_66x66_stream_bytes[0];

   /* 第 0 槽与第 1 槽各写一份真实码流。 */
   for (unsigned slot = 0u; slot < 2u; ++slot) {
      CHECKV(slot < f.blockCount && f.blocks[slot].host != NULL);
      if (slot < f.blockCount && f.blocks[slot].host != NULL &&
          f.blocks[slot].bytes >= bytes)
         memcpy(f.blocks[slot].host,
                k_dump_av1_1_b8_01_size_66x66_stream_data +
                   k_dump_av1_1_b8_01_size_66x66_stream_off[0],
                bytes);
   }

   const DXVA_PicParams_AV1 *pp =
      (const DXVA_PicParams_AV1 *)k_dump_av1_1_b8_01_size_66x66_pic[0];
   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 0u;
   in.stream_bytes = bytes;
   in.slice_cap = k_dump_av1_1_b8_01_size_66x66_tile_count[0];
   in.pic = pp;
   in.slices = (void *)k_dump_av1_1_b8_01_size_66x66_tiles[0];
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_AV1));
   FrameBuffersRecord(in.buffers, BUFFER_SLICE_CONTROL,
                      k_dump_av1_1_b8_01_size_66x66_tile_count[0] *
                         (uint32_t)sizeof(DXVA_Tile_AV1));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, bytes);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o0 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECKV(o0.result == VIDEO_DEC_OK && f.submitCount == 1u);
   if (f.submitCount != 1u) {
      VideoCoreDecDestroy(&core);
      return;
   }
   const uint64_t pendingFence = f.submittedFence;
   const unsigned waitsAtFence =
      fake_count_op(&f, FAKE_OP_CPU_WAIT, pendingFence);

   /* 第二帧：组装之前先取回上一帧的 CDF（av1_drain 在作业上下文上再等一次同一段
    * 点）。 */
   in.slot = 1u;
   in.frame = 1u;
   const unsigned mapsBefore = f.mapCount;
   const VideoCoreDecOutcome o1 = VideoCoreDecEndFrame(&core, &in, &sink);

   CHECKV(fake_count_op(&f, FAKE_OP_CPU_WAIT, pendingFence) == waitsAtFence + 1u,
         "the second AV1 frame did not wait again at pending fence %llu (the "
         "pending CDF was not drained)",
         (unsigned long long)pendingFence);
   CHECKV(f.mapCount > mapsBefore,
         "the second AV1 frame mapped nothing (the CDF output block is not read "
         "back)");
   (void)o1;

   VideoCoreDecDestroy(&core);
   CHECKV(f.releaseCount == f.blockCount);
}

int
main(void)
{
   test_h264_build_destroy();
   test_h264_one_frame();
   test_h264_mono_and_ten_bit();
   test_pick_slot();
   test_pick_slot_null_args();
   test_gray_build();
   test_post_outcomes();
   test_surface_set_luma_submit();
   test_h264_slice_errors();
   test_surface_set_luma();
   test_priv_init_and_vp9_ctx();
   test_surface_clear_luma();
   test_vp9_import();
   test_rebind();
   test_rebind_unbind();
   test_rebind_av1_pending();
   test_av1_pending_drain();
   test_h264_submit_failure();
   test_device_lost();
   test_hevc_missing_gray();
   test_av1_build();
   test_legacy_build_mpeg2();
   test_legacy_build_vp8();
   test_legacy_build_mpeg4();
   test_legacy_build_oversize();
   test_legacy_node_check();
   test_legacy_heap_bytes();
   test_legacy_native_release();
   test_legacy_surface_forget();
   test_legacy_mpeg2_frame();
   test_legacy_mpeg2_submit_failure();
   test_legacy_mpeg2_lib_reject();
   test_legacy_undocumented_values();
   test_legacy_mpeg4_pvop_bvop();
   test_legacy_mpeg4_nvop();
   test_legacy_mpeg4_nvop_native_copy_fail();
   test_legacy_mpeg4_native_copy_fail();
   test_legacy_vp8_frames();
   test_legacy_sink_callbacks_missing();
   test_legacy_reset_defer_resubmit();
   test_jpeg_build();
   test_jpeg_build_limits();
   test_jpeg_heap_bytes();
   test_jpeg_frame_testorig();
   test_jpeg_append_eoi();
   test_jpeg_gray();
   test_jpeg_yuy2();
   test_jpeg_lib_reject();
   test_jpeg_sink_callbacks_missing();

   if (g_failures != 0) {
      fprintf(stderr, "rkvcore_decode: %d FAILURE(S)\n", g_failures);
      return 1;
   }
   printf("rkvcore_decode: all checks passed\n");
   return 0;
}
