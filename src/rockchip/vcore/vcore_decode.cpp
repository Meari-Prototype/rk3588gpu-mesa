/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode.cpp --
 *    D3D11、D3D9 与 D3D12 三侧共用的解码器公共层的实现（接口与口径见
 *    vcore_decode.h）。
 *
 *    内容是四块：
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
 *    kmod 设备；写日志的两个调用点（DebugPrintf、d3d10umd_log_slot）在下面用文件内
 *    的局部宏指到表里的两项，格式串一字不改。
 */
// 文档：VID-D11V-CORE

/* <windows.h>：契约头与 dxva.h 的基本类型（调用方已包含时无影响）。 */
#include <windows.h>

#include "vcore_decode.h"
#include "VideoCaps.h"
#include "VideoFormat.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>

/* 寄存器库的公开头：纯 C，包进 extern "C"。 */
extern "C" {
#include "rockchip/vcodec/vcodec_layout.h"
#include "rockchip/vcodec/vcodec_h264.h"
#include "rockchip/vcodec/vcodec_vp9.h"
}

/* 三种格式的结束帧纯逻辑。它们自带 dxva.h 与库头的包含次序，放在上面的
 * extern "C" 之后。 */
#include "VideoHevcState.h"
#include "VideoVp9State.h"
#include "VideoAv1State.h"
#include "VideoLegacyState.h"
#include "VideoJpegState.h"

using d3d10umd_viddec::SubmitBindings;
using d3d10umd_viddec::JobSlotRing;
using d3d10umd_viddec::JOB_SLOT_COUNT;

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
static void *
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
static void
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
static uint64_t
core_fence_read(VideoCoreDecoder *core, void *node)
{
   const struct VideoCoreOps *ops = &core->ops;
   return ops->fence_read(ops->ctx, node);
}

/* CPU 等 node 的栅栏到 point（无限等待，设备丢失经上报口报一次）。 */
static int
core_cpu_wait(VideoCoreDecoder *core, void *node, uint64_t point,
              const VideoCoreLostSink *lost, const char *where)
{
   const struct VideoCoreOps *ops = &core->ops;
   return ops->cpu_wait(ops->ctx, node, point, lost, where);
}

/* CPU 等提交绑定里那份栅栏到 point（提交之后的收尾与 VP9 的恢复）。 */
static int
core_bindings_wait(VideoCoreDecoder *core, const SubmitBindings *b, uint64_t point,
                   const VideoCoreLostSink *lost, const char *where)
{
   const struct VideoCoreOps *ops = &core->ops;
   return ops->bindings_wait(ops->ctx, b, point, lost, where);
}

/* node 的提交绑定里与 kmod 有关的那几项填进 out。 */
static void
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
static void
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
static int
core_log_slot(VideoCoreDecoder *core, unsigned *counter)
{
   return core->ops.log_slot(core->ops.ctx, counter);
}

#define DebugPrintf(...) core_log(core, __VA_ARGS__)
#define d3d10umd_log_slot(counter) core_log_slot(core, (counter))

/* ---- 各格式的跨帧状态 ---- */

/* HEVC：表面号表、"等 IRAP 帧"与 CRA/BLA 恢复后的前导图像跳过。HEVC 没有跨帧的
 * 库状态，每帧的输入都来自 DXVA 与表面号表。 */
struct CoreHevc
{
   d3d10umd_vidhevc::SurfaceTable table;
   d3d10umd_vidhevc::RecoveryWait wait;
   d3d10umd_vidhevc::LeadingSkip  leading;  /* CRA/BLA 恢复后跳过的前导图像 */
};

/* VP9：上下文块（缺省表加四个帧上下文）、段图块（两块轮换）、每个作业槽一份的
 * 每帧块（差分表加计数区）、库的跨帧状态、表面号表与"等关键帧"。 */
struct CoreVp9
{
   VCODEC_VP9_STATE              state;
   struct VideoCoreBlock         ctx;
   struct VideoCoreBlock         segmap;
   struct VideoCoreBlock         per_frame[JOB_SLOT_COUNT];
   d3d10umd_vidvp9::SurfaceTable table;
   d3d10umd_vidvp9::RecoveryWait wait;
};

/* AV1：按解码器的宽高、输出格式定的位深与最大 tile 列数算的布局，解码器级块与
 * 每作业块，每个纹理号一块内部参考面（4×4 分块的亮度、色度与 mv 区）与一份
 * CPU 侧 CDF 副本，库的表面表，"等关键帧"与在途作业（本解码器同一时刻只有一个：
 * CDF 输出表要在作业完成后取回）。 */
struct CoreAv1
{
   VCODEC_AV1_LAYOUT              layout;
   struct VideoCoreBlock          dec;
   struct VideoCoreBlock          job;
   struct VideoCoreBlock          ref[d3d10umd_vidav1::SURFACE_COUNT];
   void                          *cdf_base[d3d10umd_vidav1::SURFACE_COUNT];
   VCODEC_AV1_SURFACE             surfaces[d3d10umd_vidav1::SURFACE_COUNT];
   d3d10umd_vidav1::RecoveryWait  wait;
   d3d10umd_vidav1::PendingJob    pending;
   DXVA_PicParams_AV1             pending_pic;   /* 在途作业的图像参数（finish 要用） */
   uint8_t                        pending_src[VCODEC_AV1_CDF_COPY_SIZE];
   bool                           pending_src_default;
   uint32_t                       frames;        /* 成功提交的帧数 */
};

/* 旧格式（VDPU121 的 MPEG-1/2、MPEG-4 Part 2 与 VP8）：库的跨帧状态（MPEG-1/2 的
 * 量化矩阵，库只在成功时更新）、按解码器宽高算的隐含布局，按 DXVA 表面号的原生
 * 缓冲（首次作当前帧时建）与库的表面表（项里的 Luma 是原生块的 32 位地址，MPEG-4
 * 另记 VopType），VP8 的分段图与 MPEG-4 的直接模式缓冲（解码器级各一块），"等关键
 * 帧"与最近一次提交的栅栏值（VP8 关键帧之前 CPU 等本解码器上一个作业用）。 */
