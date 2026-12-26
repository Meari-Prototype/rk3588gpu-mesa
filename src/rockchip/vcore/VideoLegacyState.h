/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoLegacyState.h --
 *    VDPU121 的三种旧格式（MPEG-1/2、MPEG-4 Part 2、VP8）解码器状态的纯逻辑。
 *    入口（解码器公共层 vcore_decode.cpp 的建块与 vcore_decode_legacy.cpp 的结束帧，
 *    D3D11 与 D3D9 两侧共用）用本头做六件事：
 *      1. 一帧的缓冲集合核对：三种格式各一份规则（LegacyBufferSetRule），判定
 *         本身是共用的 CheckBufferSet（VideoDecoderState.h）。MPEG 系的片控制
 *         一帧一项 DXVA_SliceInfo、上限 544，量化矩阵可缺、至多一份；VP8 的片
 *         控制恰 1 项 DXVA_Slice_VPx_Short，没有量化矩阵，交了按 QUANT_MATRIX
 *         拒（VP8 的 DXVA 规范没有量化矩阵缓冲，收到说明宿主走错了格式）。
 *      2. 图像参数的读取：当前与参考表面号、关键帧、N-VOP、帧宽高与表面号越界，
 *         三种格式各一个读取函数，归一成一份 LegacyPicInfo；字段名按格式另给
 *         （日志按"对象、字段、取值"写）。
 *      3. 库的 128 项表面表：就是寄存器库的 VCODEC_VDPU121_SURFACE[128]，不在
 *         本头另立镜像。项里的 Luma 是按 DXVA 表面号的原生缓冲的 32 位地址
 *         （不是应用表面的亮度地址），MPEG-4 另记 VopType（作业提交成功之后由
 *         结束帧记入，供后续帧读参考表面的 VopType）。清项有两支：按 Luma 清
 *         与四种已上板格式共用的口径一致；按号 forget 供应用销毁输出视图或
 *         解码目标时用——旧格式的表项存的是原生块地址，按应用表面的亮度地址
 *         清不到，必须按号清，原生块保留（同一号复用时下一帧作当前帧整块重写）。
 *      4. "等关键帧"：提交失败、拒绝或设备丢失后置位；等待中只收关键帧，收到
 *         后清除。状态机用 VideoDecoderState.h 的 RecoveryWait（四种已上板格式
 *         共用）。旧格式恢复不需要重写缺省表或清跨帧状态：库的状态只在成功时
 *         更新（MPEG-1/2 的量化表），VP8 的分段图由库在关键帧整块清 0。
 *      5. 各块大小：按表面号的原生缓冲、VP8 的分段图、MPEG-4 的直接模式缓冲与
 *         作业槽辅助块，全部调 vcodec_vdpu121_layout 取它的出参，不在本头另写
 *         算式；布局层的拒绝（宽高越出 48～1920 × 48～1088）原样透传原因码。
 *      6. 组库输入：PrepareMpeg2Build、PrepareMpeg4Build、PrepareVp8Build 由本
 *         帧的 DXVA 结构、码流块与辅助块的地址、表面表与解码器级块填寄存器库
 *         的三个 BUILD_IN。MPEG-1/2 的 Mode 按解码器的 profile 映射。
 *
 *    码流口径（三种格式相同）：D3D11 与 D3D9 两侧都把整份码流缓冲原样复制到
 *    作业槽码流块的偏移 0，Prepare* 的 streamGpu/streamCpu 是码流块的地址，
 *    streamLength 是本帧复制的字节数；片位置相对码流缓冲起点，不改。GPU 地址
 *    要 8 字节对齐（页对齐的块自然满足）；辅助块的地址要 64 字节对齐。
 *
 *    依赖：标准头、<windows.h>、<dxva.h>、主仓库 driver/ 的 rk3588gpu_wddm.h
 *    与寄存器库的公开头（vcodec_vdpu121.h 与三个格式的头，纯 C，头不带
 *    extern "C"）、VideoDecoderState.h（表面号的个数与上限、缓冲集合核对、
 *    "等关键帧"的状态机）、VideoCaps.h（Codec 枚举与 CodecIsVdpu121）。dxva.h
 *    与库的头都用到 <windows.h> 的基本类型，故本头自己先包含 <windows.h>，避免
 *    extern "C" 把 windows.h 包进 C 链接；dxva.h 的包含宏照 VideoCaps.h，跳过
 *    本头用不到的三段；契约头先按 C++ 处理（它只有结构、常量与内联判定），再
 *    让库的头按 C 链接包含进来，C++ 直接包含会得到 C++ 名修饰。不引 WDK 的
 *    d3d10umddi.h：DDI 的缓冲类型按原值写出并注明出处，接线时用 static_assert
 *    对齐（先例 VideoCaps.cpp）。
 *
 *    本头不分配、不写日志、没有全局可写状态，可重入；判定只在成功时改调用方
 *    给的表面号表与"等关键帧"状态，出错时出参给出原因与取值。
 */
