/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode.cpp --
 *    D3D11、D3D9 与 D3D12 三侧共用的解码器公共层的实现（接口与口径见
 *    vcore_decode.h）。
 *
 *    内容是四块。前三块在本文件；第四块按格式在
 *    vcore_decode_{h264,hevc,vp9,av1,legacy,jpeg}.cpp，按格式分派的入口
 *    VideoCoreDecEndFrame 在 vcore_decode_endframe.cpp，八份文件共用的声明在
 *    vcore_decode_priv.h：
 *      · 建与拆：一种格式的块计划（行缓冲、每号 colmv 块的大小、码流块与私有表）
 *        只在 core_build_slots 建一次，各格式只给块大小与私有表的首写；VP9 另建
 *        上下文块、段图块与每帧块，AV1 另建解码器级块与每作业块（内部参考面与
 *        CDF 副本按纹理号在结束帧首次用到时建），旧格式另建 VP8 的分段图与
 *        MPEG-4 的直接模式缓冲（按表面号的原生缓冲在结束帧首次用到时建）；
 *      · 提交绑定、开始帧选槽、表面号表清项与每号 colmv 块；
 *      · 一帧的收尾（core_finish、core_after_decode）：3D → 视频的等待、写表
 *        提交、视频 → 3D 的等待、紧凑区转 P010、旧格式的原生布局拷进应用表面、
 *        输出资源记栅栏值；
 *      · 各格式的结束帧：缓冲集合、输出目标、编码尺寸、表面号与 colmv、32 位
 *        地址、映射、组库输入（VideoDecoderState.h 的 BuildH264FrameInput、
 *        VideoHevcState.h 的 PrepareHevcFrame、VideoVp9State.h 的 PrepareFrame、
 *        VideoAv1State.h 的 PrepareAv1Build、VideoLegacyState.h 的
 *        PrepareMpeg2/Mpeg4/Vp8Build、VideoJpegState.h 的 PrepareJpegBuild）与库的
 *        写表构造，失败按各格式的恢复规则置等待；旧格式另处理 N-VOP（不调库，3D 上
 *        拷前向参考的原生块）与 VP8 关键帧之前对上一个作业的 CPU 等待；JPEG 类格式
 *        直接写应用的输出表面，4:0:0 图在提交之前经 3D 上下文填色度。
 *
 *    日志行的入口名与对象名取解码器对象的 names（D3D11 与 D3D9 各一份），其余
 *    文字两侧相同。拒绝写对象、字段与取值；同一原因每个解码器只写第一次（限频位
 *    在解码器对象里），没有解码器状态可记的写全进程限频（接点表的 log_slot）。
 *
 *    与 gallium、kmod 的每一处接点都经解码器对象的接点表（vcore_decode.h 的
 *    VideoCoreOps）：本文件不包含 gallium 与 kmod 的头，也不认 pipe、D3D 设备与
 *    kmod 设备；写日志的两个调用点（DebugPrintf、d3d10umd_log_slot）用
 *    vcore_decode_priv.h 里的局部宏指到表里的两项，格式串一字不改。
 */
// 文档：VID-D11V-CORE

#include "vcore_decode_priv.h"

/* 表面表项与库结构的对齐、写表的字节数（库按整块读写）。 */
static_assert(sizeof(d3d10umd_viddec::LibSurfaceEntry) == sizeof(VCODEC_H264_SURFACE),
              "LibSurfaceEntry mirrors VCODEC_H264_SURFACE");
static_assert(offsetof(d3d10umd_viddec::LibSurfaceEntry, lumaGpu) ==
              offsetof(VCODEC_H264_SURFACE, LumaGpu), "surface luma offset drift");
static_assert(offsetof(d3d10umd_viddec::LibSurfaceEntry, colmvGpu) ==
              offsetof(VCODEC_H264_SURFACE, ColmvGpu), "surface colmv offset drift");
static_assert(offsetof(d3d10umd_viddec::LibSurfaceEntry, fieldCoded) ==
              offsetof(VCODEC_H264_SURFACE, FieldCoded), "surface field offset drift");
static_assert(offsetof(d3d10umd_viddec::LibSurfaceEntry, colmvValid) ==
              offsetof(VCODEC_H264_SURFACE, ColmvValid), "surface valid offset drift");
static_assert(sizeof(RKG_VID_SUB_PRIV) == (size_t)RKG_VID_SUB_PRIV_SIZE,
              "RKG_VID_SUB_PRIV size drift");
/* 旧格式的表面表按 DXVA 表面号索引，项数与共用的下标空间一致。 */
static_assert(VCODEC_VDPU121_MAX_SURFACES == (uint32_t)d3d10umd_viddec::SURFACE_COUNT,
              "legacy surface table matches the DXVA surface index space");