struct CoreLegacy
{
   VCODEC_MPEG2_STATE            mpeg2;
   VCODEC_VDPU121_LAYOUT         layout;
   struct VideoCoreBlock         native[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VDPU121_SURFACE        surfaces[VCODEC_VDPU121_MAX_SURFACES];
   struct VideoCoreBlock         segmap;
   struct VideoCoreBlock         directmv;
   d3d10umd_viddec::RecoveryWait wait;
   uint64_t                      last_fence;
};

struct VideoCoreDecFormat
{
   CoreHevc   hevc;
   CoreVp9    vp9;
   CoreAv1    av1;
   CoreLegacy legacy;
};

/* 四种格式结束帧的限频位（记在解码器对象的 logged；一个解码器只有一种格式，四组
 * 位互不相见）。每个原因一位：先出现的原因不吞掉后到原因的第一行，成功的完成行
 * 另占一位。 */
enum H264LogBit {
   VIDEO_H264_LOG_END_SLOT     = 1u << 0,
   VIDEO_H264_LOG_END_BUFFERS  = 1u << 1,
   VIDEO_H264_LOG_END_TARGET   = 1u << 2,
   VIDEO_H264_LOG_END_EMPTY    = 1u << 3,  /* CurrPic 是空项 */
   VIDEO_H264_LOG_END_SIZE     = 1u << 4,
   VIDEO_H264_LOG_END_COLMV    = 1u << 5,
   VIDEO_H264_LOG_END_MAP      = 1u << 6,
   VIDEO_H264_LOG_END_ADDR     = 1u << 7,
   VIDEO_H264_LOG_END_IDR      = 1u << 8,  /* 等 IDR 帧中拒掉非 IDR 帧 */
   VIDEO_H264_LOG_END_RECOVER  = 1u << 9,  /* 等到 IDR 帧，恢复 */
   VIDEO_H264_LOG_WAIT_MARKED  = 1u << 10, /* 失败之后置"等 IDR 帧" */
   VIDEO_H264_LOG_END_SURFACE  = 1u << 11, /* 当前帧的号不在表面号表里 */
   VIDEO_H264_LOG_END_LAYOUT   = 1u << 12,
   VIDEO_H264_LOG_END_MISSING  = 1u << 13,
   VIDEO_H264_LOG_END_PACK     = 1u << 14,
   VIDEO_H264_LOG_END_BUILD    = 1u << 15,
   VIDEO_H264_LOG_END_SUBMIT   = 1u << 16,
   VIDEO_H264_LOG_END_DONE     = 1u << 17,
   VIDEO_H264_LOG_END_SLICES   = 1u << 18, /* 片头核对查出错误 */
   VIDEO_H264_LOG_END_DEPTH    = 1u << 19, /* 位深与输出纹理的格式不符 */
   VIDEO_H264_LOG_END_CHROMA   = 1u << 20, /* 4:0:0 的色度填充失败，或缺这项回调 */
};

enum HevcLogBit {
   HEVC_LOG_END_SLOT     = 1u << 0,
   HEVC_LOG_END_OUT      = 1u << 1,
   HEVC_LOG_END_COLMV    = 1u << 2,
   HEVC_LOG_END_ADDR     = 1u << 3,
   HEVC_LOG_END_MAP      = 1u << 4,
   HEVC_LOG_END_BUFFERS  = 1u << 5,
   HEVC_LOG_END_IRAP     = 1u << 6,
   HEVC_LOG_END_DEPTH    = 1u << 7,
   HEVC_LOG_END_SLICES   = 1u << 8,
   HEVC_LOG_END_SURFACE  = 1u << 9,
   HEVC_LOG_END_MISSING  = 1u << 10,
   HEVC_LOG_END_BUILD    = 1u << 11,
   HEVC_LOG_END_SUBMIT   = 1u << 12,
   HEVC_LOG_WAIT_MARKED  = 1u << 13,
   HEVC_LOG_END_RECOVER  = 1u << 14,
   HEVC_LOG_END_DONE     = 1u << 15,
   HEVC_LOG_END_MOVED    = 1u << 16,
   HEVC_LOG_END_REFS     = 1u << 17,
   HEVC_LOG_END_SIZE     = 1u << 18,
   HEVC_LOG_END_STREAM   = 1u << 19, /* 这一帧比作业槽的码流块大 */
   HEVC_LOG_END_PREPARE  = 1u << 20, /* 组库输入的调用方错误 */
   HEVC_LOG_END_LEADING  = 1u << 21, /* CRA/BLA 恢复后跳过前导图像 */
};

enum Vp9LogBit {
   VP9_LOG_END_SLOT     = 1u << 0,
   VP9_LOG_END_OUT      = 1u << 1,
   VP9_LOG_END_COLMV    = 1u << 2,
   VP9_LOG_END_BUFFERS  = 1u << 3,
   VP9_LOG_END_KEYFRAME = 1u << 4,
   VP9_LOG_END_RANGE    = 1u << 5,
   VP9_LOG_END_SURFACE  = 1u << 6,
   VP9_LOG_END_MISSING  = 1u << 7,
   VP9_LOG_END_BUILD    = 1u << 8,
   VP9_LOG_END_SUBMIT   = 1u << 9,
   VP9_LOG_END_RECOVER  = 1u << 10,
   VP9_LOG_END_DONE     = 1u << 11,
   VP9_LOG_WAIT_MARKED  = 1u << 12,
   VP9_LOG_END_ADDR     = 1u << 13,
   VP9_LOG_END_PROFILE  = 1u << 14,
   VP9_LOG_END_WAIT_CPU = 1u << 15,
   VP9_LOG_END_SIZE     = 1u << 16,
   VP9_LOG_END_MAP      = 1u << 17, /* 码流块或每帧块映射不到 */
   VP9_LOG_END_STREAM   = 1u << 18, /* 这一帧比作业槽的码流块大 */
   VP9_LOG_END_PREPARE  = 1u << 19, /* 组库输入的调用方错误 */
   VP9_LOG_END_REFDIM   = 1u << 20, /* 参考尺寸越界，按缺失参考回退 */
};

enum Av1LogBit {
   AV1_LOG_END_SLOT     = 1u << 0,
   AV1_LOG_END_OUT      = 1u << 1,
   AV1_LOG_END_BUFFERS  = 1u << 2,
   AV1_LOG_END_FRAME    = 1u << 3,
   AV1_LOG_END_KEYFRAME = 1u << 4,
   AV1_LOG_END_PENDING  = 1u << 5,
   AV1_LOG_END_LAYOUT   = 1u << 6,
   AV1_LOG_END_REF      = 1u << 7,
   AV1_LOG_END_MAP      = 1u << 8,
   AV1_LOG_END_ADDR     = 1u << 9,
   AV1_LOG_END_BUILD    = 1u << 10,
   AV1_LOG_END_STATE    = 1u << 11,
   AV1_LOG_END_SUBMIT   = 1u << 12,
   AV1_LOG_END_CHAIN    = 1u << 13,
   AV1_LOG_END_DONE     = 1u << 14,
   AV1_LOG_WAIT_MARKED  = 1u << 15,
   AV1_LOG_END_RECOVER  = 1u << 16,
   AV1_LOG_END_MISSING  = 1u << 17,
   AV1_LOG_END_SIZE     = 1u << 18,
   AV1_LOG_END_CUR_PIC  = 1u << 19, /* 当前帧的纹理号越界（END_FRAME 是位深不符） */
};

/* 旧格式结束帧的限频位（一个解码器只有一种格式，与其余四组位互不相见）。 */
enum LegacyLogBit {
   LEGACY_LOG_END_SINK     = 1u << 0,  /* 回调表缺 native_copy / block_copy */
   LEGACY_LOG_END_SLOT     = 1u << 1,
   LEGACY_LOG_END_BUFFERS  = 1u << 2,
   LEGACY_LOG_END_SURFACE  = 1u << 3,  /* 当前表面号无效 */
   LEGACY_LOG_END_SIZE     = 1u << 4,  /* 本帧比解码器的原生块大 */
   LEGACY_LOG_END_KEYFRAME = 1u << 5,  /* 等关键帧中拒掉非关键帧 */
   LEGACY_LOG_END_RECOVER  = 1u << 6,  /* 等到关键帧，恢复 */
   LEGACY_LOG_END_REF      = 1u << 7,  /* N-VOP 的前向参考没有原生块 */
   LEGACY_LOG_END_NATIVE   = 1u << 8,  /* 当前号的原生块无法创建 */
   LEGACY_LOG_END_KEYWAIT  = 1u << 9,  /* VP8 关键帧之前的 CPU 等待失败 */
   LEGACY_LOG_END_ADDR     = 1u << 10,
   LEGACY_LOG_END_MAP      = 1u << 11,
   LEGACY_LOG_END_STREAM   = 1u << 12, /* 这一帧比作业槽的码流块大 */
   LEGACY_LOG_END_BUILD    = 1u << 13,
   LEGACY_LOG_END_MISMATCH = 1u << 14, /* VP8 与 DXVA 不符的字段（只报告不拒绝） */
   LEGACY_LOG_END_BLOCKCPY = 1u << 15, /* N-VOP 的缓冲拷贝失败 */
   LEGACY_LOG_END_SUBMIT   = 1u << 16,
   LEGACY_LOG_END_DONE     = 1u << 17,
   LEGACY_LOG_END_NVOP      = 1u << 18, /* N-VOP 的完成行 */
   LEGACY_LOG_WAIT_MARKED   = 1u << 19,
   LEGACY_LOG_RESET_RETRY   = 1u << 20, /* 落在单元复位窗口内未执行，补提同一写表 */
   LEGACY_LOG_RESET_EXHAUST = 1u << 21, /* 连续重提仍落在复位窗口内未执行 */
   LEGACY_LOG_UNIT_FAIL     = 1u << 22, /* 硬件报错误位或超时，内核随即后台复位单元 */
};

/* JPEG 类格式结束帧的限频位（一个解码器只有一种格式，与其余五组位互不相见）。 */
enum JpegLogBit {
   JPEG_LOG_END_SINK    = 1u << 0,  /* 回调表缺 chroma_fill */
   JPEG_LOG_END_SLOT    = 1u << 1,
   JPEG_LOG_END_BUFFERS = 1u << 2,
   JPEG_LOG_END_TARGET  = 1u << 3,
   JPEG_LOG_END_OUTPUT  = 1u << 4,  /* 输出描述不成立（JpegOutputDesc） */
   JPEG_LOG_END_STREAM  = 1u << 5,  /* 本帧的码流比作业槽的码流块大 */
   JPEG_LOG_END_TABLE   = 1u << 6,  /* 辅助块放不下 1,280 字节的表缓冲 */
   JPEG_LOG_END_MAP     = 1u << 7,
   JPEG_LOG_END_BUILD   = 1u << 8,  /* 库拒绝 */
   JPEG_LOG_END_CHROMA  = 1u << 9,  /* 4:0:0 图的色度填充失败 */
   JPEG_LOG_END_SUBMIT  = 1u << 10,
   JPEG_LOG_END_DONE    = 1u << 11,
   JPEG_LOG_END_EOI     = 1u << 12, /* 码流缺 EOI，库补了 FF D9 */
};

/* rkjpegd 作业槽的辅助块字节数：库每帧写满的 1,280 字节表缓冲在偏移 0（块按
 * 64 字节对齐映射，表缓冲因此也是 64 字节对齐）。 */
enum { JPEG_AUX_SIZE = 4096u };

/* ---- 小工具 ---- */

static const VideoCoreDecNames s_default_names = {
   "CreateVideoDecoder", "DestroyVideoDecoder", "EndFrame", "video decoder"
};

static const VideoCoreDecNames &
names_of(const VideoCoreDecoder *core)
{
   return core && core->names ? *core->names : s_default_names;
}

static bool
codec_is_vp9(uint32_t codec)
{
   return codec == (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE0 ||
          codec == (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE2;
}

static bool
codec_is_av1(uint32_t codec)
{
   return codec == (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN;
}

static bool
codec_is_hevc(uint32_t codec)
{
   return d3d10umd_vidcaps::CodecIsHevc((d3d10umd_vidcaps::Codec)codec);
}

/* VDPU121 的六种旧格式（MPEG-1/2、MPEG-4 Part 2 与 VP8）。 */
static bool
codec_is_legacy(uint32_t codec)
{
   return d3d10umd_vidcaps::CodecIsVdpu121((d3d10umd_vidcaps::Codec)codec);
}

/* rkjpegd 的六个 JPEG 类格式（MJPEG 与 JPEG 的 4:2:0、4:2:2、4:4:4）。 */
static bool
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
static const char *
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
static const char *
legacy_reason_name(uint32_t codec, uint32_t code)
{
   switch ((d3d10umd_vidcaps::Codec)codec) {
   case d3d10umd_vidcaps::CODEC_MPEG4_SP:
   case d3d10umd_vidcaps::CODEC_MPEG4_ASP: return vcodec_mpeg4_reason_name(code);
   case d3d10umd_vidcaps::CODEC_VP8:       return vcodec_vp8_reason_name(code);
   default:                                return vcodec_mpeg2_reason_name(code);
   }
}

static uint32_t
cap32(uint64_t v)
{
   return v > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)v;
}

/* 每帧 colmv 块字节数的本文件换算（与寄存器库的 vcodec_layout_colmv_size 同一
 * 算式，见 vcodec_layout.h 的注释）。本文件按每帧实际编码宽高分档分配 colmv，
 * 不再按 maxCodedExtent 的上界；Frame 非 0 是帧编码（压缩布局，SegHeight 是
 * 宏块行 16 或 VP9 的超块 64），为 0 是场或 MBAFF（块布局乘 2，只有 H.264 用）。 */
static uint64_t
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

static void
core_lost(const VideoCoreFrameSink *sink, uint64_t fence_value, uint32_t nt,
          const char *reason)
{
   if (sink && sink->lost.report)
      sink->lost.report(sink->lost.ctx, fence_value, nt, reason);
}

static VideoCoreDecOutcome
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
static int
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
static int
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
static int core_gray_build(VideoCoreDecoder *core, uint32_t bit_depth);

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
 * （VideoFormat.h 的 vfmtComputeLayout，带 BIND_DECODER）：对齐高度按 64 行；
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

/* 表面号 index 的 colmv 块：每号一块，首次用作当前帧时按本帧实际编码尺寸算出的
 * 字节数（need_bytes）建并映射，随解码器释放；已经建过但比这一帧需要的小时按新
 * 尺寸重建。回块在视频单元一侧的 32 位地址，0 = 没有（原因已写）。
 * 之前按解码器描述的 maxCodedExtent 一次按上界建（H.264 的 16384 × 16384 是
 * 256 MiB/号），1080p 的码流也按 8K 的 colmv 占内存；现按实际帧尺寸分档，内存随
 * 像素数线性缩放。上界仍由 CheckCodedSize 核对过的解码器级 core->colmv_size 兜底。
 * 参考帧的 colmv 地址取自表面号表（它们当当前帧时已建），不在这里补建。 */
static uint32_t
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
static int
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

/* 提交之后的收尾结果：OK；WAIT 是视频 → 3D 的两种等待都没成立（3D 一侧可能在
 * 解码完成之前读输出）；CONVERT 是紧凑区转 P010 失败（应用表面保持旧内容）；
 * NATIVE 是旧格式的原生布局拷进应用表面失败（应用表面保持旧内容，原生块与参考
 * 是对的）；LOST 是设备丢失（已上报）。后面几种失败都不影响参考：解码已提交，
 * 紧凑区/原生块与表面号表是对的，调用方仍然写回表面号表、不置等恢复点，只把
 * 这一帧报失败。 */
enum CorePost {
   CORE_POST_OK,
   CORE_POST_WAIT,
   CORE_POST_CONVERT,
   CORE_POST_NATIVE,
   CORE_POST_LOST,
};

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
static CorePost
core_after_decode(VideoCoreDecoder *core, SubmitBindings *b,
                  const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                  const VideoCoreTarget *target, uint32_t src_bits, uint64_t fence,
                  const VideoCoreNativeSrc *native, const char *tag,
                  bool pre_waited = false, int pre_wait_rc = 0)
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
static VideoSubmitOutcome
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

static VideoCoreDecOutcome
outcome_of_submit(VideoSubmitOutcome so, uint64_t fence)
{
   return outcome(so == VIDEO_SUBMIT_DEVICE_LOST ? VIDEO_DEC_DEVICE_LOST
                                                 : VIDEO_DEC_FAILED,
                  "Submit", fence);
}

/* 提交成功之后这一帧的结果：收尾成立回 OK，否则按收尾的结果报失败或设备丢失
 * （stage 写是哪一步）。 */
static VideoCoreDecOutcome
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

/* ---- H.264 ---- */

/* 失败之后置"等 IDR 帧"，一行原因（每解码器只写第一次）。 */
static void
h264_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_viddec::RecoveryWaitMarkFailed(core->h264_wait);
   if (VideoLogOnce(&core->logged, VIDEO_H264_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s h264 waits for an IDR frame (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 作业槽 → 缓冲集合 → 输出目标 → 当前帧非空 → 编码尺寸 → colmv → 码流块与私有表
 * 的映射 → 32 位地址 → 等 IDR 帧 → 组库输入（BuildH264FrameInput：表面号表、
 * 布局项与码流改排）→ vcodec_h264_build → 收尾 → 表面号表写回。失败时表面号表
 * 保持提交前的样子，并置"等 IDR 帧"（缓冲集合不成立与已在等待中的除外）。 */
static VideoCoreDecOutcome
core_end_frame_h264_body(VideoCoreDecoder *core, SubmitBindings &b,
                         const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                         const char **mark)
{
   using namespace d3d10umd_viddec;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);

   if (slot >= b.slot_count || !b.slot[slot].bitstream_res ||
       !b.slot[slot].priv_res) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s field=jobSlot "
                     "value=%u slotCount=%u bitstream=%p priv=%p frame=%u\n",
                     n.end, n.object, slot, (unsigned)b.slot_count,
                     slot < b.slot_count ? (void *)b.slot[slot].bitstream_res : NULL,
                     slot < b.slot_count ? (void *)b.slot[slot].priv_res : NULL,
                     frame);
      }
      return rejected;
   }

   const FrameBufferCheck fset =
      CheckFrameBuffersFor(in->buffers, H264BufferSetRule(in->slice_cap));
   const BufferSetCheck &set = fset.check;
   if (set.status != BUFFERSET_OK) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_BUFFERS)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u counts=%u/%u/%u/%u frame=%u slot=%u (one bitstream, "
                     "one picture parameters and one slice control per frame; "
                     "quant matrix optional)\n", n.end, n.object,
                     BufferSetFieldText(set.status), fset.value,
                     in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3], frame, slot);
      }
      return rejected;
   }
   /* 缓冲集合之后的任何失败都让这一帧既不提交也不写回表面号表，后续帧会引用
    * 没有解出的表面：置"等 IDR 帧"（已在等待中的除外）。 */
   *mark = "rejected";

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 0, log, VIDEO_H264_LOG_END_TARGET, "", &target) != 0)
      return rejected;

   const DXVA_PicParams_H264 &pic = *(const DXVA_PicParams_H264 *)in->pic;
   DXVA_Slice_H264_Short *slices = (DXVA_Slice_H264_Short *)in->slices;

   if (PicEntryEmpty(pic.CurrPic.bPicEntry)) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_EMPTY)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=CurrPic.bPicEntry value=0x%02X (empty) frame=%u\n",
                     n.end, n.object, (unsigned)pic.CurrPic.bPicEntry, frame);
      }
      return rejected;
   }

   /*
    * 位深与输出纹理的格式必须相符：8 位码流的单元直接写应用的 NV12 表面，10 位码流写
    * P010 的紧凑区（结束帧之后由 3D 上下文转成 P010）。10 位码流配 NV12 时装不下一行
    * 紧凑 10 位，8 位码流配 P010 时单元按紧凑 10 位的行距写 8 位像素，两者都不提交。
    * 与 HEVC（VideoHevcState.h 的 FRAME_PREPARE_BIT_DEPTH）和 AV1（VideoAv1State.h 的
    * FRAME_BIT_DEPTH）同一口径：输出格式由应用按码流挑，挑错在结束帧报出来，不静默
    * 出坏画面。
    */
   const bool ten_bit = pic.bit_depth_luma_minus8 == 2u;
   if (ten_bit != (target.compact != 0)) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_DEPTH)) {
         DebugPrintf("video: %s REJECT object=%s field=bit_depth_luma_minus8 "
                     "value=%u outputFormat=%u compact=%d frame=%u slot=%u "
                     "(8-bit streams need an NV12 output, 10-bit streams need "
                     "P010)\n", n.end, n.object,
                     (unsigned)pic.bit_depth_luma_minus8, target.dxgi,
                     target.compact, frame, slot);
      }
      /* 输出格式与码流不符不是帧内容的问题：不置"等 IDR 帧"。 */
      *mark = NULL;
      return rejected;
   }

   /*
    * 单色（chroma_format_idc 为 0）：硬件只写亮度，输出 NV12 的色度平面由调用方在 3D
    * 上下文填成 (0x80, 0x80)（与 rkjpegd 的 4:0:0 图同一入口）。填充排在 3D → 视频的
    * 等待之前，因而先于本帧的解码作业执行；缺这项回调时这一帧不交，但不置等待。
    */
   const bool mono = pic.chroma_format_idc == 0u;
   if (mono && !sink->chroma_fill) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_CHROMA)) {
         DebugPrintf("video: %s REJECT object=%s field=chroma_fill value=NULL "
                     "frame=%u slot=%u (a 4:0:0 image's chroma plane is filled "
                     "through the 3D context)\n", n.end, n.object, frame, slot);
      }
      *mark = NULL;
      return rejected;
   }

   /* 编码尺寸不超过解码器级块的界（行缓冲与 colmv 按建解码器时的宽高建，colmv
    * 取帧编码与场编码两种布局中较大的一份）。场编码与 MBAFF 的 colmv 不压缩，
    * 另比字节数，作为最后的检查。 */
   const FrameSize mbs = PictureSizeInMbs(pic);
   const uint64_t field_colmv =
      core_colmv_size(mbs.widthMbs * 16u, mbs.heightMbs * 16u, 16u, 0u);
   const uint64_t frame_colmv =
      core_colmv_size(mbs.widthMbs * 16u, mbs.heightMbs * 16u, 16u, 1u);
   const CodedSizeCheck cs =
      CheckCodedSize(pic, b.width, b.height, field_colmv, b.colmv_size);
   if (!cs.ok) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u limit=%u decoder=%ux%u frame_mbs_only_flag=%u "
                     "frame=%u slot=%u (the row buffer and colmv blocks are "
                     "sized from the decoder description; "
                     "create a larger decoder)\n", n.end, n.object, cs.field,
                     cs.value, cs.limit, b.width, b.height,
                     (unsigned)pic.frame_mbs_only_flag, frame, slot);
      }
      return rejected;
   }

   /* 当前表面号的 colmv 块：每号一块，首次用作当前帧时建。库把它的地址写进
    * 当前帧的 colmv 基址寄存器。 */
   const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
   /* 本帧实际编码尺寸对应的 colmv 字节数（帧/场编码取大），不再按
    * maxCodedExtent 的上界一次分配。 */
   const uint64_t colmv_need =
      d3d10umd_viddec::H264ColmvBlockBytes(frame_colmv, field_colmv);
   const uint32_t colmv_gpu = core_colmv_gpu(core, cur, colmv_need);
   if (colmv_gpu == 0u) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_COLMV)) {
         DebugPrintf("video: %s FAIL object=%s "
                     "field=surfaceIndex value=%u colmv=0 frame=%u slot=%u\n",
                     n.end, n.object, cur, frame, slot);
      }
      return rejected;
   }

   /* 码流块与私有表的 CPU 写入口：码流是提交缓冲阶段写好的，下面按片表就地
    * 改排，映射因此可读可写，范围取到 16 字节对齐处（库把码流长度向上对齐到
    * 16 交给单元，对齐出来的几个字节也要清零），不超过码流块。私有表的
    * SPS/PPS、RPS 与缩放表由库写。 */
   void *stream_transfer = NULL;
   void *priv_transfer = NULL;
   uint64_t stream_map_bytes = ((uint64_t)in->stream_bytes + 15u) & ~15ull;
   if (stream_map_bytes > b.slot[slot].bitstream_size)
      stream_map_bytes = b.slot[slot].bitstream_size;
   if (stream_map_bytes < in->stream_bytes)
      stream_map_bytes = in->stream_bytes;
   uint8_t *stream = (uint8_t *)core_map(
      core, b.slot[slot].bitstream_res,
      VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
      (uint32_t)stream_map_bytes, &stream_transfer);
   uint8_t *priv = (uint8_t *)core_map(core, b.slot[slot].priv_res,
                                       VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                       (uint32_t)b.slot[slot].priv_size,
                                       &priv_transfer);
   if (!stream || !priv) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (priv)
         core_unmap_buffer(core, priv_transfer);
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u bitstream=%u priv=%llu frame=%u slot=%u\n",
                     n.end, n.object, stream ? "priv.cpu" : "bitstream.cpu",
                     stream ? (unsigned)b.slot[slot].priv_size : in->stream_bytes,
                     in->stream_bytes, (unsigned long long)b.slot[slot].priv_size,
                     frame, slot);
      }
      return rejected;
   }

   /* 视频单元只取 32 位地址：码流块、私有表与行缓冲的地址超过 4 GiB 时不能
    * 静默截断（截断后的地址指向别的内存）。 */
   const uint64_t stream_va = b.slot[slot].bitstream_va;
   const uint64_t priv_va = b.slot[slot].priv_va;
   const uint64_t rcb_va = b.rowbuf_va;
   if (stream_va > 0xFFFFFFFFull || priv_va > 0xFFFFFFFFull ||
       rcb_va > 0xFFFFFFFFull) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address "
                     "value=above 4 GiB stream=0x%llX priv=0x%llX rcb=0x%llX "
                     "frame=%u slot=%u (the video unit takes 32-bit addresses)\n",
                     n.end, n.object, (unsigned long long)stream_va,
                     (unsigned long long)priv_va, (unsigned long long)rcb_va,
                     frame, slot);
      }
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      return rejected;
   }

   /* 等 IDR 帧：失败之后只收 IDR（nal_unit_type 取第一片的 NAL 头，改排之前）。 */
   const uint32_t nal_type =
      H264FirstSliceNalType(stream, in->stream_bytes, slices[0]);
   const RecoveryAdmit admit =
      RecoveryWaitAdmit(core->h264_wait, nal_type == (uint32_t)H264_NAL_UNIT_IDR);
   if (admit == RECOVERY_ADMIT_REJECT) {
      core->h264_rejected++;
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_IDR)) {
         DebugPrintf("video: %s REJECT object=%s field=nal_unit_type value=%u "
                     "rejected=%u frame=%u slot=%u (h264: waiting for an IDR frame "
                     "after a failed frame)\n", n.end, n.object, nal_type,
                     core->h264_rejected, frame, slot);
      }
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      *mark = NULL;
      return rejected;
   }
   if (admit == RECOVERY_ADMIT_RECOVER) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_RECOVER)) {
         DebugPrintf("video: %s h264 recovery (object=%s field=nal_unit_type "
                     "value=%u rejected=%u frame=%u)\n", n.end, n.object, nal_type,
                     core->h264_rejected, frame);
      }
      core->h264_rejected = 0u;
   }

   /* 前几片改排之前的位置与字节数，留给成功之后的片表行。 */
   enum { SLICE_LOG_MAX = 8 };
   uint32_t slice_log_loc[SLICE_LOG_MAX];
   uint32_t slice_log_bytes[SLICE_LOG_MAX];
   const uint32_t slice_log_count =
      set.sliceCount < (uint32_t)SLICE_LOG_MAX ? set.sliceCount
                                               : (uint32_t)SLICE_LOG_MAX;
   for (uint32_t i = 0; i < slice_log_count; ++i) {
      slice_log_loc[i] = slices[i].BSNALunitDataLocation;
      slice_log_bytes[i] = slices[i].SliceBytesInBuffer;
   }

   /* 片头核对用应用交来的片表，在改排之前做：改排把片的终点截到码流末尾，之后看不出
    * 片表多报的字节。查出的错误不拦提交（解码单元仍然隐藏），只写一行并随结果交回。 */
   VCODEC_H264_SLICE_CHECK sc;
   if (vcodec_h264_check_slices(&pic, slices, set.sliceCount, stream,
                                in->stream_bytes, &sc) != 0u &&
       VideoLogOnce(log, VIDEO_H264_LOG_END_SLICES)) {
      DebugPrintf("video: %s h264 slice header errors 0x%02x (object=%s field=%s "
                  "value=%u slice=%u of %u bad=%u missing-mbs=%u stream=%u "
                  "frame=%u slot=%u; the frame is submitted, its decode status "
                  "reports the errors)\n", n.end, sc.Errors, n.object, sc.Field,
                  sc.Value, sc.Index, set.sliceCount, sc.BadSlices, sc.MissingMbs,
                  in->stream_bytes, frame, slot);
   }

   /* 组库输入：表面号表（在副本上记入当前帧，提交成功才写回）、布局项（行距与
    * 对齐高度取输出目标，预留区两项为 0）与按片表改排的码流。 */
   const H264FrameBuild fb = BuildH264FrameInput(
      pic, slices, set.sliceCount, stream, in->stream_bytes, stream_map_bytes,
      target.luma, colmv_gpu, core->h264_table, target.stride,
      target.alignedHeight);
   if (fb.verdict != H264_BUILD_OK) {
      if (fb.verdict == H264_BUILD_SURFACE) {
         if (VideoLogOnce(log, VIDEO_H264_LOG_END_SURFACE)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=CurrPic.Index7Bits value=%u (surface not in table; "
                        "begin frame did not record it or it was cleared) "
                        "frame=%u\n", n.end, n.object, fb.badIndex, frame);
         }
      } else if (fb.verdict == H264_BUILD_LAYOUT) {
         if (VideoLogOnce(log, VIDEO_H264_LOG_END_LAYOUT)) {
            DebugPrintf("video: %s REJECT object=%s field=%s "
                        "value=%u alignedHeight=%u frame=%u\n", n.end, n.object,
                        LibBuildLayoutFieldText(
                           (LibBuildLayoutStatus)fb.layoutField),
                        target.stride, target.alignedHeight, frame);
         }
      } else if (VideoLogOnce(log, VIDEO_H264_LOG_END_EMPTY)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=CurrPic.bPicEntry value=0x%02X (empty) frame=%u\n",
                     n.end, n.object, (unsigned)pic.CurrPic.bPicEntry, frame);
      }
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      return rejected;
   }
   if (fb.pack.status != SLICE_PACK_OK &&
       VideoLogOnce(log, VIDEO_H264_LOG_END_PACK)) {
      DebugPrintf("video: %s slice data left as submitted (object=%s "
                  "field=%s value=%u slice=%u of %u stream=%u frame=%u "
                  "slot=%u)\n", n.end, n.object, SlicePackFieldText(fb.pack.status),
                  fb.pack.value, fb.pack.index, set.sliceCount, in->stream_bytes,
                  frame, slot);
   }

   VCODEC_H264_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pic = &pic;
   lin.Qm = (const DXVA_Qmatrix_H264 *)in->qm;
   lin.Slices = slices;
   lin.SliceCount = set.sliceCount;
   lin.StreamGpu = (uint32_t)stream_va;
   lin.StreamCpu = (const uint8_t *)stream;
   lin.StreamLength = fb.pack.bytes;
   /* 码流的可读字节数取本帧映射的范围（不超过码流块）：库核对 16 字节对齐后的
    * 长度不超过它、填充段为 0（PackSliceData 已清），单元不会读出码流块。 */
   lin.StreamCapacity = (uint32_t)stream_map_bytes;
   lin.Surfaces = (const VCODEC_H264_SURFACE *)&fb.entries[0];
   lin.OutputStride = fb.layout.output_stride;
   lin.OutputHeight = fb.layout.output_height;
   lin.PrivGpu = (uint32_t)priv_va;
   lin.PrivCpu = priv;
   lin.RcbGpu = (uint32_t)rcb_va;
   lin.ResvStart = fb.layout.resv_start;
   lin.ResvSize = fb.layout.resv_size;
   lin.TimeoutThreshold = 0u;
   /* 没有可用参考时的错误参考：解码器自有的灰色表面（建失败时为空，库退回
    * 当前帧）。 */
   VCODEC_H264_SURFACE gray_in;
   memset(&gray_in, 0, sizeof gray_in);
   /* 灰面的位深随本帧（8 位与 10 位两种）：与 HEVC 一样按需重建，重建失败时这一帧
    * 不带灰面（错误参考退回当前帧）。 */
   const uint32_t frame_depth = 8u + (uint32_t)pic.bit_depth_luma_minus8;
   if (core->gray_bit_depth != 0u && core->gray_bit_depth != frame_depth)
      (void)core_gray_build(core, frame_depth);
   if (core->gray_bit_depth != 0u) {
      gray_in.LumaGpu = (uint32_t)core->gray_luma.va;
      gray_in.ColmvGpu = (uint32_t)core->gray_colmv.va;
      gray_in.ColmvValid = 1u;
      lin.GrayErrorSurface = &gray_in;
   }

   RKG_VID_SUB_PRIV write_table;
   VCODEC_H264_BUILD_OUT hout;
   VCODEC_H264_ERROR err;
   memset(&write_table, 0, sizeof write_table);
   memset(&hout, 0, sizeof hout);
   memset(&err, 0, sizeof err);
   const uint32_t build_ret = vcodec_h264_build(&lin, &write_table, &hout, &err);
   core_unmap_buffer(core, stream_transfer);
   core_unmap_buffer(core, priv_transfer);

   if (build_ret != VCODEC_H264_OK) {
      /* 拒绝写原因码的短名、字段与取值；写表核对层拒绝（WTAB）时另写出错条目的
       * 寄存器偏移与核对层的原因码（其它原因码这两项是 0）。 */
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_BUILD)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u code=%u (%s) reg=0x%03X subcode=%u frame=%u slot=%u "
                     "entries=%u stream=%u capacity=%u\n", n.end, n.object,
                     err.Field ? err.Field : vcodec_h264_reason_name(build_ret),
                     err.Value, build_ret, vcodec_h264_reason_name(build_ret),
                     err.Reg, err.SubCode, frame, slot,
                     (unsigned)write_table.Count, lin.StreamLength,
                     lin.StreamCapacity);
      }
      *mark = "build";
      return rejected;
   }

   /* 参考缺失（表面号不在表面号表里的参考）一行：错误参考选了哪一类由库出参报
    * 出——nearest 是最接近的可选参考，gray 是解码器自有的灰色表面，current 是
    * 当前帧（没有可选参考又没有灰色表面时）。库拒绝时不写这一行。 */
   if (fb.missingRefCount != 0u && VideoLogOnce(log, VIDEO_H264_LOG_END_MISSING)) {
      const char *kind = hout.ErrorGray ? "gray"
                        : (hout.ErrorIsCurrent ? "current" : "nearest");
      DebugPrintf("video: %s h264 missing references replaced by the error "
                  "reference (object=%s field=RefFrameList count=%u "
                  "first=%u frame=%u; error_ref=%s)\n", n.end, n.object,
                  fb.missingRefCount, fb.missingRef0, frame, kind);
   }

   /* 单色：色度平面填成 0x80，排在 3D → 视频的等待之前（填充在 3D 上下文上提交，
    * 等待让本帧的视频作业等它）；失败时不提交，应用表面保持旧内容。 */
   if (mono && sink->chroma_fill(sink->ctx) != 0) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_CHROMA)) {
         DebugPrintf("video: %s FAIL object=%s field=chromaFill value=failed "
                     "frame=%u slot=%u (the 4:0:0 image's chroma plane is not "
                     "filled; the frame is not submitted)\n",
                     n.end, n.object, frame, slot);
      }
      return outcome(VIDEO_DEC_FAILED, "chroma-fill", 0u);
   }

   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, VIDEO_H264_LOG_END_SUBMIT, "", &target,
      (uint32_t)(8u + pic.bit_depth_luma_minus8), &next_fence, NULL, &post);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      return outcome_of_submit(so, next_fence);
   }

   /* 提交成功：表面号表写回（当前帧记已提交）。提交之后的收尾失败不影响参考，
    * 不置等待。 */
   *mark = NULL;
   core->h264_table = fb.surfaces;
   SurfaceMarkCommitted(core->h264_table, cur);

   if (VideoLogOnce(log, VIDEO_H264_LOG_END_DONE)) {
      DebugPrintf("video: %s decoder slot=%u frame=%u fence=%llu "
                  "entries=%u slices=%u stream=%u packed=%u\n", n.end, slot, frame,
                  (unsigned long long)next_fence, (unsigned)write_table.Count,
                  lin.SliceCount, in->stream_bytes, fb.pack.bytes);
      /* 片表行：应用交来的位置与字节数，箭头后是改排之后的值。两条路交来的
       * 排法不同时从这一行看得出来。 */
      for (uint32_t i = 0; i < slice_log_count; ++i) {
         DebugPrintf("video: %s slice[%u] at %u+%u -> %u+%u "
                     "chopping=%u\n", n.end, i, slice_log_loc[i],
                     slice_log_bytes[i], slices[i].BSNALunitDataLocation,
                     slices[i].SliceBytesInBuffer,
                     (unsigned)slices[i].wBadSliceChopping);
      }
   }
   VideoCoreDecOutcome done = outcome_of_post(post, next_fence);
   done.slice_errors = sc.Errors;
   done.slice_severe =
      (sc.Errors & ~(uint32_t)VCODEC_H264_SLICE_ERR_MINOR) != 0u ? 1u : 0u;
   done.missing_mbs = sc.MissingMbs;
   return done;
}

