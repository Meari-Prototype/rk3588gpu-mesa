/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_core.cpp --
 *     Vulkan 视频解码会话与解码器公共层（src/rockchip/vcore 的 vcore_decode.h）
 *     之间的接点表。
 *
 *     本文件是唯一包含 vcore_decode.h 的文件（C++）：公共层那张 VideoCoreOps 表
 *     在这里按 PanVK 一侧的做法填好，公共层要的块、等待与提交落到
 *     panvk_video_dec.h 的纯 C 小表（由 panvk_video_session.c 实现）。本文件不
 *     包含 PanVK 的头，也不认 PanVK 的设备与队列（照 d3d12_video_dec_core.cpp 的
 *     分法）。
 *
 *     各接点的做法：
 *       · block_alloc / block_release → 内部块（panvk_video_gpu_block_*）；
 *       · map / unmap → 块的常驻 CPU 映射（解映射不做事）；
 *       · fence_read → 回 0：工作线程没有读作业栅栏的入口，靠随后的 CPU 等确认；
 *       · node_bindings → 提交绑定里与 kmod 有关的六项按空填（提交走本层的
 *         submit，不读它们；公共层在这之前填好的其余字段不动）；
 *       · cpu_wait / bindings_wait / chain_fence → CPU 等影子上下文的作业栅栏
 *         （角色值由公共层原样传进来，C 一侧按角色找队列的上下文）；
 *       · sync_before → 回"已提交"；sync_after → 回 0，公共层随即自己 CPU 等
 *         （应用的先后由信号量表达）；
 *       · submit → panvk_video_worker_submit，成功后记公共层的作业槽环；
 *       · target 交回执行一侧算好的输出目标（10 位格式是会话的紧凑面）；
 *       · convert 交给 panvk_video_b10.c（同一个 C 入口）：公共层已 CPU 等到本帧
 *         作业，这里两趟派发把紧凑面转成应用的 P010；
 *       · log → mesa_logi；log_slot 前 3 次全写、其后每 1024 次一次。
 *
 *     两个节点之间的接力（chain_fence）在这里只 CPU 等作业值：成功回 0，主上下文
 *     上没有本帧作业、已提交最高值置 0（公共层随后走"CPU 等本帧作业"的那一支，
 *     立即返回）。D3D12 一侧按同一做法。
 */

/* VideoDecoderState.h 的 dxva.h 要 <windows.h> 的基本类型（vcore_decode.h 的文件头
 * 同一要求）。 */
#include <windows.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "vcore_decode.h"

#include "panvk_video_dec.h"

#include "util/log.h"

/* 交接结构：公共层对象之前的一段，放着 C 一侧给的接点表与公共层的日志名。公共层
 * 对象的地址由 panvk_video_dec_object_size() 与下面的取址函数算出。 */
struct panvk_video_dec_glue {
   struct panvk_video_dec_host host;
   VideoCoreDecNames names;
   VideoCoreDecoder *core; /* 公共层对象，建时填；bindings_wait 与 submit 读它的两个节点 */
   uint32_t logged;        /* 提交一行的限频位（调用方没给 mask 时用） */
};

static size_t
dec_align(size_t bytes)
{
   return (bytes + 7u) & ~(size_t)7u;
}

static struct panvk_video_dec_glue *
glue_of(void *storage)
{
   return (struct panvk_video_dec_glue *)storage;
}

static VideoCoreDecoder *
core_of(void *storage)
{
   return (VideoCoreDecoder *)((unsigned char *)storage +
                               dec_align(sizeof(struct panvk_video_dec_glue)));
}

static const VideoCoreDecoder *
core_of_const(const void *storage)
{
   return (const VideoCoreDecoder *)((const unsigned char *)storage +
                                     dec_align(sizeof(struct panvk_video_dec_glue)));
}

/* ---- 落到 PanVK 一侧的五项 ---- */

