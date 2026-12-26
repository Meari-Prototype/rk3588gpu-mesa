/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoSubmit.cpp --
 *    D3D11 解码的帧提交：开始帧、提交缓冲与结束帧。
 *
 *    覆盖七个入口（五版表里同名或换签名的槽）：
 *      · VideoDecoderBeginFrame 三个版本（11.1、2.4、2.4 RS4_0）——接输出视图、
 *        拒 pContentKey、拒上一帧未结束、选本帧的作业槽；
 *      · VideoDecoderSubmitBuffers / SubmitBuffers1 / SubmitBuffers2——三种描述
 *        归一成同一份内部描述，核对后按偏移与大小把缓冲内容搬进解码器；
 *      · VideoDecoderEndFrame——与格式无关的判定之后把本帧收下的缓冲交给解码器
 *        公共层（vcore_decode.h 的 VideoCoreDecEndFrame：缓冲集合、表面号表、
 *        组库输入、提交与收尾，四种格式各一条骨架，D3D9 的 DXVA2 解码同一份）。
 *
 *    开始帧：输出视图经解码器一侧的取数口换算成资源与层范围；表面整份分配的
 *    32 位地址若在建视图时延后（视频上下文尚未建），在这里补上；亮度地址按
 *    VideoFormat.h 的布局（层距 × 层号 + 平面偏移）算出，留在状态里给结束帧
 *    用。作业槽在这里选：四槽都忙时 CPU 等最早完成的那一槽，然后回收已完成的
 *    槽。写码流要用槽的码流块，所以槽必须在提交缓冲之前定下来。
 *
 *    提交缓冲：图像参数、量化矩阵、片控制各搬进解码器的本帧状态，码流搬进
 *    本帧作业槽的码流块。rkjpegd 的六个 JPEG 类格式改收霍夫曼表（DDI 类型 10，
 *    API 一侧的 9 由运行时换算）、不收片控制，图像参数、量化矩阵与霍夫曼表落在
 *    本状态的另外三块（三个 DXVA_MJPEG 结构）。三种描述只在字段繁简上不同，归一
 *    只保留判定与搬运要用的项；类型、加密通路（IV、子样本映射、部分加密）与数据
 *    大小的判定在 VideoDecoderState.h 的纯函数里（类型按解码器的格式判），电脑上
 *    逐值单测。源缓冲的偏移加大小越过缓冲、或数据比驱动内部的落点大，都写原因拒绝。
 *
 *    拒绝的原因写对象、字段与取值；同一原因每个解码器只写第一次（状态里的
 *    限频位），拿不到解码器状态时退回静态计数。
 *
 *    结束帧交给公共层时带几件与 D3D 有关的事（VideoCoreFrameSink）：输出目标
 *    （输出视图的资源与层；建视图时延后的 32 位映射在这里补上；YUY2 输出只有
 *    一个平面，取它的地址与行距、色度地址为 0）、P010 解码纹理的
 *    紧凑区转换（VideoB10.cpp）、4:0:0 图的色度填充（在 3D 上下文把输出表面的
 *    色度平面清成 0x80，排在提交之前）、输出资源记本帧的视频栅栏值与写它的单元，
 *    以及旧格式（VDPU121）的
 *    两个拷贝回调——native_copy 把原生布局画进本帧输出视图层的 R8、R8G8 平面
 *    别名（画完的 3D 提交点记到输出资源），block_copy 把前向参考的原生块整块
 *    拷到当前号的原生块。提交失败写原因返回 E_FAIL；
 *    栅栏读到设备丢失的饱和值或设备已判丢失时按设备已移除上报，之后本入口只写
 *    日志。
 *
 *    同步：提交前把设备的 pipe 上下文 flush，经
 *    panfrost_wddm_context_sync 的 QUERY 取 3D 上下文的 VM 栅栏提交点与已完成
 *    值，有未完成的点就在视频上下文上 GPU 等 VM 栅栏（3D → 视频）；提交成功后
 *    在 3D 上下文的 kmod 句柄上 GPU 等视频栅栏到本帧的值（视频 → 3D）；CPU
 *    访问前的等待在 Resource.cpp 的入口经 VideoResource.cpp 的
 *    VideoSyncBeforeCpuAccess 做（视频 → CPU）。三个方向的判定都是
 *    VideoDecoderState.h 的纯函数。
 *    3D → 视频、写表提交与视频 → 3D 三段在公共层（VideoCore.cpp），本文件只把
 *    设备换成公共层的设备丢失上报口（VideoCoreLostSink）。
 *    设备丢失两路：视频栅栏读到 UINT64_MAX，或提交返回 0xC01E0200 /
 *    0xC00002B6（kmod 提交入口经出参交 NT 码）。上报一次之后，有返回值的视频
 *    入口返回 DXGI_ERROR_DEVICE_REMOVED，无返回值的入口只写日志。
 *
 *    依赖真设备（解码器的私有区、作业槽的码流块与私有表、视频上下文与监视
 *    栅栏），没有可脱设备的纯片断：判定都在 VideoDecoderState.h，本文件只做
 *    取数、搬运与记账。
 * 文档：VID-D11V-SUB
 */

/* 顺序照 VideoResource.cpp：State.h（经 DriverIncludes.h → winddk_compat.h 定好
 * NTSTATUS 与 DDI 头）先于 Video.h（直接 include d3d10umddi.h）。 */
#include "State.h"
#include "Video.h"
#include "VideoInternal.h"
#include "Debug.h"

#include "VideoCaps.h"
#include "VideoDecoderState.h"
#include "VideoB10State.h"
#include "VideoCore.h"
#include "vcore_decode.h"

#include "util/u_inlines.h"
#include "util/os_time.h"
#include "gallium/drivers/panfrost/pan_wddm_sync.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>

using namespace d3d10umd_viddec;

/* ---- 寄存器库的公开头与对齐锁 ----
 * 结束帧在解码器公共层（src/rockchip/vcore/vcore_decode_endframe.cpp 按格式分派到
 * vcore_decode_<格式>.cpp）；这里只锁本文件落点与库、DDI 的
 * 对齐。写法照 VideoDecoder.cpp：先让 rk3588gpu_wddm.h 按 C++ 处理，再把 vcodec
 * 头包进 extern "C"（库是纯 C，头不带 extern "C"）。只在带寄存器库的构建里编。 */
#ifdef D3D10UMD_HAVE_VCODEC
#include "rk3588gpu_wddm.h"
extern "C" {
#include "rockchip/vcodec/vcodec_layout.h"
#include "rockchip/vcodec/vcodec_h264.h"
}

/* HEVC 与 VP9 的落点容量与片控制结构（本头的 dxva.h 与 rk3588gpu_wddm.h 包含次序
 * 自成一体）。 */
#include "VideoVp9State.h"
#include "VideoHevcState.h"
/* VDPU121 六种旧格式的缓冲规则（落点容量按它的图像参数、量化矩阵与片单元大小）。 */
#include "VideoLegacyState.h"
/* rkjpegd 六个 JPEG 类格式的缓冲规则、输出描述与落点容量。 */
#include "VideoJpegState.h"

static_assert((uint32_t)SURFACE_COUNT == VCODEC_H264_SURFACE_COUNT,
              "surface count drift");

/* 写表的字节数与契约头一致；库按整块 3088 字节读写。 */
static_assert(sizeof(RKG_VID_SUB_PRIV) == (size_t)RKG_VID_SUB_PRIV_SIZE,
              "RKG_VID_SUB_PRIV size drift");

/* VP9 与 VP8 的片控制放在 H.264 片控制落点的第一项（DXVA_Slice_VPx_Short 不比它大）。 */
static_assert(sizeof(DXVA_Slice_VPx_Short) <= sizeof(DXVA_Slice_H264_Short),
              "VP9 slice control does not fit the H.264 landing slot");

/* MPEG 系的片控制表（DXVA_SliceInfo × 544 = 11,968 字节）放进 H.264 片控制落点
 * （DXVA_Slice_H264_Short × SLICE_CONTROL_MAX = 12 × 4096 = 49,152 字节）：
 * 落点按两者中较大的一份留（H.264），按解码器的格式解释。 */
static_assert(sizeof(DXVA_SliceInfo) * (size_t)d3d10umd_vidcaps::LEGACY_MPEG_SLICE_MAX <=
              sizeof(DXVA_Slice_H264_Short) * (size_t)d3d10umd_viddec::SLICE_CONTROL_MAX,
              "MPEG slice control table does not fit the landing slot");

/* HEVC 的片控制与 H.264 的短格式逐字段同布局，放在同一个落点。 */
static_assert(sizeof(DXVA_Slice_HEVC_Short) == sizeof(DXVA_Slice_H264_Short),
              "HEVC slice control size drift");