/* 结束帧的 H.264 路径：主体失败时按它给的原因置"等 IDR 帧"。 */
static VideoCoreDecOutcome
core_end_frame_h264(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_h264_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      h264_mark_failed(core, mark);
   return o;
}

/* ---- HEVC ---- */

/* 提交失败或设备丢失之后置"等 IRAP 帧"，一行原因（每解码器只写第一次）。 */
static void
hevc_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_vidhevc::RecoveryWaitMarkFailed(core->fmt->hevc.wait);
   if (VideoLogOnce(&core->logged, HEVC_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s hevc waits for an IRAP frame (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 作业槽 → 输出目标（P010 是紧凑区）→ 当前帧有效 → 编码尺寸 → colmv → 32 位
 * 地址 → 映射 → 组库输入（PrepareHevcFrame：缓冲集合、等 IRAP 帧、片的复制计划、
 * 表面号表）→ vcodec_hevc_build → 收尾。提交失败或设备丢失后等 IRAP 帧。 */
static VideoCoreDecOutcome
core_end_frame_hevc_body(VideoCoreDecoder *core, SubmitBindings &b,
                         const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                         const char **mark)
{
   using namespace d3d10umd_vidhevc;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreHevc &h = core->fmt->hevc;

   if (!in->pic || !in->slices || slot >= b.slot_count ||
       !b.slot[slot].bitstream_res || !b.slot[slot].priv_res) {
      if (VideoLogOnce(log, HEVC_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=jobSlot value=%u slotCount=%u frame=%u (hevc)\n",
                     n.end, n.object, slot, (unsigned)b.slot_count, frame);
      }
      return rejected;
   }
   /* 作业槽之后的任何失败都让这一帧既不提交也不写回表面号表，后续帧会引用没有
    * 解出的表面：置"等 IRAP 帧"（缓冲集合不成立与已在等待中的除外）。 */
   *mark = "rejected";

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 0, log, HEVC_LOG_END_OUT, " (hevc)", &target) != 0)
      return rejected;

   DXVA_PicParams_HEVC pic;
   memcpy(&pic, in->pic, sizeof(pic));
   if (PicEntryInvalid(pic.CurrPic)) {
      if (VideoLogOnce(log, HEVC_LOG_END_SURFACE)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=CurrPic.bPicEntry value=0x%02X (invalid) frame=%u "
                     "slot=%u (hevc)\n", n.end, n.object,
                     (unsigned)pic.CurrPic.bPicEntry, frame, slot);
      }
      return rejected;
   }
   /* 编码尺寸不超过解码器级块的界（行缓冲与 colmv 按建解码器时的宽高建）。 */
   const d3d10umd_viddec::CodedSizeCheck cs = CheckCodedSize(pic, b.width, b.height);
   if (!cs.ok) {
      if (VideoLogOnce(log, HEVC_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u limit=%u decoder=%ux%u frame=%u slot=%u (hevc: the "
                     "row buffer and colmv blocks are sized from the decoder "
                     "description; create a larger decoder)\n", n.end, n.object,
                     cs.field, cs.value, cs.limit, b.width, b.height, frame, slot);
      }
      return rejected;
   }

   const uint32_t cur = PicEntryIndex(pic.CurrPic);
   /* 本帧实际编码尺寸的 colmv 字节数（与建解码器时同一份 ComputeBlockSizes），
    * 不再按 maxCodedExtent 的上界一次分配。 */
   const d3d10umd_vidhevc::CodedSize fsz =
      d3d10umd_vidhevc::PictureCodedSize(pic);
   const d3d10umd_vidhevc::BlockSizesResult fbs =
      d3d10umd_vidhevc::ComputeBlockSizes(
         fsz.width, fsz.height, d3d10umd_vidhevc::PictureBitDepth(pic),
         d3d10umd_vidcaps::BitstreamBufferSize(fsz.width, fsz.height));
   const uint64_t colmv_need =
      fbs.status == d3d10umd_vidhevc::BLOCKS_OK ? fbs.sizes.colmvSize
                                                : b.colmv_size;
   const uint32_t colmv = core_colmv_gpu(core, cur, colmv_need);
   if (colmv == 0u) {
      if (VideoLogOnce(log, HEVC_LOG_END_COLMV)) {
         DebugPrintf("video: %s FAIL object=%s "
                     "field=surfaceIndex value=%u colmv=0 frame=%u slot=%u "
                     "(hevc)\n", n.end, n.object, cur, frame, slot);
      }
      return rejected;
   }

   /* 视频单元只取 32 位地址：码流块、私有表与行缓冲的地址超过 4 GiB 时写原因
    * 拒绝，不截断。 */
   const uint64_t stream_va = b.slot[slot].bitstream_va;
   const uint64_t priv_va = b.slot[slot].priv_va;
   const uint64_t rcb_va = b.rowbuf_va;
   if (stream_va > 0xFFFFFFFFull || priv_va > 0xFFFFFFFFull ||
       rcb_va > 0xFFFFFFFFull) {
      if (VideoLogOnce(log, HEVC_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address "
                     "value=above 4 GiB stream=0x%llX priv=0x%llX rcb=0x%llX "
                     "frame=%u slot=%u (hevc: the video unit takes 32-bit "
                     "addresses)\n", n.end, n.object, (unsigned long long)stream_va,
                     (unsigned long long)priv_va, (unsigned long long)rcb_va,
                     frame, slot);
      }
      return rejected;
   }

   /* 码流块（可读写：片段在这里前移，库把补齐处清零）与私有表（库写 SPS/PPS、
    * 参考集与缩放三段）的 CPU 指针。 */
   const uint32_t streamCap = cap32(b.slot[slot].bitstream_size);
   const uint32_t privCap = cap32(b.slot[slot].priv_size);
   void *stream_transfer = NULL;
   void *priv_transfer = NULL;
   uint8_t *stream = (uint8_t *)core_map(
      core, b.slot[slot].bitstream_res,
      VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED, streamCap,
      &stream_transfer);
   uint8_t *priv = (uint8_t *)core_map(core, b.slot[slot].priv_res,
                                       VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                       privCap, &priv_transfer);
   if (!stream || !priv) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (priv)
         core_unmap_buffer(core, priv_transfer);
      if (VideoLogOnce(log, HEVC_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u frame=%u slot=%u (hevc)\n", n.end, n.object,
                     stream ? "priv.cpu" : "bitstream.cpu",
                     stream ? privCap : streamCap, frame, slot);
      }
      return rejected;
   }

   BuildResources res;
   memset(&res, 0, sizeof res);
   res.streamCpu = stream;
   res.streamGpu = (uint32_t)stream_va;
   res.streamCapacity = streamCap;
   res.privCpu = priv;
   res.privGpu = (uint32_t)priv_va;
   res.rcbGpu = (uint32_t)rcb_va;
   OutputTarget t;
   t.lumaGpu = target.luma;
   t.colmvGpu = colmv;
   t.stride = target.stride;
   t.heightAligned = target.alignedHeight;
   t.bitDepth = 0u;

   const DXVA_Qmatrix_HEVC *qm = (const DXVA_Qmatrix_HEVC *)in->qm;
   FramePrepare *prep = (FramePrepare *)malloc(sizeof(FramePrepare));
   if (!prep) {
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      DebugPrintf("video: %s FAIL object=%s field=prepare "
                  "value=%u B (out of memory) frame=%u (hevc)\n", n.end, n.object,
                  (unsigned)sizeof(FramePrepare), frame);
      return outcome(VIDEO_DEC_OUT_OF_MEMORY, "EndFrame", 0u);
   }
   const FramePrepareStatus ps = PrepareHevcFrame(
      h.wait, h.table, pic, qm, (const DXVA_Slice_HEVC_Short *)in->slices,
      in->buffers, in->slice_cap, in->stream_bytes, res, t, target.compact != 0,
      prep);
   if (ps != FRAME_PREPARE_OK) {
      *mark = (ps == FRAME_PREPARE_BUFFERS || ps == FRAME_PREPARE_NOT_IRAP)
                 ? NULL : "prepare";
      uint32_t bit = HEVC_LOG_END_BUFFERS;
      const char *why = "";
      switch (ps) {
      case FRAME_PREPARE_BUFFERS:
         why = prep->rangeExt ? "range extension is not supported"
                              : "one picture parameters, one bitstream and "
                                "1..N slice controls per frame; quant matrix "
                                "optional";
         break;
      case FRAME_PREPARE_STREAM:
         bit = HEVC_LOG_END_STREAM;
         why = "frame larger than the job slot bitstream block";
         break;
      case FRAME_PREPARE_NOT_IRAP:
         bit = HEVC_LOG_END_IRAP;
         why = "waiting for an IRAP frame after a failed submit";
         break;
      case FRAME_PREPARE_BIT_DEPTH:
         bit = HEVC_LOG_END_DEPTH;
         why = "10-bit stream needs a P010 output";
         break;
      case FRAME_PREPARE_SLICES:
         bit = HEVC_LOG_END_SLICES;
         why = "slice segments must be complete, in order and not overlap";
         break;
      case FRAME_PREPARE_SURFACE:
         bit = HEVC_LOG_END_SURFACE;
         why = "current surface not in the surface table";
         break;
      default:
         bit = HEVC_LOG_END_PREPARE;
         why = "caller error";
         break;
      }
      if (VideoLogOnce(log, bit)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u counts=%u/%u/%u/%u stream=%u frame=%u slot=%u "
                     "(hevc: %s)\n", n.end, n.object,
                     prep->field ? prep->field : "?", prep->value,
                     in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3], in->stream_bytes,
                     frame, slot, why);
      }
      free(prep);
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      return rejected;
   }
   if (prep->recovered && VideoLogOnce(log, HEVC_LOG_END_RECOVER)) {
      DebugPrintf("video: %s hevc recovery (object=%s "
                  "field=IrapPicFlag value=1 IdrPicFlag=%u poc=%d surface=%u "
                  "frame=%u)\n", n.end, n.object, (unsigned)pic.IdrPicFlag,
                  (int)pic.CurrPicOrderCntVal, prep->surfaceIndex, frame);
   }
   /* 恢复帧是 CRA/BLA 时跳过它的前导图像（POC 小于恢复帧的非 IRAP 图像引用恢复点
    * 之前没有解出的图像）。跳过是恢复的一部分，不再置等待。 */
   if (LeadingSkipAdmit(h.leading, pic, prep->recovered) == LEADING_SKIP) {
      if (VideoLogOnce(log, HEVC_LOG_END_LEADING)) {
         DebugPrintf("video: %s REJECT object=%s field=CurrPicOrderCntVal "
                     "value=%d recoveryPoc=%d skipped=%u frame=%u slot=%u (hevc: "
                     "leading picture of the CRA/BLA recovery frame)\n", n.end,
                     n.object, (int)pic.CurrPicOrderCntVal, (int)h.leading.poc,
                     h.leading.skipped, frame, slot);
      }
      *mark = NULL;
      free(prep);
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      return rejected;
   }
   if (prep->moved && VideoLogOnce(log, HEVC_LOG_END_MOVED)) {
      DebugPrintf("video: %s hevc slice segments moved together "
                  "(object=%s field=BSNALunitDataLocation "
                  "value=%u slices=%u stream=%u packed=%u frame=%u)\n", n.end,
                  n.object,
                  ((const DXVA_Slice_HEVC_Short *)in->slices)[0].BSNALunitDataLocation,
                  prep->sliceCount, in->stream_bytes, prep->streamBytes, frame);
   }
   if (prep->lib.missingCount != 0u && VideoLogOnce(log, HEVC_LOG_END_MISSING)) {
      DebugPrintf("video: %s hevc references not in the surface table "
                  "(object=%s field=RefPicList count=%u first=%u "
                  "frame=%u; the library uses the error reference)\n", n.end,
                  n.object, prep->lib.missingCount, prep->lib.missing[0], frame);
   }

   /* 没有可用参考时的错误参考：解码器自有的灰色表面。位深与本帧不符时
    * （Main10 收 8 位码流）按本帧的位深重建一次；建失败或没建成时为空，
    * 库退回"错误参考是当前帧"。 */
   VCODEC_HEVC_SURFACE gray_in;
   memset(&gray_in, 0, sizeof gray_in);
   if (core->gray_bit_depth != 0u) {
      if (core->gray_bit_depth != prep->bitDepth)
         (void)core_gray_build(core, prep->bitDepth);
      if (core->gray_bit_depth != 0u) {
         gray_in.LumaGpu = (uint32_t)core->gray_luma.va;
         gray_in.ColmvGpu = (uint32_t)core->gray_colmv.va;
         gray_in.Stride = core->gray_stride;
         gray_in.HeightAligned = core->gray_height;
         gray_in.BitDepth = core->gray_bit_depth;
         gray_in.ColmvValid = 1u;
         prep->in.GrayErrorSurface = &gray_in;
      }
   }

   RKG_VID_SUB_PRIV write_table;
   VCODEC_HEVC_BUILD_OUT out;
   VCODEC_HEVC_ERROR err;
   memset(&write_table, 0, sizeof(write_table));
   memset(&out, 0, sizeof(out));
   memset(&err, 0, sizeof(err));
   const uint32_t build_ret = vcodec_hevc_build(&prep->in, &write_table, &out, &err);
   core_unmap_buffer(core, stream_transfer);
   core_unmap_buffer(core, priv_transfer);
   if (build_ret != VCODEC_HEVC_OK) {
      if (VideoLogOnce(log, HEVC_LOG_END_BUILD)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u code=%u (%s) reg=0x%03X subcode=%u frame=%u slot=%u "
                     "slices=%u stream=%u (hevc)\n", n.end, n.object,
                     err.Field ? err.Field : vcodec_hevc_reason_name(build_ret),
                     err.Value, build_ret, vcodec_hevc_reason_name(build_ret),
                     err.Reg, err.SubCode, frame, slot, prep->sliceCount,
                     prep->streamBytes);
      }
      *mark = "build";
      free(prep);
      return rejected;
   }
   if (out.MissingRefs != 0u && VideoLogOnce(log, HEVC_LOG_END_REFS)) {
      const char *kind = out.ErrorGray ? "gray"
                        : (out.ErrorIsCurrent ? "current" : "nearest");
      DebugPrintf("video: %s hevc missing references replaced by the "
                  "error reference (object=%s field=MissingRefs "
                  "value=0x%X frame=%u; error_ref=%s)\n", n.end, n.object,
                  out.MissingRefs, frame, kind);
   }

   /* 收尾：3D → 视频的等待、提交、视频 → 3D 的等待、P010 转换（位深与交给库的
    * 相同）、记栅栏值。提交失败或设备丢失后等 IRAP 帧。 */
   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, HEVC_LOG_END_SUBMIT, " (hevc)",
      &target, prep->bitDepth, &next_fence, NULL, &post);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      free(prep);
      return outcome_of_submit(so, next_fence);
   }

   /* 提交成功：表面号表写回，当前号记已提交。提交之后的收尾失败不影响参考，
    * 不置等待。 */
   *mark = NULL;
   h.table = prep->tableAfter;
   (void)SurfaceMarkCommitted(h.table, prep->surfaceIndex);

   if (VideoLogOnce(log, HEVC_LOG_END_DONE)) {
      DebugPrintf("video: %s hevc decoder slot=%u frame=%u fence=%llu "
                  "entries=%u slices=%u stream=%u packed=%u pps=%u st=0x%X "
                  "lt=%u missing=0x%X surface=%u bits=%u compact=%d\n", n.end, slot,
                  frame, (unsigned long long)next_fence,
                  (unsigned)write_table.Count, prep->sliceCount, in->stream_bytes,
                  prep->streamBytes, out.PpsId, out.StWritten, out.LtWritten,
                  out.MissingRefs, prep->surfaceIndex, prep->bitDepth,
                  target.compact);
   }
   free(prep);
   return outcome_of_post(post, next_fence);
}