namespace rkvcore_dec {

/* ---- 接点表的取用 ----
 *
 * 下面几个小函数只把解码器对象的接点表取出来：本文件的其余部分照原样写调用，
 * 一处只多一个 core 参数。node 是节点句柄，res 是分配句柄，transfer 是 CPU 映射
 * 句柄，本文件都不解释。 */

static void *
core_block_alloc(VideoCoreDecoder *core, void *node, uint64_t bytes,
                 struct VideoCoreBlock *b)
{
   const struct VideoCoreOps *ops = &core->ops;
   return (void *)(intptr_t)ops->block_alloc(ops->ctx, node, bytes, &b->res, &b->alloc,
                                             &b->size, &b->va);
}

static void
core_block_release(VideoCoreDecoder *core, void *node, struct VideoCoreBlock *b)
{
   const struct VideoCoreOps *ops = &core->ops;
   ops->block_release(ops->ctx, node, core->keep_va, &b->res, &b->va, b->size);
}

/* CPU 映射一块的 [0, bytes)，按缓冲映射（码流块与各格式块）。失败回 NULL。写映射
 * 一律带 VCORE_MAP_UNSYNCHRONIZED：DISCARD 一类会让 gallium 换掉 BO，而这块分配的
 * 视频单元地址在建块时已经登记，换了 BO 地址就失效。 */
void *
core_map(VideoCoreDecoder *core, void *res, uint32_t usage, uint64_t bytes,
         void **transfer)
{
   const struct VideoCoreOps *ops = &core->ops;
   return ops->map(ops->ctx, res, VCORE_MAP_BUFFER, usage, bytes, transfer);
}

/* CPU 映射一块的 [0, bytes)，按纹理映射（私有表与 VP9 的上下文块）。 */
static void *
core_map_texture(VideoCoreDecoder *core, void *res, uint32_t usage, uint64_t bytes,
                 void **transfer)
{
   const struct VideoCoreOps *ops = &core->ops;
   return ops->map(ops->ctx, res, VCORE_MAP_TEXTURE, usage, bytes, transfer);
}

/* 解一次按缓冲映射的 CPU 映射。 */
void
core_unmap_buffer(VideoCoreDecoder *core, void *transfer)
{
   const struct VideoCoreOps *ops = &core->ops;
   ops->unmap(ops->ctx, transfer, VCORE_MAP_BUFFER);
}

/* 解一次按纹理映射的 CPU 映射。 */
static void
core_unmap_texture(VideoCoreDecoder *core, void *transfer)
{
   const struct VideoCoreOps *ops = &core->ops;
   ops->unmap(ops->ctx, transfer, VCORE_MAP_TEXTURE);
}

/* node 上视频栅栏的当前值。 */
uint64_t
core_fence_read(VideoCoreDecoder *core, void *node)
{
   const struct VideoCoreOps *ops = &core->ops;
   return ops->fence_read(ops->ctx, node);
}

/* CPU 等 node 的栅栏到 point（无限等待，设备丢失经上报口报一次）。 */
int
core_cpu_wait(VideoCoreDecoder *core, void *node, uint64_t point,
              const VideoCoreLostSink *lost, const char *where)
{
   const struct VideoCoreOps *ops = &core->ops;
   return ops->cpu_wait(ops->ctx, node, point, lost, where);
}

/* CPU 等提交绑定里那份栅栏到 point（提交之后的收尾与 VP9 的恢复）。 */
int
core_bindings_wait(VideoCoreDecoder *core, const SubmitBindings *b, uint64_t point,
                   const VideoCoreLostSink *lost, const char *where)
{
   const struct VideoCoreOps *ops = &core->ops;
   return ops->bindings_wait(ops->ctx, b, point, lost, where);
}

/* node 的提交绑定里与 kmod 有关的那几项填进 out。 */
void
core_node_bindings(VideoCoreDecoder *core, void *node, SubmitBindings *out)
{
   const struct VideoCoreOps *ops = &core->ops;
   ops->node_bindings(ops->ctx, node, out);
}

/* 读一次 0xE08 VIDEO_STATE 的 VDPU121 作业计数快照；接点未提供或读不到时回假。 */
static bool
core_v121_counts(VideoCoreDecoder *core, const SubmitBindings *b,
                 VideoCoreV121Counts *out)
{
   const struct VideoCoreOps *ops = &core->ops;
   if (!ops->v121_counts)
      return false;
   return ops->v121_counts(ops->ctx, b, out) == 0;
}

/* ---- 日志 ----
 *
 * 起点上直接调 DebugPrintf 与 d3d10umd_log_slot：本文件改成经接点表的 log 与
 * log_slot。局部宏保住调用点的写法与格式串，一个字都不改。缓冲区大小与起点上的
 * DebugPrintf 相同（4 KiB），截断口径因此也一样。 */

/* 按格式串写一行（格式串照起点）。 */
void
core_log(VideoCoreDecoder *core, const char *format, ...)
{
   char buf[4096];
   va_list ap;
   va_start(ap, format);
   vsnprintf(buf, sizeof buf, format, ap);
   va_end(ap);
   core->ops.log(core->ops.ctx, buf);
}

/* 限频：counter 是调用点的计数器，回非 0 表示这一次写。 */
int
core_log_slot(VideoCoreDecoder *core, unsigned *counter)
{
   return core->ops.log_slot(core->ops.ctx, counter);
}

/* ---- 小工具 ---- */

static const VideoCoreDecNames s_default_names = {
   "CreateVideoDecoder", "DestroyVideoDecoder", "EndFrame", "video decoder"
};

const VideoCoreDecNames &
names_of(const VideoCoreDecoder *core)
{
   return core && core->names ? *core->names : s_default_names;
}

bool
codec_is_vp9(uint32_t codec)
{
   return codec == (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE0 ||
          codec == (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE2;
}

bool
codec_is_av1(uint32_t codec)
{
   return codec == (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN;
}

bool
codec_is_hevc(uint32_t codec)
{
   return d3d10umd_vidcaps::CodecIsHevc((d3d10umd_vidcaps::Codec)codec);
}

/* VDPU121 的六种旧格式（MPEG-1/2、MPEG-4 Part 2 与 VP8）。 */
bool
codec_is_legacy(uint32_t codec)
{
   return d3d10umd_vidcaps::CodecIsVdpu121((d3d10umd_vidcaps::Codec)codec);
}

/* rkjpegd 的六个 JPEG 类格式（MJPEG 与 JPEG 的 4:2:0、4:2:2、4:4:4）。 */
bool
codec_is_jpeg(uint32_t codec)
{
   return d3d10umd_vidcaps::CodecIsJpeg((d3d10umd_vidcaps::Codec)codec);
}

/* 旧格式的日志格式标记（建块的行用；结束帧提交的标记按帧格式另取）。 */
static const char *
legacy_codec_tag(uint32_t codec)
{
   switch ((d3d10umd_vidcaps::Codec)codec) {
   case d3d10umd_vidcaps::CODEC_MPEG2:     return "MPEG2 ";
   case d3d10umd_vidcaps::CODEC_MPEG1:     return "MPEG1 ";
   case d3d10umd_vidcaps::CODEC_MPEG2AND1: return "MPEG2and1 ";
   case d3d10umd_vidcaps::CODEC_MPEG4_SP:
   case d3d10umd_vidcaps::CODEC_MPEG4_ASP: return "MPEG4 ";
   case d3d10umd_vidcaps::CODEC_VP8:       return "VP8 ";
   default:                                return "legacy ";
   }
}

/* 结束帧各行的格式标记（submit 与收尾行的行尾后缀，照 " (vp9)" 的写法）。 */
const char *
legacy_end_tag(uint32_t codec)
{
   switch ((d3d10umd_vidcaps::Codec)codec) {
   case d3d10umd_vidcaps::CODEC_MPEG2:     return " (mpeg2)";
   case d3d10umd_vidcaps::CODEC_MPEG1:     return " (mpeg1)";
   case d3d10umd_vidcaps::CODEC_MPEG2AND1: return " (mpeg2and1)";
   case d3d10umd_vidcaps::CODEC_MPEG4_SP:
   case d3d10umd_vidcaps::CODEC_MPEG4_ASP: return " (mpeg4)";
   case d3d10umd_vidcaps::CODEC_VP8:       return " (vp8)";
   default:                                return " (legacy)";
   }
}

/* 三个库入口的原因码短名按格式取（写库拒绝行用）。 */
const char *
legacy_reason_name(uint32_t codec, uint32_t code)
{
   switch ((d3d10umd_vidcaps::Codec)codec) {
   case d3d10umd_vidcaps::CODEC_MPEG4_SP:
   case d3d10umd_vidcaps::CODEC_MPEG4_ASP: return vcodec_mpeg4_reason_name(code);
   case d3d10umd_vidcaps::CODEC_VP8:       return vcodec_vp8_reason_name(code);
   default:                                return vcodec_mpeg2_reason_name(code);
   }
}

uint32_t
cap32(uint64_t v)
{
   return v > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)v;
}

/* 每帧 colmv 块字节数的本文件换算（与寄存器库的 vcodec_layout_colmv_size 同一
 * 算式，见 vcodec_layout.h 的注释）。本文件按每帧实际编码宽高分档分配 colmv，
 * 不再按 maxCodedExtent 的上界；Frame 非 0 是帧编码（压缩布局，SegHeight 是
 * 宏块行 16 或 VP9 的超块 64），为 0 是场或 MBAFF（块布局乘 2，只有 H.264 用）。 */
uint64_t
core_colmv_size(uint32_t width, uint32_t height, uint32_t seg_height, uint32_t frame)
{
   const uint64_t width_aligned = vfmtAlignUp(width, 64u);

   if (frame != 0u)
      return vcodec_layout_colmv_compressed((uint32_t)width_aligned,
                                            (uint32_t)vfmtAlignUp(height, 64u),
                                            64u, seg_height);

   {
      const uint64_t frame_mb_rows = ((uint64_t)height + 15u) / 16u;
      const uint64_t field_height = (frame_mb_rows + 1u) / 2u * 16u;
      const uint64_t height_aligned = vfmtAlignUp(field_height, 64u);
      const uint64_t block_w = width_aligned / 4u;
      const uint64_t block_h = height_aligned / 4u;

      return vfmtAlignUp(block_w * block_h * 16u, 128u) * 2u;
   }
}

void
core_lost(const VideoCoreFrameSink *sink, uint64_t fence_value, uint32_t nt,
          const char *reason)
{
   if (sink && sink->lost.report)
      sink->lost.report(sink->lost.ctx, fence_value, nt, reason);
}

VideoCoreDecOutcome
outcome(VideoCoreDecResult r, const char *stage, uint64_t fence)
{
   VideoCoreDecOutcome o;
   o.result = r;
   o.stage = stage;
   o.fence = fence;
   o.slice_errors = 0u;
   o.slice_severe = 0u;
   o.missing_mbs = 0u;
   return o;
}

/* ---- 块的建与放 ---- */

/* 建一块并在视频单元一侧映射 32 位地址（主上下文的分页队列）。视频单元只收 32 位
 * 地址，映射超过 4 GiB 时放掉这块并拒绝。失败写对象、字段与取值，回非 0。 */
int
core_alloc_block(VideoCoreDecoder *core, uint64_t bytes, VideoCoreBlock *b,
                 const char *object)
{
   const VideoCoreDecNames &n = names_of(core);
   if (core_block_alloc(core, core->node_home, bytes, b) != 0) {
      DebugPrintf("video: %s build %s failed (object=%s field=size value=%llu)\n",
                  n.create, object, object, (unsigned long long)bytes);
      return -1;
   }
   if (b->va > 0xFFFFFFFFull) {
      DebugPrintf("video: %s build %s failed (object=%s field=address value=0x%llX "
                  "above 4 GiB; the video unit takes 32-bit addresses)\n",
                  n.create, object, object, (unsigned long long)b->va);
      core_block_release(core, core->node_home, b);
      b->alloc = 0;
      b->size = 0;
      return -1;
   }
   return 0;
}

/* 放一块：先解映射（keep_va 为 1 时不释放地址），再放 BO，记录清零。没建的块
 * 什么都不做。 */
static void
core_release_block(VideoCoreDecoder *core, VideoCoreBlock *b)
{
   if (!b->res)
      return;
   core_block_release(core, core->node_home, b);
   b->alloc = 0;
   b->size = 0;
}

/* 一种格式的解码器级缓冲计划：行缓冲块、每号 colmv 块的大小与四个作业槽（每槽
 * 一块码流，有私有表的格式另有一份私有表）。tag 是日志里的格式标记（H.264 为
 * 空串，其余如 "VP9 "）。rcb_size 为 0 表示本格式没有行缓冲与 colmv 块（AV1 与
 * 旧格式的这两类没有）。priv_size 为 0 表示没有私有表；priv_init 写私有表的静态
 * 部分，回 0 成功，非 0 时 field、value 与 code 带出库的原因；priv_init 为空表示
 * 块建出来不写首段（旧格式的辅助块：量化表与概率表每帧整段重写，没有静态内容）。 */
typedef int (*core_priv_init_fn)(void *cpu, uint32_t bytes, const char **field,
                                 uint32_t *value, uint32_t *code);

struct core_slot_plan
{
   const char        *tag;
   uint64_t           rcb_size;
   uint64_t           colmv_size;
   uint64_t           stream_size;
   uint64_t           priv_size;
   core_priv_init_fn  priv_init;
};

/* H.264 私有表的静态部分（CABAC 表，作业期不变）。 */
static int
core_priv_init_h264(void *cpu, uint32_t bytes, const char **field,
                    uint32_t *value, uint32_t *code)
{
   VCODEC_H264_ERROR err;
   memset(&err, 0, sizeof err);
   const uint32_t r = vcodec_h264_priv_init(cpu, bytes, &err);
   *field = err.Field ? err.Field : "priv";
   *value = err.Value;
   *code = err.Code;
   return r == VCODEC_H264_OK ? 0 : -1;
}

/* HEVC 私有表的静态部分（CABAC 表，其余三段清 0，结束帧每次重写）。 */
static int
core_priv_init_hevc(void *cpu, uint32_t bytes, const char **field,
                    uint32_t *value, uint32_t *code)
{
   VCODEC_HEVC_ERROR err;
   memset(&err, 0, sizeof err);
   const uint32_t r = vcodec_hevc_priv_init(cpu, bytes, &err);
   *field = err.Field ? err.Field : "priv";
   *value = err.Value;
   *code = err.Code;
   return r == VCODEC_HEVC_OK ? 0 : -1;
}

/* CPU 写一块：映射整块、调 init、解映射。映射失败按 PRIV_NULL 报
 * （field = "priv.cpu"）。 */
static int
core_priv_write(VideoCoreDecoder *core, void *res, uint64_t bytes,
                core_priv_init_fn init, const char **field, uint32_t *value,
                uint32_t *code)
{
   void *transfer = NULL;
   void *map = core_map_texture(core, res, VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                bytes, &transfer);
   if (!map) {
      *code = (uint32_t)VCODEC_H264_REJ_PRIV_NULL;
      *field = "priv.cpu";
      *value = 0;
      return -1;
   }
   const int r = init(map, (uint32_t)bytes, field, value, code);
   core_unmap_texture(core, transfer);
   return r;
}

/* 按计划建行缓冲与四个作业槽（含映射与私有表首写），记下 colmv 块的大小。任一
 * 失败回非 0（已建的部分由调用方经 core_release_all 放掉）。成功时作业槽环清成
 * 初值。 */
static int
core_build_slots(VideoCoreDecoder *core, const core_slot_plan *plan)
{
   const VideoCoreDecNames &n = names_of(core);

   if (plan->rcb_size != 0) {
      if (core_block_alloc(core, core->node_home, plan->rcb_size,
                           &core->rowbuf) != 0) {
         DebugPrintf("video: %s build %srow buffer failed "
                     "(object=video rowbuf field=size value=%llu %ux%u)\n",
                     n.create, plan->tag, (unsigned long long)plan->rcb_size,
                     core->width, core->height);
         return -1;
      }

      /* 表面号的 colmv 块按这个尺寸建（每号一块，首次用作当前帧时建）。 */
      core->colmv_size = plan->colmv_size;
      if (core->colmv_size == 0) {
         DebugPrintf("video: %s %scolmv size is 0 "
                     "(object=%s field=ColmvSize value=0 %ux%u)\n",
                     n.create, plan->tag, n.object, core->width, core->height);
         return -1;
      }
   }

   for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i) {
      if (core_block_alloc(core, core->node_home, plan->stream_size,
                           &core->slot[i].bitstream) != 0) {
         DebugPrintf("video: %s build %sslot %u bitstream failed "
                     "(object=video bitstream field=size value=%llu)\n",
                     n.create, plan->tag, i, (unsigned long long)plan->stream_size);
         return -1;
      }
      if (plan->priv_size == 0)
         continue;
      if (core_block_alloc(core, core->node_home, plan->priv_size,
                           &core->slot[i].priv) != 0) {
         DebugPrintf("video: %s build %sslot %u priv failed "
                     "(object=video priv field=size value=%llu)\n",
                     n.create, plan->tag, i, (unsigned long long)plan->priv_size);
         return -1;
      }
      if (!plan->priv_init)
         continue;
      const char *pfield = "priv";
      uint32_t pvalue = 0, pcode = 0;
      if (core_priv_write(core, core->slot[i].priv.res, plan->priv_size,
                          plan->priv_init, &pfield, &pvalue, &pcode) != 0) {
         DebugPrintf("video: %s %spriv_init failed slot %u "
                     "(object=video priv field=%s value=%u code=%u)\n",
                     n.create, plan->tag, i, pfield, pvalue, pcode);
         return -1;
      }
   }

   d3d10umd_viddec::JobSlotRingInit(core->ring);
   return 0;
}

/* VP9 的上下文块写缺省表：映射整块、写表、解映射。where 是日志里的调用位置
 * （建解码器时与结束帧的恢复各一次）。 */
int
core_vp9_ctx_init(VideoCoreDecoder *core, const char *where)
{
   CoreVp9 &v = core->fmt->vp9;
   void *transfer = NULL;
   void *map = core_map_texture(core, v.ctx.res,
                                VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                v.ctx.size, &transfer);
   if (!map) {
      DebugPrintf("video: %s VP9 context map failed "
                  "(object=video vp9 ctx field=cpu value=NULL bytes=%llu)\n",
                  where, (unsigned long long)v.ctx.size);
      return -1;
   }

   VCODEC_LAYOUT_ERROR err;
   memset(&err, 0, sizeof err);
   const uint32_t code = vcodec_vp9_ctx_init(map, (uint32_t)v.ctx.size, &err);
   core_unmap_texture(core, transfer);
   if (code != VCODEC_VP9_CTX_OK) {
      DebugPrintf("video: %s VP9 ctx_init rejected "
                  "(object=video vp9 ctx field=%s value=%u code=%u)\n",
                  where, err.Field ? err.Field : "ctx", err.Value, code);
      return -1;
   }
   return 0;
}

/* 灰色错误参考面的建与放（实现与说明见 core_colmv_gpu 之后的一节）：建解码器
 * 与位深重建时调 core_gray_build，拆解码器时调 core_gray_release。 */
static void core_gray_release(VideoCoreDecoder *core);
int core_gray_build(VideoCoreDecoder *core, uint32_t bit_depth);

/* H.264：块大小取 vcodec_layout（行距按 16 取整），每个作业槽一块码流与一份私有
 * 表。每号 colmv 块取帧编码与场编码两种布局中较大的一份（H264ColmvBlockBytes）：
 * 建解码器时还不知道码流是帧编码还是场编码或 MBAFF，后两者关掉 colmv 压缩。行
 * 缓冲、私有表与码流块不随 frame_mbs_only_flag 变，按帧编码那一份建。 */
static int
core_build_h264(VideoCoreDecoder *core)
{
   const VideoCoreDecNames &n = names_of(core);
   VCODEC_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   /* 建解码器时还没有输出表面，行距取暂定的 align(宽, 16)（VDPU381 行距须 16 的
    * 倍数）：vcodec_layout 只用它核对行距 / 16 与亮度平面的上界，块的大小与它
    * 无关；表面真实的行距（256 的倍数）与对齐高度在每帧的 vcodec_h264_build 里按
    * 输出表面的布局再核一次（行距不小于 align(编码宽, 64) 只在那里核）。 */
   const uint32_t stride = (core->width + 15u) & ~15u;
   const uint32_t stream_len =
      d3d10umd_vidcaps::BitstreamBufferSize(core->width, core->height);
   const uint32_t lr = vcodec_layout(core->width, core->height, stride,
                                     1u /* frame */, stream_len, &layout, &lerr);
   if (lr != VCODEC_LAYOUT_OK) {
      DebugPrintf("video: %s vcodec_layout rejected "
                  "(object=%s field=%s value=%u %ux%u)\n", n.create, n.object,
                  lerr.Field ? lerr.Field : "layout", lerr.Value, core->width,
                  core->height);
      return -1;
   }
   if (layout.Priv.Size < VCODEC_H264_PRIV_SIZE) {
      DebugPrintf("video: %s priv size too small "
                  "(object=%s field=Priv.Size value=%u expected>=%u)\n", n.create,
                  n.object, (unsigned)layout.Priv.Size,
                  (unsigned)VCODEC_H264_PRIV_SIZE);
      return -1;
   }

   /* 场编码与 MBAFF 的 colmv 按同一宽高、块布局算（与 vcodec_layout 在
    * FrameMbsOnly 为 0 时的算式相同）。 */
   const uint64_t field_colmv =
      core_colmv_size(core->width, core->height, 16u, 0u);

   core_slot_plan plan;
   plan.tag = "";
   plan.rcb_size = layout.RcbSize;
   plan.colmv_size =
      d3d10umd_viddec::H264ColmvBlockBytes(layout.ColmvSize, field_colmv);
   plan.stream_size = layout.StreamSize;
   plan.priv_size = layout.Priv.Size;
   plan.priv_init = core_priv_init_h264;
   if (core_build_slots(core, &plan) != 0)
      return -1;
   d3d10umd_viddec::SurfaceTableInit(core->h264_table);
   d3d10umd_viddec::RecoveryWaitInit(core->h264_wait);
   core->h264_rejected = 0u;
   /* 灰面先按 8 位建（建解码器时还不知道码流的位深）；10 位码流的头一帧在结束帧里
    * 按本帧位深重建（与 HEVC 同一做法）。建失败不阻止解码器建立，帧路径退回"错误
    * 参考是当前帧"。 */
   (void)core_gray_build(core, 8u);
   return 0;
}

/* HEVC：块大小取 VideoHevcState.h 的 ComputeBlockSizes（宽高按 64 取整、colmv 取
 * 三种 CTB 中最大的，位深按 profile：Main 8、Main10 10），私有表首写
 * vcodec_hevc_priv_init。 */
static int
core_build_hevc(VideoCoreDecoder *core)
{
   const VideoCoreDecNames &n = names_of(core);
   const uint32_t bit_depth =
      core->codec == (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10 ? 10u : 8u;
   const uint32_t stream_len =
      d3d10umd_vidcaps::BitstreamBufferSize(core->width, core->height);
   const d3d10umd_vidhevc::BlockSizesResult bs =
      d3d10umd_vidhevc::ComputeBlockSizes(core->width, core->height, bit_depth,
                                          stream_len);
   if (bs.status != d3d10umd_vidhevc::BLOCKS_OK) {
      DebugPrintf("video: %s vcodec_hevc_layout rejected "
                  "(object=%s field=%s value=%u code=%u %ux%u bitDepth=%u)\n",
                  n.create, n.object, bs.field ? bs.field : "layout", bs.value,
                  bs.layoutCode, core->width, core->height, bit_depth);
      return -1;
   }

   core_slot_plan plan;
   plan.tag = "HEVC ";
   plan.rcb_size = bs.sizes.rcbSize;
   plan.colmv_size = bs.sizes.colmvSize;
   plan.stream_size = bs.sizes.streamSize;
   plan.priv_size = bs.sizes.privSize;
   plan.priv_init = core_priv_init_hevc;
   if (core_build_slots(core, &plan) != 0)
      return -1;
   d3d10umd_vidhevc::SurfaceTableInit(core->fmt->hevc.table);
   d3d10umd_vidhevc::RecoveryWaitInit(core->fmt->hevc.wait);
   d3d10umd_vidhevc::LeadingSkipInit(core->fmt->hevc.leading);
   /* 灰面按 profile 的位深建（Main 8 位 NV12、Main10 10 位紧凑区）；帧的位深
    * 与它不符时（Main10 收 8 位码流）按帧重建一次。建失败不阻止解码器建立。 */
   (void)core_gray_build(core, bit_depth);
   return 0;
}

/* VP9：块大小取 vcodec_vp9_layout，行距与对齐高度取解码纹理的布局
 * （VideoFormatLayout.h 的 vfmtComputeLayout，带 BIND_DECODER）：对齐高度按 64 行；
 * profile 0 位深 8、行距是 NV12 解码纹理的平面行距，profile 2 位深 10、行距是
 * P010 解码纹理紧凑区的行距（解码单元写紧凑区）；四个作业槽只有码流块，没有
 * 私有表。另建上下文块、段图块与每个作业槽一份的每帧块，上下文块写缺省表，
 * 库的跨帧状态清成初值。 */
static int
core_build_vp9(VideoCoreDecoder *core)
{
   const VideoCoreDecNames &n = names_of(core);
   const bool ten = core->codec == (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE2;
   const uint32_t bit_depth = ten ? 10u : 8u;
   struct VfmtLayout surf;
   vfmtComputeLayout(vfmtGetInfo(ten ? DXGIF_P010 : DXGIF_NV12), core->width,
                     core->height, 1, 1, &surf);
   const uint32_t stride = (uint32_t)(ten ? surf.compact_pitch : surf.row_pitch);
   const uint32_t height_aligned = surf.aligned_height;
   const uint32_t stream_len =
      d3d10umd_vidcaps::BitstreamBufferSize(core->width, core->height);

   VCODEC_VP9_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   const uint32_t lr = vcodec_vp9_layout(core->width, core->height, bit_depth,
                                         stride, height_aligned, stream_len,
                                         &layout, &lerr);
   if (lr != VCODEC_VP9_LAYOUT_OK) {
      DebugPrintf("video: %s vcodec_vp9_layout rejected "
                  "(object=%s field=%s value=%u code=%u %ux%u "
                  "stride=%u aligned=%u bitDepth=%u)\n", n.create, n.object,
                  lerr.Field ? lerr.Field : "layout", lerr.Value, lr,
                  core->width, core->height, stride, height_aligned, bit_depth);
      return -1;
   }

   core_slot_plan plan;
   plan.tag = "VP9 ";
   plan.rcb_size = layout.RcbSize;
   plan.colmv_size = layout.ColmvSize;
   plan.stream_size = layout.StreamSize;
   plan.priv_size = 0;
   plan.priv_init = NULL;
   if (core_build_slots(core, &plan) != 0)
      return -1;

   CoreVp9 &v = core->fmt->vp9;
   uint32_t sr = 0;
   if (layout.CtxSize == 0 || layout.SegMapSize == 0 || layout.PerFrameSize == 0)
      goto fail;
   if (core_alloc_block(core, layout.CtxSize, &v.ctx, "vp9 ctx") != 0)
      goto fail;
   if (core_alloc_block(core, layout.SegMapSize, &v.segmap, "vp9 segmap") != 0)
      goto fail;
   for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i) {
      if (core_alloc_block(core, layout.PerFrameSize, &v.per_frame[i],
                           "vp9 per-frame block") != 0) {
         DebugPrintf("video: %s build vp9 per-frame block %u "
                     "failed (object=video vp9 per_frame field=slot value=%u)\n",
                     n.create, i, i);
         goto fail;
      }
   }
   if (core_vp9_ctx_init(core, n.create) != 0)
      goto fail;
   sr = vcodec_vp9_state_init(&v.state);
   if (sr != VCODEC_VP9_STATE_OK) {
      DebugPrintf("video: %s VP9 state_init rejected "
                  "(object=video vp9 state field=init value=%u)\n", n.create, sr);
      goto fail;
   }
   d3d10umd_vidvp9::SurfaceTableInit(v.table);
   d3d10umd_vidvp9::RecoveryWaitInit(v.wait);
   return 0;

fail:
   DebugPrintf("video: %s build VP9 blocks failed "
               "(object=video vp9 field=size value=%u/%u/%u)\n", n.create,
               layout.CtxSize, layout.SegMapSize, layout.PerFrameSize);
   return -1;
}

/* AV1：四个作业槽各一块码流块（码流块的大小取能力报给运行时的同一公式），没有
 * 行缓冲、colmv 块与私有表。布局按解码器的宽高、输出格式定的位深（NV12 为 8、
 * P010 为 10）与最大 tile 列数算：内部参考面与解码器级块都按它建，尺寸更小的帧在
 * 大的块里解（寄存器库按帧记参考的宽高）。后处理器输出的行距与对齐高度取解码
 * 表面的布局公式，这里只用于核对；每帧按实际输出表面再核一次。 */
static int
core_build_av1(VideoCoreDecoder *core)
{
   const VideoCoreDecNames &n = names_of(core);
   const uint32_t stream_len =
      d3d10umd_vidcaps::BitstreamBufferSize(core->width, core->height);

   core_slot_plan plan;
   plan.tag = "AV1 ";
   plan.rcb_size = 0;
   plan.colmv_size = 0;
   plan.stream_size = stream_len;
   plan.priv_size = 0;
   plan.priv_init = NULL;
   if (core_build_slots(core, &plan) != 0)
      return -1;

   CoreAv1 &a = core->fmt->av1;
   const uint32_t width = core->width;
   const uint32_t height = core->height;
   const uint32_t output_format = core->output_dxgi;
   const uint32_t bit_depth = d3d10umd_vidav1::BitDepthForOutput(output_format);
   /* 后处理器输出平面的行距与对齐高度取输出纹理的布局（vfmtComputeLayout，带
    * BIND_DECODER）：10 位取 P010 的平面行距，不是紧凑区的行距；库按这个行距
    * 核对输出布局，小于它回 STRIDE_SMALL。输出格式不是 NV12、P010 时 bit_depth
    * 为 0，下面按格式拒绝，不取布局。 */
   struct VfmtLayout surf;
   memset(&surf, 0, sizeof surf);
   if (bit_depth != 0u)
      vfmtComputeLayout(vfmtGetInfo(output_format), width, height, 1, 1, &surf);
   const uint32_t stride = (uint32_t)surf.row_pitch;
   const uint32_t height_aligned = surf.aligned_height;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   const uint32_t lr = bit_depth == 0u
      ? VCODEC_AV1_LAYOUT_REJ_PP_FORMAT
      : vcodec_av1_layout(width, height, bit_depth,
                          d3d10umd_vidav1::MaxTileCols(width),
                          d3d10umd_vidav1::PpFormatForOutput(output_format), stride,
                          height_aligned, stream_len, &a.layout, &lerr);
   if (lr != VCODEC_AV1_LAYOUT_OK) {
      DebugPrintf("video: %s vcodec_av1_layout rejected "
                  "(object=%s field=%s value=%u code=%s %ux%u "
                  "tileCols=%u stride=%u aligned=%u outputFormat=%u)\n", n.create,
                  n.object, lerr.Field ? lerr.Field : "layout", lerr.Value,
                  vcodec_av1_layout_reason_name(lr), width, height,
                  d3d10umd_vidav1::MaxTileCols(width), stride, height_aligned,
                  output_format);
      return -1;
   }

   if (core_alloc_block(core, a.layout.Dec.Size, &a.dec, "av1 decoder block") != 0 ||
       core_alloc_block(core, a.layout.Job.Size, &a.job, "av1 job block") != 0)
      return -1;

   for (uint32_t i = 0; i < (uint32_t)d3d10umd_vidav1::SURFACE_COUNT; ++i)
      a.surfaces[i].Valid = 0u;
   d3d10umd_vidav1::RecoveryWaitInit(a.wait);
   d3d10umd_vidav1::PendingInit(a.pending);

   DebugPrintf("video: %s AV1 %ux%u bitDepth=%u tileCols=%u "
               "decoderBlock=%llu jobBlock=%llu referenceSurface=%llu stream=%u\n",
               n.create, width, height, bit_depth,
               d3d10umd_vidav1::MaxTileCols(width),
               (unsigned long long)a.layout.Dec.Size,
               (unsigned long long)a.layout.Job.Size,
               (unsigned long long)a.layout.Ref.Size, stream_len);
   return 0;
}

/* 旧格式（VDPU121）：块大小取 LegacyBlockSizes（vcodec_vdpu121_layout 的出参），
 * 四个作业槽各一块码流（大小照 H.264 的公式）与一块 4,096 字节的辅助块（MPEG-1/2
 * 的量化表、MPEG-4 的量化表与 VP8 的概率表都放偏移 0，每帧整段重写，没有静态首写）；
 * VP8 另建一块分段图，MPEG-4 另建一块直接模式缓冲；MPEG-1/2 的量化矩阵状态写缺省
 * 表。按表面号的原生缓冲不在这里建：第一次作当前帧时由 VideoCoreDecLegacyNativeFor
 * 建（照 AV1 的内部参考面）。 */
static int
core_build_legacy(VideoCoreDecoder *core)
{
   const VideoCoreDecNames &n = names_of(core);
   const char *tag = legacy_codec_tag(core->codec);
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)core->codec;
   const uint32_t stream_len =
      d3d10umd_vidcaps::BitstreamBufferSize(core->width, core->height);
   const d3d10umd_vidlegacy::LegacyBlocksResult bs =
      d3d10umd_vidlegacy::LegacyBlockSizes(codec, core->width, core->height);
   if (bs.status != d3d10umd_vidlegacy::LEGACY_BLOCKS_OK) {
      DebugPrintf("video: %s vcodec_vdpu121_layout rejected "
                  "(object=%s field=size value=%ux%u code=%s)\n", n.create,
                  n.object, core->width, core->height,
                  vcodec_vdpu121_reason_name(bs.code));
      return -1;
   }

   core_slot_plan plan;
   plan.tag = tag;
   plan.rcb_size = 0;
   plan.colmv_size = 0;
   plan.stream_size = stream_len;
   plan.priv_size = bs.sizes.auxSize;
   plan.priv_init = NULL;
   if (core_build_slots(core, &plan) != 0)
      return -1;

   CoreLegacy &l = core->fmt->legacy;
   if (bs.sizes.segmapSize != 0u &&
       core_alloc_block(core, bs.sizes.segmapSize, &l.segmap, "legacy segmap") != 0)
      return -1;
   if (bs.sizes.directMvSize != 0u &&
       core_alloc_block(core, bs.sizes.directMvSize, &l.directmv,
                        "legacy direct-mv block") != 0)
      return -1;
   /* 布局的出参（原生块的大小、行距与色度偏移）存解码器一份：结束帧组库输入与
    * 3D 拷贝的源布局都取它。上面的尺寸核对已过，这里不会再拒。 */
   (void)vcodec_vdpu121_layout(core->width, core->height, &l.layout);
   if (codec == d3d10umd_vidcaps::CODEC_MPEG2 ||
       codec == d3d10umd_vidcaps::CODEC_MPEG1 ||
       codec == d3d10umd_vidcaps::CODEC_MPEG2AND1)
      vcodec_mpeg2_state_init(&l.mpeg2);
   d3d10umd_viddec::RecoveryWaitInit(l.wait);

   DebugPrintf("video: %s %s%ux%u native=%u segmap=%u directMv=%u aux=%u stream=%u\n",
               n.create, tag, core->width, core->height, bs.sizes.frameSize,
               bs.sizes.segmapSize, bs.sizes.directMvSize, bs.sizes.auxSize,
               stream_len);
   return 0;
}

/* rkjpegd 作业槽的码流块字节数：缓冲信息报的码流大小（4096 × 4096 的上界）加
 * 16 字节余量。库在码流缺 EOI 时在 StreamCpu 的余量里补 FF D9 并清 0 到 16 字节
 * 对齐，容量因此要比报出的大小多出这些字节。 */
static uint32_t
jpeg_stream_bytes(uint32_t codec, uint32_t width, uint32_t height)
{
   return d3d10umd_vidcaps::DecoderBufferSize((d3d10umd_vidcaps::Codec)codec,
                                              d3d10umd_vidcaps::BUFFER_BITSTREAM,
                                              width, height) + 16u;
}

/* rkjpegd（六个 JPEG 类格式）：块大小取上面的码流块与 4,096 字节辅助块（表缓冲
 * 1,280 字节在偏移 0），尺寸取 LimitsForCodec（16～4096）核一遍。没有行缓冲、
 * colmv 与跨帧状态：库每帧独立，输出由应用表面表达，参考没有原生缓冲。 */
static int
core_build_jpeg(VideoCoreDecoder *core)
{
   const VideoCoreDecNames &n = names_of(core);
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)core->codec;
   const char *tag = "jpeg ";

   if (!d3d10umd_vidcaps::DecoderSizeSupportedFor(codec, core->width, core->height)) {
      const d3d10umd_vidcaps::CodecLimits l = d3d10umd_vidcaps::LimitsForCodec(codec);
      DebugPrintf("video: %s %ssize rejected (object=%s field=size value=%ux%u "
                  "min=%ux%u max=%ux%u)\n", n.create, tag, n.object, core->width,
                  core->height, l.minWidth, l.minHeight, l.maxWidth, l.maxHeight);
      return -1;
   }

   const uint32_t stream_len =
      jpeg_stream_bytes(core->codec, core->width, core->height);
   core_slot_plan plan;
   plan.tag = tag;
   plan.rcb_size = 0;
   plan.colmv_size = 0;
   plan.stream_size = stream_len;
   plan.priv_size = (uint64_t)JPEG_AUX_SIZE;
   plan.priv_init = NULL;
   if (core_build_slots(core, &plan) != 0)
      return -1;

   DebugPrintf("video: %s %s%ux%u sampling=%u stream=%u aux=%u\n", n.create, tag,
               core->width, core->height,
               d3d10umd_vidjpeg::JpegSampling(codec), stream_len, JPEG_AUX_SIZE);
   return 0;
}

/* ---- 解码器堆的块大小之和（纯函数，D3D12 一侧用） ---- */

/* 每表面号（AV1 为每纹理号）的块数：堆描述的 MaxDecodePictureBufferCount，按
 * DXVA 表面号的空间（7 位）取上限：号超过空间的不可能被用到（core_colmv_gpu
 * 与 av1_surface_for 对越界号拒绝）。 */
static uint32_t
heap_surface_count(uint32_t max_dpb, uint32_t index_space)
{
   return max_dpb < index_space ? max_dpb : index_space;
}

/* 10 位输出的紧凑参考面（一块放紧凑亮度与色度两个平面）：大小取 VideoFormat.h
 * 的 P010 解码布局（紧凑行距与 64 行对齐高），整块按 4096 对齐——每表面号的块
 * 与 colmv 块同一粒度（core_colmv_gpu 按这个粒度建）。 */
static uint64_t
heap_compact_ref_bytes(uint32_t width, uint32_t height)
{
   struct VfmtLayout surf;
   uint64_t bytes;

   memset(&surf, 0, sizeof surf);
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), width, height, 1, 1, &surf);
   bytes = surf.compact_pitch * surf.aligned_height +
           surf.compact_pitch * (surf.aligned_height / 2u);
   return vfmtAlignUp(bytes, 4096);
}

}  /* namespace rkvcore_dec */