static_assert(offsetof(DXVA_Slice_HEVC_Short, SliceBytesInBuffer) ==
              offsetof(DXVA_Slice_H264_Short, SliceBytesInBuffer),
              "HEVC slice control layout drift");
static_assert(offsetof(DXVA_Slice_HEVC_Short, wBadSliceChopping) ==
              offsetof(DXVA_Slice_H264_Short, wBadSliceChopping),
              "HEVC slice control layout drift");
static_assert((uint32_t)d3d10umd_vidhevc::SLICE_MAX ==
              (uint32_t)d3d10umd_vidcaps::HEVC_SLICE_MAX, "HEVC slice cap drift");

/* AV1 的图像参数（912 字节）与 128 项 tile 表（2048 字节）放在 H.264 的落点里
 * （1040 字节与 4096 × 10 字节）。 */
#include "VideoAv1State.h"
static_assert(sizeof(DXVA_PicParams_AV1) <= sizeof(DXVA_PicParams_H264),
              "AV1 picture parameters do not fit the landing slot");
static_assert(sizeof(DXVA_Tile_AV1) * (size_t)d3d10umd_vidav1::TILE_MAX <=
              sizeof(DXVA_Slice_H264_Short) * (size_t)SLICE_CONTROL_MAX,
              "AV1 tile table does not fit the landing slot");
#endif

/* 缓冲类型的镜像值与 DDI 枚举逐项相同（VideoDecoderState.h 按原值镜像）。 */
static_assert((uint32_t)BUFFER_UNKNOWN ==
              (uint32_t)D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN, "buffer type drift");
static_assert((uint32_t)BUFFER_PICTURE_PARAMETERS ==
              (uint32_t)D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS,
              "buffer type drift");
static_assert((uint32_t)BUFFER_INVERSE_QUANTIZATION_MATRIX ==
              (uint32_t)D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX,
              "buffer type drift");
static_assert((uint32_t)BUFFER_SLICE_CONTROL ==
              (uint32_t)D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL,
              "buffer type drift");
static_assert((uint32_t)BUFFER_BITSTREAM ==
              (uint32_t)D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM, "buffer type drift");
static_assert((uint32_t)BUFFER_HUFFMAN_TABLE ==
              (uint32_t)D3D11_1DDI_VIDEO_DECODER_BUFFER_HUFFMAN_TABLE,
              "buffer type drift");

/* ---- 解码器一侧的取数：就近声明 ----
 * 解码器私有区的定义在 VideoDecoder.cpp，提交路径只经取数口拿值。取数口与
 * 输出视图的取数口都按文件内的先例在这里声明（VideoResource.cpp 声明解映射
 * 入口同款）。kmod 入口的原型在 VideoKmod.h；提交与两向等待在公共层
 * （VideoCore.cpp）。 */
struct VideoDecoder;
struct pan_kmod_dev;

bool VideoDecoderBindings(struct VideoDecoder *dec, SubmitBindings *out);

struct VideoCoreDecoder *VideoDecoderCore(struct VideoDecoder *dec);

int VideoDecoderSurfaceMap(struct VideoDevice *vid, uint32_t codec,
                           struct VideoResource *v);

int VideoDecoderOutputViewSurface(D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView,
                                  Resource **out_res, uint32_t *out_first_slice,
                                  uint32_t *out_slice_count);

/* 输出视图这一层的亮度与色度平面别名（旧格式拷贝的目标平面，VideoDecoder.cpp
 * 定义）。多层数组是建视图时按层另导的单层别名，单层资源是资源级别名；这一层
 * 拿不到时两项为空。借用引用，只在当帧用。 */
int VideoDecoderOutputViewPlanes(D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView,
                                 struct pipe_resource *out_planes[2]);

/* ---- 每个解码器的提交状态 ----
 * 一块纯 POD（没有内层分配），由解码器一侧在销毁时释放整个块。字段：
 * 本帧在途标记与作业槽、输出视图的资源与层、亮度地址、片数上限、限频位、
 * 本帧已收到的四类缓冲的记账，以及小结构的内容（图像参数、量化矩阵、
 * 片控制，JPEG 类格式另多一份霍夫曼表）。表面号表与各格式的跨帧状态在解码器
 * 公共层（vcore_decode.h）。 */
struct SubmitState
{
   uint32_t active;          /* 开始帧已来、结束帧未到 */
   uint32_t slot;            /* 本帧作业槽 */
   uint32_t frame;           /* 本解码器的帧序号（开始帧递增，日志用） */
   uint32_t logged;          /* 每解码器每原因的限频位 */
   uint32_t slice_cap;       /* 本帧片数上限 */

   Resource *out_res;        /* 开始帧的输出视图资源 */
   uint32_t  out_first_slice;
   uint32_t  out_array_size;
   uint32_t  out_luma_gpu;   /* 输出表面亮度平面在视频单元一侧的 32 位地址 */
   /* 本帧输出视图层的亮度与色度平面别名（旧格式原生布局拷贝的目标平面，
    * VideoDecoderOutputViewPlanes 取）：多层数组是按层另导的单层别名，单层
    * 资源为空（拷贝用资源级别名）。四种主要格式不拷贝，不取它们。 */
   struct pipe_resource *out_plane[2];

   FrameBuffers buffers;
   /* 图像参数与量化矩阵的落点：各格式的结构共用一块，按解码器的格式解释。
    * HEVC 的图像参数按范围扩展的大小留位，好让结束帧写出"范围扩展不支持"。 */
   union {
      DXVA_PicParams_H264          h264;
      DXVA_PicParams_VP9           vp9;
      DXVA_PicParams_HEVC_RangeExt hevc;
      DXVA_PictureParameters       mpeg;    /* MPEG-1/2 与 MPEG-2 and 1 */
      DXVA_PicParams_MPEG4_PART2   mpeg4;
      DXVA_PicParams_VP8           vp8;
   } pic;
   union {
      DXVA_Qmatrix_H264 h264;
      DXVA_Qmatrix_HEVC hevc;
      DXVA_QmatrixData  mpeg;             /* MPEG 系（MPEG-4 同一结构） */
   } qm;
   /* rkjpegd 的落点：图像参数、量化矩阵与霍夫曼表各一块。JPEG 的三个结构与上面
    * 两组落点没有共同布局（图像参数 64 字节、量化矩阵 512、霍夫曼表 2,176），
    * 故各留一份；只有 JPEG 类格式的帧取这三块，其余格式不动。 */
   DXVA_PicParams_MJPEG     jpeg_pic;
   DXVA_QMatrix_MJPEG       jpeg_qm;
   DXVA_HuffmanTable_MJPEG  jpeg_huff;
   /* 片控制的落点：一块按最大单元大小留的存储，按解码器的格式解释——H.264 与
    * HEVC 是 DXVA_Slice_H264_Short / DXVA_Slice_HEVC_Short 数组（12 × 4096 =
    * 49,152 字节），MPEG 系是 DXVA_SliceInfo 数组（22 × 544 = 11,968 字节），
    * VP8 与 VP9 是一项 DXVA_Slice_VPx_Short。落点取 H.264 与 MPEG 中较大的一份
    * （49,152，static_assert 锁定），结束帧按格式交给公共层。 */
   DXVA_Slice_H264_Short slice[SLICE_CONTROL_MAX];
   uint32_t bitstream_bytes; /* 本帧搬进码流块的字节数 */

};

/* 开始帧、提交缓冲与结束帧入口一侧的限频位（SubmitState::logged）：一个原因
 * 一位，每个解码器只写第一次。结束帧各格式的原因记在解码器公共层自己的限频字里
 * （VideoCoreDecoder::logged），两者不共用。 */
enum SubmitLogBit {
   SUBMIT_LOG_PREV_ACTIVE  = 1u << 0,
   SUBMIT_LOG_CONTENT_KEY  = 1u << 1,
   SUBMIT_LOG_HISTOGRAM    = 1u << 2,
   SUBMIT_LOG_OUT_VIEW     = 1u << 3,  /* 输出视图为空或没建好 */
   SUBMIT_LOG_OUT_FORMAT   = 1u << 4,
   SUBMIT_LOG_OUT_MAP      = 1u << 5,
   SUBMIT_LOG_SLOT_WAIT    = 1u << 6,
   SUBMIT_LOG_BEGIN        = 1u << 7,
   SUBMIT_LOG_NO_FRAME     = 1u << 8,
   SUBMIT_LOG_DESC         = 1u << 9,
   SUBMIT_LOG_RESOURCE     = 1u << 10,
   SUBMIT_LOG_RANGE        = 1u << 11,
   SUBMIT_LOG_CAPACITY     = 1u << 12,
   SUBMIT_LOG_COPY         = 1u << 13,
   SUBMIT_LOG_DUP_STREAM   = 1u << 14,
   SUBMIT_LOG_NO_BEGIN     = 1u << 15, /* 结束帧之前没有开始帧 */
   SUBMIT_LOG_OUT_LAYER    = 1u << 16, /* 输出视图的层范围越过资源 */
};