static int
op_block_alloc(void *ctx, void *node, uint64_t bytes, void **out_res,
               uint32_t *out_alloc, uint64_t *out_size, uint64_t *out_va)
{
   struct panvk_video_dec_glue *g = (struct panvk_video_dec_glue *)ctx;
   void *res;

   (void)node;
   if (g == NULL || g->host.block_alloc == NULL || out_res == NULL ||
       out_alloc == NULL || out_size == NULL || out_va == NULL)
      return -1;
   res = g->host.block_alloc(g->host.ctx, bytes, out_alloc, out_size, out_va);
   if (res == NULL)
      return -1;
   *out_res = res;
   return 0;
}

static void
op_block_release(void *ctx, void *node, int keep_va, void **io_res,
                 uint64_t *io_va, uint64_t io_size)
{
   struct panvk_video_dec_glue *g = (struct panvk_video_dec_glue *)ctx;

   (void)node;
   (void)io_va;
   (void)io_size;
   if (g == NULL || io_res == NULL || *io_res == NULL)
      return;
   if (g->host.block_release != NULL)
      g->host.block_release(g->host.ctx, *io_res, keep_va);
   *io_res = NULL;
}

static void *
op_map(void *ctx, void *res, uint32_t kind, uint32_t usage, uint64_t bytes,
       void **out_transfer)
{
   struct panvk_video_dec_glue *g = (struct panvk_video_dec_glue *)ctx;

   (void)kind;
   (void)usage;
   if (g == NULL || g->host.block_cpu == NULL || res == NULL)
      return NULL;
   return g->host.block_cpu(g->host.ctx, res, bytes, out_transfer);
}

static void
op_unmap(void *ctx, void *transfer, uint32_t kind)
{
   (void)ctx;
   (void)transfer;
   (void)kind;
}

/* 工作线程没有读作业栅栏的入口：回 0，由随后的 CPU 等确认。 */
static uint64_t
op_fence_read(void *ctx, void *node)
{
   (void)ctx;
   (void)node;
   return 0;
}

/* 提交绑定里与 kmod 有关的六项按空填：写表提交走本层的 submit，不读这六项。只动
 * 这六项——公共层在这之前已经填好 codec/width/height/rowbuf_va/colmv_size/
 * slot_count/slot[]/ring。 */
static void
op_node_bindings(void *ctx, void *node, void *out)
{
   d3d10umd_viddec::SubmitBindings *bindings =
      (d3d10umd_viddec::SubmitBindings *)out;

   (void)ctx;
   (void)node;
   if (bindings == NULL)
      return;
   bindings->kmod_dev = NULL;
   bindings->hcontext = 0;
   bindings->cmd_buf_va = 0;
   bindings->cmd_buf_bytes = 0;
   bindings->video_fence = NULL;
   bindings->last_submitted = NULL;
}

static int
op_cpu_wait(void *ctx, void *node, uint64_t point,
            const VideoCoreLostSink *lost, const char *where)
{
   struct panvk_video_dec_glue *g = (struct panvk_video_dec_glue *)ctx;

   (void)lost; /* 设备丢失由 C 一侧置队列丢失，这里不重复上报 */
   if (g == NULL || g->host.fence_wait == NULL)
      return -1;
   return g->host.fence_wait(g->host.ctx, node, point, where);
}

/* 等提交绑定里那份栅栏：本实现没有单独的提交绑定栅栏，等的是主上下文（node_home）
 * 的作业栅栏，与 cpu_wait 同一条路。 */
static int
op_bindings_wait(void *ctx, const void *b, uint64_t point,
                 const VideoCoreLostSink *lost, const char *where)
{
   struct panvk_video_dec_glue *g = (struct panvk_video_dec_glue *)ctx;
   void *node = NULL;

   (void)b;
   (void)lost;
   if (g == NULL || g->host.fence_wait == NULL)
      return -1;
   if (g->core != NULL)
      node = g->core->node_home;
   return g->host.fence_wait(g->host.ctx, node, point, where);
}

/* 3D → 视频的等待：Vulkan 不做隐式同步（应用的先后由信号量表达），这里回"已
 * 提交"、不做事。 */
static int
op_sync_before(void *ctx, void *b, const VideoCoreLostSink *lost)
{
   (void)ctx;
   (void)b;
   (void)lost;
   return VIDEO_SUBMIT_OK;
}