int
VideoCoreDecHeapBytes(uint32_t codec, uint32_t width, uint32_t height,
                      uint32_t output_dxgi, uint32_t max_dpb, uint64_t *out_bytes)
{
   /* 码流块的长度是四种格式布局的共同入参（core_build_* 与下面各支同一取值）。 */
   const uint32_t stream_len =
      d3d10umd_vidcaps::BitstreamBufferSize(width, height);
   uint64_t total = 0;

   if (!out_bytes)
      return -1;

   if (codec_is_av1(codec)) {
      const uint32_t bit_depth = d3d10umd_vidav1::BitDepthForOutput(output_dxgi);
      const uint32_t count =
         heap_surface_count(max_dpb, (uint32_t)d3d10umd_vidav1::SURFACE_COUNT);
      struct VfmtLayout surf;
      VCODEC_LAYOUT_ERROR lerr;
      VCODEC_AV1_LAYOUT layout;
      uint32_t lr;

      /* 输出格式不是 NV12、P010 时按格式拒绝（core_build_av1 同一面）。 */
      if (bit_depth == 0u)
         return -1;
      memset(&surf, 0, sizeof surf);
      vfmtComputeLayout(vfmtGetInfo(output_dxgi), width, height, 1, 1, &surf);
      memset(&lerr, 0, sizeof lerr);
      lr = vcodec_av1_layout(width, height, bit_depth,
                             d3d10umd_vidav1::MaxTileCols(width),
                             d3d10umd_vidav1::PpFormatForOutput(output_dxgi),
                             (uint32_t)surf.row_pitch, surf.aligned_height,
                             stream_len, &layout, &lerr);
      if (lr != VCODEC_AV1_LAYOUT_OK)
         return -1;
      /* AV1 没有行缓冲、colmv 块与私有表：四个作业槽只有码流块。 */
      total += (uint64_t)stream_len * JOB_SLOT_COUNT;
      total += layout.Dec.Size + layout.Job.Size;
      total += (uint64_t)count *
               (layout.Ref.Size + (uint64_t)VCODEC_AV1_CDF_COPY_SIZE);
   } else if (codec_is_vp9(codec)) {
      const bool ten = codec == (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE2;
      const uint32_t bit_depth = ten ? 10u : 8u;
      const uint32_t count =
         heap_surface_count(max_dpb, (uint32_t)d3d10umd_viddec::SURFACE_COUNT);
      struct VfmtLayout surf;
      VCODEC_LAYOUT_ERROR lerr;
      VCODEC_VP9_LAYOUT layout;
      uint32_t lr;

      vfmtComputeLayout(vfmtGetInfo(ten ? DXGIF_P010 : DXGIF_NV12), width,
                        height, 1, 1, &surf);
      memset(&lerr, 0, sizeof lerr);
      lr = vcodec_vp9_layout(width, height, bit_depth,
                             (uint32_t)(ten ? surf.compact_pitch : surf.row_pitch),
                             surf.aligned_height, stream_len, &layout, &lerr);
      if (lr != VCODEC_VP9_LAYOUT_OK)
         return -1;
      /* VP9 没有私有表；另建上下文块、段图块与每作业槽一份的每帧块。 */
      total += layout.RcbSize + layout.StreamSize * JOB_SLOT_COUNT;
      total += (uint64_t)count * vfmtAlignUp(layout.ColmvSize, 4096);
      total += layout.CtxSize + layout.SegMapSize +
               layout.PerFrameSize * JOB_SLOT_COUNT;
      if (ten)
         total += (uint64_t)count * heap_compact_ref_bytes(width, height);
   } else if (codec_is_hevc(codec)) {
      const uint32_t bit_depth =
         codec == (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10 ? 10u : 8u;
      const uint32_t count =
         heap_surface_count(max_dpb, (uint32_t)d3d10umd_viddec::SURFACE_COUNT);
      const d3d10umd_vidhevc::BlockSizesResult bs =
         d3d10umd_vidhevc::ComputeBlockSizes(width, height, bit_depth, stream_len);

      if (bs.status != d3d10umd_vidhevc::BLOCKS_OK)
         return -1;
      total += bs.sizes.rcbSize;
      total += (bs.sizes.streamSize + (uint64_t)bs.sizes.privSize) * JOB_SLOT_COUNT;
      total += (uint64_t)count * vfmtAlignUp(bs.sizes.colmvSize, 4096);
      if (bit_depth == 10u)
         total += (uint64_t)count * heap_compact_ref_bytes(width, height);
   } else if (codec == (uint32_t)d3d10umd_vidcaps::CODEC_H264) {
      const uint32_t count =
         heap_surface_count(max_dpb, (uint32_t)d3d10umd_viddec::SURFACE_COUNT);
      VCODEC_LAYOUT layout;
      VCODEC_LAYOUT_ERROR lerr;
      uint32_t lr;

      memset(&lerr, 0, sizeof lerr);
      /* 行距取暂定的 align(宽, 16)（core_build_h264 同一取值：块的大小与它无关）。 */
      lr = vcodec_layout(width, height, (width + 15u) & ~15u, 1u, stream_len,
                         &layout, &lerr);
      if (lr != VCODEC_LAYOUT_OK)
         return -1;
      /* 每表面号的 colmv 块取帧编码与场编码两种布局中较大的一份（core_build_h264
       * 经 H264ColmvBlockBytes 的同一份）。 */
      const uint64_t field_colmv =
         core_colmv_size(width, height, 16u, 0u);
      total += layout.RcbSize;
      total += (layout.StreamSize + (uint64_t)layout.Priv.Size) * JOB_SLOT_COUNT;
      total += (uint64_t)count *
               vfmtAlignUp(d3d10umd_viddec::H264ColmvBlockBytes(layout.ColmvSize,
                                                                field_colmv),
                           4096);
   } else if (codec_is_legacy(codec)) {
      /* 旧格式：辅助块 × 4 + 码流块 × 4 + 解码器级块 + 128 × FrameSize（上界）。
       * 原生缓冲不按 max_dpb：参考由 DXVA 表面号表达，块随用到的号懒建，按 128 个
       * 号取上界。输出格式不进算式（解码写进原生缓冲，不由输出表面定布局）。 */
      const d3d10umd_vidlegacy::LegacyBlocksResult bs =
         d3d10umd_vidlegacy::LegacyBlockSizes((d3d10umd_vidcaps::Codec)codec,
                                              width, height);
      if (bs.status != d3d10umd_vidlegacy::LEGACY_BLOCKS_OK)
         return -1;
      total += ((uint64_t)stream_len + bs.sizes.auxSize) * JOB_SLOT_COUNT;
      total += (uint64_t)bs.sizes.segmapSize + bs.sizes.directMvSize;
      total += (uint64_t)VCODEC_VDPU121_MAX_SURFACES * bs.sizes.frameSize;
   } else if (codec_is_jpeg(codec)) {
      /* rkjpegd：四个作业槽各一块码流（缓冲信息报的上界加补 EOI 的余量）与一块
       * 辅助块；没有行缓冲、colmv 与原生缓冲。尺寸先按 LimitsForCodec 核一遍
       * （建解码器同一口径）。 */
      if (!d3d10umd_vidcaps::DecoderSizeSupportedFor((d3d10umd_vidcaps::Codec)codec,
                                                     width, height))
         return -1;
      total += ((uint64_t)jpeg_stream_bytes(codec, width, height) +
                (uint64_t)JPEG_AUX_SIZE) * JOB_SLOT_COUNT;
   } else {
      /* VDPU121 之外的其余格式没有块计划。 */
      return -1;
   }

   *out_bytes = total;
   return 0;
}

namespace rkvcore_dec {

/* 放掉全部块（逆序；没建的为空）：VP9 的每帧块、段图块与上下文块，AV1 的内部
 * 参考面、CDF 副本、每作业块与解码器级块，旧格式的原生缓冲与解码器级块，四个
 * 作业槽，行缓冲，已建的 colmv 块。JPEG 类格式只有作业槽的码流块与辅助块。调用前
 * 本解码器的作业必须都已完成（或 keep_va 已置）。 */
static void
core_release_all(VideoCoreDecoder *core)
{
   if (core->fmt) {
      CoreVp9 &v = core->fmt->vp9;
      for (int j = (int)JOB_SLOT_COUNT - 1; j >= 0; --j)
         core_release_block(core, &v.per_frame[j]);
      core_release_block(core, &v.segmap);
      core_release_block(core, &v.ctx);

      CoreAv1 &a = core->fmt->av1;
      for (int i = (int)d3d10umd_vidav1::SURFACE_COUNT - 1; i >= 0; --i) {
         core_release_block(core, &a.ref[i]);
         free(a.cdf_base[i]);
         a.cdf_base[i] = NULL;
      }
      core_release_block(core, &a.job);
      core_release_block(core, &a.dec);

      CoreLegacy &l = core->fmt->legacy;
      for (int i = (int)VCODEC_VDPU121_MAX_SURFACES - 1; i >= 0; --i)
         core_release_block(core, &l.native[i]);
      core_release_block(core, &l.directmv);
      core_release_block(core, &l.segmap);
   }
   for (int j = (int)JOB_SLOT_COUNT - 1; j >= 0; --j) {
      core_release_block(core, &core->slot[j].priv);
      core_release_block(core, &core->slot[j].bitstream);
   }
   core_release_block(core, &core->rowbuf);
   for (uint32_t i = 0; i < d3d10umd_viddec::SURFACE_COUNT; ++i)
      core_release_block(core, &core->colmv[i]);
   core_gray_release(core);
}

}  /* namespace rkvcore_dec */

int
VideoCoreDecBuild(VideoCoreDecoder *core)
{
   /* 日志行的字段名 node1、node2 沿用：上板脚本与排障记录按这两串认行，node1 指
    * 主上下文，node2 指 AV1 的作业上下文。 */
   if (!core || !core->ops.block_alloc || !core->node_home) {
      DebugPrintf("video: %s build refused (object=%s field=node1 value=%p)\n",
                  names_of(core).create, names_of(core).object,
                  core ? (void *)core->node_home : NULL);
      return -1;
   }
   /* AV1 的作业必须在 VDPU981 自己的上下文上：作业上下文为空或与主上下文是同一份
    * 时都不建。 */
   if (codec_is_av1(core->codec) &&
       (!core->node_job || core->node_job == core->node_home)) {
      DebugPrintf("video: %s build refused (object=%s field=node2 value=%p; AV1 "
                  "decodes on node 2)\n", names_of(core).create,
                  names_of(core).object, (void *)core->node_job);
      return -1;
   }
   /* 旧格式的作业就落在主上下文（VDPU121 单元的上下文）上：主上下文与作业上下文是
    * 同一份，映射、作业槽环与输出栅栏都在它上面，不需要 AV1 那样的接力栅栏。作业
    * 上下文为空或与主上下文不是同一份时都不建（与 AV1 的要求相反）。 */
   if (codec_is_legacy(core->codec) &&
       (!core->node_job || core->node_job != core->node_home)) {
      DebugPrintf("video: %s build refused (object=%s field=node_job value=%p; "
                  "legacy formats decode on the home context)\n",
                  names_of(core).create, names_of(core).object,
                  (void *)core->node_job);
      return -1;
   }
   /* JPEG 类格式的作业也落在主上下文（rkjpegd 的上下文）上：与旧格式同一要求。 */
   if (codec_is_jpeg(core->codec) &&
       (!core->node_job || core->node_job != core->node_home)) {
      DebugPrintf("video: %s build refused (object=%s field=node_job value=%p; "
                  "jpeg formats decode on the home context)\n",
                  names_of(core).create, names_of(core).object,
                  (void *)core->node_job);
      return -1;
   }

   core->built = 0;
   core->keep_va = 0;
   core->fmt = NULL;
   if (codec_is_vp9(core->codec) || codec_is_hevc(core->codec) ||
       codec_is_av1(core->codec) || codec_is_legacy(core->codec)) {
      core->fmt = (VideoCoreDecFormat *)calloc(1, sizeof *core->fmt);
      if (!core->fmt) {
         DebugPrintf("video: %s out of memory (object=%s field=format state "
                     "value=%u B)\n", names_of(core).create, names_of(core).object,
                     (unsigned)sizeof(VideoCoreDecFormat));
         return -1;
      }
   }

   int r;
   if (codec_is_vp9(core->codec))
      r = core_build_vp9(core);
   else if (codec_is_hevc(core->codec))
      r = core_build_hevc(core);
   else if (codec_is_av1(core->codec))
      r = core_build_av1(core);
   else if (codec_is_legacy(core->codec))
      r = core_build_legacy(core);
   else if (codec_is_jpeg(core->codec))
      r = core_build_jpeg(core);
   else
      r = core_build_h264(core);

   if (r != 0) {
      core_release_all(core);
      free(core->fmt);
      core->fmt = NULL;
      return -1;
   }
   core->built = 1;
   return 0;
}

void
VideoCoreDecDestroy(VideoCoreDecoder *core)
{
   if (!core)
      return;
   const VideoCoreDecNames &n = names_of(core);
   void *node = core->node_home;

   if (node) {
      /* CPU 等本解码器最后一个在途作业：提交会把环里的槽置忙并记栅栏值。设备丢失
       * 的饱和值不拿来等。 */
      uint64_t last = 0;
      for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i)
         if (core->ring.slot[i].busy && core->ring.slot[i].fence > last)
            last = core->ring.slot[i].fence;
      if (last != 0 && last != (uint64_t)UINT64_MAX) {
         const int wr = core_cpu_wait(core, node, last, &core->lost,
                                      "decoder-destroy");
         if (wr != 0) {
            /* 设备丢失（-ENODEV，已上报）时视频单元不再运行，仍然释放地址。其它
             * 失败说明没有等到作业完成：地址不释放，避免在途作业访问到已经分给
             * 别的映射的地址。 */
            core->keep_va = wr != -ENODEV;
            DebugPrintf("video: %s wait fence ret=%d fence=%llu "
                        "(object=%s field=32-bit addresses value=%s)\n", n.destroy,
                        wr, (unsigned long long)last, n.object,
                        core->keep_va ? "kept" : "released");
         }
      }
      d3d10umd_viddec::JobSlotRetire(core->ring, last ? last : (uint64_t)UINT64_MAX);
   }

   /* AV1：作业上下文上最后一个作业另等一次（主上下文的环记的是接力值，接力失败的
    * 帧只在作业上下文的栅栏上）。 */
   if (core->fmt && codec_is_av1(core->codec) && core->node_job &&
       core->fmt->av1.pending.active) {
      const int aw = core_cpu_wait(core, core->node_job,
                                   core->fmt->av1.pending.fence, &core->lost,
                                   "decoder-destroy-av1");
      if (aw != 0) {
         DebugPrintf("video: %s AV1 wait fence ret=%d fence=%llu "
                     "(object=%s field=node 2 job)\n", n.destroy, aw,
                     (unsigned long long)core->fmt->av1.pending.fence, n.object);
         if (aw != -ENODEV)
            core->keep_va = 1;
      }
   }

   core_release_all(core);
   free(core->fmt);
   core->fmt = NULL;
   core->built = 0;
}

bool
VideoCoreDecBindings(VideoCoreDecoder *core, SubmitBindings *out)
{
   if (!out)
      return false;
   memset(out, 0, sizeof *out);
   if (!core || !core->built || !core->node_home)
      return false;

   out->codec = core->codec;
   out->width = core->width;
   out->height = core->height;
   out->rowbuf_va = core->rowbuf.va;
   out->colmv_size = core->colmv_size;
   out->slot_count = (uint32_t)JOB_SLOT_COUNT;
   for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i) {
      out->slot[i].bitstream_res = (struct pipe_resource *)core->slot[i].bitstream.res;
      out->slot[i].bitstream_va = core->slot[i].bitstream.va;
      out->slot[i].bitstream_size = core->slot[i].bitstream.size;
      out->slot[i].priv_res = (struct pipe_resource *)core->slot[i].priv.res;
      out->slot[i].priv_va = core->slot[i].priv.va;
      out->slot[i].priv_size = core->slot[i].priv.size;
   }
   out->ring = &core->ring;
   out->state = NULL;
   core_node_bindings(core, core->node_home, out);
   return true;
}