/* 结束帧的 HEVC 路径：主体失败时按它给的原因置"等 IRAP 帧"。 */
static VideoCoreDecOutcome
core_end_frame_hevc(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_hevc_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      hevc_mark_failed(core, mark);
   return o;
}

/* ---- VP9 ---- */

/* 提交失败或设备丢失之后置"等关键帧"，一行原因（每解码器只写第一次）。此后
 * 非关键帧拒绝，关键帧到来时重写缺省表、把跨帧状态清成初值。 */
static void
vp9_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_vidvp9::RecoveryWaitMarkFailed(core->fmt->vp9.wait);
   if (VideoLogOnce(&core->logged, VP9_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s vp9 waits for a keyframe (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 作业槽 → 输出目标 → 位深 → 当前帧有效 → 编码尺寸 → colmv → 32 位地址 → 映射 →
 * 组库输入（PrepareFrame：缓冲集合、等关键帧、取帧、表面表、缺项）→ 恢复动作
 * （重写上下文块缺省表、跨帧状态清初值）→ 这一帧搬到码流块起点 →
 * vcodec_vp9_build → 收尾。提交失败或设备丢失后等关键帧。 */
static VideoCoreDecOutcome
core_end_frame_vp9_body(VideoCoreDecoder *core, SubmitBindings &b,
                        const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                        const char **mark)
{
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const uint32_t streamBytes = in->stream_bytes;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreVp9 &v = core->fmt->vp9;

   if (!in->pic || !in->slices || slot >= b.slot_count ||
       !b.slot[slot].bitstream_res) {
      if (VideoLogOnce(log, VP9_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=jobSlot value=%u slotCount=%u bitstream=%p "
                     "frame=%u (vp9)\n", n.end, n.object, slot,
                     (unsigned)b.slot_count,
                     slot < b.slot_count ? (void *)b.slot[slot].bitstream_res
                                         : NULL, frame);
      }
      return rejected;
   }
   /* 作业槽之后的任何失败都让这一帧既不提交也不写回表面号表：置"等关键帧"
    * （缓冲集合不成立与已在等待中的除外）。 */
   *mark = "rejected";

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 0, log, VP9_LOG_END_OUT, " (vp9)", &target) != 0)
      return rejected;

   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   memcpy(&pic, in->pic, sizeof(pic));
   memcpy(&slice, in->slices, sizeof(slice));

   /* 位深按码流取：profile 0 为 8，profile 2 为 10。10 位要 P010 解码纹理（解码
    * 单元写它的紧凑区，提交之后转成 P010）；NV12 输出放不下 10 位，写原因拒绝。 */
   const uint32_t bit_depth = d3d10umd_vidvp9::FrameBitDepth(pic);
   if (!d3d10umd_vidvp9::OutputTargetAcceptsDepth(bit_depth, target.compact != 0)) {
      if (VideoLogOnce(log, VP9_LOG_END_PROFILE)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=BitDepthMinus8Luma value=%u profile=%u frame=%u "
                     "slot=%u (vp9: a %u-bit stream needs a P010 output)\n",
                     n.end, n.object, (unsigned)pic.BitDepthMinus8Luma,
                     (unsigned)pic.profile, frame, slot, bit_depth);
      }
      return rejected;
   }

   const uint32_t cur = d3d10umd_vidvp9::PicEntryIndex(pic.CurrPic);
   if (d3d10umd_vidvp9::PicEntryInvalid(pic.CurrPic)) {
      if (VideoLogOnce(log, VP9_LOG_END_SURFACE)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=CurrPic.bPicEntry value=0x%02X (empty) frame=%u "
                     "slot=%u (vp9)\n", n.end, n.object,
                     (unsigned)pic.CurrPic.bPicEntry, frame, slot);
      }
      return rejected;
   }

   /* 编码尺寸不超过解码器级块的界（行缓冲、colmv 与段图按建解码器时的宽高建）。 */
   const d3d10umd_viddec::CodedSizeCheck cs =
      d3d10umd_vidvp9::CheckCodedSize(pic, b.width, b.height);
   if (!cs.ok) {
      if (VideoLogOnce(log, VP9_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u limit=%u decoder=%ux%u frame=%u slot=%u (vp9: the "
                     "row buffer, colmv and segment map blocks are sized from "
                     "the decoder description; create a larger decoder)\n",
                     n.end, n.object, cs.field, cs.value, cs.limit, b.width,
                     b.height, frame, slot);
      }
      return rejected;
   }

   const uint32_t colmv_need = (uint32_t)core_colmv_size(
      pic.width, pic.height, 64u, 1u);
   const uint32_t colmv = core_colmv_gpu(core, cur, colmv_need);
   if (colmv == 0u) {
      if (VideoLogOnce(log, VP9_LOG_END_COLMV)) {
         DebugPrintf("video: %s FAIL object=%s "
                     "field=surfaceIndex value=%u colmv=0 frame=%u slot=%u "
                     "(vp9)\n", n.end, n.object, cur, frame, slot);
      }
      return rejected;
   }

   /* 视频单元只取 32 位地址：码流块、每帧块、上下文块、段图块与行缓冲块的地址
    * 超过 4 GiB 时不能静默截断。 */
   const uint64_t stream_va = b.slot[slot].bitstream_va;
   const uint64_t per_frame_va = v.per_frame[slot].va;
   const uint64_t ctx_va = v.ctx.va;
   const uint64_t segmap_va = v.segmap.va;
   const uint64_t rcb_va = b.rowbuf_va;
   if (stream_va > 0xFFFFFFFFull || per_frame_va > 0xFFFFFFFFull ||
       ctx_va > 0xFFFFFFFFull || segmap_va > 0xFFFFFFFFull ||
       rcb_va > 0xFFFFFFFFull) {
      if (VideoLogOnce(log, VP9_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address "
                     "value=above 4 GiB stream=0x%llX perFrame=0x%llX ctx=0x%llX "
                     "segmap=0x%llX rcb=0x%llX frame=%u slot=%u "
                     "(vp9: the video unit takes 32-bit addresses)\n", n.end,
                     n.object, (unsigned long long)stream_va,
                     (unsigned long long)per_frame_va,
                     (unsigned long long)ctx_va, (unsigned long long)segmap_va,
                     (unsigned long long)rcb_va, frame, slot);
      }
      return rejected;
   }

   /* 码流块与每帧块的 CPU 写入口。码流块 [0, streamBytes) 是提交缓冲阶段搬进
    * 来的这一帧；每帧块的差分表与计数区由库写。 */
   const uint32_t streamCap = cap32(b.slot[slot].bitstream_size);
   const uint32_t perFrameCap = cap32(v.per_frame[slot].size);
   void *stream_transfer = NULL;
   void *per_frame_transfer = NULL;
   uint8_t *stream = (uint8_t *)core_map(
      core, b.slot[slot].bitstream_res,
      VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED, streamCap,
      &stream_transfer);
   uint8_t *per_frame = (uint8_t *)core_map(
      core, v.per_frame[slot].res, VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
      perFrameCap, &per_frame_transfer);
   if (!stream || !per_frame) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (per_frame)
         core_unmap_buffer(core, per_frame_transfer);
      if (VideoLogOnce(log, VP9_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u bitstreamBytes=%u perFrameBytes=%u frame=%u "
                     "slot=%u (vp9)\n", n.end, n.object,
                     stream ? "perFrame.cpu" : "bitstream.cpu",
                     stream ? perFrameCap : streamCap, streamBytes, perFrameCap,
                     frame, slot);
      }
      return rejected;
   }

   const d3d10umd_vidvp9::FrameBufferTotals &totals = in->buffers;

   d3d10umd_vidvp9::BuildResources res;
   memset(&res, 0, sizeof(res));
   res.streamCpu = stream;
   res.streamGpu = (uint32_t)stream_va;
   res.streamCapacity = streamCap;
   res.perFrameCpu = per_frame;
   res.perFrameGpu = (uint32_t)per_frame_va;
   res.ctxGpu = (uint32_t)ctx_va;
   res.segMapGpu = (uint32_t)segmap_va;
   res.rcbGpu = (uint32_t)rcb_va;
   res.outputStride = target.stride;
   res.outputHeight = target.alignedHeight;

   d3d10umd_vidvp9::FramePrepare prep;
   const d3d10umd_vidvp9::FramePrepareStatus ps = d3d10umd_vidvp9::PrepareFrame(
      v.wait, v.table, pic, slice, totals, streamBytes, res, target.luma, colmv,
      res.outputStride, res.outputHeight, bit_depth, &prep);
   if (ps != d3d10umd_vidvp9::FRAME_PREPARE_OK) {
      *mark = (ps == d3d10umd_vidvp9::FRAME_PREPARE_BUFFERS ||
               ps == d3d10umd_vidvp9::FRAME_PREPARE_NOT_KEYFRAME)
                 ? NULL : "prepare";
      switch (ps) {
      case d3d10umd_vidvp9::FRAME_PREPARE_BUFFERS:
         if (VideoLogOnce(log, VP9_LOG_END_BUFFERS)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u counts=%u/%u/%u/%u frame=%u "
                        "slot=%u (vp9: one picture parameters, one slice "
                        "control and one bitstream per frame; no quant "
                        "matrix)\n", n.end, n.object, prep.field, prep.value,
                        totals.count[0], totals.count[1], totals.count[2],
                        totals.count[3], frame, slot);
         }
         break;
      case d3d10umd_vidvp9::FRAME_PREPARE_NOT_KEYFRAME:
         if (VideoLogOnce(log, VP9_LOG_END_KEYFRAME)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u (waiting for a keyframe after an "
                        "failed submit; keyframe or reset the decoder) frame=%u "
                        "slot=%u (vp9)\n", n.end, n.object, prep.field, prep.value,
                        frame, slot);
         }
         break;
      case d3d10umd_vidvp9::FRAME_PREPARE_RANGE:
         if (VideoLogOnce(log, VP9_LOG_END_RANGE)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u stream=%u frame=%u slot=%u (vp9)\n",
                        n.end, n.object, prep.field, prep.value, streamBytes, frame,
                        slot);
         }
         break;
      case d3d10umd_vidvp9::FRAME_PREPARE_STREAM:
         if (VideoLogOnce(log, VP9_LOG_END_STREAM)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u capacity=%u frame=%u slot=%u "
                        "(vp9)\n", n.end, n.object, prep.field, prep.value,
                        streamCap, frame, slot);
         }
         break;
      case d3d10umd_vidvp9::FRAME_PREPARE_SURFACE:
         if (VideoLogOnce(log, VP9_LOG_END_SURFACE)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u frame=%u slot=%u (vp9)\n", n.end,
                        n.object, prep.field, prep.value, frame, slot);
         }
         break;
      default:
         if (VideoLogOnce(log, VP9_LOG_END_PREPARE)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u frame=%u slot=%u (vp9 caller "
                        "error)\n", n.end, n.object,
                        d3d10umd_vidvp9::FramePrepareFieldText(ps), prep.value,
                        frame, slot);
         }
         break;
      }
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, per_frame_transfer);
      return rejected;
   }

   /* 等关键帧恢复：关键帧到来时先重写上下文块的缺省表、把跨帧状态清成初值，
    * 再出这一帧的写表。上下文块是已提交的帧仍在读的缓冲，重写之前 CPU 先等本
    * 解码器作业槽环里最后提交的栅栏（与销毁路径同一口径）。 */
   if (prep.rewriteDefaults) {
      uint64_t last = 0u;
      for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i) {
         if (b.ring->slot[i].busy && b.ring->slot[i].fence > last)
            last = b.ring->slot[i].fence;
      }
      if (last != 0u && last != (uint64_t)UINT64_MAX) {
         const int wr = core_bindings_wait(core, &b, last, &sink->lost,
                                           "vp9-recovery");
         if (wr != 0) {
            if (VideoLogOnce(log, VP9_LOG_END_WAIT_CPU)) {
               DebugPrintf("video: %s FAIL object=%s "
                           "field=recovery.waitFence value=%llu ret=%d "
                           "frame=%u slot=%u (vp9: a submitted frame may still "
                           "read the context block)\n", n.end, n.object,
                           (unsigned long long)last, wr, frame, slot);
            }
            vp9_mark_failed(core, wr == -ENODEV ? "device-lost" : "wait-fence");
            core_unmap_buffer(core, stream_transfer);
            core_unmap_buffer(core, per_frame_transfer);
            if (wr == -ENODEV)
               return outcome(VIDEO_DEC_DEVICE_LOST, "Recovery", last);
            return outcome(VIDEO_DEC_FAILED, "Recovery", last);
         }
      }
      if (core_vp9_ctx_init(core, n.end) != 0) {
         vp9_mark_failed(core, "ctx-init");
         core_unmap_buffer(core, stream_transfer);
         core_unmap_buffer(core, per_frame_transfer);
         return rejected;
      }
   }
   if (prep.resetState) {
      const uint32_t sr = vcodec_vp9_state_init(&v.state);
      if (sr != VCODEC_VP9_STATE_OK) {
         vp9_mark_failed(core, "state-init");
         core_unmap_buffer(core, stream_transfer);
         core_unmap_buffer(core, per_frame_transfer);
         return rejected;
      }
   }
   if (prep.recovered && VideoLogOnce(log, VP9_LOG_END_RECOVER)) {
      DebugPrintf("video: %s vp9 recovery (object=%s "
                  "field=keyframe value=%u rewriteDefaults=%d resetState=%d "
                  "frame=%u)\n", n.end, n.object, prep.surfaceIndex,
                  prep.rewriteDefaults ? 1 : 0, prep.resetState ? 1 : 0, frame);
   }

   /* 片的位置不是 0 时把这一帧搬到码流块起点：寄存器库只收位置为 0 的片。 */
   if (prep.frameOffset != 0u)
      memmove(stream, stream + prep.frameOffset, prep.frameBytes);

   /* 表里没有、但被本帧点名的号：无效参考按库的规则取当前帧的地址，不拒绝。帧内
    * 帧（关键帧与 intra_only）不读参考，库的缺失位图也是 0（完成行的 missing），
    * 这一行只写帧间帧。 */
   const bool vp9_intra = d3d10umd_vidvp9::FrameIsKeyframe(pic) || pic.intra_only;
   if (!vp9_intra &&
       (prep.lib.missingCount != 0u || prep.lib.missingRefCount != 0u) &&
       VideoLogOnce(log, VP9_LOG_END_MISSING)) {
      DebugPrintf("video: %s vp9 references not in the surface table "
                  "(object=%s field=surfaceTable count=%u refs=%u "
                  "first=%u frame=%u)\n", n.end, n.object, prep.lib.missingCount,
                  prep.lib.missingRefCount,
                  prep.lib.missingCount != 0u ? prep.lib.missing[0]
                                              : prep.lib.missingRef[0], frame);
   }

   RKG_VID_SUB_PRIV write_table;
   VCODEC_VP9_BUILD_OUT out;
   VCODEC_VP9_ERROR err;
   memset(&write_table, 0, sizeof(write_table));
   memset(&out, 0, sizeof(out));
   memset(&err, 0, sizeof(err));
   const uint32_t build_ret =
      vcodec_vp9_build(&prep.in, &v.state, &write_table, &out, &err);
   core_unmap_buffer(core, stream_transfer);
   core_unmap_buffer(core, per_frame_transfer);

   if (build_ret != VCODEC_VP9_OK) {
      if (VideoLogOnce(log, VP9_LOG_END_BUILD)) {
         /* expected 在码流与 DXVA 不一致的拒绝里是 DXVA 一侧的取值（value 是码流
          * 一侧的），其它原因码为 0；subcode 是透传层自己的原因码。 */
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u expected=%u code=%u (%s) reg=0x%03X subcode=%u "
                     "frame=%u slot=%u entries=%u (vp9)\n", n.end, n.object,
                     err.Field ? err.Field : vcodec_vp9_reason_name(build_ret),
                     err.Value, err.Expected, build_ret,
                     vcodec_vp9_reason_name(build_ret), err.Reg, err.SubCode,
                     frame, slot, (unsigned)write_table.Count);
      }
      /* 这一帧没解出来：要求重新等关键帧，否则下一帧帧间帧会引用没有解出的
       * 表面（恢复帧时还会在初值状态下照收），输出错而不报。 */
      *mark = "build";
      return rejected;
   }

   /* 参考尺寸越界：库照收本帧，越界参考按缺失参考的规则取当前帧的地址，在
    * RefDimMask 里逐位报出（位 0～2 = LAST、GOLDEN、ALTREF）。完成行只写首帧，
    * 首帧是关键帧、掩码恒 0；掩码非 0 时另写一次这一行。 */
   if (out.RefDimMask != 0u && VideoLogOnce(log, VP9_LOG_END_REFDIM)) {
      DebugPrintf("video: %s vp9 references outside the scaling limits "
                  "(object=%s field=RefDimMask value=0x%X bits=LAST:0,GOLDEN:1,"
                  "ALTREF:2 fallback=missing-reference frame=%u)\n", n.end,
                  n.object, out.RefDimMask, frame);
   }

   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, VP9_LOG_END_SUBMIT, " (vp9)", &target,
      bit_depth, &next_fence, NULL, &post);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      return outcome_of_submit(so, next_fence);
   }

   /* 提交成功：表面号表写回。提交之后的收尾失败不影响参考，不置等待。 */
   *mark = NULL;
   v.table = prep.tableAfter;

   if (VideoLogOnce(log, VP9_LOG_END_DONE)) {
      DebugPrintf("video: %s vp9 decoder slot=%u frame=%u fence=%llu "
                  "entries=%u stream=%u bytes=%u ctx=%u valid=%u rotate=%u "
                  "missing=0x%X ref_dim_invalid=0x%X surface=%u bits=%u "
                  "compact=%d\n", n.end, slot,
                  frame, (unsigned long long)next_fence,
                  (unsigned)write_table.Count, streamBytes, prep.frameBytes,
                  out.Ctx, out.CtxValid, out.SegRotate, out.MissingMask,
                  out.RefDimMask, prep.surfaceIndex, bit_depth, target.compact);
   }
   return outcome_of_post(post, next_fence);
}