/* 提交状态：没有就建。回非空；内存不足回空并写原因。 */
static SubmitState *
st_get_or_create(SubmitBindings &b)
{
   SubmitState *st = (SubmitState *)*b.state;
   if (st)
      return st;
   st = (SubmitState *)calloc(1, sizeof *st);
   if (!st) {
      DebugPrintf("video: SubmitState allocation failed (object=video decoder "
                  "field=sizeof value=%u)\n", (unsigned)sizeof(SubmitState));
      return NULL;
   }
   *b.state = st;
   return st;
}

/* 销毁解码器时释放提交状态（VideoDecoder.cpp 的 DestroyVideoDecoder 调）。 */
void
VideoSubmitStateFree(void *state)
{
   free(state);
}

/* 取解码器的提交取数结构。返回 false 表示解码器没建好或没有视频上下文。 */
static bool
submit_bindings(struct VideoDecoder *dec, SubmitBindings *b)
{
   memset(b, 0, sizeof *b);
   return dec != NULL && VideoDecoderBindings(dec, b);
}

/* 在缓冲的一段上取 CPU 指针（不等待、不换 BO）。源缓冲是 CPU 写、驱动读的
 * 解析缓冲，GPU 不写它，读映射用 UNSYNCHRONIZED 不会漏同步；码流块的写映射
 * 必须用 UNSYNCHRONIZED，DISCARD 一类会让 gallium 换掉 BO，而这块分配的
 * 视频单元地址在建解码器时已经登记，换了 BO 地址就失效。 */
static void *
map_range(struct pipe_context *pipe, struct pipe_resource *res, unsigned usage,
          uint32_t offset, uint32_t bytes, struct pipe_transfer **transfer)
{
   struct pipe_box box;
   box.x = (int)offset;
   box.y = 0;
   box.z = 0;
   box.width = (int)bytes;
   box.height = 1;
   box.depth = 1;
   return pipe->buffer_map(pipe, res, 0, usage, &box, transfer);
}

/* 从解析缓冲的（偏移，大小）搬进 dst。返回 false 表示映射失败。 */
static bool
copy_from_buffer(struct pipe_context *pipe, struct pipe_resource *src,
                 uint32_t offset, uint32_t bytes, void *dst)
{
   struct pipe_transfer *transfer = NULL;
   void *map = map_range(pipe, src, PIPE_MAP_READ | PIPE_MAP_UNSYNCHRONIZED,
                         offset, bytes, &transfer);
   if (!map)
      return false;
   memcpy(dst, map, bytes);
   pipe_buffer_unmap(pipe, transfer);
   return true;
}

/* 三类小结构（图像参数、量化矩阵、片控制）搬进解码器的落点。码流不经这里。
 * JPEG 类格式的三块落在 SubmitState 的 jpeg_* 字段，霍夫曼表另算一类。 */
static bool
copy_structure_buffer(Device *pDevice, SubmitState *st, bool jpeg, uint32_t type,
                      Resource *pRes, uint32_t offset, uint32_t bytes)
{
   struct pipe_context *pipe = pDevice->pipe;

   switch (type) {
   case BUFFER_PICTURE_PARAMETERS:
      return copy_from_buffer(pipe, pRes->resource, offset, bytes,
                              jpeg ? (void *)&st->jpeg_pic : (void *)&st->pic);
   case BUFFER_INVERSE_QUANTIZATION_MATRIX:
      return copy_from_buffer(pipe, pRes->resource, offset, bytes,
                              jpeg ? (void *)&st->jpeg_qm : (void *)&st->qm);
   case BUFFER_HUFFMAN_TABLE:
      /* 只有 JPEG 类格式收这一类型（CheckSubmitDesc 已按格式判过）。 */
      if (!jpeg)
         return false;
      return copy_from_buffer(pipe, pRes->resource, offset, bytes,
                              &st->jpeg_huff);
   case BUFFER_SLICE_CONTROL:
      return copy_from_buffer(pipe, pRes->resource, offset, bytes, &st->slice[0]);
   default:
      return false;
   }
}

/* 输出视图某层给解码单元的亮度地址：整份分配的 32 位基址 + 层距 × 层号 + 层内
 * 偏移（布局取 VideoFormat.h 的公式，偏移取 VideoB10State.h 的 b10DecodeTarget）。
 * NV12 是亮度平面的偏移；带紧凑区的 P010 是紧凑亮度的偏移：解码单元写紧凑区，
 * 表面号表按这个地址记当前帧与参考，资源或视图销毁时按同一个地址清项。
 * 未映射或超出 32 位返回 0。 */
static uint32_t
output_luma_gpu(const struct VideoResource *v, uint32_t first_slice)
{
   if (!v || v->map_va == 0)
      return 0u;
   struct B10DecodeTarget t;
   b10DecodeTarget(&v->layout, first_slice, &t);
   const uint64_t addr = v->map_va + t.luma_offset;
   return addr <= 0xFFFFFFFFull ? (uint32_t)addr : 0u;
}

/* 输出视图或资源销毁时清表面号表。表面号表按解码器存在，销毁的对象可以属于设备
 * 上任一解码器，所以沿本设备的解码器链（VideoDevice::decoders）逐个查：亮度地址
 * 落在被销毁视图的层范围（由资源布局折算的层起点）里的项清掉。视图销毁后这一号
 * 可能被复用成别的资源，留着已解映射的地址会让后续帧拿它当参考；资源销毁时同一份
 * 表面的所有层都清。地址尚未映射（map_va = 0）时表里不会有指向它的项，直接返回。
 * 旧格式（VDPU121）的表项存的是按号的原生块地址，按亮度地址清不到：同一层改按号
 * 清（VideoCoreDecLegacyForget）——D3D11 的表面号与视图层同号（应用按数组层编号，
 * 与 D3D9 一侧解码目标的子资源号同一口径），非旧格式解码器是空操作。旧格式的表项
 * 清掉只是去掉一个参考项，原生块保留且地址有效，没有按号清到的项不会吊起已释放
 * 的地址。 */
void
VideoSubmitSurfaceClear(struct VideoDevice *vid, const Resource *pRes,
                        uint32_t first_layer, uint32_t layer_count,
                        const char *where)
{
   if (!vid || !pRes || !pRes->video || layer_count == 0)
      return;

   const struct VideoResource *v = pRes->video;
   for (uint32_t layer = first_layer; layer < first_layer + layer_count; ++layer) {
      const uint32_t luma = output_luma_gpu(v, layer);
      if (luma != 0u) {
         for (struct VideoCoreDecoder *core = vid->decoders; core;
              core = core->next)
            VideoCoreDecSurfaceClearLuma(core, (uint64_t)luma, where);
      }
      for (struct VideoCoreDecoder *core = vid->decoders; core; core = core->next)
         VideoCoreDecLegacyForget(core, layer);
   }
}

/* ---- 设备丢失的上报 ---- */

/* 设备已移除的一次上报。与 State.h 的 CheckDeviceLost 同一口径：置粘滞位、写
 * 一行带发现路径的日志、经 pfnSetErrorCb 交运行时认得的 D3DDDIERR_DEVICEREMOVED，
 * 只报这一次。视频单元出错不会置 panfrost 的 pipe 复位状态，所以这里按视频
 * 栅栏的饱和值、提交返回的 NT 码与等待的 -ENODEV 判定，不调 CheckDeviceLost。
 * 公共层（VideoCore.cpp、src/rockchip/vcore/vcore_decode.cpp）不认 D3D 设备，发现设备丢失时经
 * VideoCoreLostSink 回调到这里（开始帧选槽、结束帧、拆解码器与表面解映射的等待
 * 都经它）；reason 写是哪一路发现的（"vm-fence" / "video-fence" / "submit" /
 * "job-slot" 等），nt 为提交返回的 NT 码（不是从提交返回里发现时为 0）。 */
static void
submit_lost_report(void *ctx, uint64_t fence_value, uint32_t nt,
                   const char *reason)
{
   Device *pDevice = (Device *)ctx;
   if (!pDevice || pDevice->DeviceLost)
      return;
   pDevice->DeviceLost = TRUE;
   DebugPrintf("video: device lost (object=video decoder field=%s fence=%llu "
               "nt=0x%08lX)\n", reason ? reason : "unrecorded",
               (unsigned long long)fence_value, (unsigned long)nt);
   pDevice->UMCallbacks.pfnSetErrorCb(pDevice->hRTCoreLayer,
                                      D3DDDIERR_DEVICEREMOVED);
}