int
VideoCoreDecPickSlot(VideoCoreDecoder *core, uint32_t *out_slot,
                     uint64_t *out_wait_fence)
{
   if (!core || !out_slot || !out_wait_fence)
      return -EINVAL;
   *out_slot = 0;
   *out_wait_fence = 0;
   const uint64_t done = core_fence_read(core, core->node_home);
   if (done == (uint64_t)UINT64_MAX) {
      /* 栅栏已饱和：设备在之前的作业里丢失了，不再选槽。 */
      if (core->lost.report)
         core->lost.report(core->lost.ctx, done, 0u, "video-fence");
      *out_wait_fence = done;
      return -ENODEV;
   }
   if (done != 0u)
      d3d10umd_viddec::JobSlotRetire(core->ring, done);

   const d3d10umd_viddec::JobSlotPick pick =
      d3d10umd_viddec::JobSlotSelect(core->ring);
   if (pick.needWait) {
      const int wr = core_cpu_wait(core, core->node_home, pick.waitFence,
                                   &core->lost, "job-slot");
      if (wr != 0) {
         *out_wait_fence = pick.waitFence;
         return wr;
      }
      d3d10umd_viddec::JobSlotRetire(core->ring, pick.waitFence);
   }
   *out_slot = (uint32_t)pick.slot;
   return 0;
}