/* 结束帧的 VP9 路径：主体失败时按它给的原因置"等关键帧"。 */
static VideoCoreDecOutcome
core_end_frame_vp9(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_vp9_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      vp9_mark_failed(core, mark);
   return o;
}

/* ---- AV1 ---- */

/* 一帧失败之后置"等关键帧"：失败的帧既不提交也不写回表面表，跨帧的参考与 CDF
 * 副本不可信，后续帧要等到下一个关键帧。 */
static void
av1_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_vidav1::RecoveryWaitMarkFailed(core->fmt->av1.wait);
   if (VideoLogOnce(&core->logged, AV1_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s av1 waits for a keyframe (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 取回在途作业的 CDF：作业没完成时 CPU 等作业上下文的栅栏，再把 CDF 输出表经
 * vcodec_av1_cdf_finish 写进它那一纹理号的副本。回 0 = 取回或没有在途作业；
 * -ENODEV = 设备丢失（已经 lost 上报）；其它 = 失败（原因已写）。失败时在途作业
 * 作废，副本没有取回。 */
static int
av1_drain(VideoCoreDecoder *core, uint32_t frame, const VideoCoreLostSink *lost)
{
   const VideoCoreDecNames &n = names_of(core);
   CoreAv1 &a = core->fmt->av1;
   const uint64_t now = core_fence_read(core, core->node_job);
   const d3d10umd_vidav1::PendingStep step = d3d10umd_vidav1::PendingNext(a.pending, now);
   if (step == d3d10umd_vidav1::PENDING_NONE)
      return 0;
   if (step == d3d10umd_vidav1::PENDING_DEVICE_LOST) {
      if (lost && lost->report)
         lost->report(lost->ctx, now, 0u, "av1-pending");
      d3d10umd_vidav1::PendingInit(a.pending);
      return -ENODEV;
   }
   if (step == d3d10umd_vidav1::PENDING_WAIT) {
      const int wr = core_cpu_wait(core, core->node_job, a.pending.fence, lost,
                                   "av1-pending");
      if (wr != 0) {
         if (VideoLogOnce(&core->logged, AV1_LOG_END_PENDING)) {
            DebugPrintf("video: %s FAIL object=%s field=pending.wait "
                        "value=%llu ret=%d texture=%u frame=%u (av1: the previous "
                        "job's CDF cannot be read back)\n", n.end, n.object,
                        (unsigned long long)a.pending.fence, wr,
                        a.pending.texture, frame);
         }
         d3d10umd_vidav1::PendingInit(a.pending);
         return wr == -ENODEV ? -ENODEV : -EIO;
      }
   }

   const uint32_t tex = a.pending.texture;
   void *transfer = NULL;
   const uint8_t *job = (const uint8_t *)core_map(
      core, a.job.res, VCORE_MAP_READ | VCORE_MAP_UNSYNCHRONIZED,
      (uint32_t)a.layout.Job.Size, &transfer);
   if (!job || tex >= (uint32_t)d3d10umd_vidav1::SURFACE_COUNT ||
       !a.surfaces[tex].Cdf) {
      if (job)
         core_unmap_buffer(core, transfer);
      if (VideoLogOnce(&core->logged, AV1_LOG_END_PENDING)) {
         DebugPrintf("video: %s FAIL object=%s field=pending.cdf "
                     "value=%s texture=%u frame=%u (av1)\n", n.end, n.object,
                     job ? "no-copy" : "map-failed", tex, frame);
      }
      d3d10umd_vidav1::PendingInit(a.pending);
      return -EIO;
   }
   vcodec_av1_cdf_finish(&a.pending_pic, a.pending_src_default ? NULL : a.pending_src,
                         job + a.layout.Job.CdfOut.Offset, a.surfaces[tex].Cdf);
   core_unmap_buffer(core, transfer);
   d3d10umd_vidav1::PendingInit(a.pending);
   return 0;
}

/* 当前纹理号的内部参考面与 CDF 副本：首次用作当前帧时建（按解码器的布局），之后
 * 一直用这一块。三个地址写进表面表的这一项（库要求提交前写好当前帧的三个地址）。
 * 回 0 成功。 */
static int
av1_surface_for(VideoCoreDecoder *core, uint32_t tex, uint32_t frame)
{
   const VideoCoreDecNames &n = names_of(core);
   CoreAv1 &a = core->fmt->av1;
   if (!a.ref[tex].res) {
      if (core_alloc_block(core, a.layout.Ref.Size, &a.ref[tex],
                           "av1 reference surface") != 0) {
         if (VideoLogOnce(&core->logged, AV1_LOG_END_REF)) {
            DebugPrintf("video: %s FAIL object=%s "
                        "field=referenceSurface value=%u bytes=%llu frame=%u "
                        "(av1)\n", n.end, n.object, tex,
                        (unsigned long long)a.layout.Ref.Size, frame);
         }
         return -1;
      }
   }
   if (!a.cdf_base[tex]) {
      a.cdf_base[tex] = malloc((size_t)VCODEC_AV1_CDF_COPY_SIZE + 63u);
      if (!a.cdf_base[tex]) {
         if (VideoLogOnce(&core->logged, AV1_LOG_END_REF)) {
            DebugPrintf("video: %s FAIL object=%s field=cdfCopy "
                        "value=%u bytes=%u frame=%u (av1: out of memory)\n", n.end,
                        n.object, tex, (unsigned)VCODEC_AV1_CDF_COPY_SIZE, frame);
         }
         return -1;
      }
      uint8_t *cdf =
         (uint8_t *)(((uintptr_t)a.cdf_base[tex] + 63u) & ~(uintptr_t)63u);
      memset(cdf, 0, VCODEC_AV1_CDF_COPY_SIZE);
      a.surfaces[tex].Cdf = cdf;
   }
   VCODEC_AV1_SURFACE &s = a.surfaces[tex];
   s.LumaAddr = a.ref[tex].va;
   s.ChromaAddr = a.ref[tex].va + a.layout.Ref.ChromaOffset;
   s.MvAddr = a.ref[tex].va + a.layout.Ref.MvOffset;
   return 0;
}

/* 作业槽 → 输出目标（后处理器直接写纹理自己的两个平面，没有紧凑区与转换）→
 * 缓冲集合 → 每帧的取舍（位深与输出格式、纹理号）→ 取回上一帧的 CDF → 等关键帧
 * → 输出布局 → 内部参考面与 CDF 副本 → 32 位地址 → CDF 的源 → 映射 → 组库输入
 * （PrepareAv1Build）→ vcodec_av1_build_ex 与跨帧推导 → 提交到作业上下文 → 表面表
 * 写回、记在途作业 → 作业上下文 → 主上下文的栅栏接力 → 视频 → 3D 的等待、记栅栏值。
 * 接力失败时 CPU 等作业上下文上的这一帧，输出资源记 0（已经完成）。 */
static VideoCoreDecOutcome
core_end_frame_av1_body(VideoCoreDecoder *core, SubmitBindings &b,
                        const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                        const char **mark)
{
   using namespace d3d10umd_vidav1;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreAv1 &a = core->fmt->av1;

   if (!core->node_job || !in->pic || !in->slices || slot >= b.slot_count ||
       !b.slot[slot].bitstream_res || !b.ring) {
      if (VideoLogOnce(log, AV1_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s field=jobSlot "
                     "value=%u slotCount=%u av1Context=%p frame=%u (av1)\n", n.end,
                     n.object, slot, (unsigned)b.slot_count,
                     core->node_job, frame);
      }
      return rejected;
   }
   /* 作业槽之后的任何失败都让这一帧既不提交也不写回表面表，跨帧的参考与 CDF
    * 副本不可信：置"等关键帧"（缓冲集合不成立与已在等待中的除外）。 */
   *mark = "rejected";

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 1, log, AV1_LOG_END_OUT, " (av1)", &target) != 0)
      return rejected;

   const d3d10umd_viddec::FrameBufferCheck set = CheckAv1FrameBuffers(in->buffers);
   if (set.check.status != d3d10umd_viddec::BUFFERSET_OK) {
      if (VideoLogOnce(log, AV1_LOG_END_BUFFERS)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u "
                     "counts=%u/%u/%u/%u frame=%u slot=%u (av1: one picture "
                     "parameters, one tile control of 1..128 DXVA_Tile_AV1 and one "
                     "bitstream per frame; no quant matrix)\n", n.end, n.object,
                     d3d10umd_viddec::BufferSetFieldText(set.check.status),
                     set.value, in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3], frame, slot);
      }
      *mark = NULL;
      return rejected;
   }
   const uint32_t tile_count = set.check.sliceCount;
   DXVA_PicParams_AV1 pic;
   DXVA_Tile_AV1 tiles[TILE_MAX];
   memcpy(&pic, in->pic, sizeof pic);
   memcpy(tiles, in->slices, sizeof(DXVA_Tile_AV1) * tile_count);

   const FrameCheck fc = CheckFrame(pic, target.dxgi);
   if (fc.status != FRAME_OK) {
      if (VideoLogOnce(log, fc.status == FRAME_BIT_DEPTH ? AV1_LOG_END_FRAME
                                                         : AV1_LOG_END_CUR_PIC)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u "
                     "outputFormat=%u frame=%u slot=%u (av1: %s)\n", n.end,
                     n.object, fc.field, fc.value, target.dxgi, frame, slot,
                     fc.status == FRAME_BIT_DEPTH
                        ? "8-bit streams go to NV12 and 10-bit streams to P010"
                        : "texture index outside 0..127");
      }
      return rejected;
   }
   const uint32_t cur = pic.CurrPicTextureIndex;

   /* 本帧的尺寸不超过建解码器时的布局（解码器级块、每作业块与内部参考面都按它
    * 建）：放大后的宽与高（库按同一界再核一次）。 */
   const d3d10umd_viddec::CodedSizeCheck cs =
      CheckCodedSize(pic, a.layout.Width, a.layout.Height);
   if (!cs.ok) {
      if (VideoLogOnce(log, AV1_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u limit=%u "
                     "decoder=%ux%u frame=%u slot=%u (av1: the decoder blocks and "
                     "reference surfaces are sized from the decoder description; "
                     "create a larger decoder)\n", n.end, n.object, cs.field,
                     cs.value, cs.limit, b.width, b.height, frame, slot);
      }
      return rejected;
   }

   /* 上一个作业的 CDF 取回（本解码器同一时刻只有一个在途作业）。 */
   const int dr = av1_drain(core, frame, &sink->lost);
   if (dr != 0) {
      *mark = dr == -ENODEV ? "device-lost" : "cdf-readback";
      if (dr == -ENODEV)
         return outcome(VIDEO_DEC_DEVICE_LOST, "CDF", 0u);
      return outcome(VIDEO_DEC_FAILED, "CDF", 0u);
   }

   const FrameAdmitStatus admit = AdmitFrame(a.wait, pic);
   if (admit == ADMIT_NOT_KEYFRAME) {
      if (VideoLogOnce(log, AV1_LOG_END_KEYFRAME)) {
         DebugPrintf("video: %s REJECT object=%s field=frame_type "
                     "value=%u frame=%u slot=%u (av1: waiting for a keyframe after a "
                     "failed submit)\n", n.end, n.object,
                     (unsigned)pic.format.frame_type, frame, slot);
      }
      *mark = NULL;
      return rejected;
   }
   if (admit == ADMIT_KEYFRAME_RECOVER) {
      InvalidateSurfaces(a.surfaces);
      if (VideoLogOnce(log, AV1_LOG_END_RECOVER)) {
         DebugPrintf("video: %s av1 recovery (object=%s "
                     "field=keyframe value=%u frame=%u; every texture index's "
                     "reference and CDF copy is invalidated)\n", n.end, n.object,
                     cur, frame);
      }
   }

   const OutputLayout ol = OutputLayoutFor(target.dxgi, target.stride,
                                           target.alignedHeight, pic.width,
                                           pic.height);
   if (ol.status != OUTPUT_OK) {
      if (VideoLogOnce(log, AV1_LOG_END_LAYOUT)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%llu "
                     "outputFormat=%u frame=%u %ux%u (av1)\n", n.end, n.object,
                     ol.field, (unsigned long long)ol.value, target.dxgi, frame,
                     (unsigned)pic.width, (unsigned)pic.height);
      }
      *mark = "layout";
      return rejected;
   }

   if (av1_surface_for(core, cur, frame) != 0) {
      *mark = "reference-surface";
      return rejected;
   }

   const uint64_t stream_va = b.slot[slot].bitstream_va;
   if (stream_va > 0xFFFFFFFFull) {
      if (VideoLogOnce(log, AV1_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address "
                     "value=above 4 GiB stream=0x%llX frame=%u slot=%u (av1: the "
                     "video unit takes 32-bit addresses)\n", n.end, n.object,
                     (unsigned long long)stream_va, frame, slot);
      }
      return rejected;
   }

   /* CDF 的源：primary ref 那一帧的副本，或默认表。源的内容先存一份快照，作业
    * 完成后 finish 用同一份（期间源纹理号可能被后面的帧改写）。 */
   const uint32_t src_tex = vcodec_av1_primary_ref_texture(&pic, a.surfaces);
   const uint8_t *src = src_tex != (uint32_t)INVALID_TEXTURE ? a.surfaces[src_tex].Cdf
                                                             : NULL;
   if (src)
      memcpy(a.pending_src, src, VCODEC_AV1_CDF_COPY_SIZE);

   const uint32_t stream_cap = cap32(b.slot[slot].bitstream_size);
   void *stream_transfer = NULL;
   void *dec_transfer = NULL;
   void *job_transfer = NULL;
   uint8_t *stream = (uint8_t *)core_map(
      core, b.slot[slot].bitstream_res,
      VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED, stream_cap,
      &stream_transfer);
   uint8_t *dec_cpu = (uint8_t *)core_map(
      core, a.dec.res, VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
      (uint32_t)a.layout.Dec.Size, &dec_transfer);
   uint8_t *job_cpu = (uint8_t *)core_map(
      core, a.job.res, VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
      (uint32_t)a.layout.Job.Size, &job_transfer);
   if (!stream || !dec_cpu || !job_cpu) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (dec_cpu)
         core_unmap_buffer(core, dec_transfer);
      if (job_cpu)
         core_unmap_buffer(core, job_transfer);
      if (VideoLogOnce(log, AV1_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=NULL "
                     "frame=%u slot=%u (av1)\n", n.end, n.object,
                     !stream ? "bitstream.cpu" : !dec_cpu ? "decoderBlock.cpu"
                                                          : "jobBlock.cpu",
                     frame, slot);
      }
      *mark = "map";
      return rejected;
   }

   vcodec_av1_cdf_prepare(&pic, src ? a.pending_src : NULL,
                          job_cpu + a.layout.Job.CdfIn.Offset);

   /* 组库输入（PrepareAv1Build）：图像参数、tile 表、表面表与输出目标由本层的
    * 地址填进去，写表清零后随它交出。 */
   BuildResources res;
   memset(&res, 0, sizeof res);
   res.streamGpu = (uint32_t)stream_va;
   res.streamCpu = stream;
   res.streamLength = in->stream_bytes;
   res.streamCapacity = stream_cap;
   res.av1_tile_size_bytes = in->tileSizeBytes;
   res.decGpu = a.dec.va;
   res.decCpu = dec_cpu;
   res.cdfInGpu = a.job.va + a.layout.Job.CdfIn.Offset;
   res.cdfOutGpu = a.job.va + a.layout.Job.CdfOut.Offset;
   res.outputAddr = target.luma;
   res.outputStride = ol.stride;
   res.outputHeightAligned = ol.heightAligned;
   res.outputFormat = ol.ppFormat;
   res.decoderLayout = &a.layout;
   FrameBuild build;
   PrepareAv1Build(pic, tiles, tile_count, a.surfaces, res, &build);

   VCODEC_AV1_BUILD_OUT bo;
   VCODEC_AV1_ERROR err;
   memset(&bo, 0, sizeof bo);
   memset(&err, 0, sizeof err);
   const uint32_t build_ret = vcodec_av1_build_ex(&build.bin, &bo, &err);
   VCODEC_AV1_FRAME derived;
   memset(&derived, 0, sizeof derived);
   VCODEC_LAYOUT_ERROR derr;
   memset(&derr, 0, sizeof derr);
   const uint32_t state_ret = build_ret == VCODEC_AV1_BUILD_OK
      ? vcodec_av1_state_derive(&pic, a.surfaces, &derived, &derr)
      : VCODEC_AV1_STATE_OK;
   core_unmap_buffer(core, stream_transfer);
   core_unmap_buffer(core, dec_transfer);
   core_unmap_buffer(core, job_transfer);

   if (build_ret != VCODEC_AV1_BUILD_OK || state_ret != VCODEC_AV1_STATE_OK) {
      const bool build_bad = build_ret != VCODEC_AV1_BUILD_OK;
      /* 写表核对层拒绝时（WTAB）另写出错条目的寄存器偏移与核对层的原因码，其它
       * 原因码这两项是 0。 */
      if (VideoLogOnce(log, build_bad ? AV1_LOG_END_BUILD : AV1_LOG_END_STATE)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=%u "
                     "code=%s reg=0x%03X subcode=%u frame=%u slot=%u entries=%u "
                     "tiles=%u stream=%u decoder=%ux%u bitDepth=%u tileCols=%u "
                     "(av1)\n",
                     n.end, n.object,
                     build_bad ? (err.Field ? err.Field : "build")
                               : (derr.Field ? derr.Field : "state"),
                     build_bad ? err.Value : derr.Value,
                     build_bad ? vcodec_av1_build_reason_name(build_ret)
                               : vcodec_av1_state_reason_name(state_ret),
                     build_bad ? err.Reg : 0u, build_bad ? err.SubCode : 0u,
                     frame, slot, (unsigned)build.table.Count, tile_count,
                     in->stream_bytes, a.layout.Width, a.layout.Height,
                     a.layout.BitDepth, a.layout.TileCols);
      }
      *mark = "build";
      return rejected;
   }
   if (bo.MissingRefs != 0u && VideoLogOnce(log, AV1_LOG_END_MISSING)) {
      DebugPrintf("video: %s av1 missing references treated as the current "
                  "frame (object=%s field=frame_refs mask=0x%X frame=%u)\n", n.end,
                  n.object, bo.MissingRefs, frame);
   }

   /* 3D → 作业上下文：提交解码之前 flush 3D 上下文的批次，并在作业上下文上 GPU 等
    * VM 栅栏到它的提交点（上下文换成作业上下文）。作业槽记账交给一份只在这里用的
    * 环，主上下文的环下面记接力值。 */
   SubmitBindings b2 = b;
   JobSlotRing job_ring;
   d3d10umd_viddec::JobSlotRingInit(job_ring);
   core_node_bindings(core, core->node_job, &b2);
   b2.ring = &job_ring;
   const VideoSubmitOutcome sync = (VideoSubmitOutcome)core->ops.sync_before(
      core->ops.ctx, &b2, &sink->lost);
   if (sync != VIDEO_SUBMIT_OK) {
      *mark = "3D->video";
      return outcome(sync == VIDEO_SUBMIT_DEVICE_LOST ? VIDEO_DEC_DEVICE_LOST
                                                      : VIDEO_DEC_FAILED,
                     "3D->video", 0u);
   }

   uint64_t av1_fence = 0u;
   const VideoSubmitOutcome so = (VideoSubmitOutcome)core->ops.submit(
      core->ops.ctx, &b2, &build.table, log, AV1_LOG_END_SUBMIT, frame, 0u, " (av1)",
      &av1_fence, &sink->lost);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      return outcome_of_submit(so, av1_fence);
   }

   /* 本帧的元数据写进表面表（宽高、order hint、OrderHints[8] 等由下一帧的跨帧推导
    * 读，不依赖作业的结果）；CDF 在作业完成后由下一次结束帧取回。 */
   vcodec_av1_surface_commit(&pic, a.surfaces, &derived, a.surfaces[cur].LumaAddr,
                             a.surfaces[cur].ChromaAddr, a.surfaces[cur].MvAddr,
                             a.surfaces[cur].Cdf);
   a.pending.active = true;
   a.pending.fence = av1_fence;
   a.pending.texture = cur;
   a.pending_pic = pic;
   a.pending_src_default = (src == NULL);

   /* 作业上下文 → 主上下文的接力：在作业上下文的栅栏上等本帧提交（av1_fence），
    * 在主上下文的栅栏上信号；作业槽与输出资源记主上下文的值，再走各格式共用的收尾
    * （视频 → 3D 的等待、记栅栏值）。两份上下文都交给回调。 */
   int chain_lost = 0;
   const uint64_t node1_fence = core->ops.chain_fence(
      core->ops.ctx, core->node_home, core->node_job, av1_fence, b.last_submitted,
      log, AV1_LOG_END_CHAIN, frame, "av1", &chain_lost);
   uint64_t out_fence = node1_fence;
   CorePost post = CORE_POST_OK;
   if (node1_fence != 0u) {
      (void)d3d10umd_viddec::JobSlotCommit(*b.ring, slot, node1_fence);
      post = core_after_decode(core, &b, in, sink, &target, pic.bitdepth,
                               node1_fence, NULL, " (av1)");
   } else if (chain_lost) {
      core_lost(sink, av1_fence, 0u, "av1-chain");
      *mark = "device-lost";
      return outcome(VIDEO_DEC_DEVICE_LOST, "Chain", av1_fence);
   } else {
      const int wr = core_cpu_wait(core, core->node_job, av1_fence, &sink->lost,
                                   "av1-wait");
      if (wr != 0) {
         *mark = wr == -ENODEV ? "device-lost" : "wait-fence";
         if (wr == -ENODEV)
            return outcome(VIDEO_DEC_DEVICE_LOST, "Wait", av1_fence);
         return outcome(VIDEO_DEC_FAILED, "Wait", av1_fence);
      }
      if (sink->record)
         sink->record(sink->ctx, 0u);
      out_fence = 0u;
   }
   /* 提交成功：表面表已写回；提交之后的收尾失败不影响参考，不置等待。 */
   *mark = NULL;
   a.frames++;

   if (VideoLogOnce(log, AV1_LOG_END_DONE)) {
      DebugPrintf("video: %s av1 decoder slot=%u frame=%u fence=%llu node1=%llu "
                  "entries=%u tiles=%u stream=%u texture=%u primaryRef=%u "
                  "defaultCdf=%u grain=%u bitDepth=%u outputFormat=%u out=0x%X "
                  "stride=%u aligned=%u\n", n.end, slot, frame,
                  (unsigned long long)av1_fence, (unsigned long long)node1_fence,
                  (unsigned)build.table.Count, bo.TileCount, in->stream_bytes, cur,
                  bo.PrimaryRefTexture, bo.DefaultCdf, bo.ApplyGrain,
                  (unsigned)pic.bitdepth, target.dxgi, target.luma, ol.stride,
                  ol.heightAligned);
   }
   return outcome_of_post(post, out_fence);
}