/* 视频 → 3D 的等待：回 0（"没有已排上的等待"），公共层随后自己 CPU 等本帧的
 * 作业。AV1 的帧在 chain_fence 里已经等到，公共层再等一次立即返回。 */
static int
op_sync_after(void *ctx, void *b, uint64_t fence, const VideoCoreLostSink *lost)
{
   (void)ctx;
   (void)b;
   (void)fence;
   (void)lost;
   return 0;
}

/* 写表提交：C 一侧在影子上下文上提交（panvk_video_worker_submit），交回本帧的
 * 栅栏值；成功后按公共层的作业槽环记账（与 D3D12 的 dec_op_submit 同一位置：
 * 拆会话与选槽都按环里最后一个作业等）。 */
static int
op_submit(void *ctx, void *b, const RKG_VID_SUB_PRIV *table, uint32_t *log_mask,
          uint32_t log_bit, uint32_t frame, uint32_t slot, const char *tag,
          uint64_t *out_fence, const VideoCoreLostSink *lost)
{
   struct panvk_video_dec_glue *g = (struct panvk_video_dec_glue *)ctx;
   d3d10umd_viddec::SubmitBindings *bindings =
      (d3d10umd_viddec::SubmitBindings *)b;
   uint64_t fence = 0;
   int rc;

   (void)lost;
   if (out_fence != NULL)
      *out_fence = 0;
   if (g == NULL)
      return VIDEO_SUBMIT_FAILED;
   if (g->host.submit == NULL) {
      if (VideoLogOnce(log_mask != NULL ? log_mask : &g->logged,
                       log_mask != NULL ? log_bit : 1u)) {
         mesa_logi("panvk: video submit refused (field=host value=NULL "
                   "frame=%u slot=%u)", frame, slot);
      }
      return VIDEO_SUBMIT_FAILED;
   }
   rc = g->host.submit(g->host.ctx, table, log_mask, log_bit, frame, slot,
                       tag != NULL ? tag : "", &fence);
   if (rc != 0)
      return rc == -ENODEV ? VIDEO_SUBMIT_DEVICE_LOST : VIDEO_SUBMIT_FAILED;
   if (bindings == NULL || bindings->ring == NULL ||
       !d3d10umd_viddec::JobSlotCommit(*bindings->ring, slot, fence)) {
      if (VideoLogOnce(log_mask != NULL ? log_mask : &g->logged,
                       log_mask != NULL ? log_bit : 1u)) {
         mesa_logi("panvk: video submit has no job slot (field=fence value=%llu "
                   "frame=%u slot=%u)", (unsigned long long)fence, frame, slot);
      }
      return VIDEO_SUBMIT_FAILED;
   }
   if (out_fence != NULL)
      *out_fence = fence;
   return VIDEO_SUBMIT_OK;
}

/* 两个节点之间的接力：CPU 等 node_job 上这一帧的作业值。成功回 0、主上下文上没有
 * 本帧作业，*last_submitted 置 0；失败按约定置 *out_lost。 */
static uint64_t
op_chain_fence(void *ctx, void *node_home, void *node_job, uint64_t wait_value,
               uint64_t *last_submitted, uint32_t *log_mask, uint32_t log_bit,
               uint32_t frame, const char *tag, int *out_lost)
{
   struct panvk_video_dec_glue *g = (struct panvk_video_dec_glue *)ctx;
   int ret;

   (void)node_home;
   (void)tag;
   if (out_lost != NULL)
      *out_lost = 0;
   if (last_submitted != NULL)
      *last_submitted = 0;
   if (wait_value == 0u || node_job == NULL || g == NULL ||
       g->host.fence_wait == NULL)
      return 0;
   ret = g->host.fence_wait(g->host.ctx, node_job, wait_value, "chain-fence");
   if (ret == 0)
      return 0;
   if (ret == -ENODEV) {
      if (out_lost != NULL)
         *out_lost = 1;
      return 0;
   }
   if (VideoLogOnce(log_mask != NULL ? log_mask : &g->logged,
                    log_mask != NULL ? log_bit : 1u)) {
      mesa_logi("panvk: video chain fence failed (field=chain value=%llu "
                "frame=%u)", (unsigned long long)wait_value, frame);
   }
   return 0;
}