// 文档：VID-D11V-LEGCY
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <windows.h>

/* 解码段（__DIRECTX_VA_DECODER__）保留，其余三段跳过（写法照 VideoCaps.h：
 * 其中 DXVAColorMask 用负值左移，clang-cl 在 C++ 下判为非常量表达式）。 */
#define __DIRECTX_VA_SAMPLEFORMAT__
#define __DIRECTX_VA_DEINTERLACE__
#define __DIRECTX_VA_PROCAMPCONTROL__
#define __DIRECTX_VA_CERTOUTPUTPROTECT__
#include <dxva.h>

/* 契约头先按 C++ 处理（它只有结构、常量与内联判定），再让库的头按 C 链接
 * 包含进来：库是纯 C，头不带 extern "C"，C++ 直接包含会得到 C++ 名修饰。 */
#include "rk3588gpu_wddm.h"
#ifdef __cplusplus
extern "C" {
#endif
#include "vcodec_vdpu121.h"
#include "vcodec_mpeg2.h"
#include "vcodec_mpeg4.h"
#include "vcodec_vp8.h"
#ifdef __cplusplus
}
#endif

/* 三种格式共用的表面号个数与上限、缓冲类型与缓冲集合核对、"等关键帧"的
 * 状态机。 */
#include "VideoDecoderState.h"

/* Codec 枚举：三种旧格式各一行，解码器的 profile 决定 Mode 与按格式分支。 */
#include "VideoCaps.h"