/* 结束帧的 AV1 路径：主体失败时按它给的原因置"等关键帧"。 */
static VideoCoreDecOutcome
core_end_frame_av1(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_av1_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      av1_mark_failed(core, mark);
   return o;
}

/* ---- 旧格式（VDPU121 的 MPEG-1/2、MPEG-4 Part 2 与 VP8） ---- */

/* 提交失败、拒绝或设备丢失之后置"等关键帧"，一行原因（每解码器只写第一次）。
 * 旧格式恢复不做"重写缺省表、清跨帧状态"两个动作：MPEG-1/2 的量化表状态由库
 * 只在成功时更新，VP8 的分段图由库在关键帧整块清 0，MPEG-4 没有跨帧状态。 */
static void
legacy_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_viddec::RecoveryWaitMarkFailed(core->fmt->legacy.wait);
   if (VideoLogOnce(&core->logged, LEGACY_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s legacy waits for a keyframe (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 写表里某个偏移的值；表里没有这一条时回 0（库每帧发完整的一份，未用到的寄存器
 * 写 0）。只给日志用。 */
static uint32_t
legacy_write_value(const RKG_VID_SUB_PRIV &table, uint32_t reg)
{
   for (uint32_t i = 0; i < table.Count; i++) {
      if (table.Entry[i].Reg == reg)
         return table.Entry[i].Value;
   }
   return 0;
}

/* 一帧的库输入组装、调用与收尾：缓冲集合 → 等关键帧 → 当前号有效 → 本帧不大于
 * 解码器 → N-VOP（不调库，3D 上把前向参考的原生块拷到当前号）→ 当前号的原生块 →
 * VP8 关键帧 CPU 等上一个作业（库在 CPU 上清分段图）→ 32 位地址 → 映射 →
 * 组库输入（VideoLegacyState.h 的 Prepare*Build）→ vcodec_mpeg2/mpeg4/vp8_build →
 * 收尾（sync_before → submit → CPU 等本帧栅栏（bindings_wait）→ native_copy →
 * record）→ 表面表写回（MPEG-4 记 VopType）、记最近一次提交的栅栏值。旧格式的
 * 拷贝不走 sync_after 的 GPU 等待：CPU 等栅栏到点之后再排拷贝（core_after_decode
 * 有一段说明）；非旧格式路径仍是 3D 上的 GPU 等待（sync_after）。
 *
 * 按旧格式的阶段拆成四个静态辅助：legacy_frame_admit（参数与缓冲校验、图像参数、
 * 当前号与尺寸）、legacy_frame_nvop（N-VOP 拷贝）、legacy_frame_build（寄存器填充：
 * 映射、调库、写表与日志）、legacy_frame_submit（提交与后处理）。 */

/* 旧格式一帧的校验与解析结果，后三个阶段共用。 */
struct LegacyFrameState
{
   d3d10umd_vidlegacy::LegacyPicInfo pic;
   const DXVA_PictureParameters *pp_mpeg;
   const DXVA_PicParams_MPEG4_PART2 *pp_mpeg4;
   const DXVA_PicParams_VP8 *pp_vp8;
   d3d10umd_viddec::FrameBufferCheck fset;
   uint32_t cur;
   uint32_t frameW;
   uint32_t frameH;
};

/* 第一阶段：参数与缓冲校验、图像参数归一、等关键帧、当前号与尺寸。通过回真；
 * 拒绝或失败时写 out 并按原口径改 *mark，回假。 */
static bool
legacy_frame_admit(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                   LegacyFrameState &st, const char **mark,
                   VideoCoreDecOutcome &out)
{
   using d3d10umd_viddec::BufferSetFieldText;
   using d3d10umd_viddec::BUFFERSET_OK;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreLegacy &l = core->fmt->legacy;
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)core->codec;
   const bool is_vp8 = codec == d3d10umd_vidcaps::CODEC_VP8;
   const bool is_mpeg4 = codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
                         codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP;
   const char *tag = legacy_end_tag(core->codec);

   /* 旧格式的两个回调两侧都必须填：拷贝的路径都在调用方一侧，缺了任何一项旧
    * 格式没有可走的路。这不是帧内容问题，不置等待。 */
   if (!sink->native_copy || !sink->block_copy) {
      if (VideoLogOnce(log, LEGACY_LOG_END_SINK)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=NULL frame=%u "
                     "slot=%u (legacy formats need the native_copy and block_copy "
                     "callbacks)%s\n", n.end, n.object,
                     sink->native_copy ? "block_copy" : "native_copy", frame, slot,
                     tag);
      }
      out = rejected;
      return false;
   }

   if (!in->pic || !in->slices || slot >= b.slot_count ||
       !b.slot[slot].bitstream_res || !b.slot[slot].priv_res) {
      if (VideoLogOnce(log, LEGACY_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s field=jobSlot value=%u "
                     "slotCount=%u bitstream=%p priv=%p frame=%u%s\n", n.end,
                     n.object, slot, (unsigned)b.slot_count,
                     slot < b.slot_count ? (void *)b.slot[slot].bitstream_res : NULL,
                     slot < b.slot_count ? (void *)b.slot[slot].priv_res : NULL,
                     frame, tag);
      }
      out = rejected;
      return false;
   }
   /* 作业槽之后的任何失败都让这一帧既不提交也不写回表面表，后续帧会引用没有
    * 解出的表面：置"等关键帧"（缓冲集合不成立、回调缺失与已在等待中的除外）。 */
   *mark = "rejected";

   st.fset = d3d10umd_viddec::CheckFrameBuffersFor(
      in->buffers, d3d10umd_vidlegacy::LegacyBufferSetRule(codec));
   const d3d10umd_viddec::FrameBufferCheck &fset = st.fset;
   if (fset.check.status != BUFFERSET_OK) {
      if (VideoLogOnce(log, LEGACY_LOG_END_BUFFERS)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u "
                     "counts=%u/%u/%u/%u frame=%u slot=%u (one bitstream, one "
                     "picture parameters and one slice control per frame; the "
                     "quant matrix is optional for MPEG and absent for VP8)%s\n",
                     n.end, n.object, BufferSetFieldText(fset.check.status),
                     fset.value, in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3], frame, slot, tag);
      }
      *mark = NULL;
      out = rejected;
      return false;
   }

   /* 图像参数按格式读成一份归一的 LegacyPicInfo。 */
   d3d10umd_vidlegacy::LegacyPicInfo pic;
   const DXVA_PictureParameters *pp_mpeg = NULL;
   const DXVA_PicParams_MPEG4_PART2 *pp_mpeg4 = NULL;
   const DXVA_PicParams_VP8 *pp_vp8 = NULL;
   if (is_vp8) {
      pp_vp8 = (const DXVA_PicParams_VP8 *)in->pic;
      pic = d3d10umd_vidlegacy::Vp8PicInfo(*pp_vp8);
   } else if (is_mpeg4) {
      pp_mpeg4 = (const DXVA_PicParams_MPEG4_PART2 *)in->pic;
      pic = d3d10umd_vidlegacy::Mpeg4PicInfo(*pp_mpeg4);
   } else {
      pp_mpeg = (const DXVA_PictureParameters *)in->pic;
      pic = d3d10umd_vidlegacy::MpegPicInfo(*pp_mpeg);
   }
   st.pic = pic;
   st.pp_mpeg = pp_mpeg;
   st.pp_mpeg4 = pp_mpeg4;
   st.pp_vp8 = pp_vp8;

   /* 等关键帧：等待中只收关键帧（MPEG 系 bPicIntra、MPEG-4 vop_coding_type、
    * VP8 frame_type），收到时状态机清除等待。 */
   const d3d10umd_vidlegacy::LegacyFrameAdmit admit =
      d3d10umd_vidlegacy::LegacyAdmit(l.wait, pic);
   if (admit.status == d3d10umd_vidlegacy::LEGACY_ADMIT_NOT_KEYFRAME) {
      if (VideoLogOnce(log, LEGACY_LOG_END_KEYFRAME)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u (waiting for a "
                     "keyframe after a failed submit; keyframe or reset the "
                     "decoder) frame=%u slot=%u%s\n", n.end, n.object,
                     d3d10umd_vidlegacy::LegacyAdmitFieldText(), admit.value, frame,
                     slot, tag);
      }
      *mark = NULL;
      out = rejected;
      return false;
   }
   if (admit.status == d3d10umd_vidlegacy::LEGACY_ADMIT_KEYFRAME_RECOVER &&
       VideoLogOnce(log, LEGACY_LOG_END_RECOVER)) {
      DebugPrintf("video: %s legacy recovery (object=%s field=%s value=%u "
                  "frame=%u)\n", n.end, n.object,
                  d3d10umd_vidlegacy::LegacyKeyframeFieldText(codec), pic.keyValue,
                  frame);
   }

   /* 当前表面号：越界（MPEG 系 ≥ 128、VP8 的 0x7F）没有可解的目标。 */
   if (!pic.currValid) {
      if (VideoLogOnce(log, LEGACY_LOG_END_SURFACE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u (invalid "
                     "surface index) frame=%u slot=%u%s\n", n.end, n.object,
                     d3d10umd_vidlegacy::LegacyCurrFieldText(codec), pic.curr,
                     frame, slot, tag);
      }
      out = rejected;
      return false;
   }
   const uint32_t cur = pic.curr;
   st.cur = cur;

   /* 本帧的像素尺寸：MPEG 系的场图按整帧布局（库把场图高加倍，两场写同一个
    * 原生缓冲），本帧尺寸与拷贝的源宽高都按整帧算。 */
   uint32_t frameW = pic.width;
   uint32_t frameH = pic.height;
   if (pp_mpeg && pp_mpeg->bPicStructure != 3u)
      frameH *= 2u;
   st.frameW = frameW;
   st.frameH = frameH;

   /* 本帧不大于解码器：原生块按建解码器时的宽高建，硬件按本帧自己的布局写，
    * 大于解码器的帧会写出块外（四种已上板格式的 CheckCodedSize 同一目的）。 */
   VCODEC_VDPU121_LAYOUT frameLayout;
   memset(&frameLayout, 0, sizeof frameLayout);
   if (vcodec_vdpu121_layout(frameW, frameH, &frameLayout) == VCODEC_VDPU121_OK &&
       frameLayout.FrameSize > l.layout.FrameSize) {
      if (VideoLogOnce(log, LEGACY_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=size value=%ux%u "
                     "decoder=%ux%u frame=%u slot=%u (the native buffer is sized "
                     "from the decoder description; create a larger decoder)%s\n",
                     n.end, n.object, frameW, frameH, core->width, core->height,
                     frame, slot, tag);
      }
      *mark = "size";
      out = rejected;
      return false;
   }
   return true;
}