/* 本设备的视频设备丢失上报口（VideoDecoder.cpp 建解码器与解映射表面时取）。 */
VideoCoreLostSink
VideoSubmitLostSink(Device *pDevice)
{
   VideoCoreLostSink lost;
   lost.report = submit_lost_report;
   lost.ctx = pDevice;
   return lost;
}

/* ---- 开始帧 ---- */

/* 三个版本的开始帧共用的前半与收尾。histogramRequested 表示 2.4 的直方图
 * 请求里是否有一项非空：本驱动不报直方图能力，请求忽略并写一次原因。 */
static HRESULT
submit_begin_frame(Device *pDevice, D3D11_1DDI_HDECODE hDecode,
                   D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hOutputView,
                   const void *pContentKey, UINT contentKeySize,
                   bool histogramRequested)
{
   struct VideoDecoder *dec = (struct VideoDecoder *)hDecode.pDrvPrivate;

   if (!pDevice || !pDevice->video || !dec) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder field=decoder "
                     "value=%p (entry only for panfrost D3D11.1+ decoders)\n",
                     hDecode.pDrvPrivate);
      }
      return E_INVALIDARG;
   }

   /* 设备已上报丢失之后，有返回值的视频入口回
    * DXGI_ERROR_DEVICE_REMOVED，不再走提交（无返回值的结束帧只写日志）。 */
   if (pDevice->DeviceLost) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: BeginFrame returns device removed (object=video "
                     "decoder field=device value=removed)\n");
      }
      return DXGI_ERROR_DEVICE_REMOVED;
   }

   SubmitBindings b;
   if (!submit_bindings(dec, &b)) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder field=video "
                     "context value=NULL (decoder not built or no video context)\n");
      }
      return E_INVALIDARG;
   }

   SubmitState *st = st_get_or_create(b);
   if (!st)
      return E_OUTOFMEMORY;

   if (st->active) {
      if (VideoLogOnce(&st->logged, SUBMIT_LOG_PREV_ACTIVE)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder "
                     "field=previousFrame value=not-ended slot=%u\n", st->slot);
      }
      return E_INVALIDARG;
   }
   if (pContentKey != NULL) {
      if (VideoLogOnce(&st->logged, SUBMIT_LOG_CONTENT_KEY)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder "
                     "field=pContentKey value=%p size=%u (no protected path)\n",
                     pContentKey, contentKeySize);
      }
      return E_INVALIDARG;
   }
   if (histogramRequested) {
      if (VideoLogOnce(&st->logged, SUBMIT_LOG_HISTOGRAM)) {
         DebugPrintf("video: BeginFrame histogram request ignored "
                     "(object=video decoder field=Histograms "
                     "reason=not-advertised)\n");
      }
   }

   Resource *res = NULL;
   uint32_t first_slice = 0, slice_count = 0;
   if (VideoDecoderOutputViewSurface(hOutputView, &res, &first_slice,
                                     &slice_count) != 0) {
      if (VideoLogOnce(&st->logged, SUBMIT_LOG_OUT_VIEW)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder "
                     "field=hOutputView value=%p (view empty or not built)\n",
                     hOutputView.pDrvPrivate);
      }
      return E_INVALIDARG;
   }
   /* 输出表面是带 BIND_DECODER 的 NV12、P010 或 YUY2（P010 由解码单元写紧凑区、
    * 结束帧提交之后转换；YUY2 只给 rkjpegd 的 4:2:2 两行，解码单元把打包的
    * 4:2:2 直接写进唯一平面）。格式与 profile 的对应在建输出视图时已按能力表
    * 核过。 */
   struct VideoResource *v = res ? res->video : NULL;
   if (!v || v->is_buffer || !v->is_decoder ||
       (v->dxgi_format != (uint32_t)DXGIF_NV12 &&
        v->dxgi_format != (uint32_t)DXGIF_P010 &&
        v->dxgi_format != (uint32_t)DXGIF_YUY2)) {
      if (VideoLogOnce(&st->logged, SUBMIT_LOG_OUT_FORMAT)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder "
                     "field=outputView.Format value=%u decoder=%d buffer=%d "
                     "expected=NV12, P010 or YUY2 with BIND_DECODER\n",
                     v ? v->dxgi_format : 0u, v ? v->is_decoder : 0,
                     v ? v->is_buffer : 0);
      }
      return E_INVALIDARG;
   }
   if (first_slice >= v->array_size || first_slice + slice_count > v->array_size) {
      if (VideoLogOnce(&st->logged, SUBMIT_LOG_OUT_LAYER)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder "
                     "field=outputView.Layer value=%u count=%u array=%u\n",
                     first_slice, slice_count, v->array_size);
      }
      return E_INVALIDARG;
   }

   /* 输出表面的 32 位地址：建视图时视频上下文还没建就延后到这里补映射。
    * 映射失败这一帧没有输出地址，结束帧也解不了。旧格式的解码单元不写应用
    * 表面（拷贝在 3D 上下文），VideoDecoderSurfaceMap 对旧格式不映射。 */
   const int map_ret = VideoDecoderSurfaceMap(pDevice->video, b.codec, v);
   if (map_ret < 0) {
      if (VideoLogOnce(&st->logged, SUBMIT_LOG_OUT_MAP)) {
         DebugPrintf("video: BeginFrame FAIL object=video decoder "
                     "field=outputView.Map value=0x%llX fmt=%u %ux%u array=%u\n",
                     (unsigned long long)v->map_va, v->dxgi_format, v->width,
                     v->height, v->array_size);
      }
      return E_FAIL;
   }

   /* 本帧的亮度地址：层距 × 层号 + 平面偏移。延后映射时留 0，结束帧补（旧格式
    * 不映射，恒 0；目标地址只有四种主要格式的结束帧取）。 */
   const uint32_t luma_gpu = output_luma_gpu(v, first_slice);

   /* 选作业槽（公共层）：先按栅栏的当前值回收已完成的槽；四槽都忙时 CPU 等最早
    * 完成的那一槽（写码流之前必须保证那一槽的上一帧已经读完）。 */
   uint32_t slot = 0;
   uint64_t wait_fence = 0;
   const int wr = VideoCoreDecPickSlot(VideoDecoderCore(dec), &slot, &wait_fence);
   if (wr != 0) {
      if (VideoLogOnce(&st->logged, SUBMIT_LOG_SLOT_WAIT)) {
         DebugPrintf("video: BeginFrame FAIL object=video decoder "
                     "field=jobSlot.Wait value=%llu ret=%d (all %u slots busy)\n",
                     (unsigned long long)wait_fence, wr, (unsigned)b.slot_count);
      }
      /* 设备丢失（-ENODEV）已经经解码器的上报口置了粘滞位并交运行时；本入口有
       * 返回值，回设备已移除。 */
      return wr == -ENODEV ? DXGI_ERROR_DEVICE_REMOVED : E_FAIL;
   }

   st->active = 1;
   st->slot = slot;
   st->frame++;
   st->out_res = res;
   st->out_first_slice = first_slice;
   st->out_array_size = slice_count;
   st->out_luma_gpu = luma_gpu;
   /* 旧格式拷贝的目标平面：本帧输出视图层的 R8 亮度与 R8G8 色度别名（多层数组
    * 是建视图时按层另导的，单层资源为空）。拿不到的层在结束帧拷贝时写原因拒绝。 */
   if (VideoDecoderOutputViewPlanes(hOutputView, st->out_plane) != 0)
      st->out_plane[0] = st->out_plane[1] = NULL;
   /* JPEG 类格式没有片控制，片数上限取 0；否则 BeginFrame 与容量拒绝行会打印
    * 无意义的片数。 */
   st->slice_cap = d3d10umd_vidcaps::CodecIsJpeg((d3d10umd_vidcaps::Codec)b.codec)
                      ? 0u
                      : d3d10umd_viddec::SliceControlCapForCodec(
                           (d3d10umd_vidcaps::Codec)b.codec, b.width, b.height);
   st->bitstream_bytes = 0u;
   FrameBuffersInit(st->buffers);
   memset(&st->pic, 0, sizeof st->pic);
   memset(&st->qm, 0, sizeof st->qm);
   memset(&st->jpeg_pic, 0, sizeof st->jpeg_pic);
   memset(&st->jpeg_qm, 0, sizeof st->jpeg_qm);
   memset(&st->jpeg_huff, 0, sizeof st->jpeg_huff);

   if (VideoLogOnce(&st->logged, SUBMIT_LOG_BEGIN)) {
      DebugPrintf("video: BeginFrame decoder slot=%u out=%ux%u layer=%u/%u "
                  "luma=0x%X sliceCap=%u\n", st->slot, v->width, v->height,
                  first_slice, v->array_size, luma_gpu, st->slice_cap);
   }
   return S_OK;
}