namespace rkvcore_dec {

/* 一张表面号表里按亮度地址清项，每清一项写一行（全进程限频）。 */
template <typename Table>
static void
surface_clear_luma(VideoCoreDecoder *core, Table &table, uint64_t luma,
                   const char *codec, const char *where)
{
   uint32_t cleared[d3d10umd_viddec::SURFACE_COUNT];
   const uint32_t n = d3d10umd_viddec::SurfaceClearLuma(table, luma, cleared);
   for (uint32_t k = 0; k < n; ++k) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: surface table cleared (object=video surface "
                     "codec=%s field=surfaceIndex value=%u luma=0x%X "
                     "reason=%s)\n", codec, cleared[k], (unsigned)luma, where);
      }
   }
}

}  /* namespace rkvcore_dec */

void
VideoCoreDecSurfaceClearLuma(VideoCoreDecoder *core, uint64_t luma,
                             const char *where)
{
   if (!core || luma == 0u)
      return;
   /* 旧格式的表面号表存的是按表面号的原生块地址，按调用方给的应用表面亮度地址
    * 清不到对应的项，而且原生块的地址与别的资源的地址可能相同：这里不改旧格式的
    * 表，清项由 VideoCoreDecLegacyForget 按号做（销毁输出视图或解码目标时调）。 */
   if (codec_is_legacy(core->codec))
      return;
   surface_clear_luma(core, core->h264_table, luma, "h264", where);
   if (core->fmt) {
      surface_clear_luma(core, core->fmt->vp9.table, luma, "vp9", where);
      surface_clear_luma(core, core->fmt->hevc.table, luma, "hevc", where);
   }
}

