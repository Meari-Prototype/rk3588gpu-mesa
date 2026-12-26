/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_priv.h --
 *    解码器公共层（rkvcore）的内部头，只给本库的八个 .cpp 包含：vcore_decode.cpp
 *    （建与拆、提交绑定与选槽、一帧的收尾、换句柄与表面改记）、
 *    vcore_decode_endframe.cpp（结束帧按格式分派）与六个格式文件
 *    vcore_decode_{h264,hevc,vp9,av1,legacy,jpeg}.cpp（各格式的结束帧）。对外接口
 *    仍只在 vcore_decode.h；单测与本库的使用方不包含本头。
 *
 *    内容按 vcore_decode.cpp 原来的次序原样搬来：包含次序、三条 using、写日志的两个
 *    局部宏、"各格式的跨帧状态"一节与 enum CorePost，再加 28 个公共工具（格式文件与
 *    分派要用的）与 6 个结束帧入口的原型。rkvcore 是静态库，链进 d3d10umd、d3d12 等
 *    多个 DLL：这 34 个函数由文件内 static 改成外部链接，名字放在具名命名空间
 *    rkvcore_dec 里，不进全局命名空间；本头末尾的 using namespace 让八个 .cpp 里的
 *    调用照原样写。
 *
 *    分派单独成文件是为了不成环：vcore_decode.cpp 不调格式文件，格式文件只调
 *    vcore_decode.cpp，分派调两边。
 */
// 文档：VID-D11V-CORE

#pragma once

/* <windows.h>：契约头与 dxva.h 的基本类型（调用方已包含时无影响）。 */
#include <windows.h>

#include "vcore_decode.h"
#include "VideoCaps.h"
#include "VideoFormat.h"
#include "VideoFormatLayout.h"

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

namespace rkvcore_dec {

/* vcore_decode.cpp 的"接点表的取用"一节 */
void *
core_map(VideoCoreDecoder *core, void *res, uint32_t usage, uint64_t bytes,
         void **transfer);
void
core_unmap_buffer(VideoCoreDecoder *core, void *transfer);
uint64_t
core_fence_read(VideoCoreDecoder *core, void *node);
int
core_cpu_wait(VideoCoreDecoder *core, void *node, uint64_t point,
              const VideoCoreLostSink *lost, const char *where);
int
core_bindings_wait(VideoCoreDecoder *core, const SubmitBindings *b, uint64_t point,
                   const VideoCoreLostSink *lost, const char *where);
void
core_node_bindings(VideoCoreDecoder *core, void *node, SubmitBindings *out);
/* vcore_decode.cpp 的"日志"一节 */
void
core_log(VideoCoreDecoder *core, const char *format, ...);
int
core_log_slot(VideoCoreDecoder *core, unsigned *counter);
/* vcore_decode.cpp 的"小工具"一节 */
const VideoCoreDecNames &
names_of(const VideoCoreDecoder *core);
bool
codec_is_vp9(uint32_t codec);
bool
codec_is_av1(uint32_t codec);
bool
codec_is_hevc(uint32_t codec);
bool
codec_is_legacy(uint32_t codec);
bool
codec_is_jpeg(uint32_t codec);
const char *
legacy_end_tag(uint32_t codec);
const char *
legacy_reason_name(uint32_t codec, uint32_t code);
uint32_t
cap32(uint64_t v);
uint64_t
core_colmv_size(uint32_t width, uint32_t height, uint32_t seg_height, uint32_t frame);
void
core_lost(const VideoCoreFrameSink *sink, uint64_t fence_value, uint32_t nt,
          const char *reason);
VideoCoreDecOutcome
outcome(VideoCoreDecResult r, const char *stage, uint64_t fence);
/* vcore_decode.cpp 的"块的建与放"一节 */
int
core_alloc_block(VideoCoreDecoder *core, uint64_t bytes, VideoCoreBlock *b,
                 const char *object);
int
core_vp9_ctx_init(VideoCoreDecoder *core, const char *where);
/* vcore_decode.cpp 的"旧格式（VDPU121 六行）的两个入口"一节 */
uint32_t
core_colmv_gpu(VideoCoreDecoder *core, uint32_t index, uint64_t need_bytes);
/* vcore_decode.cpp 的"灰色错误参考面"一节 */
int
core_gray_build(VideoCoreDecoder *core, uint32_t bit_depth);
/* vcore_decode.cpp 的"一帧的收尾"一节 */
CorePost
core_after_decode(VideoCoreDecoder *core, SubmitBindings *b,
                  const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                  const VideoCoreTarget *target, uint32_t src_bits, uint64_t fence,
                  const VideoCoreNativeSrc *native, const char *tag,
                  bool pre_waited = false, int pre_wait_rc = 0);
VideoSubmitOutcome
core_finish(VideoCoreDecoder *core, SubmitBindings *b, const VideoCoreFrameIn *in,
            const VideoCoreFrameSink *sink, const RKG_VID_SUB_PRIV *table,
            uint32_t *log_mask, uint32_t log_bit, const char *tag,
            const VideoCoreTarget *target, uint32_t src_bits, uint64_t *out_fence,
            const VideoCoreNativeSrc *native, CorePost *out_post);
VideoCoreDecOutcome
outcome_of_submit(VideoSubmitOutcome so, uint64_t fence);
VideoCoreDecOutcome
outcome_of_post(CorePost post, uint64_t fence);
/* vcore_decode_h264.cpp */
VideoCoreDecOutcome
core_end_frame_h264(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink);
/* vcore_decode_hevc.cpp */
VideoCoreDecOutcome
core_end_frame_hevc(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink);
/* vcore_decode_vp9.cpp */
VideoCoreDecOutcome
core_end_frame_vp9(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink);
/* vcore_decode_av1.cpp */
VideoCoreDecOutcome
core_end_frame_av1(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink);
/* vcore_decode_legacy.cpp */
VideoCoreDecOutcome
core_end_frame_legacy(VideoCoreDecoder *core, SubmitBindings &b,
                      const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink);
/* vcore_decode_jpeg.cpp */
VideoCoreDecOutcome
core_end_frame_jpeg(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink);

}  /* namespace rkvcore_dec */

using namespace rkvcore_dec;