/* ---- 提交缓冲 ---- */

/* 一份归一后的描述与源缓冲句柄。 */
struct SubmitItem
{
   SubmitDesc       desc;
   D3D10DDI_HRESOURCE res;
};

/* 三种描述共用的搬运与记账。返回 S_OK 或错误码；每个拒绝写原因。 */
static HRESULT
submit_buffers_common(Device *pDevice, D3D11_1DDI_HDECODE hDecode,
                      UINT bufferCount, const SubmitItem *items)
{
   struct VideoDecoder *dec = (struct VideoDecoder *)hDecode.pDrvPrivate;

   if (!pDevice || !pDevice->video || !dec) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: SubmitBuffers REJECT object=video decoder "
                     "field=decoder value=%p (entry only for panfrost D3D11.1+ "
                     "decoders)\n", hDecode.pDrvPrivate);
      }
      return E_INVALIDARG;
   }

   if (pDevice->DeviceLost) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: SubmitBuffers returns device removed (object=video "
                     "decoder field=device value=removed buffers=%u)\n",
                     (unsigned)bufferCount);
      }
      return DXGI_ERROR_DEVICE_REMOVED;
   }

   SubmitBindings b;
   if (!submit_bindings(dec, &b)) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: SubmitBuffers REJECT object=video decoder "
                     "field=video context value=NULL\n");
      }
      return E_INVALIDARG;
   }

   SubmitState *st = (SubmitState *)*b.state;
   if (!st || !st->active) {
      if (st) {
         if (VideoLogOnce(&st->logged, SUBMIT_LOG_NO_FRAME)) {
            DebugPrintf("video: SubmitBuffers REJECT object=video decoder "
                        "field=beginFrame value=missing buffers=%u\n",
                        (unsigned)bufferCount);
         }
      } else {
         static unsigned cnt = 0;
         if (d3d10umd_log_slot(&cnt)) {
            DebugPrintf("video: SubmitBuffers REJECT object=video decoder "
                        "field=beginFrame value=missing buffers=%u\n",
                        (unsigned)bufferCount);
         }
      }
      return E_INVALIDARG;
   }

   const uint64_t stream_cap =
      (st->slot < b.slot_count) ? b.slot[st->slot].bitstream_size : 0u;
   /* 本帧解码器的格式决定收哪些缓冲类型（JPEG 类格式收霍夫曼表、不收片控制）。 */
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)b.codec;
   const bool jpeg = d3d10umd_vidcaps::CodecIsJpeg(codec);

   for (UINT i = 0; i < bufferCount; ++i) {
      const SubmitDesc &d = items[i].desc;

      const SubmitDescCheck sc = CheckSubmitDesc(codec, d);
      if (sc.status != SUBMITDESC_OK) {
         if (VideoLogOnce(&st->logged, SUBMIT_LOG_DESC)) {
            DebugPrintf("video: SubmitBuffers REJECT object=video buffer "
                        "field=%s value=%u (type=%u offset=%u size=%u iv=%u "
                        "subsamples=%u)\n", SubmitDescFieldText(sc.status),
                        sc.offendingValue, d.bufferType, d.dataOffset, d.dataSize,
                        d.ivSize, d.subSampleCount);
         }
         return E_INVALIDARG;
      }

      Resource *pRes = CastResource(items[i].res);
      if (!pRes || !pRes->video || !pRes->video->is_buffer || !pRes->resource) {
         if (VideoLogOnce(&st->logged, SUBMIT_LOG_RESOURCE)) {
            DebugPrintf("video: SubmitBuffers REJECT object=video buffer "
                        "field=hResource value=%p (not a decoder buffer)\n",
                        items[i].res.pDrvPrivate);
         }
         return E_INVALIDARG;
      }

      const uint64_t src_bytes = (uint64_t)pRes->resource->width0;
      const BufferRangeCheck rc =
         CheckBufferRange(d.dataOffset, d.dataSize, src_bytes);
      if (rc.status != BUFFER_RANGE_OK) {
         if (VideoLogOnce(&st->logged, SUBMIT_LOG_RANGE)) {
            DebugPrintf("video: SubmitBuffers REJECT object=video buffer "
                        "field=DataOffset+DataSize value=%llu resourceBytes=%llu "
                        "type=%u offset=%u size=%u\n",
                        (unsigned long long)rc.end, (unsigned long long)src_bytes,
                        d.bufferType, d.dataOffset, d.dataSize);
         }
         return E_INVALIDARG;
      }

      /* 落点容量：VDPU121 的旧格式按解码器状态头的规则（LegacyBufferSetRule 的
       * 图像参数、量化矩阵与片单元大小；VP8 没有量化矩阵，交了按 QUANT_MATRIX
       * 拒），JPEG 类格式按三个 DXVA 结构的 sizeof（没有片控制），HEVC 按它自己
       * 的结构，H.264 与 VP9 按 H.264 的上限（VP9 的结构都比它小）。 */
#ifdef D3D10UMD_HAVE_VCODEC
      uint64_t cap;
      if (d3d10umd_vidcaps::CodecIsVdpu121(codec)) {
         const d3d10umd_viddec::BufferSetRule rule =
            d3d10umd_vidlegacy::LegacyBufferSetRule(codec);
         cap = d3d10umd_viddec::SubmitBufferCapacityFor(
            d.bufferType, rule.picSize, rule.qmSize, rule.sliceUnit,
            st->slice_cap, stream_cap);
      } else if (jpeg) {
         cap = d3d10umd_vidjpeg::JpegSubmitBufferCapacity(d.bufferType, stream_cap);
      } else if (d3d10umd_vidcaps::CodecIsHevc(codec)) {
         cap = d3d10umd_vidhevc::HevcSubmitBufferCapacity(d.bufferType,
                                                          st->slice_cap,
                                                          stream_cap);
      } else {
         cap = d3d10umd_viddec::SubmitBufferCapacity(d.bufferType, st->slice_cap,
                                                     stream_cap);
      }
#else
      const uint64_t cap =
         SubmitBufferCapacity(d.bufferType, st->slice_cap, stream_cap);
#endif
      if ((uint64_t)d.dataSize > cap) {
         if (VideoLogOnce(&st->logged, SUBMIT_LOG_CAPACITY)) {
            DebugPrintf("video: SubmitBuffers REJECT object=video buffer "
                        "field=DataSize value=%u capacity=%llu type=%u "
                        "sliceCap=%u streamCap=%llu\n", d.dataSize,
                        (unsigned long long)cap, d.bufferType, st->slice_cap,
                        (unsigned long long)stream_cap);
         }
         return E_INVALIDARG;
      }

      /* 每帧一份码流：第二份会覆盖第一份在作业槽码流块里的内容，解码的帧
       * 就不完整。按原因拒绝，不静默覆盖。 */
      if (d.bufferType == BUFFER_BITSTREAM &&
          st->buffers.count[FRAME_BUF_BITSTREAM] != 0u) {
         if (VideoLogOnce(&st->logged, SUBMIT_LOG_DUP_STREAM)) {
            DebugPrintf("video: SubmitBuffers REJECT object=video buffer "
                        "field=bitstream.count value=%u (frame=%u slot=%u "
                        "offset=%u size=%u; one bitstream per frame)\n",
                        st->buffers.count[FRAME_BUF_BITSTREAM] + 1u, st->frame,
                        st->slot, d.dataOffset, d.dataSize);
         }
         return E_INVALIDARG;
      }

      bool copied = false;
      if (d.bufferType == BUFFER_BITSTREAM) {
         /* 码流：源的一段搬到本帧作业槽的码流块，不经中间缓冲。 */
         const uint32_t slot = st->slot;
         struct pipe_transfer *src_transfer = NULL;
         struct pipe_transfer *dst_transfer = NULL;
         void *src = map_range(pDevice->pipe, pRes->resource,
                               PIPE_MAP_READ | PIPE_MAP_UNSYNCHRONIZED,
                               d.dataOffset, d.dataSize, &src_transfer);
         if (src && slot < b.slot_count && b.slot[slot].bitstream_res) {
            void *dst = map_range(pDevice->pipe, b.slot[slot].bitstream_res,
                                  PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                  0u, d.dataSize, &dst_transfer);
            if (dst) {
               memcpy(dst, src, d.dataSize);
               pipe_buffer_unmap(pDevice->pipe, dst_transfer);
               copied = true;
            }
         }
         if (src)
            pipe_buffer_unmap(pDevice->pipe, src_transfer);
         if (copied)
            st->bitstream_bytes = d.dataSize;
      } else {
         copied = copy_structure_buffer(pDevice, st, jpeg, d.bufferType, pRes,
                                        d.dataOffset, d.dataSize);
      }

      if (!copied) {
         if (VideoLogOnce(&st->logged, SUBMIT_LOG_COPY)) {
            DebugPrintf("video: SubmitBuffers FAIL object=video buffer "
                        "field=copy value=map-failed type=%u offset=%u size=%u "
                        "slot=%u\n", d.bufferType, d.dataOffset, d.dataSize,
                        st->slot);
         }
         return E_FAIL;
      }

      FrameBuffersRecord(st->buffers, d.bufferType, d.dataSize);
   }

   return S_OK;
}