/* 第二阶段：N-VOP（MPEG-4 的 vop_coded = 0）不调库、不提交。前向参考的原生块
 * 拷到当前号的原生块（3D 上下文的缓冲拷贝排在前一帧的视频 → 3D 等待之后），再
 * 拷进应用表面、记输出栅栏（0 = 已完成）。本帧是 N-VOP 时写 out 并回真，否则
 * 回假。 */
static bool
legacy_frame_nvop(VideoCoreDecoder *core, const VideoCoreFrameSink *sink,
                  LegacyFrameState &st, uint32_t slot, uint32_t frame,
                  const char *tag, const char **mark, VideoCoreDecOutcome &out)
{
   if (!st.pic.nvop)
      return false;

   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   CoreLegacy &l = core->fmt->legacy;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   const d3d10umd_vidlegacy::LegacyPicInfo &pic = st.pic;
   const uint32_t cur = st.cur;
   const uint32_t frameW = st.frameW;
   const uint32_t frameH = st.frameH;

   const uint32_t fwd = pic.refs[0];
   if (!pic.refValid[0] || l.surfaces[fwd].Luma == 0u) {
      if (VideoLogOnce(log, LEGACY_LOG_END_REF)) {
         DebugPrintf("video: %s REJECT object=%s field=wForwardRefPictureIndex "
                     "value=%u frame=%u slot=%u (the N-VOP copies the forward "
                     "reference's native buffer, which this surface has not)%s\n",
                     n.end, n.object, fwd, frame, slot, tag);
      }
      *mark = "forward-ref";
      out = rejected;
      return true;
   }
   if (VideoCoreDecLegacyNativeFor(core, cur) != 0) {
      if (VideoLogOnce(log, LEGACY_LOG_END_NATIVE)) {
         DebugPrintf("video: %s FAIL object=%s field=surfaceIndex value=%u "
                     "bytes=%u frame=%u slot=%u (the current surface's native "
                     "buffer cannot be built)%s\n", n.end, n.object, cur,
                     l.layout.FrameSize, frame, slot, tag);
      }
      *mark = "native-buffer";
      out = outcome(VIDEO_DEC_OUT_OF_MEMORY, "EndFrame", 0u);
      return true;
   }
   if (sink->block_copy(sink->ctx, &l.native[cur], &l.native[fwd],
                        l.layout.FrameSize) != 0) {
      if (VideoLogOnce(log, LEGACY_LOG_END_BLOCKCPY)) {
         DebugPrintf("video: %s FAIL object=%s field=block copy value=failed "
                     "forward=%u surface=%u bytes=%u frame=%u slot=%u (the "
                     "N-VOP copy failed; the current surface is not "
                     "decoded)%s\n", n.end, n.object, fwd, cur,
                     l.layout.FrameSize, frame, slot, tag);
      }
      *mark = "block-copy";
      out = outcome(VIDEO_DEC_FAILED, "block-copy", 0u);
      return true;
   }
   VideoCoreNativeSrc nsrc;
   memset(&nsrc, 0, sizeof nsrc);
   nsrc.res = l.native[cur].res;
   nsrc.size = l.layout.FrameSize;
   nsrc.pitch = l.layout.Pitch;
   nsrc.chromaOffset = l.layout.ChromaOffset;
   nsrc.width = frameW;
   nsrc.height = frameH;
   const int cr = sink->native_copy(sink->ctx, &nsrc);
   if (cr != 0) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s FAIL object=%s field=native copy value=failed "
                     "frame=%u slot=%u (the app surface keeps its previous "
                     "content; the native buffer and references stay valid)%s\n",
                     n.end, n.object, frame, slot, tag);
      }
   }
   if (sink->record)
      sink->record(sink->ctx, 0u);
   /* 当前号的 VopType 记前向参考的值（内容即前向参考的内容）。 */
   (void)d3d10umd_vidlegacy::LegacySurfaceRecordVopType(
      l.surfaces, cur, l.surfaces[fwd].VopType);
   if (VideoLogOnce(log, LEGACY_LOG_END_NVOP)) {
      DebugPrintf("video: %s %s nvop slot=%u frame=%u forward=%u surface=%u "
                  "vop=%u bytes=%u\n", n.end, tag + 2, frame, fwd, cur,
                  l.surfaces[fwd].VopType, l.layout.FrameSize);
   }
   /* 拷贝失败时应用表面保持旧内容，原生块与表面表是对的：不置等待（作业槽
    * 之后置的 mark 在这里清掉，照 P010 转换失败的口径）。 */
   *mark = NULL;
   out = cr != 0 ? outcome(VIDEO_DEC_FAILED, "native-copy", 0u)
                 : outcome(VIDEO_DEC_OK, "EndFrame", 0u);
   return true;
}

/* 第三阶段：寄存器填充。当前号的原生块、VP8 关键帧等待、32 位地址与码流容量
 * 校验、CPU 映射、调库填 write_table、unmap、build 失败与 VP8 帧头差异日志、
 * MPEG 场寄存器日志。通过回真；拒绝或失败时写 out 并改 *mark，回假。 */
static bool
legacy_frame_build(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                   const LegacyFrameState &st, uint32_t slot, uint32_t frame,
                   const char *tag, const char **mark,
                   RKG_VID_SUB_PRIV &write_table,
                   uint32_t &vop_out, uint32_t &slice_count,
                   VideoCoreDecOutcome &out)
{
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreLegacy &l = core->fmt->legacy;
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)core->codec;
   const bool is_vp8 = codec == d3d10umd_vidcaps::CODEC_VP8;
   const bool is_mpeg4 = codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
                         codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP;
   const d3d10umd_vidlegacy::LegacyPicInfo &pic = st.pic;
   const DXVA_PictureParameters *pp_mpeg = st.pp_mpeg;
   const DXVA_PicParams_MPEG4_PART2 *pp_mpeg4 = st.pp_mpeg4;
   const DXVA_PicParams_VP8 *pp_vp8 = st.pp_vp8;
   const d3d10umd_viddec::FrameBufferCheck &fset = st.fset;
   const uint32_t cur = st.cur;

   /* 当前号的原生块：首次作当前帧时建，块的地址同时记进表面表（库按表项核对
    * 当前帧与参考的原生缓冲）。 */
   if (VideoCoreDecLegacyNativeFor(core, cur) != 0) {
      if (VideoLogOnce(log, LEGACY_LOG_END_NATIVE)) {
         DebugPrintf("video: %s FAIL object=%s field=surfaceIndex value=%u "
                     "bytes=%u frame=%u slot=%u (the current surface's native "
                     "buffer cannot be built)%s\n", n.end, n.object, cur,
                     l.layout.FrameSize, frame, slot, tag);
      }
      *mark = "native-buffer";
      out = outcome(VIDEO_DEC_OUT_OF_MEMORY, "EndFrame", 0u);
      return false;
   }

   /* VP8 的关键帧：库在 CPU 上整块清 0 分段图，上一个作业可能还在读它，调库
    * 之前 CPU 等本解码器最近一次提交完成。 */
   if (is_vp8 && pic.keyframe && l.last_fence != 0u &&
       l.last_fence != (uint64_t)UINT64_MAX) {
      const int wr = core_cpu_wait(core, core->node_home, l.last_fence,
                                   &sink->lost, "vp8-key-wait");
      if (wr != 0) {
         if (VideoLogOnce(log, LEGACY_LOG_END_KEYWAIT)) {
            DebugPrintf("video: %s FAIL object=%s field=keyframe.waitFence "
                        "value=%llu ret=%d frame=%u slot=%u (vp8: the segment map "
                        "is cleared on the CPU before a keyframe, so the previous "
                        "job must be done first)%s\n", n.end, n.object,
                        (unsigned long long)l.last_fence, wr, frame, slot, tag);
         }
         *mark = wr == -ENODEV ? "device-lost" : "vp8-key-wait";
         if (wr == -ENODEV)
            out = outcome(VIDEO_DEC_DEVICE_LOST, "vp8-key-wait", l.last_fence);
         else
            out = outcome(VIDEO_DEC_FAILED, "vp8-key-wait", l.last_fence);
         return false;
      }
   }

   /* 视频单元只取 32 位地址：码流块与辅助块的地址超过 4 GiB 时不能静默截断
    * （分段图与直接模式缓冲在建块时已核过）。 */
   const uint64_t stream_va = b.slot[slot].bitstream_va;
   const uint64_t aux_va = b.slot[slot].priv_va;
   if (stream_va > 0xFFFFFFFFull || aux_va > 0xFFFFFFFFull ||
       (is_vp8 && l.segmap.va > 0xFFFFFFFFull) ||
       (is_mpeg4 && l.directmv.va > 0xFFFFFFFFull)) {
      if (VideoLogOnce(log, LEGACY_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address value=above 4 GiB "
                     "stream=0x%llX aux=0x%llX frame=%u slot=%u (the video unit "
                     "takes 32-bit addresses)%s\n", n.end, n.object,
                     (unsigned long long)stream_va, (unsigned long long)aux_va,
                     frame, slot, tag);
      }
      out = rejected;
      return false;
   }

   /* 本帧比作业槽的码流块大：库按 StreamLength 读码流，超出的部分不在块里。 */
   const uint32_t stream_cap = cap32(b.slot[slot].bitstream_size);
   if (in->stream_bytes == 0u || in->stream_bytes > stream_cap) {
      if (VideoLogOnce(log, LEGACY_LOG_END_STREAM)) {
         DebugPrintf("video: %s REJECT object=%s field=stream value=%u "
                     "capacity=%u frame=%u slot=%u (the frame is larger than the "
                     "job slot bitstream block)%s\n", n.end, n.object,
                     in->stream_bytes, stream_cap, frame, slot, tag);
      }
      out = rejected;
      return false;
   }

   /* CPU 映射：辅助块每帧整段重写（量化表或概率表，库写）；VP8 另映射码流块
    * （库在 CPU 上解帧头，只读）与分段图（关键帧时库整块清 0）。 */
   const uint32_t aux_cap = cap32(b.slot[slot].priv_size);
   void *aux_transfer = NULL;
   void *stream_transfer = NULL;
   void *segmap_transfer = NULL;
   uint8_t *aux = (uint8_t *)core_map(core, b.slot[slot].priv_res,
                                      VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                      aux_cap, &aux_transfer);
   uint8_t *stream = NULL;
   uint8_t *segmap = NULL;
   if (is_vp8) {
      stream = (uint8_t *)core_map(core, b.slot[slot].bitstream_res,
                                   VCORE_MAP_READ | VCORE_MAP_UNSYNCHRONIZED,
                                   stream_cap, &stream_transfer);
      if (l.segmap.res)
         segmap = (uint8_t *)core_map(core, l.segmap.res,
                                      VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                      cap32(l.segmap.size), &segmap_transfer);
   }
   if (!aux || (is_vp8 && (!stream || !segmap))) {
      if (aux)
         core_unmap_buffer(core, aux_transfer);
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (segmap)
         core_unmap_buffer(core, segmap_transfer);
      if (VideoLogOnce(log, LEGACY_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=NULL frame=%u "
                     "slot=%u%s\n", n.end, n.object,
                     !aux ? "aux.cpu" : !stream ? "bitstream.cpu" : "segmap.cpu",
                     frame, slot, tag);
      }
      out = rejected;
      return false;
   }

   /* 组库输入与调库：三个入口的拒绝码、字段与取值写一行（写表核对层拒绝时另
    * 出错条目的寄存器偏移与子码）。 */
   memset(&write_table, 0, sizeof write_table);
   uint32_t build_ret = 0;
   const char *build_field = NULL;
   uint32_t build_value = 0, build_reg = 0, build_sub = 0;
   vop_out = 0;
   const char *mismatch = NULL;
   uint32_t mismatch_hdr = 0, mismatch_dxva = 0;
   slice_count = fset.check.sliceCount;
   if (is_vp8) {
      const VCODEC_VP8_BUILD_IN bin = d3d10umd_vidlegacy::PrepareVp8Build(
         *pp_vp8, *(const DXVA_Slice_VPx_Short *)in->slices, (uint32_t)stream_va,
         stream, in->stream_bytes, l.surfaces, (uint32_t)aux_va, aux,
         (uint32_t)l.segmap.va, segmap, l.layout.SegmapSize);
      VCODEC_VP8_BUILD_OUT build_out;
      VCODEC_VP8_ERROR err;
      memset(&build_out, 0, sizeof build_out);
      memset(&err, 0, sizeof err);
      build_ret = vcodec_vp8_build(&bin, &write_table, &build_out, &err);
      build_field = err.Field;
      build_value = err.Value;
      build_reg = err.Reg;
      build_sub = err.SubCode;
      mismatch = build_out.Mismatch;
      mismatch_hdr = build_out.MismatchHdr;
      mismatch_dxva = build_out.MismatchDxva;
   } else if (is_mpeg4) {
      const VCODEC_MPEG4_BUILD_IN bin = d3d10umd_vidlegacy::PrepareMpeg4Build(
         *pp_mpeg4, (const DXVA_QmatrixData *)in->qm,
         (const DXVA_SliceInfo *)in->slices, slice_count, (uint32_t)stream_va,
         in->stream_bytes, l.surfaces, (uint32_t)aux_va, aux,
         (uint32_t)l.directmv.va);
      VCODEC_MPEG4_BUILD_OUT build_out;
      VCODEC_MPEG4_ERROR err;
      memset(&build_out, 0, sizeof build_out);
      memset(&err, 0, sizeof err);
      build_ret = vcodec_mpeg4_build(&bin, &write_table, &build_out, &err);
      build_field = err.Field;
      build_value = err.Value;
      build_reg = err.Reg;
      build_sub = err.SubCode;
      vop_out = build_out.VopType;
   } else {
      const VCODEC_MPEG2_BUILD_IN bin = d3d10umd_vidlegacy::PrepareMpeg2Build(
         codec, *pp_mpeg, (const DXVA_QmatrixData *)in->qm,
         (const DXVA_SliceInfo *)in->slices, slice_count, (uint32_t)stream_va,
         in->stream_bytes, l.surfaces, (uint32_t)aux_va, aux);
      VCODEC_MPEG2_ERROR err;
      memset(&err, 0, sizeof err);
      build_ret = vcodec_mpeg2_build(&bin, &l.mpeg2, &write_table, &err);
      build_field = err.Field;
      build_value = err.Value;
      build_reg = err.Reg;
      build_sub = err.SubCode;
   }
   core_unmap_buffer(core, aux_transfer);
   if (stream)
      core_unmap_buffer(core, stream_transfer);
   if (segmap)
      core_unmap_buffer(core, segmap_transfer);

   if (build_ret != 0u) {
      if (VideoLogOnce(log, LEGACY_LOG_END_BUILD)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=%u code=%u (%s) "
                     "reg=0x%03X subcode=%u frame=%u slot=%u entries=%u "
                     "slices=%u stream=%u%s\n", n.end, n.object,
                     build_field ? build_field
                                 : legacy_reason_name(core->codec, build_ret),
                     build_value, build_ret,
                     legacy_reason_name(core->codec, build_ret), build_reg,
                     build_sub, frame, slot, (unsigned)write_table.Count,
                     slice_count, in->stream_bytes, tag);
      }
      *mark = "build";
      out = rejected;
      return false;
   }
   if (mismatch && VideoLogOnce(log, LEGACY_LOG_END_MISMATCH)) {
      /* VP8 的帧头与 DXVA 不符只报告不拒绝（寄存器一律取 DXVA 的值）。 */
      DebugPrintf("video: %s vp8 header differs from DXVA, reported only "
                  "(object=%s field=%s streamValue=%u dxvaValue=%u frame=%u)%s\n",
                  n.end, n.object, mismatch, mismatch_hdr, mismatch_dxva, frame,
                  tag);
   }

   /* MPEG-1/2 的场寄存器随帧抽样写一行：与 vdecprobe 每幅图像的 "submitted" 行
    * 同一组值（写表里交给内核的那几条），两条路读到的硬件应当逐位相同。寄存器
    * 57 的隔行、场结构、顶场、B、inter 五位决定这一帧写到哪些行，63 是输出亮度
    * 地址（底场加一行），120 是宏块数与场图的场序位（bit5）、交替扫描（bit6），
    * 131、148 是前向的两个参考、134、135 是后向的两个参考——场序与参考场选择写
    * 错时的判读全在这一行。 */
   if (pp_mpeg != NULL) {
      static unsigned field_cnt = 0;
      if (d3d10umd_log_slot(&field_cnt)) {
         const uint32_t r57 = legacy_write_value(write_table, 57u * 4u);
         const uint32_t r63 = legacy_write_value(write_table, 63u * 4u);
         const uint32_t r120 = legacy_write_value(write_table, 120u * 4u);

         DebugPrintf("video: %s legacy mpeg field regs r57=0x%08X (interlace %u fieldmode "
                     "%u topfield %u b %u inter %u) r63=0x%08X r120=0x%08X "
                     "(topfieldfirst %u alt_scan %u mb %ux%u) r131=0x%08X r148=0x%08X "
                     "r134=0x%08X r135=0x%08X frame=%u surface=%u%s\n",
                     n.end, (unsigned)r57, (unsigned)((r57 >> 17) & 1u),
                     (unsigned)((r57 >> 16) & 1u), (unsigned)((r57 >> 13) & 1u),
                     (unsigned)((r57 >> 15) & 1u), (unsigned)((r57 >> 14) & 1u),
                     (unsigned)r63, (unsigned)r120, (unsigned)((r120 >> 5) & 1u),
                     (unsigned)((r120 >> 6) & 1u), (unsigned)((r120 >> 23) & 0x1FFu),
                     (unsigned)((r120 >> 11) & 0xFFu),
                     (unsigned)legacy_write_value(write_table, 131u * 4u),
                     (unsigned)legacy_write_value(write_table, 148u * 4u),
                     (unsigned)legacy_write_value(write_table, 134u * 4u),
                     (unsigned)legacy_write_value(write_table, 135u * 4u), frame, cur,
                     tag);
      }
   }
   return true;
}