/* 写一行日志：公共层交来的行带结尾换行，日志入口自己加一个。 */
static void
op_log(void *ctx, const char *line)
{
   char text[1024];
   size_t len;

   (void)ctx;
   if (line == NULL)
      return;
   len = strlen(line);
   while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r'))
      --len;
   if (len >= sizeof text)
      len = sizeof text - 1u;
   memcpy(text, line, len);
   text[len] = '\0';
   mesa_logi("%s", text);
}

/* 限频：前 3 次全写，其后每 1024 次一条。 */
static int
op_log_slot(void *ctx, unsigned *counter)
{
   unsigned n;

   (void)ctx;
   if (counter == NULL)
      return 1;
   n = ++*counter;
   return n <= 3u || (n % 1024u) == 0u;
}

static struct VideoCoreOps
dec_ops(struct panvk_video_dec_glue *g)
{
   struct VideoCoreOps ops;

   memset(&ops, 0, sizeof ops);
   ops.ctx = g;
   ops.block_alloc = op_block_alloc;
   ops.block_release = op_block_release;
   ops.map = op_map;
   ops.unmap = op_unmap;
   ops.fence_read = op_fence_read;
   ops.node_bindings = op_node_bindings;
   ops.cpu_wait = op_cpu_wait;
   ops.bindings_wait = op_bindings_wait;
   ops.sync_before = op_sync_before;
   ops.sync_after = op_sync_after;
   ops.submit = op_submit;
   ops.chain_fence = op_chain_fence;
   ops.log = op_log;
   ops.log_slot = op_log_slot;
   return ops;
}

size_t
panvk_video_dec_object_size(void)
{
   return dec_align(sizeof(struct panvk_video_dec_glue)) +
          dec_align(sizeof(VideoCoreDecoder));
}

int
panvk_video_dec_object_create(void *storage,
                              const struct panvk_video_dec_host *host,
                              void *node_home, void *node_job, uint32_t codec,
                              uint32_t width, uint32_t height,
                              uint32_t output_dxgi,
                              const struct panvk_video_dec_names *names)
{
   struct panvk_video_dec_glue *g;
   VideoCoreDecoder *core;

   if (storage == NULL || host == NULL || names == NULL)
      return -1;
   g = glue_of(storage);
   memset(g, 0, sizeof *g);
   g->host = *host;
   g->names.create = names->create;
   g->names.destroy = names->destroy;
   g->names.end = names->end;
   g->names.object = names->object;

   core = core_of(storage);
   g->core = core;
   memset(core, 0, sizeof *core);
   core->ops = dec_ops(g);
   core->node_home = node_home;
   core->node_job = node_job;
   core->codec = codec;
   core->width = width;
   core->height = height;
   core->output_dxgi = output_dxgi;
   core->names = &g->names;
   core->lost.report = NULL;
   core->lost.ctx = NULL;

   return VideoCoreDecBuild(core);
}

void
panvk_video_dec_object_destroy(void *storage)
{
   if (storage == NULL)
      return;
   VideoCoreDecDestroy(core_of(storage));
}

int
panvk_video_dec_object_rebind(void *storage, void *home, void *job)
{
   if (storage == NULL)
      return -EINVAL;
   return VideoCoreDecRebind(core_of(storage), home, job);
}

/* ------------------------------------------------------------------ */
/* 重建、一帧的执行与单测取数                                          */
/* ------------------------------------------------------------------ */