namespace d3d10umd_vidlegacy {

/* 表面号的个数与上限是共用的一对（VideoDecoderState.h），这里只引名字。 */
using d3d10umd_viddec::SURFACE_COUNT;
using d3d10umd_viddec::SURFACE_INDEX_MAX;

using d3d10umd_vidcaps::Codec;

/* ------------------------------------------------------------------ */
/* 1. 一帧的缓冲集合规则                                               */
/* ------------------------------------------------------------------ */

/* MPEG 系每帧的片控制项数上限：1920 × 1088 的一幅图有 68 个宏块行，每行至多
 * 8 片，上限 544。VP8 的片控制一帧恰 1 项。 */
enum { LEGACY_SLICE_MAX_MPEG = 544u };

/* 一种旧格式一帧的缓冲规则。MPEG-1、MPEG-2 与 MPEG-2 and 1 用同一套 DXVA 1.0
 * 结构（DXVA_PictureParameters、DXVA_QmatrixData、DXVA_SliceInfo）；MPEG-4 的
 * 图像参数换成 DXVA_PicParams_MPEG4_PART2，量化矩阵与片控制同 MPEG 系；VP8 的
 * 图像参数是 DXVA_PicParams_VP8、片控制是 DXVA_Slice_VPx_Short、没有量化矩阵。
 * 只对六种旧格式调用；其它格式回全 0 的规则（任何图像参数都过不了大小核对）。
 * 片控制交了多份：MPEG 系按 SLICE_CONTROL_MISSING 报（照 H.264 的口径），VP8
 * 按 SLICE_CONTROL_COUNT 报（照 VP9 的口径：VP8 与 VP9 用同一份 DXVA_VPx 规范）。 */
inline d3d10umd_viddec::BufferSetRule
LegacyBufferSetRule(Codec codec)
{
   d3d10umd_viddec::BufferSetRule r;
   memset(&r, 0, sizeof(r));
   if (!d3d10umd_vidcaps::CodecIsVdpu121(codec))
      return r;
   if (codec == d3d10umd_vidcaps::CODEC_VP8) {
      r.picSize = (uint32_t)sizeof(DXVA_PicParams_VP8);
      r.qmSize = 0u;
      r.sliceUnit = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
      r.sliceMax = 1u;
      r.sliceManyIsCount = true;
      return r;
   }
   if (codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
       codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP)
      r.picSize = (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2);
   else
      r.picSize = (uint32_t)sizeof(DXVA_PictureParameters);
   r.qmSize = (uint32_t)sizeof(DXVA_QmatrixData);
   r.sliceUnit = (uint32_t)sizeof(DXVA_SliceInfo);
   r.sliceMax = LEGACY_SLICE_MAX_MPEG;
   r.sliceManyIsCount = false;
   return r;
}

/* 缓冲类型、BufferItem、BufferSetStatus 与 BufferSetCheck 是共用的；MPEG-4 与
 * MPEG 系收图像参数、量化矩阵（可缺）、片控制与码流四类，VP8 收三类（没有
 * 量化矩阵）。 */
using d3d10umd_viddec::DecoderBufferType;
using d3d10umd_viddec::BUFFER_UNKNOWN;
using d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS;
using d3d10umd_viddec::BUFFER_MACROBLOCK_CONTROL;
using d3d10umd_viddec::BUFFER_RESIDUAL_DIFFERENCE;
using d3d10umd_viddec::BUFFER_DEBLOCKING_CONTROL;
using d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX;
using d3d10umd_viddec::BUFFER_SLICE_CONTROL;
using d3d10umd_viddec::BUFFER_BITSTREAM;
using d3d10umd_viddec::BUFFER_MOTION_VECTOR;
using d3d10umd_viddec::BUFFER_FILM_GRAIN;
using d3d10umd_viddec::BUFFER_HUFFMAN_TABLE;
using d3d10umd_viddec::BufferItem;
using d3d10umd_viddec::BufferSetStatus;
using d3d10umd_viddec::BUFFERSET_OK;
using d3d10umd_viddec::BUFFERSET_PIC_PARAMS_MISSING;
using d3d10umd_viddec::BUFFERSET_PIC_PARAMS_SIZE;
using d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_MISSING;
using d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_SIZE;
using d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_COUNT;
using d3d10umd_viddec::BUFFERSET_BITSTREAM_MISSING;
using d3d10umd_viddec::BUFFERSET_BITSTREAM_EMPTY;
using d3d10umd_viddec::BUFFERSET_QUANT_MATRIX_MANY;
using d3d10umd_viddec::BUFFERSET_QUANT_MATRIX_SIZE;
using d3d10umd_viddec::BUFFERSET_TYPE_UNSUPPORTED;
using d3d10umd_viddec::BUFFERSET_QUANT_MATRIX;
using d3d10umd_viddec::BufferSetCheck;
using d3d10umd_viddec::BufferSetFieldText;

/* 按本格式的规则核一帧收到的缓冲集合（逐描述的清单由调用方拼，提交路径按
 * FrameBuffers 记账拼）。 */
inline BufferSetCheck
CheckLegacyBufferSet(const BufferItem *items, uint32_t count, Codec codec)
{
   return d3d10umd_viddec::CheckBufferSet(items, count, LegacyBufferSetRule(codec));
}

/* ------------------------------------------------------------------ */
/* 2. 图像参数的读取                                                   */
/* ------------------------------------------------------------------ */

/* 三种格式的图像参数归一成这一份。MPEG 系与 MPEG-4 的参考槽是前向、后向两个
 * （refs[2] 不用）；VP8 的三个参考缓冲没有前后之分，按 alt、gld、lst 的次序记
 * refs[0..2]。 */
enum { LEGACY_REF_COUNT = 3u };

struct LegacyPicInfo {
   uint32_t curr;                   /* 当前帧的表面号 */
   bool     currValid;              /* 号在界内：MPEG 系 < 128，VP8 Index7Bits 非 127 */
   uint32_t refs[LEGACY_REF_COUNT]; /* 参考表面号 */
   bool     refValid[LEGACY_REF_COUNT];
   bool     keyframe;               /* 关键帧：MPEG 系 bPicIntra = 1；MPEG-4
                                       vop_coding_type = 0；VP8 frame_type = 0 */
   bool     nvop;                   /* MPEG-4 的 vop_coded = 0：不调库，由结束帧
                                       把前向参考的原生块拷到当前号；其它格式恒假 */
   uint32_t width;                  /* 帧宽（像素）：MPEG 系 (宏块行宽 + 1) × 16；
                                       MPEG-4 与 VP8 直接给像素 */
   uint32_t height;
   uint32_t keyValue;               /* 关键帧字段的取值（等关键帧拒绝行写取值用） */
};

/* MPEG-1、MPEG-2 与 MPEG-2 and 1 共用：DXVA_PictureParameters 的表面号是 WORD，
 * 0xFFFF 表示没有这个参考（≥ 128 都视为无效）。关键帧按 bPicIntra；N-VOP 是
 * MPEG-4 的概念，这里恒假。 */
inline LegacyPicInfo
MpegPicInfo(const DXVA_PictureParameters &pp)
{
   LegacyPicInfo p;
   memset(&p, 0, sizeof(p));
   p.curr = pp.wDecodedPictureIndex;
   p.currValid = pp.wDecodedPictureIndex < SURFACE_COUNT;
   p.refs[0] = pp.wForwardRefPictureIndex;
   p.refValid[0] = pp.wForwardRefPictureIndex < SURFACE_COUNT;
   p.refs[1] = pp.wBackwardRefPictureIndex;
   p.refValid[1] = pp.wBackwardRefPictureIndex < SURFACE_COUNT;
   p.keyframe = pp.bPicIntra == 1u;
   p.keyValue = pp.bPicIntra;
   p.width = ((uint32_t)pp.wPicWidthInMBminus1 + 1u) * 16u;
   p.height = ((uint32_t)pp.wPicHeightInMBminus1 + 1u) * 16u;
   return p;
}

/* MPEG-4 Part 2（Simple 与 Advanced Simple 共用）：关键帧按 vop_coding_type = 0
 * （I-VOP），N-VOP 按 vop_coded = 0；vop_coding_type = 3（S-VOP）不是关键帧，
 * 由寄存器库按 VOP 类型拒绝。 */
inline LegacyPicInfo
Mpeg4PicInfo(const DXVA_PicParams_MPEG4_PART2 &pp)
{
   LegacyPicInfo p;
   memset(&p, 0, sizeof(p));
   p.curr = pp.wDecodedPictureIndex;
   p.currValid = pp.wDecodedPictureIndex < SURFACE_COUNT;
   p.refs[0] = pp.wForwardRefPictureIndex;
   p.refValid[0] = pp.wForwardRefPictureIndex < SURFACE_COUNT;
   p.refs[1] = pp.wBackwardRefPictureIndex;
   p.refValid[1] = pp.wBackwardRefPictureIndex < SURFACE_COUNT;
   p.keyframe = pp.vop_coding_type == 0u;
   p.keyValue = pp.vop_coding_type;
   p.nvop = pp.vop_coded == 0u;
   p.width = pp.vop_width;
   p.height = pp.vop_height;
   return p;
}

/* VP8：表面号是 DXVA_PicEntry_VPx 的 Index7Bits（7 位），127 是 DXVA 约定的
 * 无效号（bPicEntry 为 0xFF 或 0x7F，两种写法同判）；frame_type 为 0 是关键帧
 * （DXVA 的位域，与 VP8 规范同义）。 */
inline LegacyPicInfo
Vp8PicInfo(const DXVA_PicParams_VP8 &pp)
{
   LegacyPicInfo p;
   memset(&p, 0, sizeof(p));
   p.curr = pp.CurrPic.Index7Bits;
   p.currValid = pp.CurrPic.Index7Bits != SURFACE_INDEX_MAX;
   p.refs[0] = pp.alt_fb_idx.Index7Bits;
   p.refValid[0] = pp.alt_fb_idx.Index7Bits != SURFACE_INDEX_MAX;
   p.refs[1] = pp.gld_fb_idx.Index7Bits;
   p.refValid[1] = pp.gld_fb_idx.Index7Bits != SURFACE_INDEX_MAX;
   p.refs[2] = pp.lst_fb_idx.Index7Bits;
   p.refValid[2] = pp.lst_fb_idx.Index7Bits != SURFACE_INDEX_MAX;
   p.keyframe = pp.frame_type == 0u;
   p.keyValue = pp.frame_type;
   p.width = pp.width;
   p.height = pp.height;
   return p;
}

/* 日志的字段名（按"对象、字段、取值"写）。当前号与参考号按格式取 DXVA 的
 * 字段名；等关键帧拒绝的字段是 wait-key，取值是本帧关键帧字段的值（value），
 * 字段本身的旧名按 LegacyKeyframeFieldText 写。 */
inline const char *
LegacyCurrFieldText(Codec codec)
{
   return codec == d3d10umd_vidcaps::CODEC_VP8 ? "CurrPic.Index7Bits"
                                               : "wDecodedPictureIndex";
}

inline const char *
LegacyRefFieldText(Codec codec, uint32_t slot)
{
   if (codec == d3d10umd_vidcaps::CODEC_VP8) {
      return slot == 0u ? "alt_fb_idx" : slot == 1u ? "gld_fb_idx" : "lst_fb_idx";
   }
   return slot == 0u ? "wForwardRefPictureIndex" : "wBackwardRefPictureIndex";
}

inline const char *
LegacyKeyframeFieldText(Codec codec)
{
   if (codec == d3d10umd_vidcaps::CODEC_VP8)
      return "frame_type";
   if (codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
       codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP)
      return "vop_coding_type";
   return "bPicIntra";
}

/* ------------------------------------------------------------------ */
/* 3. 库的 128 项表面表                                                 */
/* ------------------------------------------------------------------ */

/* 表面号表就是寄存器库的 128 项 VCODEC_VDPU121_SURFACE，不在本头另立镜像：
 * Luma 是这一号的原生缓冲的 32 位 GPU 地址（0 = 这个号没有块），MPEG-4 的
 * VopType 是最近一次解进这块的 vop_coding_type。 */
typedef VCODEC_VDPU121_SURFACE LegacySurfaces[VCODEC_VDPU121_MAX_SURFACES];

enum LegacySurfaceStatus {
   LEGACY_SURFACE_OK,
   LEGACY_SURFACE_BAD_INDEX, /* 表面号 ≥ 128 */
   LEGACY_SURFACE_NO_LUMA,   /* 块地址为 0：Luma 0 的语义是这一号没有块 */
};

struct LegacySurfaceWrite {
   LegacySurfaceStatus status;
   uint32_t            index;
};

/* 把当前号的 Luma 记成这一号的原生块地址（提交成功之后由结束帧调）。VopType
 * 一并清 0：MPEG-4 在同一处再调 LegacySurfaceRecordVopType 记本帧的类型，其它
 * 格式不用这一项。 */
inline LegacySurfaceWrite
LegacySurfaceRecord(LegacySurfaces &t, uint32_t index, uint32_t lumaGpu)
{
   LegacySurfaceWrite w;
   w.index = index;
   w.status = LEGACY_SURFACE_OK;
   if (index >= SURFACE_COUNT) {
      w.status = LEGACY_SURFACE_BAD_INDEX;
      return w;
   }
   if (lumaGpu == 0u) {
      w.status = LEGACY_SURFACE_NO_LUMA;
      return w;
   }
   t[index].Luma = lumaGpu;
   t[index].VopType = 0u;
   return w;
}

/* MPEG-4 的 VopType 记录：作业提交成功之后由结束帧把库出参的 VopType 记到当前
 * 表面号，供后续帧读参考表面的 VopType（寄存器 136 的 PREV_PIC_TYPE）。回
 * false 表示表面号越界。 */
inline bool
LegacySurfaceRecordVopType(LegacySurfaces &t, uint32_t index, uint8_t vopType)
{
   if (index >= SURFACE_COUNT)
      return false;
   t[index].VopType = vopType;
   return true;
}

/* 按 Luma 地址清项：把 Luma 等于 luma 的项整项清 0，清掉的号依次写进 cleared
 * （容量 SURFACE_COUNT），回清掉的项数。旧格式的一个号一块，同一地址至多记在
 * 一个号上；逐项清到底与四种已上板格式共用的 SurfaceClearLuma 同一口径。 */
inline uint32_t
LegacySurfaceClearLuma(LegacySurfaces &t, uint32_t luma, uint32_t *cleared)
{
   uint32_t n = 0u;
   for (uint32_t i = 0; i < SURFACE_COUNT; ++i) {
      if (t[i].Luma == 0u || t[i].Luma != luma)
         continue;
      memset(&t[i], 0, sizeof(t[i]));
      cleared[n++] = i;
   }
   return n;
}

/* 按号清项（forget）：应用销毁这一号的输出视图或解码目标时调用。旧格式的表项
 * 存的是原生块地址，按应用表面的亮度地址清不到，所以按号清。表项整项清 0，
 * 原生块保留：它的内容只被本解码器的表面表引用，同一号复用时下一帧作当前帧
 * 整块重写。回 false 表示本来没有块或号越界。 */
inline bool
LegacySurfaceForget(LegacySurfaces &t, uint32_t index)
{
   if (index >= SURFACE_COUNT || t[index].Luma == 0u)
      return false;
   memset(&t[index], 0, sizeof(t[index]));
   return true;
}

/* ------------------------------------------------------------------ */
/* 4. 等关键帧                                                         */
/* ------------------------------------------------------------------ */

/* 提交失败、拒绝或设备丢失之后，这一帧没有解出来，引用它的后续帧不可信；
 * 旧格式的恢复点是关键帧。等待用 VideoDecoderState.h 的 RecoveryWait，这里只
 * 给各格式的关键帧判定。与 VP9、AV1 不同，旧格式恢复不做重写缺省表与清跨帧
 * 状态两个动作：MPEG-1/2 的量化表状态由库只在成功时更新，失败后的状态仍是
 * 上一个成功帧的；VP8 的分段图由库在关键帧整块清 0；MPEG-4 没有跨帧状态。 */
using d3d10umd_viddec::RecoveryWait;
using d3d10umd_viddec::RecoveryWaitInit;
using d3d10umd_viddec::RecoveryWaitMarkFailed;

enum LegacyAdmitStatus {
   LEGACY_ADMIT_OK,               /* 不在等待中，仍然出表 */
   LEGACY_ADMIT_KEYFRAME_RECOVER, /* 等待中且本帧是关键帧：清除等待 */
   LEGACY_ADMIT_NOT_KEYFRAME,     /* 等待中但本帧不是关键帧：拒绝 */
};

struct LegacyFrameAdmit {
   LegacyAdmitStatus status;
   uint32_t          value; /* 拒绝时关键帧字段的取值（bPicIntra / vop_coding_type / frame_type） */
};

/* 收帧判定。未等待时照收；等待时只收关键帧，收到后清除等待。本帧若随后提交
 * 失败，提交路径再调 RecoveryWaitMarkFailed 置位。 */
inline LegacyFrameAdmit
LegacyAdmit(RecoveryWait &w, const LegacyPicInfo &pic)
{
   LegacyFrameAdmit a;
   a.value = pic.keyValue;
   const d3d10umd_viddec::RecoveryAdmit r =
      d3d10umd_viddec::RecoveryWaitAdmit(w, pic.keyframe);
   a.status = r == d3d10umd_viddec::RECOVERY_ADMIT_OK      ? LEGACY_ADMIT_OK
            : r == d3d10umd_viddec::RECOVERY_ADMIT_RECOVER ? LEGACY_ADMIT_KEYFRAME_RECOVER
                                                           : LEGACY_ADMIT_NOT_KEYFRAME;
   return a;
}

/* 按本帧的图像参数判定的三个重载：格式由结构类型定。 */
inline LegacyFrameAdmit
LegacyAdmit(RecoveryWait &w, const DXVA_PictureParameters &pp)
{
   return LegacyAdmit(w, MpegPicInfo(pp));
}

inline LegacyFrameAdmit
LegacyAdmit(RecoveryWait &w, const DXVA_PicParams_MPEG4_PART2 &pp)
{
   return LegacyAdmit(w, Mpeg4PicInfo(pp));
}

inline LegacyFrameAdmit
LegacyAdmit(RecoveryWait &w, const DXVA_PicParams_VP8 &pp)
{
   return LegacyAdmit(w, Vp8PicInfo(pp));
}

/* 等待中拒绝非关键帧的原因字段；取值用 LegacyFrameAdmit 的 value，关键帧字段
 * 本身的名字按格式另取（LegacyKeyframeFieldText）。 */
inline const char *
LegacyAdmitFieldText(void)
{
   return "wait-key";
}

/* ------------------------------------------------------------------ */
/* 5. 各块大小                                                         */
/* ------------------------------------------------------------------ */

/* 作业槽辅助块的大小：MPEG-1/2 的量化表 256、MPEG-4 的量化表 128、VP8 的概率
 * 表 1,208 字节都放偏移 0，同一解码器的多个在途帧各用各的槽，一档取 4,096；
 * 64 字节对齐由块的分配保证。 */
enum { LEGACY_AUX_SIZE = 4096u };
static_assert(LEGACY_AUX_SIZE >= VCODEC_MPEG2_QTABLE_SIZE &&
              LEGACY_AUX_SIZE >= VCODEC_MPEG4_QTABLE_SIZE &&
              LEGACY_AUX_SIZE >= VCODEC_VP8_PROBS_SIZE,
              "LEGACY_AUX_SIZE 放不下三种格式各自的量化表与概率表");

struct LegacyBlockSizes {
   uint32_t frameSize;    /* 按表面号的原生缓冲（每号一块） */
   uint32_t segmapSize;   /* VP8 的分段图（解码器级一块）；其它格式为 0 */
   uint32_t directMvSize; /* MPEG-4 的直接模式缓冲（解码器级一块）；其它格式为 0 */
   uint32_t auxSize;      /* 作业槽辅助块 */
};

enum LegacyBlocksStatus {
   LEGACY_BLOCKS_OK,
   LEGACY_BLOCKS_REJECTED, /* 布局层拒绝：宽高越出 48～1920 × 48～1088 */
};

struct LegacyBlocksResult {
   LegacyBlocksStatus status;
   LegacyBlockSizes   sizes;
   uint32_t           code; /* 拒绝时布局层的 VCODEC_VDPU121_REJ_* 值 */
};

/* 算三种旧格式的块大小。width、height 是这一帧的像素尺寸；原生块与辅助块三种
 * 格式同算式，分段图只有 VP8 用、直接模式缓冲只有 MPEG-4 用，其余格式这两项
 * 为 0。布局层的拒绝（VCODEC_VDPU121_REJ_SIZE）原样透传原因码，调用方按宽高
 * 写日志的取值。 */
inline LegacyBlocksResult
LegacyBlockSizes(Codec codec, uint32_t width, uint32_t height)
{
   LegacyBlocksResult r;
   memset(&r, 0, sizeof(r));
   r.code = VCODEC_VDPU121_OK;

   VCODEC_VDPU121_LAYOUT l;
   const uint32_t code = vcodec_vdpu121_layout(width, height, &l);
   if (code != VCODEC_VDPU121_OK) {
      r.status = LEGACY_BLOCKS_REJECTED;
      r.code = code;
      return r;
   }
   r.status = LEGACY_BLOCKS_OK;
   r.sizes.frameSize = l.FrameSize;
   r.sizes.segmapSize = codec == d3d10umd_vidcaps::CODEC_VP8 ? l.SegmapSize : 0u;
   r.sizes.directMvSize =
      (codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
       codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP) ? l.DirectMvSize : 0u;
   r.sizes.auxSize = LEGACY_AUX_SIZE;
   return r;
}

/* ------------------------------------------------------------------ */
/* 6. 组库输入                                                         */
/* ------------------------------------------------------------------ */

/* MPEG-1/2 的模式：MPEG2_VLD、MPEG1_VLD 与 MPEG2and1_VLD 三种 profile 各对应
 * 一个。BOTH 表示 MPEG-2 与 MPEG-1 两种 GUID 共用一份入口路径，MPEG-1 还是
 * MPEG-2 由库按 PCE 的 picture_structure 判。 */
inline uint32_t
LegacyMpeg2Mode(Codec codec)
{
   if (codec == d3d10umd_vidcaps::CODEC_MPEG1)
      return VCODEC_MPEG2_MODE_MPEG1;
   if (codec == d3d10umd_vidcaps::CODEC_MPEG2AND1)
      return VCODEC_MPEG2_MODE_BOTH;
   return VCODEC_MPEG2_MODE_MPEG2;
}

/* MPEG-1/2 一帧的库输入：结构与片表由调用方从解码缓冲原样转交；qm 是本帧的
 * 量化矩阵缓冲，本帧没交时为 NULL（矩阵跨帧持久，不交就沿用）；qtableGpu 与
 * qtableCpu 是本作业槽辅助块里的 256 字节量化表。 */
inline VCODEC_MPEG2_BUILD_IN
PrepareMpeg2Build(Codec codec, const DXVA_PictureParameters &pp,
                  const DXVA_QmatrixData *qm, const DXVA_SliceInfo *slices,
                  uint32_t sliceCount, uint32_t streamGpu, uint32_t streamLength,
                  const VCODEC_VDPU121_SURFACE *surfaces, uint32_t qtableGpu,
                  uint8_t *qtableCpu)
{
   VCODEC_MPEG2_BUILD_IN in;
   memset(&in, 0, sizeof(in));
   in.Pp = &pp;
   in.Qm = qm;
   in.Slices = slices;
   in.SliceCount = sliceCount;
   in.Mode = LegacyMpeg2Mode(codec);
   in.StreamGpu = streamGpu;
   in.StreamLength = streamLength;
   in.Surfaces = surfaces;
   in.QtableGpu = qtableGpu;
   in.QtableCpu = qtableCpu;
   in.ResvStart = 0u;
   in.ResvSize = 0u;
   return in;
}

/* MPEG-4 一帧的库输入：qm 在 quant_type = 0 或本帧没交时为 NULL；qtableGpu 与
 * qtableCpu 是本作业槽辅助块里的 128 字节量化表（H.263 短头不用）；directMvGpu
 * 是解码器级的直接模式缓冲（P-VOP 硬件写、B-VOP 读；H.263 短头不用）。 */
inline VCODEC_MPEG4_BUILD_IN
PrepareMpeg4Build(const DXVA_PicParams_MPEG4_PART2 &pp, const DXVA_QmatrixData *qm,
                  const DXVA_SliceInfo *slices, uint32_t sliceCount,
                  uint32_t streamGpu, uint32_t streamLength,
                  const VCODEC_VDPU121_SURFACE *surfaces, uint32_t qtableGpu,
                  uint8_t *qtableCpu, uint32_t directMvGpu)
{
   VCODEC_MPEG4_BUILD_IN in;
   memset(&in, 0, sizeof(in));
   in.Pp = &pp;
   in.Qm = qm;
   in.Slices = slices;
   in.SliceCount = sliceCount;
   in.StreamGpu = streamGpu;
   in.StreamLength = streamLength;
   in.Surfaces = surfaces;
   in.QtableGpu = qtableGpu;
   in.QtableCpu = qtableCpu;
   in.DirectMvGpu = directMvGpu;
   in.ResvStart = 0u;
   in.ResvSize = 0u;
   return in;
}

/* VP8 一帧的库输入：码流是整帧，streamCpu 是码流块的 CPU 映射（库在 CPU 上解
 * 帧头）；probGpu 与 probCpu 是本作业槽辅助块里的 1,208 字节概率表；segmapGpu、
 * segmapCpu 与 segmapSize 是解码器级的分段图（跨帧持久，关键帧时库整块清 0，
 * 关键帧之前调用方要 CPU 等本解码器上一个作业完成）。 */
inline VCODEC_VP8_BUILD_IN
PrepareVp8Build(const DXVA_PicParams_VP8 &pp, const DXVA_Slice_VPx_Short &slice,
                uint32_t streamGpu, const uint8_t *streamCpu, uint32_t streamLength,
                const VCODEC_VDPU121_SURFACE *surfaces, uint32_t probGpu,
                uint8_t *probCpu, uint32_t segmapGpu, uint8_t *segmapCpu,
                uint32_t segmapSize)
{
   VCODEC_VP8_BUILD_IN in;
   memset(&in, 0, sizeof(in));
   in.Pp = &pp;
   in.Slice = &slice;
   in.StreamGpu = streamGpu;
   in.StreamCpu = streamCpu;
   in.StreamLength = streamLength;
   in.Surfaces = surfaces;
   in.ProbGpu = probGpu;
   in.ProbCpu = probCpu;
   in.SegmapGpu = segmapGpu;
   in.SegmapCpu = segmapCpu;
   in.SegmapSize = segmapSize;
   in.ResvStart = 0u;
   in.ResvSize = 0u;
   return in;
}

/* ------------------------------------------------------------------ */
/* 7. VDPU121 复位窗口内的延迟完成判定                                  */
/* ------------------------------------------------------------------ */

/* VDPU121 作业遇到错误位或超时后，内核先上报该作业的完成栅栏，再在后台工作项里做
 * 单元复位。工作项进行期间（约百毫秒）到达的新提交被内核按"正在复位"登记为不执行
 * 的延迟完成：LegSubmit 与完成后的 LegDone 递增，LegOk、LegStart 与 LegReject 都不
 * 变，待单元复位完成后才补报完成栅栏。前一段码流末帧报错触发后台复位时，紧接的新建
 * 解码器首帧落在这一窗口内就会被不执行跳过，原生缓冲保持全 0。
 *
 * 旧格式每帧本来就要在 CPU 等完本帧栅栏后再排 3D 拷贝：提交前与栅栏到点后各读一次
 * 0xE08 的 VDPU121 计数，只要 LegOk、LegStart 与 LegReject 三项都没涨，就说明本次
 * 提交在内核侧走了"复位窗口延迟完成、未写一笔寄存器"分支，而且栅栏到点时后台复位通
 * 常已走完放行步（极端情况下刚过清队列步，再提一次也会等到放行步完成），重提同一份
 * 写表即可让该帧在干净复位后的单元上真正执行。重试设小上界，防止整卡持续处于复位态
 * 时无限重提。 */
enum { LEGACY_RESET_RETRY_MAX = 4u };

enum LegacyV121Verdict {
   LEGACY_V121_JOB_OK = 0,       /* 已启动执行并正常完成，或计数不可读 */
   LEGACY_V121_JOB_DEFERRED = 1, /* 落在单元复位窗口内，内核按不执行延迟完成 */
   LEGACY_V121_JOB_FAILED = 2,   /* 已启动执行，硬件报错误位、超时或页错误 */
};

/* 提交前与栅栏完成后的七项计数对比（各参数按模 2^32 无符号差求增量）。单测直接用
 * 开发板实测的计数序列核对。 */
inline LegacyV121Verdict
LegacyV121JobJudge(bool haveBefore, uint32_t beforeOk, uint32_t beforeStart,
                   uint32_t beforeFail, uint32_t beforeTimeout,
                   uint32_t beforeFault, uint32_t beforeReject,
                   bool haveAfter, uint32_t afterOk, uint32_t afterStart,
                   uint32_t afterFail, uint32_t afterTimeout,
                   uint32_t afterFault, uint32_t afterReject)
{
   if (!haveBefore || !haveAfter)
      return LEGACY_V121_JOB_OK;
   const uint32_t dOk = afterOk - beforeOk;
   const uint32_t dStart = afterStart - beforeStart;
   const uint32_t dReject = afterReject - beforeReject;
   if (dOk == 0u && dStart == 0u && dReject == 0u)
      return LEGACY_V121_JOB_DEFERRED;
   const uint32_t dFail = (afterFail - beforeFail) +
                          (afterTimeout - beforeTimeout) +
                          (afterFault - beforeFault);
   if (dFail != 0u)
      return LEGACY_V121_JOB_FAILED;
   return LEGACY_V121_JOB_OK;
}

} /* namespace d3d10umd_vidlegacy */