/* ---- 旧格式（VDPU121 六行）的两个入口 ---- */

int
VideoCoreDecLegacyNativeFor(struct VideoCoreDecoder *core, uint32_t index)
{
   if (!core || !core->built || !core->fmt || !codec_is_legacy(core->codec)) {
      static unsigned st_log = 0;
      if (d3d10umd_log_slot(&st_log)) {
         DebugPrintf("video: legacy native buffer refused (object=video surface "
                     "field=decoder value=%p built=%u)\n", (void *)core,
                     core ? (unsigned)core->built : 0u);
      }
      return -1;
   }
   if (index >= d3d10umd_viddec::SURFACE_COUNT) {
      static unsigned idx_log = 0;
      if (d3d10umd_log_slot(&idx_log)) {
         DebugPrintf("video: legacy native buffer refused (object=video surface "
                     "field=surfaceIndex value=%u expected<=%u)\n", index,
                     (unsigned)d3d10umd_viddec::SURFACE_INDEX_MAX);
      }
      return -1;
   }
   CoreLegacy &l = core->fmt->legacy;
   if (!l.native[index].res) {
      if (core_alloc_block(core, l.layout.FrameSize, &l.native[index],
                           "legacy native buffer") != 0)
         return -1;
   }
   const uint32_t va = (uint32_t)l.native[index].va;
   if (l.surfaces[index].Luma != va) {
      /* 首次建块或表项刚被 forget 清过：把这一号的 Luma 记成块地址。库按表项的
       * Luma 核对当前帧与参考的原生缓冲，提交之前就要写好（照 AV1 的
       * av1_surface_for 写三个地址）；MPEG-4 的 VopType 一并清 0，本帧成功之后由
       * 结束帧再记本帧的类型。 */
      const d3d10umd_vidlegacy::LegacySurfaceWrite w =
         d3d10umd_vidlegacy::LegacySurfaceRecord(l.surfaces, index, va);
      if (w.status != d3d10umd_vidlegacy::LEGACY_SURFACE_OK)
         return -1;
   }
   return 0;
}

int
VideoCoreDecLegacyForget(struct VideoCoreDecoder *core, uint32_t index)
{
   if (!core || !core->fmt || !codec_is_legacy(core->codec))
      return 0;
   CoreLegacy &l = core->fmt->legacy;
   if (!d3d10umd_vidlegacy::LegacySurfaceForget(l.surfaces, index))
      return 0;
   static unsigned cnt = 0;
   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: legacy surface forgotten (object=video surface "
                  "field=surfaceIndex value=%u)\n", index);
   }
   return 1;
}