int
panvk_video_dec_object_rebuild(void *storage)
{
   struct panvk_video_dec_glue *g;
   VideoCoreDecoder *core;

   if (storage == NULL)
      return -1;
   g = glue_of(storage);
   core = core_of(storage);
   if (core->built == 0)
      return -1;

   VideoCoreDecDestroy(core);
   /* 拆的那一步没等到最后一个作业：32 位地址按公共层的 keep_va 留着，不能在其上
    * 建新块（新块的地址与留着的那几份重叠时，在途作业会写到别的分配里）。 */
   if (core->keep_va != 0)
      return -2;
   /* VideoCoreDecDestroy 不动接点表、句柄、编码格式、尺寸与日志名；VideoCoreDecBuild
    * 从这些重建。lost 口仍为空：设备丢失由 PanVK 一侧置队列丢失。 */
   core->ops = dec_ops(g);
   core->names = &g->names;
   core->lost.report = NULL;
   core->lost.ctx = NULL;
   return VideoCoreDecBuild(core);
}

int
panvk_video_dec_pick_slot(void *storage, uint32_t *out_slot,
                          uint64_t *out_wait_fence)
{
   if (out_slot != NULL)
      *out_slot = 0;
   if (out_wait_fence != NULL)
      *out_wait_fence = 0;
   if (storage == NULL || out_slot == NULL || out_wait_fence == NULL)
      return -1;
   return VideoCoreDecPickSlot(core_of(storage), out_slot, out_wait_fence);
}

int
panvk_video_dec_slot_stream(void *storage, uint32_t slot, void **out_block,
                            uint64_t *out_size, uint64_t *out_va)
{
   d3d10umd_viddec::SubmitBindings b;

   if (out_block != NULL)
      *out_block = NULL;
   if (out_size != NULL)
      *out_size = 0;
   if (out_va != NULL)
      *out_va = 0;
   if (storage == NULL || out_block == NULL || out_size == NULL ||
       out_va == NULL)
      return -1;
   if (!VideoCoreDecBindings(core_of(storage), &b))
      return -1;
   if (slot >= b.slot_count || b.slot[slot].bitstream_res == NULL)
      return -1;
   *out_block = b.slot[slot].bitstream_res;
   *out_size = b.slot[slot].bitstream_size;
   *out_va = b.slot[slot].bitstream_va;
   return 0;
}

int
panvk_video_dec_surface_set_luma(void *storage, uint32_t index, uint64_t luma)
{
   if (storage == NULL)
      return -EINVAL;
   return VideoCoreDecSurfaceSetLuma(core_of(storage), index, luma);
}

/* 10 位格式的紧凑面转成应用的 P010：实现在 panvk_video_b10.c（要 PanVK 的会话、
 * 内部 GPU 队列与 vk_meta），本文件只按公共层的 convert 回调转交。参数是本会话的
 * 存放区与交给库的位深；回 0 成功，非 0 已写原因（公共层把这一帧报 FAILED）。 */
extern "C" int
panvk_video_b10_convert(void *session_ctx, uint32_t src_bits);

/* 结束帧的交还口：目标在 PanVK 一侧已经算好（10 位格式是紧凑面的两个平面地址、
 * 紧凑行距与对齐高度，compact 为 1；其余是输出图像自己的两个平面），这里只交回
 * 同一份。convert 转交 panvk_video_b10_convert；record 不做事。 */
struct dec_sink_ctx {
   struct panvk_video_dec_glue *glue;
   const struct panvk_video_dec_target *target;
};

static int
dec_sink_target(void *ctx, int direct, uint32_t *log_mask, uint32_t log_bit,
                const char *tag, struct VideoCoreTarget *out)
{
   const struct panvk_video_dec_target *t =
      ((const struct dec_sink_ctx *)ctx)->target;

   (void)direct;
   (void)log_mask;
   (void)log_bit;
   (void)tag;
   memset(out, 0, sizeof *out);
   out->luma = t->luma;
   out->chroma = t->chroma;
   out->stride = t->stride;
   out->alignedHeight = t->aligned_height;
   out->compact = (int)t->compact;
   out->dxgi = t->dxgi;
   return 0;
}

static void
dec_sink_record(void *ctx, uint64_t fence)
{
   (void)ctx;
   (void)fence;
}

/* 紧凑面转成应用的 P010（公共层已 CPU 等到本帧作业完成）；失败时公共层把这一帧
 * 报 FAILED（stage "P010"），紧凑面与参考仍是对的。 */