/* ---- 结束帧 ---- */

#ifdef D3D10UMD_HAVE_VCODEC

/* 结束帧交还本前端的三件事（vcore_decode.h 的 VideoCoreFrameSink）：输出
 * 目标、P010 转换与输出资源记栅栏值，加旧格式的两个拷贝回调。ctx 指本帧的
 * 这一份。 */
struct SubmitFrameSink
{
   Device   *pDevice;
   Resource *outRes;
   uint32_t  outFirstSlice;
   uint32_t  outLumaGpu;     /* 开始帧记下的输出亮度地址，建视图时延后映射的为 0 */
   uint32_t  frame;
   uint32_t  codec;          /* 本帧解码器的编码格式（VideoCaps.h 的 Codec 值） */
   struct pipe_resource *outPlane[2]; /* 视图层的两个平面别名（旧格式拷贝的目标） */
};

/* 结束帧的输出目标：建视图时延后的 32 位映射在这里补上，再取这一层的目标（参考
 * 表面的地址来自表面号表，它们成为当前帧时已映射）。返回 0 成功；非 0 已写原因
 * （log_mask/log_bit 限频，tag 是日志末尾的格式标记，H.264 为空串）。 */
static int
submit_sink_target(void *ctx, int direct, uint32_t *log_mask, uint32_t log_bit,
                   const char *tag, VideoCoreTarget *out)
{
   const SubmitFrameSink *fs = (const SubmitFrameSink *)ctx;
   memset(out, 0, sizeof *out);
   struct VideoResource *ov = fs->outRes ? fs->outRes->video : NULL;
   if (!ov || !fs->pDevice || !fs->pDevice->video) {
      if (VideoLogOnce(log_mask, log_bit)) {
         DebugPrintf("video: EndFrame REJECT object=video decoder "
                     "field=outputView value=%p (video resource gone) "
                     "frame=%u%s\n", (void *)fs->outRes, fs->frame, tag);
      }
      return -1;
   }

   /* 建视图时视频上下文还没建就延后到这里补映射。 */
   if (fs->outLumaGpu == 0u &&
       VideoDecoderSurfaceMap(fs->pDevice->video, fs->codec, ov) != 0) {
      if (VideoLogOnce(log_mask, log_bit)) {
         DebugPrintf("video: EndFrame FAIL object=video decoder "
                     "field=outputView.Map value=0x%llX fmt=%u %ux%u "
                     "layer=%u array=%u frame=%u%s\n",
                     (unsigned long long)ov->map_va, ov->dxgi_format,
                     ov->width, ov->height, fs->outFirstSlice, ov->array_size,
                     fs->frame, tag);
      }
      return -1;
   }

   uint32_t luma = 0, chroma = 0, stride = 0, height = 0;
   int compact = 0;
   if (VideoB10TargetPlanes(ov, fs->outFirstSlice, direct, &luma, &chroma, &stride,
                            &height, &compact) != 0 ||
       luma == 0u) {
      if (VideoLogOnce(log_mask, log_bit)) {
         DebugPrintf("video: EndFrame FAIL object=video decoder "
                     "field=outputView.LumaGpu value=0 layer=%u array=%u "
                     "map=0x%llX frame=%u%s\n", fs->outFirstSlice,
                     ov->array_size, (unsigned long long)ov->map_va, fs->frame,
                     tag);
      }
      return -1;
   }
   out->luma = luma;
   /* YUY2 只有一个平面：打包的 4:2:2 元素里 Y、U、V 交错，没有单独的色度地址，
    * 库的色度偏移固定 0（JpegOutputDesc 按格式取）。 */
   out->chroma = ov->dxgi_format == (uint32_t)DXGIF_YUY2 ? 0u : chroma;
   out->stride = stride;
   out->alignedHeight = height;
   out->compact = compact;
   out->dxgi = ov->dxgi_format;
   return 0;
}

/* P010 解码纹理：解码单元写的是紧凑区，视频 → 3D 的等待排上之后转成 P010。回
 * 0 成功，非 0 已写原因。 */
static int
submit_sink_convert(void *ctx, uint32_t src_bits)
{
   const SubmitFrameSink *fs = (const SubmitFrameSink *)ctx;
   return VideoB10ConvertAfterDecode(fs->pDevice, fs->outRes, fs->outFirstSlice,
                                     src_bits);
}

/* rkjpegd 的 4:0:0 图：硬件只写亮度，输出的 NV12 色度平面由本入口在 3D 上下文
 * 清成 (0x80, 0x80)。清的是输出视图这一层的 R8G8 色度别名，经 pipe 的
 * clear_texture（按格式整块填，与解码器输出视图的 ClearView 同一入口：不要求
 * 平面格式能当渲染目标）。清完 flush 取 3D 上下文 VM 栅栏的提交点，记到输出资源
 * （b10_point）：应用表面这一层的色度最后由 3D 上下文写，CPU 访问前的等待要覆盖
 * 它。公共层在这次调用之后才排 3D → 视频的等待，填充因而先于视频作业执行。
 * 返回 0 成功；非 0 已写原因，公共层报 FAILED、不提交。 */
static int
submit_sink_chroma_fill(void *ctx)
{
   const SubmitFrameSink *fs = (const SubmitFrameSink *)ctx;
   Device *pDevice = fs->pDevice;
   struct VideoResource *v = fs->outRes ? fs->outRes->video : NULL;
   if (!pDevice || !pDevice->pipe || !pDevice->pipe->clear_texture) {
      static unsigned rej_pipe = 0;
      if (d3d10umd_log_slot(&rej_pipe)) {
         DebugPrintf("video: chroma fill REJECT object=video decoder field=pipe "
                     "value=%p clear=%p (the fill runs on the 3D context)\n",
                     pDevice ? (void *)pDevice->pipe : NULL,
                     pDevice && pDevice->pipe
                        ? (void *)pDevice->pipe->clear_texture : NULL);
      }
      return -1;
   }
   if (!v || !v->alias[1] || v->dxgi_format != (uint32_t)DXGIF_NV12) {
      static unsigned rej_args = 0;
      if (d3d10umd_log_slot(&rej_args)) {
         DebugPrintf("video: chroma fill REJECT object=video decoder "
                     "field=chromaPlane value=%p fmt=%u layer=%u (a 4:0:0 "
                     "image fills the chroma plane of an NV12 output surface)\n",
                     v && v->alias[1] ? (void *)v->alias[1] : NULL,
                     v ? v->dxgi_format : 0u, fs->outFirstSlice);
      }
      return -1;
   }

   struct pipe_box box;
   box.x = 0;
   box.y = 0;
   box.z = (int)fs->outFirstSlice;
   box.width = (int)v->alias[1]->width0;
   box.height = (int)v->alias[1]->height0;
   box.depth = 1;
   const uint8_t pattern[2] = { 0x80u, 0x80u };   /* R8G8_UNORM：U、V 各一个字节 */
   pDevice->pipe->clear_texture(pDevice->pipe, v->alias[1], 0, &box, pattern);
   pDevice->pipe->flush(pDevice->pipe, NULL, 0);

   struct panfrost_wddm_sync_info info;
   memset(&info, 0, sizeof info);
   if (panfrost_wddm_context_sync(pDevice->pipe, PANFROST_WDDM_SYNC_QUERY, 0,
                                  &info) == 0)
      v->b10_point = info.submit_point;
   return 0;
}

/* 输出资源记本帧的视频栅栏值（CPU 访问、拷贝与解映射之前按它等）。旧格式的
 * 解码单元不写应用表面（拷贝在 3D 上下文），视频栅栏不记：应用表面的等待取
 * native_copy 记的 3D 提交点（Video.h 的 b10_point），fence_value 保持没有视频
 * 作业写过它的 0——视频栅栏与 3D 的 VM 栅栏是两条时间线，把 3D 的提交点记进
 * fence_value 会让视频栅栏等一个到不了的值。
 * 视频栅栏按单元各有一份（每个视频节点的上下文自带监视栅栏），栅栏值只在它那一
 * 份上有意义：本入口把写这份表面的单元（CodecHomeUnit：四种主要格式与 AV1 是
 * VDPU381，JPEG 类是 RKJPEGD）一并记进 fence_unit，CPU 访问与解映射的等待据此
 * 取同一份栅栏。 */