namespace rkvcore_dec {

/* 表面号 index 的 colmv 块：每号一块，首次用作当前帧时按本帧实际编码尺寸算出的
 * 字节数（need_bytes）建并映射，随解码器释放；已经建过但比这一帧需要的小时按新
 * 尺寸重建。回块在视频单元一侧的 32 位地址，0 = 没有（原因已写）。
 * 之前按解码器描述的 maxCodedExtent 一次按上界建（H.264 的 16384 × 16384 是
 * 256 MiB/号），1080p 的码流也按 8K 的 colmv 占内存；现按实际帧尺寸分档，内存随
 * 像素数线性缩放。上界仍由 CheckCodedSize 核对过的解码器级 core->colmv_size 兜底。
 * 参考帧的 colmv 地址取自表面号表（它们当当前帧时已建），不在这里补建。 */
uint32_t
core_colmv_gpu(VideoCoreDecoder *core, uint32_t index, uint64_t need_bytes)
{
   if (index >= d3d10umd_viddec::SURFACE_COUNT) {
      static unsigned idx_log = 0;
      if (d3d10umd_log_slot(&idx_log)) {
         DebugPrintf("video: colmv block refused (object=video surface "
                     "field=surfaceIndex value=%u expected<=%u)\n", index,
                     (unsigned)d3d10umd_viddec::SURFACE_INDEX_MAX);
      }
      return 0;
   }
   /* 不超过解码器描述的界（校验已由各格式的 CheckCodedSize 做过，这里是兜底）。 */
   if (need_bytes > core->colmv_size)
      need_bytes = core->colmv_size;
   const uint64_t bytes = vfmtAlignUp(need_bytes, 4096);

   VideoCoreBlock &b = core->colmv[index];
   if (b.va != 0) {
      if (b.size >= bytes)
         return (uint32_t)b.va;
      /* 这一号之前按更小的帧建过：本帧要大块。作业都串行 CPU 等过，旧块不再
       * 在途；keep_va 置位时（拆解码器时没等到最后一个作业）不能在同一份
       * 地址上重建新块，按失败返回。 */
      if (core->keep_va != 0)
         return 0;
      core_block_release(core, core->node_home, &b);
      b.alloc = 0;
      b.size = 0;
   }

   if (!core->node_home || core->colmv_size == 0) {
      static unsigned noc_log = 0;
      if (d3d10umd_log_slot(&noc_log)) {
         DebugPrintf("video: colmv block refused (object=video surface "
                     "field=surfaceIndex value=%u reason=%s)\n", index,
                     core->node_home ? "ColmvSize-0" : "no-video-context");
      }
      return 0;
   }

   if (core_block_alloc(core, core->node_home, bytes, &b) != 0) {
      static unsigned map_log = 0;
      if (d3d10umd_log_slot(&map_log)) {
         DebugPrintf("video: colmv block build failed (object=video surface "
                     "field=surfaceIndex value=%u bytes=%llu %ux%u)\n", index,
                     (unsigned long long)bytes, core->width, core->height);
      }
      return 0;
   }
   if (b.va > 0xFFFFFFFFull) {
      static unsigned above4g_log = 0;
      if (d3d10umd_log_slot(&above4g_log)) {
         DebugPrintf("video: colmv block address above 4 GiB (object=video surface "
                     "field=surfaceIndex value=%u va=0x%llX)\n", index,
                     (unsigned long long)b.va);
      }
      core_block_release(core, core->node_home, &b);
      return 0;
   }
   return (uint32_t)b.va;
}

/* ---- 灰色错误参考面 ----
 *
 * H.264 与 HEVC 没有可用参考时，错误参考用解码器自有的一块灰色表面，不用当前帧
 * （当前帧在解码之前的内容是这块表面上一次的内容，新表面是全 0，两者显示出来都
 * 不如灰色接近"没有参考"的观感；取值照 FFmpeg 软件解码的缺失参考：8 位 128、
 * 10 位 512）。布局跟随解码器的输出格式与编码尺寸：8 位是 NV12 的两个平面，10 位
 * 是 P010 紧凑区的两个平面（解码单元写参考按码流的位深，10 位读 RK 紧凑 10 位）。
 * 随解码器建、随解码器拆；位深与帧不符时按帧的位深重建一次，不随每帧分配。
 */

/* 放掉灰面的两块。没建时两块的 res 为空。 */
static void
core_gray_release(VideoCoreDecoder *core)
{
   core_block_release(core, core->node_home, &core->gray_colmv);
   core_block_release(core, core->node_home, &core->gray_luma);
   core->gray_bit_depth = 0u;
}

/* 建灰面与它的 colmv 块，按 bit_depth 填灰。失败时放掉已建的部分、写原因（对象、
 * 字段与取值）、返回非 0；调用方仍然解码，错误参考退回当前帧。 */
int
core_gray_build(VideoCoreDecoder *core, uint32_t bit_depth)
{
   const VideoCoreDecNames &n = names_of(core);
   const bool ten = bit_depth == 10u;

   core_gray_release(core);

   /* 布局取解码输出表面的公式（VideoFormat.h），10 位是紧凑区的行距与高度：
    * 硬件读参考表面用 reg018～020 的行距（取自输出表面），灰面与输出表面同一
    * 公式才不会被读错位置。 */
   struct VfmtLayout surf;
   memset(&surf, 0, sizeof surf);
   vfmtComputeLayout(vfmtGetInfo(ten ? DXGIF_P010 : DXGIF_NV12),
                     core->width, core->height, 1, 1, &surf);
   const uint64_t stride = ten ? surf.compact_pitch : surf.row_pitch;
   const uint32_t height = surf.aligned_height;
   if (stride == 0u || height == 0u) {
      static unsigned layout_log = 0;
      if (d3d10umd_log_slot(&layout_log)) {
         DebugPrintf("video: %s gray error reference build failed "
                     "(object=%s field=stride value=%llu bitDepth=%u)\n",
                     n.create, n.object, (unsigned long long)stride, bit_depth);
      }
      return -1;
   }

   const uint64_t bytes = vfmtAlignUp(stride * (uint64_t)height * 3u / 2u, 4096);
   if (core_block_alloc(core, core->node_home, bytes, &core->gray_luma) != 0 ||
       core->gray_luma.va > 0xFFFFFFFFull) {
      static unsigned luma_log = 0;
      if (d3d10umd_log_slot(&luma_log)) {
         DebugPrintf("video: %s gray error reference build failed "
                     "(object=%s field=bytes value=%llu bitDepth=%u "
                     "va=0x%llX)\n", n.create, n.object,
                     (unsigned long long)bytes, bit_depth,
                     (unsigned long long)core->gray_luma.va);
      }
      if (core->gray_luma.va > 0xFFFFFFFFull)
         core_block_release(core, core->node_home, &core->gray_luma);
      return -1;
   }

   /* colmv 块：HEVC 的参考槽地址段要写错误参考的 colmv 地址。 */
   const uint64_t colmv_bytes = vfmtAlignUp(core->colmv_size, 4096);
   if (colmv_bytes != 0u &&
       (core_block_alloc(core, core->node_home, colmv_bytes,
                         &core->gray_colmv) != 0 ||
        core->gray_colmv.va > 0xFFFFFFFFull)) {
      static unsigned colmv_log = 0;
      if (d3d10umd_log_slot(&colmv_log)) {
         DebugPrintf("video: %s gray error reference colmv build failed "
                     "(object=%s field=bytes value=%llu va=0x%llX)\n", n.create,
                     n.object, (unsigned long long)colmv_bytes,
                     (unsigned long long)core->gray_colmv.va);
      }
      if (core->gray_colmv.va > 0xFFFFFFFFull)
         core_block_release(core, core->node_home, &core->gray_colmv);
      core_block_release(core, core->node_home, &core->gray_luma);
      return -1;
   }

   /* 建时填一次灰，不在每帧做。8 位两个平面都写 128；10 位按 RK 紧凑 10 位
    * 的排法（低位在前的位串，样本 S 占位 10S～10S+9）把 512 的第 9 位置 1。 */
   void *transfer = NULL;
   uint8_t *map = (uint8_t *)core_map(
      core, core->gray_luma.res,
      VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED, bytes, &transfer);
   if (!map) {
      static unsigned map_log = 0;
      if (d3d10umd_log_slot(&map_log)) {
         DebugPrintf("video: %s gray error reference map failed "
                     "(object=%s field=cpu value=NULL bytes=%llu)\n", n.create,
                     n.object, (unsigned long long)bytes);
      }
      core_gray_release(core);
      return -1;
   }

   if (!ten) {
      memset(map, 128, (size_t)bytes);
   } else {
      /* 两个平面的行数：亮度 height 行、色度 height / 2 行；每行 width 个样本
       * （色度是 width / 2 对交错的 Cb、Cr，与亮度同宽）。 */
      memset(map, 0, (size_t)bytes);
      for (uint32_t plane = 0u; plane < 2u; ++plane) {
         uint8_t *base = map + (uint64_t)stride * (uint64_t)height * plane;
         for (uint32_t y = 0u;
              y < (plane == 0u ? height : height / 2u); ++y) {
            uint8_t *row = base + (uint64_t)stride * y;
            for (uint32_t x = 0u; x < core->width; ++x) {
               const uint32_t bit = x * 10u + 9u;
               row[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
            }
         }
      }
   }
   core_unmap_buffer(core, transfer);

   core->gray_bit_depth = bit_depth;
   core->gray_stride = (uint32_t)stride;
   core->gray_height = height;
   return 0;
}

/* ---- 一帧的收尾 ---- */

/* 提交之后：在 3D 上下文上 GPU 等 b 的视频栅栏到 fence（此后排进 3D 的工作，含
 * 下面的转换与旧格式拷贝，都在解码完成之后执行）；GPU 等待没排上时 CPU 等视频
 * 栅栏到 fence（等到之后再排的 3D 工作同样在解码之后）→ 目标是紧凑区时转成
 * P010 → 旧格式把原生布局拷进应用表面（native 非 NULL 时；native_copy 失败不影
 * 响参考，原生块是对的）→ 输出资源记 fence。
 *
 * 旧格式的拷贝（native 非 NULL，只有旧格式传）不走 GPU 等待，直接 CPU 等视频
 * 栅栏到 fence 再排拷贝。开发板实测（-d3d11legacy 与 -d3d9mpeg2 的 MPEG-2/MPEG-1 各段）：HwSch = 0 时上下文档的 GPU 等待回 0 而
 * 没有挡住同一 3D 队列上其后的拷贝批次，拷贝在 VDPU121 作业写完原生块之前读
 * 块，读出的输出整帧近全 0（sony-ct3 的第 1、2、3、5、8、9 幅与 zelda 第 0 幅；
 * 同一码流直接提交逐位正确，x64 探针因模拟层变慢而不复现，zelda-both 与 japad
 * 各帧因前一作业早已完成也不复现）。CPU 等到点之后才排的工作没有这条竞态，与
 * 直接提交一侧"CPU 等栅栏到点再读块"同一口径。 */
CorePost
core_after_decode(VideoCoreDecoder *core, SubmitBindings *b,
                  const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                  const VideoCoreTarget *target, uint32_t src_bits, uint64_t fence,
                  const VideoCoreNativeSrc *native, const char *tag,
                  bool pre_waited, int pre_wait_rc)
{
   const VideoCoreDecNames &n = names_of(core);
   CorePost post = CORE_POST_OK;
   const bool waited = !pre_waited && native == NULL &&
      core->ops.sync_after(core->ops.ctx, b, fence, &sink->lost) != 0;
   if (!waited) {
      const int cr = pre_waited
         ? pre_wait_rc
         : core_bindings_wait(core, b, fence, &sink->lost, "video->3D");
      if (cr != 0) {
         post = cr == -ENODEV ? CORE_POST_LOST : CORE_POST_WAIT;
         static unsigned cnt = 0;
         if (d3d10umd_log_slot(&cnt)) {
            DebugPrintf("video: %s FAIL object=%s field=video->3D value=%llu "
                        "ret=%d frame=%u slot=%u compact=%d (neither the 3D "
                        "context wait nor a CPU wait succeeded)%s\n", n.end,
                        n.object, (unsigned long long)fence, cr, in->frame,
                        in->slot, target->compact, tag);
         }
      }
   }

   if (target->compact && post == CORE_POST_OK && sink->convert &&
       sink->convert(sink->ctx, src_bits) != 0) {
      post = CORE_POST_CONVERT;
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s FAIL object=%s field=P010 convert value=failed "
                     "fence=%llu frame=%u slot=%u (the output keeps its previous "
                     "content; references stay valid)%s\n", n.end, n.object,
                     (unsigned long long)fence, in->frame, in->slot, tag);
      }
   }
   if (native && post == CORE_POST_OK && sink->native_copy &&
       sink->native_copy(sink->ctx, native) != 0) {
      post = CORE_POST_NATIVE;
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s FAIL object=%s field=native copy value=failed "
                     "fence=%llu frame=%u slot=%u (the app surface keeps its "
                     "previous content; the native buffer and references stay "
                     "valid)%s\n", n.end, n.object, (unsigned long long)fence,
                     in->frame, in->slot, tag);
      }
   }
   if (sink->record)
      sink->record(sink->ctx, fence);
   return post;
}

/* 主上下文上的一帧收尾：3D → 视频的等待（等不到或设备丢失时不提交）→ 写表提交 →
 * 提交之后的收尾。返回提交的结果（失败与设备丢失时这一帧没有提交）；提交成功时
 * *out_fence 是本帧的栅栏值，*out_post 是提交之后的收尾结果。native 是旧格式的
 * 拷贝源（其它格式为 NULL）。
 *
 * 旧格式（native 非 NULL）落点在 VDPU121：前序作业若在硬件侧报错误位（例如坏码流
 * 的 0x4dc = 0x00001001），内核先报完成栅栏、再在后台工作项里复位单元，窗口内到达
 * 的新提交被内核登记为"不执行的延迟完成"并在复位结束后才补报栅栏。旧格式在提交前与
 * CPU 等完本帧栅栏后各取一次 0xE08 的 VDPU121 计数：判出本次提交被延迟跳过（未执行）
 * 时在原位补提同一份写表，不把全 0 原生块当作已解出的帧拷出去。 */