/* 第四阶段：提交与后处理。sync_before → submit → CPU 等本帧栅栏（bindings_wait，
 * 旧格式不走 sync_after 的 GPU 等待）→ 等到之后再排 native_copy（源是当前号的
 * 原生块与解码器布局）→ record → 表面表写回（MPEG-4 记 VopType）→ 记最近一次
 * 提交的栅栏值。 */
static VideoCoreDecOutcome
legacy_frame_submit(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                    const LegacyFrameState &st, uint32_t slot, uint32_t frame,
                    const char *tag, const RKG_VID_SUB_PRIV &write_table,
                    uint32_t vop_out, uint32_t slice_count, const char **mark)
{
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   CoreLegacy &l = core->fmt->legacy;
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)core->codec;
   const bool is_mpeg4 = codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
                         codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP;
   const uint32_t cur = st.cur;
   const uint32_t frameW = st.frameW;
   const uint32_t frameH = st.frameH;

   VideoCoreNativeSrc nsrc;
   memset(&nsrc, 0, sizeof nsrc);
   nsrc.res = l.native[cur].res;
   nsrc.size = l.layout.FrameSize;
   nsrc.pitch = l.layout.Pitch;
   nsrc.chromaOffset = l.layout.ChromaOffset;
   nsrc.width = frameW;
   nsrc.height = frameH;

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, LEGACY_LOG_END_SUBMIT, tag, &target,
      8u, &next_fence, &nsrc, &post);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      return outcome_of_submit(so, next_fence);
   }

   /* 提交成功：表面表写当前号的 Luma（原生块的地址；NativeFor 已记过，这里把
    * "成功才写回"写显），MPEG-4 记本帧的 VopType；记最近一次提交的栅栏值。提交
    * 之后的收尾失败（含 native_copy）不影响参考，不置等待。 */
   *mark = NULL;
   (void)d3d10umd_vidlegacy::LegacySurfaceRecord(
      l.surfaces, cur, (uint32_t)l.native[cur].va);
   if (is_mpeg4)
      (void)d3d10umd_vidlegacy::LegacySurfaceRecordVopType(l.surfaces, cur,
                                                           (uint8_t)vop_out);
   l.last_fence = next_fence;

   if (VideoLogOnce(log, LEGACY_LOG_END_DONE)) {
      DebugPrintf("video: %s %s decoder slot=%u frame=%u fence=%llu entries=%u "
                  "slices=%u stream=%u surface=%u vop=%u\n", n.end, tag + 2,
                  slot, frame, (unsigned long long)next_fence,
                  (unsigned)write_table.Count, slice_count, in->stream_bytes, cur,
                  vop_out);
   }
   return outcome_of_post(post, next_fence);
}

static VideoCoreDecOutcome
core_end_frame_legacy_body(VideoCoreDecoder *core, SubmitBindings &b,
                           const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                           const char **mark)
{
   LegacyFrameState st;
   VideoCoreDecOutcome out = outcome(VIDEO_DEC_OK, "EndFrame", 0u);
   if (!legacy_frame_admit(core, b, in, sink, st, mark, out))
      return out;

   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const char *tag = legacy_end_tag(core->codec);

   if (legacy_frame_nvop(core, sink, st, slot, frame, tag, mark, out))
      return out;

   RKG_VID_SUB_PRIV write_table;
   uint32_t vop_out = 0u;
   uint32_t slice_count = 0u;
   if (!legacy_frame_build(core, b, in, sink, st, slot, frame, tag, mark,
                           write_table, vop_out, slice_count, out))
      return out;

   return legacy_frame_submit(core, b, in, sink, st, slot, frame, tag,
                              write_table, vop_out, slice_count, mark);
}

/* 结束帧的旧格式路径：主体失败时按它给的原因置"等关键帧"。 */
static VideoCoreDecOutcome
core_end_frame_legacy(VideoCoreDecoder *core, SubmitBindings &b,
                      const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_legacy_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      legacy_mark_failed(core, mark);
   return o;
}

/* 结束帧的 JPEG 路径：回调表与作业槽 → 缓冲集合（VideoJpegState.h 的
 * JpegBufferSetRule）→ 输出目标（直接写应用表面）→ 输出描述（JpegOutputDesc）→
 * 码流块与辅助块的 CPU 映射 → 组库输入（PrepareJpegBuild）→ vcodec_jpeg_build →
 * 4:0:0 图经 sink->chroma_fill 填色度 → 收尾（sync_before → submit → sync_after →
 * record）。
 *
 * 色度填充必须在 sync_before 之前：填充在 3D 上下文上提交，sync_before 让视频作业
 * 等 3D 已提交的工作，次序因此是"先填色度、再跑视频作业"。填充失败时不提交（应用
 * 表面保持旧内容），本层报 FAILED、stage "chroma-fill"。库没有跨帧状态：失败不置
 * 等待，也没有表面号表要写回。 */
static VideoCoreDecOutcome
core_end_frame_jpeg_body(VideoCoreDecoder *core, SubmitBindings &b,
                         const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   using d3d10umd_viddec::BufferSetFieldText;
   using d3d10umd_viddec::BUFFERSET_OK;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   const char *tag = " (jpeg)";

   /* 4:0:0 图的色度要经调用方的 3D 上下文填成 0x80，而本帧是不是灰度图要在调库
    * 之后才知道：每一帧都要求这项回调。这不是帧内容问题，不置等待。 */
   if (!sink->chroma_fill) {
      if (VideoLogOnce(log, JPEG_LOG_END_SINK)) {
         DebugPrintf("video: %s REJECT object=%s field=chroma_fill value=NULL "
                     "frame=%u slot=%u (a 4:0:0 image's chroma plane is filled "
                     "through the 3D context)%s\n", n.end, n.object, frame, slot,
                     tag);
      }
      return rejected;
   }

   if (!in->pic || slot >= b.slot_count || !b.slot[slot].bitstream_res ||
       !b.slot[slot].priv_res) {
      if (VideoLogOnce(log, JPEG_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s field=jobSlot value=%u "
                     "slotCount=%u bitstream=%p aux=%p frame=%u%s\n", n.end,
                     n.object, slot, (unsigned)b.slot_count,
                     slot < b.slot_count ? (void *)b.slot[slot].bitstream_res : NULL,
                     slot < b.slot_count ? (void *)b.slot[slot].priv_res : NULL,
                     frame, tag);
      }
      return rejected;
   }

   const d3d10umd_viddec::FrameBufferCheck fset =
      d3d10umd_viddec::CheckFrameBuffersFor(
         in->buffers, d3d10umd_vidjpeg::JpegBufferSetRule());
   if (fset.check.status != BUFFERSET_OK) {
      if (VideoLogOnce(log, JPEG_LOG_END_BUFFERS)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u "
                     "counts=%u/%u/%u/%u/%u frame=%u slot=%u (one picture "
                     "parameters and one bitstream per frame; the quant matrix and "
                     "the huffman table are optional and there is no slice "
                     "control)%s\n", n.end, n.object,
                     BufferSetFieldText(fset.check.status), fset.value,
                     in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3],
                     in->buffers.count[4], frame, slot, tag);
      }
      return rejected;
   }

   /* 输出目标：direct = 1，取输出视图那一层的资源与层（解码直接写应用表面）。 */
   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 1, log, JPEG_LOG_END_TARGET, tag, &target) != 0)
      return rejected;

   d3d10umd_vidjpeg::JpegTarget jt;
   jt.luma = target.luma;
   jt.chroma = target.chroma;
   jt.pitch = target.stride;
   jt.alignedHeight = target.alignedHeight;
   d3d10umd_vidjpeg::JpegOutput output;
   const d3d10umd_vidjpeg::JpegOutputStatus ost =
      d3d10umd_vidjpeg::JpegOutputDesc(jt, target.dxgi, output);
   if (ost != d3d10umd_vidjpeg::JPEG_OUTPUT_OK) {
      if (VideoLogOnce(log, JPEG_LOG_END_OUTPUT)) {
         const uint32_t value =
            ost == d3d10umd_vidjpeg::JPEG_OUTPUT_LUMA ? target.luma
            : ost == d3d10umd_vidjpeg::JPEG_OUTPUT_PITCH ? target.stride
            : ost == d3d10umd_vidjpeg::JPEG_OUTPUT_CHROMA ? target.chroma
            : target.dxgi;
         DebugPrintf("video: %s REJECT object=%s field=%s value=0x%X "
                     "outputFormat=%u outputGpu=0x%X outputChroma=0x%X "
                     "outputPitch=%u alignedHeight=%u frame=%u slot=%u (the app "
                     "output surface does not meet the layout the jpeg decoder "
                     "writes)%s\n", n.end, n.object,
                     d3d10umd_vidjpeg::JpegOutputFieldText(ost), value, target.dxgi,
                     target.luma, target.chroma, target.stride,
                     target.alignedHeight, frame, slot, tag);
      }
      return rejected;
   }

   const uint32_t stream_cap = cap32(b.slot[slot].bitstream_size);
   const uint32_t aux_cap = cap32(b.slot[slot].priv_size);
   if (in->stream_bytes == 0u || in->stream_bytes > stream_cap) {
      if (VideoLogOnce(log, JPEG_LOG_END_STREAM)) {
         DebugPrintf("video: %s REJECT object=%s field=stream value=%u "
                     "capacity=%u frame=%u slot=%u (the frame is larger than the "
                     "job slot bitstream block)%s\n", n.end, n.object,
                     in->stream_bytes, stream_cap, frame, slot, tag);
      }
      return rejected;
   }
   if (aux_cap < VCODEC_JPEG_TABLE_SIZE) {
      if (VideoLogOnce(log, JPEG_LOG_END_TABLE)) {
         DebugPrintf("video: %s REJECT object=%s field=table capacity=%u "
                     "required=%u frame=%u slot=%u (the aux block holds the 1,280 "
                     "byte table buffer at offset 0)%s\n", n.end, n.object, aux_cap,
                     VCODEC_JPEG_TABLE_SIZE, frame, slot, tag);
      }
      return rejected;
   }

   /* CPU 映射：码流块可读可写（库在余量里补 EOI、清 0 到 16 字节对齐），辅助块
    * 写成表缓冲（库每帧写满前 1,280 字节）。 */
   void *stream_transfer = NULL;
   void *aux_transfer = NULL;
   uint8_t *stream = (uint8_t *)core_map(core, b.slot[slot].bitstream_res,
                                         VCORE_MAP_READ | VCORE_MAP_WRITE |
                                            VCORE_MAP_UNSYNCHRONIZED,
                                         stream_cap, &stream_transfer);
   uint8_t *aux = (uint8_t *)core_map(core, b.slot[slot].priv_res,
                                      VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                      aux_cap, &aux_transfer);
   if (!stream || !aux) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (aux)
         core_unmap_buffer(core, aux_transfer);
      if (VideoLogOnce(log, JPEG_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=NULL frame=%u "
                     "slot=%u%s\n", n.end, n.object, !stream ? "stream.cpu" :
                     "table.cpu", frame, slot, tag);
      }
      return rejected;
   }

   /* 组库输入与调库：库的拒绝写原因短名、字段与取值；写表本地核对拒绝时另写
    * 出错条目的寄存器偏移与子码。 */
   const VCODEC_JPEG_BUILD_IN bin = d3d10umd_vidjpeg::PrepareJpegBuild(
      *(const DXVA_PicParams_MJPEG *)in->pic, (const DXVA_QMatrix_MJPEG *)in->qm,
      (const DXVA_HuffmanTable_MJPEG *)in->huff,
      d3d10umd_vidjpeg::JpegSampling((d3d10umd_vidcaps::Codec)core->codec),
      (uint32_t)b.slot[slot].bitstream_va, stream, in->stream_bytes, stream_cap,
      (uint32_t)b.slot[slot].priv_va, aux, output);
   RKG_VID_SUB_PRIV write_table;
   VCODEC_JPEG_BUILD_OUT out;
   VCODEC_JPEG_ERROR err;
   memset(&write_table, 0, sizeof write_table);
   memset(&out, 0, sizeof out);
   memset(&err, 0, sizeof err);
   const uint32_t build_ret = vcodec_jpeg_build(&bin, &write_table, &out, &err);
   core_unmap_buffer(core, aux_transfer);
   core_unmap_buffer(core, stream_transfer);

   if (build_ret != VCODEC_JPEG_OK) {
      if (VideoLogOnce(log, JPEG_LOG_END_BUILD)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=%u code=%u (%s) "
                     "reg=0x%03X subcode=%u frame=%u slot=%u entries=%u stream=%u "
                     "%s\n", n.end, n.object,
                     err.Field ? err.Field : vcodec_jpeg_reason_name(build_ret),
                     err.Value, build_ret, vcodec_jpeg_reason_name(build_ret),
                     err.Reg, err.SubCode, frame, slot, (unsigned)write_table.Count,
                     in->stream_bytes, tag);
      }
      return rejected;
   }

   /* 码流缺 EOI：库已在余量里补了 FF D9（每解码器只写第一次）。 */
   if (out.EoiAppended != 0u && VideoLogOnce(log, JPEG_LOG_END_EOI)) {
      DebugPrintf("video: %s jpeg appends the end-of-image marker (object=%s "
                  "field=stream.eoi value=1 frame=%u slot=%u length=%u)%s\n",
                  n.end, n.object, frame, slot, in->stream_bytes, tag);
   }

   /* 4:0:0 图：硬件只写亮度，色度平面在这里填成 0x80。填充排在 sync_before
    * 之前（见本节开头的次序说明）；失败时不提交。 */
   if (out.Gray != 0u && sink->chroma_fill(sink->ctx) != 0) {
      if (VideoLogOnce(log, JPEG_LOG_END_CHROMA)) {
         DebugPrintf("video: %s FAIL object=%s field=chromaFill value=failed "
                     "frame=%u slot=%u (the 4:0:0 image's chroma plane is not "
                     "filled; the frame is not submitted)%s\n", n.end, n.object,
                     frame, slot, tag);
      }
      return outcome(VIDEO_DEC_FAILED, "chroma-fill", 0u);
   }

   /* 提交与收尾：sync_before → submit → sync_after → record。没有 P010 转换，也
    * 没有原生布局的拷贝。 */
   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, JPEG_LOG_END_SUBMIT, tag, &target, 8u,
      &next_fence, NULL, &post);
   if (so != VIDEO_SUBMIT_OK)
      return outcome_of_submit(so, next_fence);

   if (VideoLogOnce(log, JPEG_LOG_END_DONE)) {
      DebugPrintf("video: %s jpeg decoder slot=%u frame=%u fence=%llu entries=%u "
                  "stream=%u outputFormat=%u gray=%u\n", n.end, slot, frame,
                  (unsigned long long)next_fence, (unsigned)write_table.Count,
                  in->stream_bytes, target.dxgi, out.Gray);
   }
   return outcome_of_post(post, next_fence);
}

/* 结束帧的 JPEG 外壳：库没有跨帧状态，失败不置等待，外壳只把主体的结果交回。 */
static VideoCoreDecOutcome
core_end_frame_jpeg(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   return core_end_frame_jpeg_body(core, b, in, sink);
}

VideoCoreDecOutcome
VideoCoreDecEndFrame(VideoCoreDecoder *core, const VideoCoreFrameIn *in,
                     const VideoCoreFrameSink *sink)
{
   SubmitBindings b;
   if (!core || !in || !sink || !sink->target || !VideoCoreDecBindings(core, &b)) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s REJECT object=%s field=decoder value=%p "
                     "(decoder blocks not built)\n", names_of(core).end,
                     names_of(core).object, (void *)core);
      }
      return outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   }
   if (!core->fmt && (codec_is_vp9(core->codec) || codec_is_hevc(core->codec) ||
                      codec_is_av1(core->codec) || codec_is_legacy(core->codec))) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s REJECT object=%s field=format state value=NULL "
                     "codec=%u frame=%u\n", names_of(core).end,
                     names_of(core).object, core->codec, in->frame);
      }
      return outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   }

   if (codec_is_vp9(core->codec))
      return core_end_frame_vp9(core, b, in, sink);
   if (codec_is_hevc(core->codec))
      return core_end_frame_hevc(core, b, in, sink);
   if (codec_is_av1(core->codec))
      return core_end_frame_av1(core, b, in, sink);
   if (codec_is_legacy(core->codec))
      return core_end_frame_legacy(core, b, in, sink);
   if (codec_is_jpeg(core->codec))
      return core_end_frame_jpeg(core, b, in, sink);
   return core_end_frame_h264(core, b, in, sink);
}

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