static void
submit_sink_record(void *ctx, uint64_t fence)
{
   const SubmitFrameSink *fs = (const SubmitFrameSink *)ctx;
   if (fs->outRes && fs->outRes->video) {
      if (d3d10umd_vidcaps::CodecIsVdpu121((d3d10umd_vidcaps::Codec)fs->codec))
         return;
      fs->outRes->video->fence_unit =
         d3d10umd_vidcaps::CodecHomeUnit((d3d10umd_vidcaps::Codec)fs->codec);
      fs->outRes->video->fence_value = fence;
   }
}

/* 旧格式的原生布局拷贝（VideoCoreFrameSink::native_copy）：源是本帧当前号的
 * 原生块（PIPE_BUFFER、R8_UINT，VideoCoreNativeSrc 带布局的 Pitch、
 * ChromaOffset、FrameSize 与本帧宽高），目标是本帧输出视图层的 R8 亮度与
 * R8G8 色度平面别名。公共层画两次并 flush（排在视频 → 3D 的等待之后），提交
 * 点记到输出资源（b10_point）：应用表面最后由 3D 上下文写，CPU 访问按它等。
 * 返回 0 成功；非 0 已写原因（结束帧另写一行失败，应用表面保持旧内容）。 */
static int
submit_sink_native_copy(void *ctx, const VideoCoreNativeSrc *src)
{
   const SubmitFrameSink *fs = (const SubmitFrameSink *)ctx;
   Device *pDevice = fs->pDevice;
   struct VideoResource *v = fs->outRes ? fs->outRes->video : NULL;
   if (!pDevice || !pDevice->video || !pDevice->pipe || !v || !src || !src->res) {
      static unsigned rej_args = 0;
      if (d3d10umd_log_slot(&rej_args)) {
         DebugPrintf("video: native copy REJECT object=video decoder "
                     "field=native copy value=%p (needs the device, the output "
                     "resource and the source block)\n",
                     fs->outRes ? (void *)fs->outRes : NULL);
      }
      return -1;
   }
   if (!fs->outPlane[0] || !fs->outPlane[1]) {
      static unsigned rej_plane = 0;
      if (d3d10umd_log_slot(&rej_plane)) {
         DebugPrintf("video: native copy REJECT object=video decoder "
                     "field=planeAlias value=%p,%p layer=%u array=%u (this "
                     "output view has no R8 and R8G8 plane aliases for the "
                     "legacy copy)\n", (void *)fs->outPlane[0],
                     (void *)fs->outPlane[1], fs->outFirstSlice,
                     v->array_size);
      }
      return -1;
   }

   struct VideoCoreNativeDesc desc;
   memset(&desc, 0, sizeof desc);
   desc.src = (struct pipe_resource *)src->res;
   desc.frame_size = src->size;
   desc.pitch = src->pitch;
   desc.chroma_offset = src->chromaOffset;
   desc.width = src->width;
   desc.height = src->height;
   desc.dst[0] = fs->outPlane[0];
   desc.dst[1] = fs->outPlane[1];

   /* 提交点只在 3D 上下文回答了查询时前移：拷贝没画成、或查询失败时保持原值
      （与 P010 转换同一口径）。 */
   uint64_t point = v->b10_point;
   const int ret = VideoCoreNativeCopy(pDevice->pipe, &pDevice->video->native,
                                       &desc, &point);
   if (ret == 0)
      v->b10_point = point;
   return ret;
}

/* 旧格式的缓冲拷贝（VideoCoreFrameSink::block_copy）：MPEG-4 的 N-VOP 把前向
 * 参考的原生块拷到当前号的原生块（缓冲到缓冲的 resource_copy_region）。它在
 * 同一帧的 native_copy 之前，两次拷贝在 3D 上下文按调用次序执行；flush 后的
 * 提交点同样记到输出资源（拷贝失败时 native_copy 不会再记，CPU 访问等到的仍
 * 是这次拷贝）。返回 0 成功；非 0 已写原因。 */
static int
submit_sink_block_copy(void *ctx, const struct VideoCoreBlock *dst,
                       const struct VideoCoreBlock *src, uint64_t bytes)
{
   const SubmitFrameSink *fs = (const SubmitFrameSink *)ctx;
   Device *pDevice = fs->pDevice;
   if (!pDevice || !pDevice->pipe || !dst || !src || !dst->res || !src->res ||
       bytes == 0u || bytes > dst->size || bytes > src->size) {
      static unsigned rej_args = 0;
      if (d3d10umd_log_slot(&rej_args)) {
         DebugPrintf("video: block copy REJECT object=video decoder "
                     "field=block copy value=%llu (needs two native blocks and "
                     "a byte count within both)\n", (unsigned long long)bytes);
      }
      return -1;
   }

   struct pipe_box box;
   box.x = 0;
   box.y = 0;
   box.z = 0;
   box.width = (int)bytes;
   box.height = 1;
   box.depth = 1;
   pDevice->pipe->resource_copy_region(pDevice->pipe,
                                       (struct pipe_resource *)dst->res, 0u,
                                       0u, 0u, 0u,
                                       (struct pipe_resource *)src->res, 0u,
                                       &box);
   pDevice->pipe->flush(pDevice->pipe, NULL, 0);
   struct panfrost_wddm_sync_info info;
   memset(&info, 0, sizeof info);
   struct VideoResource *v = fs->outRes ? fs->outRes->video : NULL;
   if (v && panfrost_wddm_context_sync(pDevice->pipe, PANFROST_WDDM_SYNC_QUERY,
                                       0, &info) == 0)
      v->b10_point = info.submit_point;
   return 0;
}

#endif

/* 结束帧：与格式无关的判定（解码器、设备丢失、开始帧已来）之后，把本帧收下的
 * 缓冲交给解码器公共层（VideoCoreDecEndFrame 按格式分到四种结束帧）。 */
VOID APIENTRY
VideoSubmitEndFrame(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode)
{
   Device *pDevice = CastDevice(hDevice);
   struct VideoDecoder *dec = (struct VideoDecoder *)hDecode.pDrvPrivate;

   if (!pDevice || !pDevice->video || !dec) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: EndFrame REJECT object=video decoder field=decoder "
                     "value=%p (entry only for panfrost D3D11.1+ decoders)\n",
                     hDecode.pDrvPrivate);
      }
      return;
   }
   if (pDevice->DeviceLost) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: EndFrame skipped (object=video decoder "
                     "field=device value=removed)\n");
      }
      return;
   }

   SubmitBindings b;
   if (!submit_bindings(dec, &b)) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: EndFrame REJECT object=video decoder "
                     "field=video context value=NULL\n");
      }
      return;
   }

   SubmitState *st = (SubmitState *)*b.state;
   if (!st || !st->active) {
      if (st) {
         if (VideoLogOnce(&st->logged, SUBMIT_LOG_NO_BEGIN)) {
            DebugPrintf("video: EndFrame REJECT object=video decoder "
                        "field=beginFrame value=missing frame=%u\n", st->frame);
         }
      } else {
         static unsigned cnt = 0;
         if (d3d10umd_log_slot(&cnt)) {
            DebugPrintf("video: EndFrame REJECT object=video decoder "
                        "field=beginFrame value=missing\n");
         }
      }
      return;
   }

#ifdef D3D10UMD_HAVE_VCODEC
   SubmitFrameSink fs;
   fs.pDevice = pDevice;
   fs.outRes = st->out_res;
   fs.outFirstSlice = st->out_first_slice;
   fs.outLumaGpu = st->out_luma_gpu;
   fs.frame = st->frame;
   fs.codec = b.codec;
   fs.outPlane[0] = st->out_plane[0];
   fs.outPlane[1] = st->out_plane[1];

   VideoCoreFrameSink sink;
   sink.ctx = &fs;
   sink.target = submit_sink_target;
   sink.convert = submit_sink_convert;
   sink.chroma_fill = submit_sink_chroma_fill;
   sink.record = submit_sink_record;
   sink.native_copy = submit_sink_native_copy;
   sink.block_copy = submit_sink_block_copy;
   sink.lost.report = submit_lost_report;
   sink.lost.ctx = pDevice;

   /* 本帧收下的小结构按解码器的格式解释：JPEG 类格式取 jpeg_* 三块，量化矩阵与
    * 霍夫曼表本帧没交时为空（公共层按空指针交给库，库用缺省表）。 */
   const bool jpeg = d3d10umd_vidcaps::CodecIsJpeg((d3d10umd_vidcaps::Codec)b.codec);

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = st->slot;
   in.frame = st->frame;
   in.stream_bytes = st->bitstream_bytes;
   in.slice_cap = st->slice_cap;
   in.pic = jpeg ? (const void *)&st->jpeg_pic : (const void *)&st->pic;
   in.qm = st->buffers.count[FRAME_BUF_QUANT_MATRIX] != 0u
              ? (const void *)(jpeg ? (const void *)&st->jpeg_qm
                                    : (const void *)&st->qm)
              : NULL;
   in.huff = jpeg && st->buffers.count[FRAME_BUF_HUFFMAN] != 0u
                ? (const void *)&st->jpeg_huff
                : NULL;
   in.slices = &st->slice[0];
   in.buffers = st->buffers;

   const VideoCoreDecOutcome o =
      VideoCoreDecEndFrame(VideoDecoderCore(dec), &in, &sink);
   /* 一帧解不了时只跳过这一帧：结束帧入口没有可交回运行时的错误（VideoCore.h 的
    * VideoCoreEndFrameError），交回即被判为致命并移除设备。设备丢失已在公共层的
    * 发现处经上报口交过 D3DDDIERR_DEVICEREMOVED。 */
   {
      const uint32_t hr = VideoCoreEndFrameError(o.result);

      if (hr != 0u)
         SetError(hDevice, (HRESULT)hr);
   }