static int
dec_sink_convert(void *ctx, uint32_t src_bits)
{
   struct dec_sink_ctx *sc = (struct dec_sink_ctx *)ctx;

   return panvk_video_b10_convert(sc->glue->host.ctx, src_bits);
}

int
panvk_video_dec_end_frame(void *storage, const struct panvk_video_dec_frame *in,
                          const struct panvk_video_dec_target *target,
                          struct panvk_video_dec_outcome *out)
{
   struct VideoCoreFrameIn fin;
   struct VideoCoreFrameSink sink;
   struct dec_sink_ctx sc;
   struct VideoCoreDecOutcome o;

   if (out != NULL) {
      memset(out, 0, sizeof *out);
      out->result = VIDEO_DEC_FAILED;
   }
   if (storage == NULL || in == NULL || target == NULL || out == NULL)
      return -1;

   memset(&fin, 0, sizeof fin);
   fin.slot = in->slot;
   fin.frame = in->frame;
   fin.stream_bytes = in->stream_bytes;
   fin.slice_cap = in->slice_cap;
   fin.tileSizeBytes = in->av1_tile_size_bytes;
   fin.pic = in->pic;
   /* 量化矩阵与霍夫曼表没交时为空（公共层按"没有"处理） */
   fin.qm = in->qm_bytes != 0u ? in->qm : NULL;
   fin.huff = NULL;
   fin.slices = in->slices;

   /* 缓冲集合：每帧一份图像参数、一份片表与一份码流，量化矩阵按有没有给。 */
   fin.buffers.count[d3d10umd_viddec::FRAME_BUF_PICTURE_PARAMETERS] = 1u;
   fin.buffers.size[d3d10umd_viddec::FRAME_BUF_PICTURE_PARAMETERS] = in->pic_bytes;
   fin.buffers.count[d3d10umd_viddec::FRAME_BUF_QUANT_MATRIX] =
      in->qm_bytes != 0u ? 1u : 0u;
   fin.buffers.size[d3d10umd_viddec::FRAME_BUF_QUANT_MATRIX] = in->qm_bytes;
   fin.buffers.count[d3d10umd_viddec::FRAME_BUF_SLICE_CONTROL] = 1u;
   fin.buffers.size[d3d10umd_viddec::FRAME_BUF_SLICE_CONTROL] =
      in->slice_size * in->slice_count;
   fin.buffers.count[d3d10umd_viddec::FRAME_BUF_BITSTREAM] = 1u;
   fin.buffers.size[d3d10umd_viddec::FRAME_BUF_BITSTREAM] = in->stream_bytes;

   memset(&sink, 0, sizeof sink);
   sc.glue = glue_of(storage);
   sc.target = target;
   sink.ctx = &sc;
   sink.target = dec_sink_target;
   sink.convert = dec_sink_convert;
   sink.chroma_fill = NULL;
   sink.record = dec_sink_record;
   sink.native_copy = NULL;
   sink.block_copy = NULL;
   sink.lost.report = NULL;
   sink.lost.ctx = NULL;

   o = VideoCoreDecEndFrame(core_of(storage), &fin, &sink);

   out->result = (int32_t)o.result;
   out->fence = o.fence;
   if (o.stage != NULL) {
      const size_t len = strlen(o.stage);

      memcpy(out->stage, o.stage, len < sizeof out->stage - 1u
                               ? len : sizeof out->stage - 1u);
   }
   return 0;
}

int
panvk_video_dec_test_surface_luma(const void *storage, uint32_t index,
                                  uint64_t *out_luma)
{
   const VideoCoreDecoder *core;

   if (out_luma != NULL)
      *out_luma = 0;
   if (storage == NULL || out_luma == NULL)
      return -1;
   core = core_of_const(storage);
   if (core->built == 0 ||
       core->codec != (uint32_t)d3d10umd_vidcaps::CODEC_H264)
      return -1;
   const d3d10umd_viddec::SurfaceEntry *e =
      d3d10umd_viddec::SurfaceFind(core->h264_table, index);
   if (e == NULL)
      return -1;
   *out_luma = e->lumaGpu;
   return 0;
}