VideoSubmitOutcome
core_finish(VideoCoreDecoder *core, SubmitBindings *b, const VideoCoreFrameIn *in,
            const VideoCoreFrameSink *sink, const RKG_VID_SUB_PRIV *table,
            uint32_t *log_mask, uint32_t log_bit, const char *tag,
            const VideoCoreTarget *target, uint32_t src_bits, uint64_t *out_fence,
            const VideoCoreNativeSrc *native, CorePost *out_post)
{
   *out_post = CORE_POST_OK;
   const VideoSubmitOutcome sync = (VideoSubmitOutcome)core->ops.sync_before(
      core->ops.ctx, b, &sink->lost);
   if (sync != VIDEO_SUBMIT_OK)
      return sync;

   if (native == NULL) {
      uint64_t next_fence = 0u;
      const VideoSubmitOutcome so = (VideoSubmitOutcome)core->ops.submit(
         core->ops.ctx, b, table, log_mask, log_bit, in->frame, in->slot, tag,
         &next_fence, &sink->lost);
      if (so != VIDEO_SUBMIT_OK)
         return so;

      *out_post = core_after_decode(core, b, in, sink, target, src_bits,
                                    next_fence, NULL, tag);
      *out_fence = next_fence;
      return VIDEO_SUBMIT_OK;
   }

   const VideoCoreDecNames &n = names_of(core);
   for (uint32_t attempt = 0u; ; ++attempt) {
      VideoCoreV121Counts before;
      memset(&before, 0, sizeof before);
      const bool have_before = core_v121_counts(core, b, &before);

      uint64_t next_fence = 0u;
      const VideoSubmitOutcome so = (VideoSubmitOutcome)core->ops.submit(
         core->ops.ctx, b, table, log_mask, log_bit, in->frame, in->slot, tag,
         &next_fence, &sink->lost);
      if (so != VIDEO_SUBMIT_OK)
         return so;

      const int cr =
         core_bindings_wait(core, b, next_fence, &sink->lost, "video->3D");
      if (cr == 0 && have_before) {
         VideoCoreV121Counts after;
         memset(&after, 0, sizeof after);
         const bool have_after = core_v121_counts(core, b, &after);
         const d3d10umd_vidlegacy::LegacyV121Verdict vd =
            d3d10umd_vidlegacy::LegacyV121JobJudge(
               have_before, before.ok, before.start, before.fail, before.timeout,
               before.fault, before.reject, have_after, after.ok, after.start,
               after.fail, after.timeout, after.fault, after.reject);
         if (vd == d3d10umd_vidlegacy::LEGACY_V121_JOB_DEFERRED) {
            if (attempt < (uint32_t)d3d10umd_vidlegacy::LEGACY_RESET_RETRY_MAX) {
               if (VideoLogOnce(log_mask, LEGACY_LOG_RESET_RETRY)) {
                  DebugPrintf("video: %s legacy resubmits after engine reset "
                              "(object=%s field=reset-defer value=%u fence=%llu "
                              "frame=%u slot=%u)%s\n", n.end, n.object,
                              attempt + 1u, (unsigned long long)next_fence,
                              in->frame, in->slot, tag);
               }
               continue;
            }
            if (VideoLogOnce(log_mask, LEGACY_LOG_RESET_EXHAUST)) {
               DebugPrintf("video: %s FAIL object=%s field=reset-defer value=%u "
                           "fence=%llu frame=%u slot=%u (the VDPU121 unit stayed "
                           "in engine reset across retries; the job was not "
                           "executed)%s\n", n.end, n.object, attempt + 1u,
                           (unsigned long long)next_fence, in->frame, in->slot,
                           tag);
            }
            *out_fence = next_fence;
            return VIDEO_SUBMIT_FAILED;
         }
         if (vd == d3d10umd_vidlegacy::LEGACY_V121_JOB_FAILED &&
             VideoLogOnce(log_mask, LEGACY_LOG_UNIT_FAIL)) {
            DebugPrintf("video: %s legacy unit reported a decode error "
                        "(object=%s field=0x4dc value=0x%08X fail=%u->%u "
                        "fence=%llu frame=%u slot=%u; the kernel resets VDPU121 "
                        "asynchronously)%s\n", n.end, n.object, after.last,
                        before.fail, after.fail, (unsigned long long)next_fence,
                        in->frame, in->slot, tag);
         }
      }

      *out_post = core_after_decode(core, b, in, sink, target, src_bits,
                                    next_fence, native, tag, true, cr);
      *out_fence = next_fence;
      return VIDEO_SUBMIT_OK;
   }
}

VideoCoreDecOutcome
outcome_of_submit(VideoSubmitOutcome so, uint64_t fence)
{
   return outcome(so == VIDEO_SUBMIT_DEVICE_LOST ? VIDEO_DEC_DEVICE_LOST
                                                 : VIDEO_DEC_FAILED,
                  "Submit", fence);
}

/* 提交成功之后这一帧的结果：收尾成立回 OK，否则按收尾的结果报失败或设备丢失
 * （stage 写是哪一步）。 */
VideoCoreDecOutcome
outcome_of_post(CorePost post, uint64_t fence)
{
   switch (post) {
   case CORE_POST_OK:
      return outcome(VIDEO_DEC_OK, "EndFrame", fence);
   case CORE_POST_LOST:
      return outcome(VIDEO_DEC_DEVICE_LOST, "video->3D", fence);
   case CORE_POST_CONVERT:
      return outcome(VIDEO_DEC_FAILED, "P010", fence);
   case CORE_POST_NATIVE:
      return outcome(VIDEO_DEC_FAILED, "native-copy", fence);
   default:
      return outcome(VIDEO_DEC_FAILED, "video->3D", fence);
   }
}

}  /* namespace rkvcore_dec */

int
VideoCoreDecRebind(VideoCoreDecoder *core, void *home, void *job)
{
   if (!core)
      return -EINVAL;
   const VideoCoreDecNames &n = names_of(core);
   int result = 0;

   if (core->built) {
      /* 与 VideoCoreDecDestroy 同一口径：作业槽环里最后一个在途作业。设备丢失的
       * 饱和值不拿来等。 */
      void *old = core->node_home;
      if (old) {
         uint64_t last = 0;
         for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i)
            if (core->ring.slot[i].busy && core->ring.slot[i].fence > last)
               last = core->ring.slot[i].fence;
         if (last != 0 && last != (uint64_t)UINT64_MAX) {
            const int wr = core_cpu_wait(core, old, last, &core->lost,
                                         "decoder-rebind");
            if (wr != 0) {
               DebugPrintf("video: %s wait fence ret=%d fence=%llu (object=%s "
                           "field=context value=%s)\n", n.end, wr,
                           (unsigned long long)last, n.object,
                           wr == -ENODEV ? "lost" : "kept");
               /* 设备丢失：视频单元不再运行，没有在途作业会访问这些块，照旧换句柄；
                * 其它失败说明没有等到作业完成，句柄不换，让调用方把这一帧或这次解绑
                * 报失败。 */
               if (wr != -ENODEV)
                  return wr;
               result = -ENODEV;
            }
         }
      }

      /* AV1：主上下文的作业槽环里不记这一帧（作业在单元 2 上，它的作业值不能拿到
       * 主上下文上去等），在途作业由 av1.pending 记着，这里另等一次；接力失败的帧
       * 同样只记在那里。 */
      if (core->fmt && codec_is_av1(core->codec) && core->node_job &&
          core->fmt->av1.pending.active) {
         const int aw = core_cpu_wait(core, core->node_job,
                                      core->fmt->av1.pending.fence, &core->lost,
                                      "decoder-rebind-av1");
         if (aw != 0) {
            DebugPrintf("video: %s AV1 wait fence ret=%d fence=%llu (object=%s "
                        "field=node 2 job value=%s)\n", n.end, aw,
                        (unsigned long long)core->fmt->av1.pending.fence,
                        n.object, aw == -ENODEV ? "lost" : "kept");
            if (aw != -ENODEV)
               return aw;
            result = -ENODEV;
         }
      }
   }

   d3d10umd_viddec::JobSlotRingInit(core->ring);
   if (core->fmt && codec_is_av1(core->codec))
      d3d10umd_vidav1::PendingInit(core->fmt->av1.pending);
   core->node_home = home;
   core->node_job = job;
   return result;
}

int
VideoCoreDecSurfaceSetLuma(struct VideoCoreDecoder *core, uint32_t index,
                           uint64_t luma)
{
   if (!core || !core->built || luma == 0u || luma > 0xFFFFFFFFull ||
       index >= (uint32_t)d3d10umd_viddec::SURFACE_COUNT)
      return -EINVAL;

   /* 参考读堆内面的格式：表里那一项不是参考的地址，不改也不报错。H.264 的 10 位
    * 会话（输出 P010）也走紧凑参考面，表里的项不能被覆写成应用 P010 的地址。 */
   if (codec_is_av1(core->codec) || codec_is_legacy(core->codec) ||
       core->codec == (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10 ||
       core->codec == (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE2 ||
       (core->codec == (uint32_t)d3d10umd_vidcaps::CODEC_H264 &&
        core->output_dxgi == (uint32_t)DXGIF_P010))
      return 0;

   if (core->codec == (uint32_t)d3d10umd_vidcaps::CODEC_H264) {
      d3d10umd_viddec::SurfaceEntry *e =
         d3d10umd_viddec::SurfaceFind(core->h264_table, index);
      if (!e)
         return -EINVAL;
      e->lumaGpu = (uint32_t)luma;
      return 0;
   }
   if (core->fmt && core->codec ==
                        (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN) {
      d3d10umd_vidhevc::SurfaceEntry *e =
         d3d10umd_vidhevc::SurfaceFind(core->fmt->hevc.table, index);
      if (!e)
         return -EINVAL;
      e->surface.LumaGpu = (uint32_t)luma;
      return 0;
   }
   if (core->fmt && core->codec ==
                        (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE0) {
      d3d10umd_vidvp9::SurfaceEntry *e =
         d3d10umd_vidvp9::SurfaceFind(core->fmt->vp9.table, index);
      if (!e)
         return -EINVAL;
      e->surface.YAddress = luma;
      return 0;
   }
   return -EINVAL;
}

int
VideoCoreDecVp9Query(struct VideoCoreDecoder *core, uint32_t index,
                     uint64_t *out_luma, uint32_t *out_width,
                     uint32_t *out_height, uint32_t *out_stride,
                     uint32_t *out_height_aligned, uint32_t *out_bit_depth)
{
   d3d10umd_vidvp9::SurfaceEntry *e;

   if (!core || !core->built || !core->fmt || !codec_is_vp9(core->codec) ||
       index >= (uint32_t)d3d10umd_viddec::SURFACE_COUNT)
      return -EINVAL;
   e = d3d10umd_vidvp9::SurfaceFind(core->fmt->vp9.table, index);
   if (!e || !e->used)
      return -EINVAL;
   if (out_luma)
      *out_luma = e->surface.YAddress;
   if (out_width)
      *out_width = e->surface.Width;
   if (out_height)
      *out_height = e->surface.Height;
   if (out_stride)
      *out_stride = e->surface.Stride;
   if (out_height_aligned)
      *out_height_aligned = e->surface.HeightAligned;
   if (out_bit_depth)
      *out_bit_depth = e->surface.BitDepth;
   return 0;
}

int
VideoCoreDecVp9Import(struct VideoCoreDecoder *core, uint32_t index,
                      uint64_t luma, uint32_t width, uint32_t height,
                      uint32_t stride, uint32_t height_aligned,
                      uint32_t bit_depth)
{
   d3d10umd_vidvp9::SurfaceEntry *e;

   if (!core || !core->built || !core->fmt || !codec_is_vp9(core->codec) ||
       index >= (uint32_t)d3d10umd_viddec::SURFACE_COUNT || luma == 0u ||
       luma > 0xFFFFFFFFull || width == 0u || height == 0u || stride == 0u ||
       height_aligned == 0u || (bit_depth != 8u && bit_depth != 10u))
      return -EINVAL;
   e = &core->fmt->vp9.table.entry[index];
   /* 与 RecordCurrentSurface 同一组字段；colmv 不跨堆带过来，记 0。 */
   e->used = true;
   e->surface.YAddress = luma;
   e->surface.ColmvAddress = 0u;
   e->surface.Stride = stride;
   e->surface.HeightAligned = height_aligned;
   e->surface.BitDepth = bit_depth;
   e->surface.Width = width;
   e->surface.Height = height;
   return 0;
}