#else
   (void)hDevice;
#endif
   st->active = 0;
}

/* ---- 七个入口 ---- */

HRESULT APIENTRY
VideoSubmitBeginFrame11_1(D3D10DDI_HDEVICE hDevice,
                          D3D11_1DDI_HDECODE hDecode,
                          CONST D3D11_1DDIARG_VIDEODECODERBEGINFRAME *pBeginFrame)
{
   if (!pBeginFrame) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder "
                     "field=pBeginFrame value=NULL\n");
      }
      return E_INVALIDARG;
   }
   return submit_begin_frame(CastDevice(hDevice), hDecode,
                             pBeginFrame->hOutputView, pBeginFrame->pContentKey,
                             pBeginFrame->ContentKeySize, false);
}

HRESULT APIENTRY
VideoSubmitBeginFrame2_4(D3D10DDI_HDEVICE hDevice,
                         D3D11_1DDI_HDECODE hDecode,
                         CONST D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME *pBeginFrame)
{
   if (!pBeginFrame) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder "
                     "field=pBeginFrame value=NULL\n");
      }
      return E_INVALIDARG;
   }
   bool hist = false;
   for (UINT i = 0; i < D3DWDDM2_4DDI_VIDEO_DECODER_MAX_HISTOGRAM_COMPONENTS; ++i) {
      if (pBeginFrame->Histograms[i].hBuffer.pDrvPrivate != NULL ||
          pBeginFrame->Histograms[i].Offset != 0u)
         hist = true;
   }
   return submit_begin_frame(CastDevice(hDevice), hDecode,
                             pBeginFrame->hOutputView, pBeginFrame->pContentKey,
                             pBeginFrame->ContentKeySize, hist);
}

HRESULT APIENTRY
VideoSubmitBeginFrameRS4_0(
   D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode,
   CONST D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME_RS4_0 *pBeginFrame)
{
   if (!pBeginFrame) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: BeginFrame REJECT object=video decoder "
                     "field=pBeginFrame value=NULL\n");
      }
      return E_INVALIDARG;
   }
   bool hist = false;
   for (UINT i = 0; i < D3DWDDM2_4DDI_VIDEO_DECODER_MAX_HISTOGRAM_COMPONENTS; ++i) {
      if (pBeginFrame->Histograms[i].hBuffer.pDrvPrivate != NULL ||
          pBeginFrame->Histograms[i].Offset != 0u)
         hist = true;
   }
   return submit_begin_frame(CastDevice(hDevice), hDecode,
                             pBeginFrame->hOutputView, pBeginFrame->pContentKey,
                             pBeginFrame->ContentKeySize, hist);
}

/* 11.1 的描述：宏块范围与宽高行距不参与判定，只取搬运与加密判定要用的项；
 * 部分加密的布尔位与加密块信息任一非 0 都按部分加密处理。 */
HRESULT APIENTRY
VideoSubmitBuffers(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode,
                   UINT bufferCount,
                   CONST D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *pBufferDesc)
{
   if (bufferCount != 0u && !pBufferDesc) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: SubmitBuffers REJECT object=video buffer "
                     "field=pBufferDesc value=NULL count=%u\n",
                     (unsigned)bufferCount);
      }
      return E_INVALIDARG;
   }
   if (bufferCount == 0u)
      return S_OK;

   SubmitItem *items =
      (SubmitItem *)calloc(bufferCount, sizeof(SubmitItem));
   if (!items)
      return E_OUTOFMEMORY;
   for (UINT i = 0; i < bufferCount; ++i) {
      const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC &s = pBufferDesc[i];
      SubmitDesc &d = items[i].desc;
      memset(&d, 0, sizeof d);
      d.bufferType = (uint32_t)s.BufferType;
      d.dataOffset = s.DataOffset;
      d.dataSize = s.DataSize;
      d.ivSize = s.IVSize;
      d.hasIV = s.pIV != NULL ? 1u : 0u;
      d.partialEncryption = (s.PartialEncryption ||
                             s.EncryptedBlockInfo.NumEncryptedBytesAtBeginning != 0u ||
                             s.EncryptedBlockInfo.NumBytesInSkipPattern != 0u ||
                             s.EncryptedBlockInfo.NumBytesInEncryptPattern != 0u)
                            ? 1u : 0u;
      items[i].res = s.hResource;
   }
   const HRESULT hr = submit_buffers_common(
      CastDevice(hDevice), hDecode, bufferCount, items);
   free(items);
   return hr;
}

/* 2.0 的 DESC1：有 IV 与子样本映射，没有部分加密位（子样本映射即加密流）。 */
HRESULT APIENTRY
VideoSubmitBuffers1(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode,
                    UINT bufferCount,
                    CONST D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 *pBufferDesc)
{
   if (bufferCount != 0u && !pBufferDesc) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: SubmitBuffers1 REJECT object=video buffer "
                     "field=pBufferDesc value=NULL count=%u\n",
                     (unsigned)bufferCount);
      }
      return E_INVALIDARG;
   }
   if (bufferCount == 0u)
      return S_OK;

   SubmitItem *items =
      (SubmitItem *)calloc(bufferCount, sizeof(SubmitItem));
   if (!items)
      return E_OUTOFMEMORY;
   for (UINT i = 0; i < bufferCount; ++i) {
      const D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 &s = pBufferDesc[i];
      SubmitDesc &d = items[i].desc;
      memset(&d, 0, sizeof d);
      d.bufferType = (uint32_t)s.BufferType;
      d.dataOffset = s.DataOffset;
      d.dataSize = s.DataSize;
      d.ivSize = s.IVSize;
      d.hasIV = s.pIV != NULL ? 1u : 0u;
      d.subSampleCount = s.SubSampleMappingCount;
      items[i].res = s.hResource;
   }
   const HRESULT hr = submit_buffers_common(
      CastDevice(hDevice), hDecode, bufferCount, items);
   free(items);
   return hr;
}

/* 2.4 的 DESC2：在 DESC1 之上多两个条带块计数，同样按部分加密拒绝。 */
HRESULT APIENTRY
VideoSubmitBuffers2(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode,
                    UINT bufferCount,
                    CONST D3DWDDM2_4DDI_VIDEO_DECODER_BUFFER_DESC *pBufferDesc)
{
   if (bufferCount != 0u && !pBufferDesc) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: SubmitBuffers2 REJECT object=video buffer "
                     "field=pBufferDesc value=NULL count=%u\n",
                     (unsigned)bufferCount);
      }
      return E_INVALIDARG;
   }
   if (bufferCount == 0u)
      return S_OK;

   SubmitItem *items =
      (SubmitItem *)calloc(bufferCount, sizeof(SubmitItem));
   if (!items)
      return E_OUTOFMEMORY;
   for (UINT i = 0; i < bufferCount; ++i) {
      const D3DWDDM2_4DDI_VIDEO_DECODER_BUFFER_DESC &s = pBufferDesc[i];
      SubmitDesc &d = items[i].desc;
      memset(&d, 0, sizeof d);
      d.bufferType = (uint32_t)s.BufferType;
      d.dataOffset = s.DataOffset;
      d.dataSize = s.DataSize;
      d.ivSize = s.IVSize;
      d.hasIV = s.pIV != NULL ? 1u : 0u;
      d.subSampleCount = s.SubSampleMappingCount;
      d.stripeEncrypted = s.cBlocksStripeEncrypted;
      d.stripeClear = s.cBlocksStripeClear;
      items[i].res = s.hResource;
   }
   const HRESULT hr = submit_buffers_common(
      CastDevice(hDevice), hDecode, bufferCount, items);
   free(items);
   return hr;
}
