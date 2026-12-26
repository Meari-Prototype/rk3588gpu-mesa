/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9VideoDecode.cpp --
 *    D3D9 的 DXVA2 解码设备与一帧的骨架（D3D9 设备函数表里 pfnCreateDecodeDevice
 *    起的七项）。
 *
 *    建（CreateDecodeDevice）：核对 GUID、DXVADDI_VIDEODESC 的尺寸与解码目标格式、
 *    DXVADDI_CONFIGPICTUREDECODE 的逐项配置，判定全在 D3D9VideoState.h；通过后按
 *    单元取（或建）本设备的节点上下文——公共层 VideoCore.h 的 VideoNodeCtxCreate，
 *    一台设备每个视频单元至多一份，与 D3D11 一侧同一做法：主上下文按格式取
 *    （VideoCaps.h 的 CodecHomeUnit）——VDPU121 的六种旧格式以本单元的那一份作
 *    主上下文（主上下文与作业上下文同一个对象，映射、作业槽环与输出栅栏都在同一
 *    处，不要求 VDPU381 的节点），其余格式用 VDPU381 的那一份，作业上下文在该格式
 *    所在的单元（H.264、HEVC、VP9 就是主上下文，AV1 在 VDPU981）。节点序取自打开
 *    适配器时查到的节点映射（D3D9Video.h 的 D3D9VideoCaps），映射里没有所需单元时
 *    建解码设备失败并写原因。上下文随设备，与 D3D11 一侧的 VideoDecoderCtx 同一
 *    语义。
 *
 *    拆（DestroyDecodeDevice）：本节点的解码设备计数减一，计数只作记账与日志，
 *    上下文不在这里拆。设备销毁时经 D3D9VideoDecodeDestroyDevice 拆掉还留着的
 *    节点上下文（VideoNodeCtxDestroy：先栅栏、再命令缓冲、最后上下文）。
 *
 *    一帧：SetDecodeRenderTarget 记下目标资源与子资源号（子资源号即解码目标表面
 *    数组的层号，本帧写进的那一层）；表面号取图像参数的 CurrPic.Index7Bits，与
 *    子资源号相等是程序按数组顺序编号时的情形；DecodeBeginFrame 核对保护密钥与上一帧、选
 *    作业槽并清本帧状态；DecodeExecute 把缓冲描述换算成 DXVA 编号、从压缩缓冲的
 *    后备存储里取数据、按 D3D11 一侧的同一份规则核对缓冲集合，再拷进本帧状态与
 *    作业槽的码流块；DecodeEndFrame 把本帧收下的缓冲交给解码器公共层。
 *
 *    解码器级缓冲（行缓冲、四个作业槽的码流与私有表、每个表面号一块 colmv，VP9
 *    的上下文块、段图块与每帧块，AV1 的解码器级块、每作业块、内部参考面与 CDF
 *    副本，VDPU121 六种旧格式的按表面号原生缓冲、VP8 分段图、MPEG-4 直接模式
 *    缓冲与作业槽辅助块）、作业槽环、表面号表、各格式的跨帧状态与全部格式的
 *    结束帧都在解码器公共层（vcore_decode.h 的 VideoCoreDecoder，嵌在解码设备的
 *    私有数据里），与 D3D11 一侧同一份：本文件只把 DXVA2 的入参换成公共层的输入，
 *    输出目标、P010 转换与目标表面记栅栏值、旧格式的原生布局拷贝与 N-VOP 的缓冲
 *    拷贝经 VideoCoreFrameSink 回调交还本文件。32 位映射、作业槽与目标表面的栅栏
 *    都按主上下文；AV1 的作业提交在 VDPU981 的作业上下文，经公共层接力到主上下文
 *    的栅栏上。旧格式（VDPU121）的解码单元只写按表面号的原生缓冲：应用表面由
 *    3D 上下文写（native_copy 的两次绘制，目标平面是解码目标这一层的 R8、R8G8
 *    平面别名），视频栅栏不记（应用表面的等待按同一 3D 上下文的次序保证，P010
 *    转换同一口径）；解码目标的表面号表按号清（VideoCoreDecLegacyForget）。
 *
 *    10 位目标（P010）：VDPU381 写不出 P010，解码单元写资源的紧凑区；提交之后、
 *    3D 上下文已排好对本帧视频栅栏的等待时，经 D3D9VideoResourceB10Convert（公共层
 *    的 VideoCoreB10Convert）把这一层的紧凑区转成 P010 的两个平面。AV1 的后处理器
 *    直接写应用表面的两个平面，不转换；NV12 目标没有紧凑区，也不转换。
 *
 *    扩展执行（DecodeExtensionExecute）按核定不支持：返回 E_NOTIMPL 并写功能号与
 *    缓冲长度，同一功能号只写第一次。扩展设备的能力查询报 0 个 GUID，程序正常
 *    不会走到这里。
 *
 *    入口都持 D3D9PipeLockGuard（运行时有工作线程），拒绝与不支持写对象、字段与
 *    取值，同一原因只写第一次。
 * 文档：VID-D9V-DEC
 */

#include "D3D9Private.h"

#include "D3D9Video.h"
#include "D3D9VideoCaps.h"
#include "D3D9VideoState.h"
#include "Debug.h"
#include "VideoCore.h"
#include "VideoCoreVp.h"
#include "vcore_decode.h"

#include "util/os_time.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* kmod 与 panfrost 视频入口的原型在 VideoKmod.h（经 VideoCore.h 取到），与 D3D11
 * 一侧同一份。 */

using namespace d3d10umd_d9vstate;
using namespace d3d10umd_d9vcaps;

/* 提交结果与公共层 VideoSubmitOutcome 逐值相同（本文件按 VideoOutcome 判上报）。 */
static_assert((unsigned)VIDEO_SUBMIT_OK == (unsigned)VIDEO_OUTCOME_OK &&
                 (unsigned)VIDEO_SUBMIT_FAILED == (unsigned)VIDEO_OUTCOME_FAILED &&
                 (unsigned)VIDEO_SUBMIT_DEVICE_LOST ==
                    (unsigned)VIDEO_OUTCOME_DEVICE_LOST,
              "video submit outcome values match VideoCore.h");

/* 解码目标这一层的 R8、R8G8 平面别名（旧格式原生布局拷贝的目标平面，定义在
 * D3D9VideoResource.cpp）。多层数组是按层另导的单层别名（存在资源上，随资源放），
 * 单层资源是资源级别名；借用引用，只在当帧用。返回 0 成功；层号越界或别名不可用
 * 回非 0（out 两项清空），原因已写。 */
int
D3D9VideoResourceNativePlanes(D3D9Device *device, D3D9Resource *resource,
                              uint32_t layer, struct pipe_resource *out[2]);


/* 一个视频节点在本设备上的上下文。refs 是这个节点上还挂着的解码设备数，只作记账
 * 与日志：建第一个解码设备时建上下文，上下文留到整个设备销毁（与 D3D11 一侧
 * VideoDecoderCtx 同一语义：上下文随设备、缓冲随解码器）。 */
struct D3D9DecodeDevice;

struct D3D9DecodeNode
{
   struct VideoNodeCtx ctx;   /* 公共层：kmod 上下文、命令缓冲与监视栅栏 */
   uint32_t            ordinal; /* 建上下文时取自节点映射的节点序（日志用） */
   unsigned            refs;
   bool                built;
   /* 这个节点上的解码设备（经 D3D9DecodeDevice::next 链起）。解码目标销毁时沿它
    * 清各解码设备表面号表里指向该表面的项（D3D9VideoDecodeSurfaceDestroy）。 */
   struct D3D9DecodeDevice *decoders;
};

/* 节点表按视频单元存：下标 = 单元号 - 1（VideoCaps.h 的 VideoUnit，八个单元；
 * 单元 6 是 VEPU121 编码单元、用户态解码不用，单元 7、8 是 RGA3 与 IEP2）。
 * 下标 D3D9_DECODE_HOME 是 VDPU381 的那一份，即每个解码设备的主上下文。 */
enum {
   D3D9_DECODE_NODES = d3d10umd_vidcaps::VIDEO_UNIT_COUNT,
   D3D9_DECODE_HOME = d3d10umd_vidcaps::VIDEO_UNIT_VDPU381 - 1
};

/* 一帧收的压缩缓冲描述最多几条。DXVA2 的解码一帧至多十四类缓冲，32 条足够；
 * 超出按原因拒绝，不静默截断。 */
enum { D3D9_DECODE_MAX_BUFFERS = 32 };

/* 解码设备的私有数据（D3D9Object 的 payload，同 D3D9QueryData 的放法）。
 * 只放标量与指针，随 D3D9_OBJECT_DECODE_DEVICE 的对象一起分配与释放。
 * 片表另分配（slices），拆解码设备时放；块与各格式的跨帧状态在解码器公共层的
 * 对象里（core），随它建与放。 */
struct D3D9DecodeDevice
{
   D3D9Device *device;      /* 建它的设备（拆设备时按它取节点表） */
   unsigned    codec;       /* d3d10umd_vidcaps::Codec 的值 */
   unsigned    home;        /* 主上下文在节点表的下标（CodecHomeUnit - 1；旧格式
                             * 是 VDPU121，其余格式是 VDPU381） */
   unsigned    node;        /* 作业上下文在节点表的下标（单元号 - 1） */
   uint32_t    width;       /* 解码描述的样本宽 */
   uint32_t    height;      /* 解码描述的样本高 */
   uint32_t    format;      /* DXVADDI_VIDEODESC::Format 原值（D3DDDIFORMAT） */
   bool        frame_open;  /* BeginFrame 之后、EndFrame 之前 */
   unsigned    frames;      /* 结束帧次数（含失败的一帧） */
   HANDLE      target;      /* SetDecodeRenderTarget 记下的目标资源 */
   UINT        target_sub;  /* 目标资源上的子资源号（层号，本帧写进的那一层） */

   /* 本帧的片表副本：上一帧收到几片由缓冲集合核对给出，容量按建解码设备时的
    * 样本宽高取片数上限（旧格式不随幅面变：MPEG 系 544、VP8 恰 1）。各格式的
    * 片控制结构大小不同，按编码格式分配；旧格式的 MPEG 系与 VP8 都进这一份。 */
   uint8_t                 *slices;
   uint32_t                 slice_cap;
   uint32_t                 slice_unit;
   uint32_t                 slot;            /* 本帧的作业槽 */
   uint32_t                 bitstream_bytes; /* 本帧码流的字节数 */
   d3d10umd_viddec::FrameBuffers buffers;    /* 本帧四类缓冲的份数与大小 */
   /* 四种主要格式各一份图像参数的副本，量化矩阵只有 H.264 与 HEVC 各一份，
    * 按编码格式取用与拷贝。VP9 的片控制恰一项，执行阶段直接拷进 vp9_slice，
    * 结束帧读它（H.264、HEVC 与 AV1 的片表在 slices 里）。VDPU121 旧格式另三份
    * 图像参数（MPEG 系、MPEG-4、VP8）与一份量化矩阵（MPEG 系与 MPEG-4 共用），
    * 片表共用 slices。 */
   DXVA_PicParams_H264      pic;
   DXVA_Qmatrix_H264        qm;
   DXVA_PicParams_HEVC      hevc_pic;
   DXVA_Qmatrix_HEVC        hevc_qm;
   DXVA_PicParams_VP9       vp9_pic;
   DXVA_Slice_VPx_Short     vp9_slice;
   DXVA_PicParams_AV1       av1_pic;
   DXVA_PictureParameters   mpeg_pic;
   DXVA_QmatrixData         mpeg_qm;
   DXVA_PicParams_MPEG4_PART2 mpeg4_pic;
   DXVA_PicParams_VP8       vp8_pic;
   /* 解码器公共层的解码器对象：块、作业槽、表面号表与各格式的跨帧状态（与
    * D3D11 一侧同一份）。core.built 为 0 表示块没建。 */
   struct VideoCoreDecoder  core;
   struct D3D9DecodeDevice *next;            /* 同一节点上的下一个解码设备 */
};

/* 拒绝的限频位，按原因一项（同一个原因只写第一次，之后不再写）。建解码设备
 * 的判据之外另占两槽："编码格式的块没接"（软件档与库拒绝）与"profile 没有
 * 报出"。 */
enum {
   DEC_CREATE_CODEC_SLOT = DEC_CREATE_VERDICT_COUNT,
   DEC_CREATE_NOT_REPORTED_SLOT,
   DEC_CREATE_SLOT_COUNT
};
static volatile LONG s_create_reject[DEC_CREATE_SLOT_COUNT];
static volatile LONG s_target_reject[DEC_TARGET_VERDICT_COUNT];
static volatile LONG s_frame_reject[DEC_FRAME_VERDICT_COUNT];
/* 执行一帧的拒绝与失败按原因各记第一次：建块的失败、开始帧等作业槽、执行的
 * 各条核对各占一槽。不同原因不并进同一槽，否则后到的原因一行也不写。 */
enum {
   DEC_EXEC_BAD_HANDLE = 0,   /* hBuffer 不是压缩缓冲资源 */
   DEC_EXEC_BAD_TYPE,         /* 类型换不出 DXVA 编号 */
   DEC_EXEC_BAD_RANGE,        /* 偏移与长度越过后备存储 */
   DEC_EXEC_NOT_ACCEPTED,     /* 逐条受理不成立（类型、大小、落点、码流份数） */
   DEC_EXEC_STREAM_MAP,       /* 码流块的 CPU 入口映射不到 */
   DEC_EXEC_STORE,            /* 片控制放不进片表副本 */
   DEC_EXEC_TOO_MANY,         /* 描述条数超过上限 */
   DEC_EXEC_NOT_BUILT,        /* 格式的解码器级缓冲没接 */
   DEC_EXEC_SLOT_WAIT,        /* 四槽都忙，等栅栏失败 */
   DEC_EXEC_REJECT_COUNT
};
static volatile LONG s_execute_reject[DEC_EXEC_REJECT_COUNT];
/* 结束帧的拒绝与失败按原因各记第一次；结束帧各格式的原因在解码器公共层，记在
 * 解码设备自己的公共层对象里。 */
enum {
   DEC_END_CODEC = 0,         /* 格式的解码器级缓冲没接 */
   DEC_END_REJECT_COUNT
};
static volatile LONG s_end_reject[DEC_END_REJECT_COUNT];
/* 扩展执行的功能号各记一次：表满之后不再写新的功能号。 */
enum { D3D9_EXTENSION_FUNCS_LOGGED = 16 };
static volatile LONG s_extension_lock;
static unsigned s_extension_funcs[D3D9_EXTENSION_FUNCS_LOGGED];
static unsigned s_extension_count;

/* D3D9Object 的 payload 起点（与 D3D9QueryDataCast 同一放法与对齐核对）。 */
static D3D9DecodeDevice *
DecodeDeviceCast(D3D9Object *object)
{
   static_assert(offsetof(D3D9Object, data) % alignof(void *) == 0,
                 "decode device payload misaligned");
   return (D3D9DecodeDevice *)object->data;
}

/* 句柄是不是一个解码设备，是就回它的私有数据。句柄不是本类对象时返回 NULL。 */
static D3D9DecodeDevice *
DecodeDeviceOf(D3D9Device *device, HANDLE hDecode)
{
   D3D9Object *object = (D3D9Object *)hDecode;

   if (!object || object->kind != D3D9_OBJECT_DECODE_DEVICE)
      return NULL;
   D3D9DecodeDevice *dec = DecodeDeviceCast(object);
   return dec->device == device ? dec : NULL;
}

/* 本设备的节点表，第一次用到时建（两台设备各一份）。 */
static D3D9DecodeNode *
DecodeNodeTable(D3D9Device *device)
{
   if (!device->video_decode_nodes)
      device->video_decode_nodes = calloc(D3D9_DECODE_NODES,
                                          sizeof(D3D9DecodeNode));
   return (D3D9DecodeNode *)device->video_decode_nodes;
}

/* GUID 换成公共层的 CapsGuid（两者都是 4 + 2 + 2 + 8 字节，字段次序相同）。 */
static d3d10umd_vidcaps::CapsGuid
DecodeGuidToCaps(const GUID *guid)
{
   d3d10umd_vidcaps::CapsGuid caps;

   memcpy(&caps, guid, sizeof caps);
   return caps;
}

/* 运行时的配置结构换成能力表用的镜像（D3D9VideoCaps.h 的 DecodeConfig，布局与
 * DXVADDI_CONFIGPICTUREDECODE 逐项相同）。 */
static DecodeConfig
DecodeConfigFromDdi(const DXVADDI_CONFIGPICTUREDECODE *config)
{
   DecodeConfig mirror;

   memcpy(mirror.encryption[0], &config->guidConfigBitstreamEncryption, 16);
   memcpy(mirror.encryption[1], &config->guidConfigMBcontrolEncryption, 16);
   memcpy(mirror.encryption[2], &config->guidConfigResidDiffEncryption, 16);
   mirror.configBitstreamRaw = config->ConfigBitstreamRaw;
   mirror.configMBcontrolRasterOrder = config->ConfigMBcontrolRasterOrder;
   mirror.configResidDiffHost = config->ConfigResidDiffHost;
   mirror.configSpatialResid8 = config->ConfigSpatialResid8;
   mirror.configResid8Subtraction = config->ConfigResid8Subtraction;
   mirror.configSpatialHost8or9Clipping = config->ConfigSpatialHost8or9Clipping;
   mirror.configSpatialResidInterleaved = config->ConfigSpatialResidInterleaved;
   mirror.configIntraResidUnsigned = config->ConfigIntraResidUnsigned;
   mirror.configResidDiffAccelerator = config->ConfigResidDiffAccelerator;
   mirror.configHostInverseScan = config->ConfigHostInverseScan;
   mirror.configSpecificIDCT = config->ConfigSpecificIDCT;
   mirror.config4GroupedCoefs = config->Config4GroupedCoefs;
   mirror.configMinRenderTargetBuffCount = config->ConfigMinRenderTargetBuffCount;
   mirror.configDecoderSpecific = config->ConfigDecoderSpecific;
   return mirror;
}

/* 能力表为该 profile 报出的配置：三个加密 GUID 与 ConfigBitstreamRaw 取公共层的
 * DecoderConfigSpecForProfile（与 D3D9Adapter.cpp 报 GETDECODECONFIGURATIONS 的
 * 同一处），其余项清 0。 */
static DecodeConfig
DecodeConfigExpected(const d3d10umd_vidcaps::CapsGuid &guid)
{
   d3d10umd_vidcaps::ProfilePlan plan = {};
   const d3d10umd_vidcaps::DecoderConfigSpec spec =
      d3d10umd_vidcaps::DecoderConfigSpecForProfile(guid, plan);
   uint8_t guid_bytes[3][16];

   memcpy(guid_bytes[0], &spec.guidConfigBitstreamEncryption, 16);
   memcpy(guid_bytes[1], &spec.guidConfigMBcontrolEncryption, 16);
   memcpy(guid_bytes[2], &spec.guidConfigResidDiffEncryption, 16);
   return DecodeConfigOf(guid_bytes, spec.configBitstreamRaw);
}

/* 配置项的字段名是三个加密 GUID 之一时回它在 encryption 里的下标，否则回 -1。
 * DecodeConfigFirstDiff 报出的 GUID 字段名就是这三个（D3D9VideoState.h）。 */
static int
DecodeEncryptionIndexOf(const char *field)
{
   static const char *const names[3] = {
      "ConfigBitstreamEncryption", "ConfigMBcontrolEncryption",
      "ConfigResidDiffEncryption"
   };

   if (!field)
      return -1;
   for (unsigned i = 0; i < 3; ++i)
      if (strcmp(field, names[i]) == 0)
         return (int)i;
   return -1;
}

/* 取（必要时建）unit 号单元的上下文：已有就沿用；没有时在节点映射给的 ordinal 号
 * 节点上建。映射里没有该单元的节点（ordinal 为 0）时不建，写一行（对象 decode
 * device、字段单元名、取值 0），与 D3D11 一侧 vd_unit_ctx_get 同一口径。成功返回 0；
 * 失败写原因回非 0。 */
static int
DecodeNodeAcquire(D3D9Device *device, uint32_t unit, uint32_t ordinal)
{
   /* 缺不同单元的节点是不同原因：按单元号各一个计数（下标 = 单元号 - 1），各写
    * 第一次。 */
   static volatile LONG s_unit_logged, s_nomap_logged[D3D9_DECODE_NODES];

   if (unit < 1u || unit > (uint32_t)D3D9_DECODE_NODES) {
      /* 格式不在能力表里时 CodecUnit 返回 0；能走到这里的格式都在表里，这一支是防御。 */
      D3D9WarnOncef(&s_unit_logged,
                    "video: CreateDecodeDevice REJECT object=decode device "
                    "field=unit value=%u expected=1..%u\n", (unsigned)unit,
                    (unsigned)D3D9_DECODE_NODES);
      return -1;
   }
   D3D9DecodeNode *nodes = DecodeNodeTable(device);

   if (!nodes) {
      D3D9Warnf("video: CreateDecodeDevice out of memory (object=decode device "
                "field=video_decode_nodes bytes=%u)\n",
                (unsigned)(D3D9_DECODE_NODES * sizeof(D3D9DecodeNode)));
      return -1;
   }
   D3D9DecodeNode *node = &nodes[unit - 1u];
   if (node->built) {
      ++node->refs;
      return 0;
   }
   const char *name = d3d10umd_vidcaps::VIDEO_NODE_NAMES[unit - 1u].name;
   if (name == NULL)
      name = "(unit without a name)";
   if (ordinal == 0u) {
      D3D9WarnOncef(&s_nomap_logged[unit - 1u],
                    "video: CreateDecodeDevice REJECT object=decode device "
                    "field=%s value=0 (the node map has no node for unit %u; see "
                    "the 'node-map' part of the caps summary line)\n", name,
                    (unsigned)unit);
      return -1;
   }
#ifdef D3D10UMD_HAVE_VCODEC
   struct pan_kmod_dev *dev = panfrost_wddm_video_kmod_dev(device->screen);
   if (!dev) {
      D3D9Warnf("video: CreateDecodeDevice REJECT object=decode device "
                "field=kmod_dev value=NULL (not CSF or kmod not built)\n");
      return -1;
   }
   if (VideoNodeCtxCreate(dev, ordinal, unit, &node->ctx) != 0) {
      /* 公共层已写原因（带节点序与单元号）。 */
      D3D9Warnf("video: CreateDecodeDevice FAIL object=video context "
                "field=NodeOrdinal value=%u\n", (unsigned)ordinal);
      return -1;
   }
   node->ordinal = ordinal;
   node->built = true;
   node->refs = 1;
   return 0;
#else
   D3D9Warnf("video: CreateDecodeDevice REJECT object=decode device "
             "field=vcodec value=absent (built without register library) "
             "node=%u\n", (unsigned)ordinal);
   return -1;
#endif
}

/* 一个单元的解码设备少了一台：计数减一。上下文随设备（D3D11 一侧 VideoDecoderCtx
 * 同一语义），这里不拆；计数只作记账，供设备销毁时写原因。 */
static void
DecodeNodeRelease(D3D9Device *device, uint32_t unit)
{
   D3D9DecodeNode *nodes = (D3D9DecodeNode *)device->video_decode_nodes;

   if (!nodes || unit < 1u || unit > (uint32_t)D3D9_DECODE_NODES)
      return;
   D3D9DecodeNode *node = &nodes[unit - 1u];
   if (!node->built || !node->refs)
      return;
   --node->refs;
}

/* 一个解码设备要用的上下文（D3D9VideoState.h 的 DecodeNodesOf）：先取主上下文
 * （VDPU381；32 位映射走它的分页队列），作业上下文在别的单元时（AV1 在 VDPU981）
 * 再取那一份。输出与 3D 一侧的等待都记在主上下文的栅栏上。成功返回 0；失败时已取的
 * 退回、回非 0（原因已写）。 */
static int
DecodeNodesAcquireFor(D3D9Device *device, const d3d10umd_d9vstate::DecodeNodes &n)
{
   if (DecodeNodeAcquire(device, n.home_unit, n.home_ordinal) != 0)
      return -1;
   if (n.job_unit != n.home_unit &&
       DecodeNodeAcquire(device, n.job_unit, n.job_ordinal) != 0) {
      DecodeNodeRelease(device, n.home_unit);
      return -1;
   }
   return 0;
}

/* home 与 job 是主、作业上下文的节点表下标（D3D9DecodeDevice::home 与 ::node）。
 * 旧格式的两份是同一个对象（CodecHomeUnit = CodecUnit = VDPU121），只减一次。 */
static void
DecodeNodesReleaseFor(D3D9Device *device, unsigned home, unsigned job)
{
   if (job != home)
      DecodeNodeRelease(device, job + 1u);
   DecodeNodeRelease(device, home + 1u);
}

/* 视频处理（RGA3）的上下文（单元 7）：放在本设备的按单元节点表里（D3D9_DECODE_NODES
 * 那一组），第一次用到时按节点映射的节点序建。建法与 DecodeNodeAcquire 相同，只是
 * 不计解码设备的引用数（refs 归零：这台上下文随设备，拆设备时不算"还在用"）。
 * 节点映射没有该单元的节点、kmod 设备取不到或建上下文失败时返回 NULL，原因各写
 * 一行（建上下文的失败行由公共层写，带节点序与单元号）。 */
struct VideoNodeCtx *
D3D9VideoVpHwCtx(D3D9Device *device, uint32_t unit)
{
   static volatile LONG s_nomap_logged, s_table_logged, s_dev_logged;

   if (!device || unit < 1u || unit > (uint32_t)D3D9_DECODE_NODES)
      return NULL;

   const D3D9VideoCaps *caps = D3D9VideoCapsOfDevice(device);
   const uint32_t ordinal =
      caps && caps->nodes_read ? caps->node_ordinal[unit - 1u] : 0u;
   const char *name = d3d10umd_vidcaps::VIDEO_NODE_NAMES[unit - 1u].name;
   if (name == NULL)
      name = "(unit without a name)";
   if (ordinal == 0u) {
      D3D9WarnOncef(&s_nomap_logged,
                    "video: video processing REJECT object=rga3 context "
                    "field=%s value=0 (the node map has no node for unit %u; "
                    "see the 'node-map' part of the caps summary line)\n",
                    name, (unsigned)unit);
      return NULL;
   }

   D3D9DecodeNode *nodes = DecodeNodeTable(device);
   if (!nodes) {
      D3D9WarnOncef(&s_table_logged,
                    "video: video processing out of memory (object=rga3 context "
                    "field=video_decode_nodes bytes=%u)\n",
                    (unsigned)(D3D9_DECODE_NODES * sizeof(D3D9DecodeNode)));
      return NULL;
   }
   D3D9DecodeNode *node = &nodes[unit - 1u];
   if (node->built)
      return &node->ctx;

#ifdef D3D10UMD_HAVE_VCODEC
   struct pan_kmod_dev *dev = panfrost_wddm_video_kmod_dev(device->screen);
   if (!dev) {
      D3D9WarnOncef(&s_dev_logged,
                    "video: video processing REJECT object=rga3 context "
                    "field=kmod_dev value=NULL (not CSF or kmod not built)\n");
      return NULL;
   }
   if (VideoNodeCtxCreate(dev, ordinal, unit, &node->ctx) != 0) {
      D3D9Warnf("video: video processing FAIL object=video context "
                "field=NodeOrdinal value=%u unit=%u\n", (unsigned)ordinal,
                (unsigned)unit);
      return NULL;
   }
   node->ordinal = ordinal;
   node->built = true;
   node->refs = 0;
   return &node->ctx;
#else
   D3D9WarnOncef(&s_dev_logged,
                 "video: video processing REJECT object=rga3 context "
                 "field=vcodec value=absent (built without register library) "
                 "node=%u\n", (unsigned)ordinal);
   return NULL;
#endif
}

/* 32 位映射用的上下文（选分页队列）：有解码主上下文（VDPU381）时用它（与解码同一
 * 做法：映射在它的分页队列上建），否则用 RGA3 自己的；节点映射里没有 RGA3 而有
 * IEP2 时用 IEP2 的（第一次用到时建，次序见 VideoCaps.h 的 VpHwMapUnit）。都没有时
 * 返回 NULL。*out_node 写选中的节点在节点表的下标。 */
struct VideoNodeCtx *
D3D9VideoVpHwMapCtx(D3D9Device *device, unsigned *out_node)
{
   D3D9DecodeNode *nodes =
      device ? (D3D9DecodeNode *)device->video_decode_nodes : NULL;

   if (out_node != NULL)
      *out_node = 0u;
   if (nodes && nodes[D3D9_DECODE_HOME].built)
      return &nodes[D3D9_DECODE_HOME].ctx;
   const unsigned rga3 = d3d10umd_vidcaps::VIDEO_UNIT_RGA3 - 1u;
   if (nodes && rga3 < (unsigned)D3D9_DECODE_NODES && nodes[rga3].built) {
      if (out_node != NULL)
         *out_node = rga3;
      return &nodes[rga3].ctx;
   }

   /* 只有节点映射里没有 RGA3、有 IEP2 时才建 IEP2 的上下文来映射；有 RGA3 却没建
    * （开关关或已停用）时照旧返回 NULL。 */
   const D3D9VideoCaps *caps = device ? D3D9VideoCapsOfDevice(device) : NULL;
   if (caps == NULL || !caps->nodes_read)
      return NULL;
   d3d10umd_vidcaps::VideoNodeMap map = d3d10umd_vidcaps::VideoNodeMapEmpty();
   for (unsigned u = 0; u < (unsigned)d3d10umd_vidcaps::VIDEO_UNIT_COUNT; ++u)
      map.ordinal[u] = caps->node_ordinal[u];
   if (d3d10umd_vidcaps::VpHwMapUnit(false, map) !=
       (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_IEP2)
      return NULL;
   struct VideoNodeCtx *ctx =
      D3D9VideoVpHwCtx(device, d3d10umd_vidcaps::VIDEO_UNIT_IEP2);
   if (ctx != NULL && out_node != NULL)
      *out_node = d3d10umd_vidcaps::VIDEO_UNIT_IEP2 - 1u;
   return ctx;
}

/* 把解码设备从它所在节点的链上摘下（拆解码设备时）。 */
static void
DecodeNodeUnlink(D3D9Device *device, D3D9DecodeDevice *dec)
{
   D3D9DecodeNode *nodes = (D3D9DecodeNode *)device->video_decode_nodes;

   if (!nodes)
      return;
   for (D3D9DecodeDevice **link = &nodes[dec->node].decoders; *link;
        link = &(*link)->next) {
      if (*link == dec) {
         *link = dec->next;
         dec->next = NULL;
         return;
      }
   }
}

/* 在块的一段上取 CPU 指针（不等待、不换 BO）。码流与私有表的映射一律取
 * PIPE_MAP_UNSYNCHRONIZED：丢弃式映射会让 gallium 换掉后备 BO，而这块分配的
 * 视频单元 32 位地址在建块时已经登记，换了 BO 地址就失效。 */
static void *
DecodeMapRange(D3D9Device *device, struct pipe_resource *res, unsigned usage,
               uint32_t offset, uint32_t bytes,
               struct pipe_transfer **transfer)
{
   struct pipe_box box;
   box.x = (int)offset;
   box.y = 0;
   box.z = 0;
   box.width = (int)bytes;
   box.height = 1;
   box.depth = 1;
   return device->pipe->buffer_map(device->pipe, res, 0, usage, &box, transfer);
}

#ifdef D3D10UMD_HAVE_VCODEC
/* 同步与出错的三处限频位：提交收尾的一行按结果各一次（提交失败、设备丢失），
 * 3D 读取之前的等待两行（取不到 3D 上下文、等待失败），Lock 之前的等待一行。
 * 这三组都在本文件内，计数不分设备（同一原因写到第一次即止）。 */
static volatile LONG s_submit_result_logged[2];
static volatile LONG s_read_wait_logged[2];
static volatile LONG s_lock_wait_logged;

/* 设备丢失的上报口（公共层发现设备丢失时回调一次）。写对象、字段与取值：对象
 * 是解码设备，字段是栅栏值，取值是视频栅栏读回的饱和值、提交回的 NT 码与发现
 * 路径。同一路只写第一次，之后只计数（VideoLostPath 的位即限频位）；随后按
 * D3D9 现行的设备丢失处理推进设备状态（D3D9State.cpp 的 D3D9DeviceRecordCallback，
 * 与运行时回调回设备移除码同一条路），之后的入口由 D3D9DeviceStateGate 回
 * D3DDDIERR_DEVICEREMOVED。 */
static void
DecodeLostReport(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason)
{
   D3D9Device *device = (D3D9Device *)ctx;

   if (!device)
      return;

   const unsigned path = VideoLostPathOf(reason);
   device->video_lost_hits++;
   if (!(device->video_lost_mask & path)) {
      device->video_lost_mask |= path;
      D3D9Warnf("video: decode device lost (object=decode device field=fence "
                "value=%llu nt=0x%08lX reason=%s path=0x%x device=%p hits=%u "
                "-> D3DDDIERR_DEVICEREMOVED (0x%08lx)\n",
                (unsigned long long)fence_value, (long)nt,
                reason ? reason : "unrecorded", path, (void *)device,
                device->video_lost_hits,
                d3d10umd_d9lost::D3DDDIERR_DEVICEREMOVED_VALUE);
   }

   D3D9DeviceRecordCallback(
      device, (HRESULT)d3d10umd_d9lost::D3DDDIERR_DEVICEREMOVED_VALUE, false,
      "video-decode");
}

/* 视频处理硬件发现设备丢失时的上报口（公共层的 VideoCoreLostSink 回调）：与解码
 * 同一路推进设备状态，日志的对象写 RGA3 的上下文（作业在单元 7 的上下文上）。 */
void
D3D9VpHwLostReport(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason)
{
   D3D9Device *device = (D3D9Device *)ctx;

   if (!device)
      return;

   const unsigned path = VideoLostPathOf(reason);
   device->video_lost_hits++;
   if (!(device->video_lost_mask & path)) {
      device->video_lost_mask |= path;
      D3D9Warnf("video: video processing device lost (object=rga3 context "
                "field=fence value=%llu nt=0x%08lX reason=%s path=0x%x device=%p "
                "hits=%u -> D3DDDIERR_DEVICEREMOVED (0x%08lx)\n",
                (unsigned long long)fence_value, (long)nt,
                reason ? reason : "unrecorded", path, (void *)device,
                device->video_lost_hits,
                d3d10umd_d9lost::D3DDDIERR_DEVICEREMOVED_VALUE);
   }

   D3D9DeviceRecordCallback(
      device, (HRESULT)d3d10umd_d9lost::D3DDDIERR_DEVICEREMOVED_VALUE, false,
      "video-processing");
}

/* 一帧提交的收尾：按结果决定写不写原因、要不要按设备丢失推进状态（判定在
 * D3D9VideoState.h 的 VideoSubmitReportOf）。对象是解码设备句柄，字段是这一路
 * 的名字（提交、3D → 视频的等待），取值是结果与栅栏值。设备已丢失时返回码换成
 * D3DDDIERR_DEVICEREMOVED，其余失败返回 E_FAIL。 */
static HRESULT
DecodeSubmitResult(D3D9Device *device, HANDLE hDecode, unsigned outcome,
                   const char *field, uint64_t fence_value)
{
   const unsigned report =
      VideoSubmitReportOf(outcome, device ? device->device_state
                                          : d3d10umd_d9lost::DEVICE_OK);

   if (report != VIDEO_REPORT_NONE) {
      D3D9WarnOncef(&s_submit_result_logged[report - 1u],
                    "video: DecodeEndFrame FAIL object=decode device handle=%p "
                    "field=%s value=%s fence=%llu device=%p state=%s -> %s\n",
                    hDecode, field, VideoOutcomeName(outcome),
                    (unsigned long long)fence_value, (void *)device,
                    d3d10umd_d9lost::DeviceStateName(
                       device ? device->device_state
                              : d3d10umd_d9lost::DEVICE_OK),
                    report == VIDEO_REPORT_DEVICE_LOST
                       ? "D3DDDIERR_DEVICEREMOVED" : "E_FAIL");
   }

   if (!device)
      return E_FAIL;
   return D3D9DeviceFailureResult(device, E_FAIL, "DecodeEndFrame");
}

/* 本设备主上下文（VDPU381）的 kmod 设备与视频栅栏。主上下文收 H.264、HEVC 与 VP9；
 * AV1 在 VDPU981 的作业上下文上解码，作业经 VideoCoreChainFence 接到主上下文的栅栏
 * 上，输出表面记的也是主上下文的值。旧格式的目标不记视频栅栏（DecodeSinkRecord），
 * fence 0 在调用方就走不到等待。上下文还没建（本设备没建过解码设备）时返回 false：这块表面
 * 不是本设备解出来的，跨设备的次序由运行时自己保。 */
static bool
DecodeNodeFence(D3D9Device *device, struct pan_kmod_dev **out_dev,
                struct pan_wddm_fence **out_fence)
{
   D3D9DecodeNode *nodes = (D3D9DecodeNode *)device->video_decode_nodes;

   if (!nodes)
      return false;
   D3D9DecodeNode *home = &nodes[D3D9_DECODE_HOME];
   if (!home->built || !home->ctx.dev || !home->ctx.hcontext)
      return false;
   *out_dev = home->ctx.dev;
   *out_fence = &home->ctx.fence;
   return true;
}

/* 视频处理硬件的作业在 3D 读取之前排不上等待：写一行原因。 */
static volatile LONG s_vphw_read_wait_logged;

/* 3D 读取解码表面之前的一次 GPU 等待（判定在 VideoSyncBefore3DRead）。挂在 3D
 * 上下文（本设备的组句柄）上，此后排进 3D 上下文的工作都在这次等待之后。两路都
 * 等：解码写它的视频栅栏（主上下文）与视频处理写过它的作业（RGA3 上下文；执行层
 * 提交之后已在 3D 上下文上排过一次等待，这里按表面记的值再排一次，覆盖输出表面被
 * 另一个对象当输入、以及等待之后又提交了新作业的路径）。失败只写原因：读取入口
 * 仍然走，不因为这行日志改变行为。 */
void
D3D9VideoWaitBefore3DRead(D3D9Device *device, D3D9Resource *resource,
                          const char *entry)
{
   if (!device || !resource || !resource->video || !device->pipe)
      return;

   const uint64_t surface_fence = D3D9VideoResourceFenceValue(resource);
   const struct VideoVpHwUse *hw = D3D9VideoResourceVpHwUse(resource);
   if (surface_fence == 0u && !VideoVpHwWaitNeeded(hw))
      return;

   uint32_t group = 0;
   if (panfrost_wddm_video_context_sync(device->pipe, &group, NULL) != 0 ||
       group == 0) {
      D3D9WarnOncef(&s_read_wait_logged[0],
                    "video: 3D read wait skipped (object=video surface "
                    "resource=%p entry=%s fence=%llu group=%u "
                    "reason=no-3d-context)\n",
                    (void *)resource, entry,
                    (unsigned long long)(surface_fence != 0u ? surface_fence
                                                             : hw->fence),
                    group);
      return;
   }

   /* 解码写它的视频栅栏（主上下文）。 */
   struct pan_kmod_dev *dev = NULL;
   struct pan_wddm_fence *fence = NULL;
   if (surface_fence != 0u && DecodeNodeFence(device, &dev, &fence)) {
      const uint64_t now = pan_wddm_fence_read(fence);
      const VideoWaitPlan plan = VideoSyncBefore3DRead(
         surface_fence, now, device->device_state,
         D3D9VideoResourceReadWaitValue(resource));
      if (plan.deviceLost) {
         DecodeLostReport(device, now, 0u, "video-fence");
      } else if (plan.wait) {
         const int wr = pan_wddm_fence_wait_from_gpu(dev, (uint64_t)group, 1,
                                                     fence, &plan.value);
         if (wr == 0) {
            D3D9VideoResourceNoteReadWait(resource, plan.value);
         } else {
            D3D9WarnOncef(&s_read_wait_logged[1],
                          "video: 3D read wait failed (object=decode target "
                          "resource=%p entry=%s field=video->3D value=%llu "
                          "current=%llu group=%u ret=%d)\n",
                          (void *)resource, entry,
                          (unsigned long long)plan.value,
                          (unsigned long long)now, group, wr);
            if (wr == -ENODEV)
               DecodeLostReport(device, now, 0u, "video-fence-wait");
         }
      }
   }

   /* 视频处理写过它：RGA3 上下文上的栅栏。这张表面记的值之后可能又推进过，
    * 因此不按"已排过等待"短路（每次读之前都排一次，排在同一提交点之后没有额外
    * 代价）。 */
   if (VideoVpHwWaitNeeded(hw) && hw->ctx->dev != NULL &&
       hw->ctx->fence.handle != 0) {
      const uint64_t now = pan_wddm_fence_read(&hw->ctx->fence);
      const VideoWaitPlan plan =
         VideoSyncBefore3DRead(hw->fence, now, device->device_state, 0u);
      if (plan.deviceLost) {
         D3D9VpHwLostReport(device, now, 0u, "video-fence");
      } else if (plan.wait) {
         const uint64_t value = plan.value;
         const int wr = pan_wddm_fence_wait_from_gpu(hw->ctx->dev,
                                                     (uint64_t)group, 1,
                                                     &hw->ctx->fence, &value);
         if (wr != 0) {
            D3D9WarnOncef(&s_vphw_read_wait_logged,
                          "video: 3D read wait failed (object=rga3 surface "
                          "resource=%p entry=%s field=video->3D value=%llu "
                          "current=%llu group=%u ret=%d)\n",
                          (void *)resource, entry, (unsigned long long)value,
                          (unsigned long long)now, group, wr);
            if (wr == -ENODEV)
               D3D9VpHwLostReport(device, now, 0u, "video-fence-wait");
         }
      }
   }
}

/* Lock 之前的一次 CPU 等待（判定在 VideoSyncBeforeCpuLock）：等到完成或设备丢失
 * （VideoCoreCpuWait，不设上限；到点照旧访问会读到解码之前的数据）。设备丢失
 * 经 DecodeLostReport 推进设备状态，之后的入口由状态门回设备已移除；其它等待
 * 失败已写原因，锁仍然进行。DoNotWait 的锁遇到未满足的点返回 false，调用方回
 * D3DDDIERR_WASSTILLDRAWING。 */
bool
D3D9VideoWaitBeforeLock(D3D9Device *device, D3D9Resource *resource,
                        bool do_not_wait, const char *entry)
{
   if (!device || !resource || !resource->video)
      return true;

   const uint64_t surface_fence = D3D9VideoResourceFenceValue(resource);
   if (surface_fence == 0u)
      return true;

   struct pan_kmod_dev *dev = NULL;
   struct pan_wddm_fence *fence = NULL;
   if (!DecodeNodeFence(device, &dev, &fence))
      return true;

   const uint64_t now = pan_wddm_fence_read(fence);
   const VideoWaitPlan plan =
      VideoSyncBeforeCpuLock(surface_fence, now, device->device_state);
   if (plan.deviceLost) {
      DecodeLostReport(device, now, 0u, "video-fence");
      return true;
   }
   if (!plan.wait)
      return true;
   if (do_not_wait)
      return false;

   VideoCoreLostSink lost;
   lost.report = DecodeLostReport;
   lost.ctx = device;
   const int wr = VideoCoreCpuWait(dev, fence, plan.value, &lost, "video-fence-wait");
   if (wr != 0) {
      D3D9WarnOncef(&s_lock_wait_logged,
                    "video: Lock wait failed (object=decode target resource=%p "
                    "entry=%s field=fence value=%llu current=%llu ret=%d)\n",
                    (void *)resource, entry, (unsigned long long)plan.value,
                    (unsigned long long)now, wr);
   }
   return true;
}

/* 视频处理硬件的作业跟踪槽的等待失败与上下文已拆：各写一行原因。 */
static volatile LONG s_vphw_wait_logged, s_vphw_ctx_gone;

/* CPU 等一块表面记下的视频处理作业（跟踪槽）：到点、没有记过或设备已丢失时不
 * 阻塞（设备丢失上报一次后照旧访问）；DoNotWait 的锁遇到未完成的点返回 false，调用
 * 方回"还在画"。等的是 RGA3 上下文上的监视栅栏，不设上限：视频与 3D 的栅栏都由
 * 内核推进，设上限会把慢而正确的作业当成错误。 */
bool
D3D9VpHwWaitUse(D3D9Device *device, const struct VideoVpHwUse *use,
                bool do_not_wait, const char *where)
{
   if (!VideoVpHwWaitNeeded(use))
      return true;

   struct VideoNodeCtx *ctx = use->ctx;
   if (ctx->dev == NULL || ctx->fence.handle == 0)
      return true;

   const uint64_t point = use->fence;
   const uint64_t now = pan_wddm_fence_read(&ctx->fence);
   const unsigned state =
      device ? device->device_state : d3d10umd_d9lost::DEVICE_OK;
   const VideoWaitPlan plan = VideoSyncBeforeCpuLock(point, now, state);
   if (plan.deviceLost) {
      if (device != NULL)
         D3D9VpHwLostReport(device, now, 0u, "video-fence");
      return true;
   }
   if (!plan.wait)
      return true;
   if (do_not_wait)
      return false;

   VideoCoreLostSink lost;
   lost.report = D3D9VpHwLostReport;
   lost.ctx = device;
   const int wr = VideoCoreCpuWait(ctx->dev, &ctx->fence, plan.value,
                                   device ? &lost : NULL, where);
   if (wr != 0) {
      D3D9WarnOncef(&s_vphw_wait_logged,
                    "video: video processing wait failed (object=rga3 context "
                    "field=fence value=%llu current=%llu ret=%d where=%s)\n",
                    (unsigned long long)plan.value,
                    (unsigned long long)now, wr, where ? where : "?");
   }
   return true;
}

/* 解码目标销毁时的限频位，按原因一项。 */
enum {
   DEC_SURF_WAIT = 0,      /* 等节点上已提交的最后一个作业失败 */
   DEC_SURF_NO_CTX,        /* 映射所在的节点上下文已拆 */
   DEC_SURF_REJECT_COUNT
};
static volatile LONG s_surface_reject[DEC_SURF_REJECT_COUNT];

void
D3D9VideoDecodeSurfaceDestroy(D3D9Device *device, HANDLE resource,
                              const D3D9DecodeSurfaceMap *map)
{
   D3D9DecodeNode *nodes = device ? (D3D9DecodeNode *)device->video_decode_nodes
                                  : NULL;
   const uint64_t map_va = map ? map->va : 0u;
   const unsigned map_node = map ? map->node : 0u;
   if (!nodes)
      goto no_ctx;

   /* 1. 各解码设备记着的目标与表面号表。表只在同一调用线程的帧入口里更新
    *    （入口都持 pipe 锁），这里没有并发写入；在途作业已在 CPU 侧组好写表，
    *    GPU 不再读主机侧的表。四种主要格式的表项按亮度地址清（地址没映射过
    *    时表里不会有指向它的项）；旧格式（VDPU121）的表项存的是按表面号的原生
    *    块地址，按亮度地址清不到，改按号清（VideoCoreDecLegacyForget，对非旧
    *    格式解码器是空操作）——D3D9 的子资源号即 DXVA 表面号，与 D3D11 一侧的
    *    视图层同号同一口径。原生块随解码器保留且地址有效，没有按号清到的项不会
    *    吊起已释放的地址。 */
   for (unsigned n = 0; n < (unsigned)D3D9_DECODE_NODES; ++n) {
      for (D3D9DecodeDevice *dec = nodes[n].decoders; dec; dec = dec->next) {
         if (dec->target == resource) {
            dec->target = NULL;
            dec->target_sub = 0;
         }
         const uint32_t kinds =
            map_va != 0 ? DecodeSurfaceLumaKinds(*map->layout) : 0u;
         const uint32_t layers = map ? map->layers : 0u;
         for (uint32_t layer = 0; layer < layers; ++layer) {
            for (uint32_t k = 0; k < kinds; ++k) {
               const uint64_t luma =
                  DecodeSurfaceLumaAt(map_va, *map->layout, layer, k);
               VideoCoreDecSurfaceClearLuma(&dec->core, luma,
                                            "resource-destroyed");
            }
            VideoCoreDecLegacyForget(&dec->core, layer);
         }
      }
   }

   if (map_va == 0)
      return;
   if (map_node >= (unsigned)D3D9_DECODE_NODES || !nodes[map_node].built)
      goto no_ctx;

   {
      /* 2. 解映射把这段 32 位地址整块释放，要等的不只是最后一次写本表面的作业：
       *    本表面还可能是之后某个作业的参考帧，那个作业只记在它自己的输出表面上。
       *    视频上下文按提交次序执行，等到各节点已提交的最高值，用过本表面的作业
       *    就都完成了（与 D3D11 一侧 VideoDecoderSurfaceUnmap 同一口径）。设备
       *    丢失的饱和值不拿来等；设备丢失（-ENODEV）时视频单元不再运行，仍然
       *    释放；其它失败说明没等到，地址不释放，留到分配销毁时由系统收回。 */
      bool keep_va = false;
      VideoCoreLostSink lost;
      lost.report = DecodeLostReport;
      lost.ctx = device;
      for (unsigned n = 0; n < (unsigned)D3D9_DECODE_NODES; ++n) {
         const struct VideoNodeCtx *ctx = &nodes[n].ctx;
         if (!nodes[n].built || ctx->fence_value == 0u ||
             ctx->fence_value == UINT64_MAX)
            continue;
         const int wr = VideoCoreCpuWait(ctx->dev, &ctx->fence, ctx->fence_value,
                                         &lost, "decode-target-unmap");
         if (wr != 0) {
            keep_va = keep_va || wr != -ENODEV;
            D3D9WarnOncef(&s_surface_reject[DEC_SURF_WAIT],
                          "video: decode target unmap wait failed "
                          "(object=decode target resource=%p field=fence "
                          "node=%u value=%llu ret=%d va=0x%llX -> %s)\n",
                          resource, (unsigned)nodes[n].ordinal,
                          (unsigned long long)ctx->fence_value, wr,
                          (unsigned long long)map_va,
                          wr != -ENODEV ? "address kept" : "address released");
         }
      }
      if (!keep_va)
         pan_wddm_kmod_video_unmap(nodes[map_node].ctx.dev, map_va, map->size,
                                   nodes[map_node].ctx.cmdbuf.paging_queue);
      return;
   }

no_ctx:
   if (map_va != 0) {
      /* 上下文已拆（设备销毁之后才放资源）：地址随分配销毁由系统收回。 */
      D3D9WarnOncef(&s_surface_reject[DEC_SURF_NO_CTX],
                    "video: decode target unmap skipped (object=decode target "
                    "resource=%p field=video context node=%u value=NULL "
                    "va=0x%llX)\n", resource, map_node + 1u,
                    (unsigned long long)map_va);
   }
}

/* 在 node 号节点上解一块视频表面在视频处理硬件上的 32 位映射（资源销毁时用）：
 * 节点上下文已拆时不解映射、写一行原因并回非 0（地址随分配销毁由系统收回）。 */
int
D3D9VideoResourceVpHwUnmap(D3D9Device *device, unsigned node, uint64_t va,
                           uint64_t size, D3D9Resource *resource)
{
   D3D9DecodeNode *nodes =
      device ? (D3D9DecodeNode *)device->video_decode_nodes : NULL;

   if (!nodes || node >= (unsigned)D3D9_DECODE_NODES || !nodes[node].built) {
      D3D9WarnOncef(&s_vphw_ctx_gone,
                    "video: video processing unmap skipped (object=video "
                    "surface resource=%p field=video context node=%u value=NULL "
                    "va=0x%llX)\n", (void *)resource, node + 1u,
                    (unsigned long long)va);
      return -1;
   }
   pan_wddm_kmod_video_unmap(nodes[node].ctx.dev, va, size,
                             nodes[node].ctx.cmdbuf.paging_queue);
   return 0;
}

#else /* !D3D10UMD_HAVE_VCODEC */

/* 软件档没有解码：建解码设备在建上下文之前就回不支持，没有视频栅栏可等。 */
void
D3D9VideoWaitBefore3DRead(D3D9Device *device, D3D9Resource *resource,
                          const char *entry)
{
   (void)device;
   (void)resource;
   (void)entry;
}

bool
D3D9VideoWaitBeforeLock(D3D9Device *device, D3D9Resource *resource,
                        bool do_not_wait, const char *entry)
{
   (void)device;
   (void)resource;
   (void)do_not_wait;
   (void)entry;
   return true;
}

void
D3D9VideoDecodeSurfaceDestroy(D3D9Device *device, HANDLE resource,
                              const D3D9DecodeSurfaceMap *map)
{
   (void)device;
   (void)resource;
   (void)map;
}

/* 软件档没有视频单元：没有作业可记，也没有地址可解。 */
void
D3D9VpHwLostReport(void *ctx, uint64_t fence_value, uint32_t nt,
                   const char *reason)
{
   (void)ctx;
   (void)fence_value;
   (void)nt;
   (void)reason;
}

bool
D3D9VpHwWaitUse(D3D9Device *device, const struct VideoVpHwUse *use,
                bool do_not_wait, const char *where)
{
   (void)device;
   (void)use;
   (void)do_not_wait;
   (void)where;
   return true;
}

int
D3D9VideoResourceVpHwUnmap(D3D9Device *device, unsigned node, uint64_t va,
                           uint64_t size, D3D9Resource *resource)
{
   (void)device;
   (void)node;
   (void)va;
   (void)size;
   (void)resource;
   return -1;
}

#endif /* D3D10UMD_HAVE_VCODEC */

/* 日志行里 D3D9 一侧的入口名与对象名（解码器公共层按它们拼行）。 */
static const VideoCoreDecNames k_d3d9_dec_names = {
   "CreateDecodeDevice", "DestroyDecodeDevice", "DecodeEndFrame", "decode device"
};

/* 解码器级缓冲（各格式的块、作业槽、表面号表与跨帧状态）由解码器公共层建：本
 * 侧只填屏、pipe、主上下文与作业上下文、编码格式、样本宽高与输出格式。32 位映射
 * 与作业槽一律按主上下文（主上下文按 CodecHomeUnit：旧格式是 VDPU121 的那一份，
 * 其余格式是 VDPU381 的那一份）；作业在作业上下文上提交（H.264、HEVC、VP9 与
 * 主上下文是同一份，AV1 是 VDPU981 的那一份，旧格式的主、作业上下文是同一个
 * 对象；建解码设备时都已取得，见 DecodeNodesAcquireFor）。失败时公共层已写原因
 * 并放掉已建的部分。 */
static int
DecodeBlocksBuild(D3D9Device *device, D3D9DecodeDevice *dec)
{
   const unsigned family = d3d10umd_d9vstate::DecodeFamilyOfCodec(dec->codec);
   if (family != d3d10umd_d9vstate::DEC_FAMILY_H264 &&
       family != d3d10umd_d9vstate::DEC_FAMILY_HEVC &&
       family != d3d10umd_d9vstate::DEC_FAMILY_VP9 &&
       family != d3d10umd_d9vstate::DEC_FAMILY_AV1 &&
       family != d3d10umd_d9vstate::DEC_FAMILY_LEGACY) {
      D3D9WarnOncef(&s_create_reject[DEC_CREATE_CODEC_SLOT],
                    "video: CreateDecodeDevice REJECT object=decode device "
                    "codec=%u field=codec value=%u reason=%s\n", dec->codec,
                    dec->codec, "codec-not-wired");
      return -1;
   }

   D3D9DecodeNode *nodes = (D3D9DecodeNode *)device->video_decode_nodes;
   VideoCoreDecoder *core = &dec->core;
   memset(core, 0, sizeof *core);
   /* 接点表与它的上下文：表按解码设备取一份模板，上下文是本设备的 3D 上下文
    * （D3D11 一侧同一份表，见 VideoCoreDecodeOps.cpp）。 */
   core->ops = *VideoCoreDecodeOps();
   core->ops.ctx = device->pipe;
   core->node_home = nodes ? &nodes[dec->home].ctx : NULL;
   core->node_job = nodes ? &nodes[dec->node].ctx : NULL;
   core->codec = dec->codec;
   core->width = dec->width;
   core->height = dec->height;
   core->output_dxgi = DxgiFormatOf(dec->format);
   core->names = &k_d3d9_dec_names;
#ifdef D3D10UMD_HAVE_VCODEC
   core->lost.report = DecodeLostReport;
   core->lost.ctx = device;
#endif
   return VideoCoreDecBuild(core);
}

/* 建解码设备。 */
HRESULT APIENTRY
D3D9CreateDecodeDevice(HANDLE hDevice, D3DDDIARG_CREATEDECODEDEVICE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "CreateDecodeDevice");
   D3D9_STATE_GATE(device, "CreateDecodeDevice");

   if (!data->pGuid || !data->pConfig) {
      D3D9Warnf("video: CreateDecodeDevice REJECT object=decode device "
                "field=%s value=NULL -> E_INVALIDARG\n",
                data->pGuid ? "pConfig" : "pGuid");
      return E_INVALIDARG;
   }

   const d3d10umd_vidcaps::CapsGuid guid = DecodeGuidToCaps(data->pGuid);
   const d3d10umd_vidcaps::ProfileRow *row = d3d10umd_vidcaps::FindProfile(guid);

   /* 读数与节点映射：查询解码 GUID 时已读过这台适配器，这里取回同一份读数；没读过
    * 时按建本设备的那台适配器的句柄与 LUID 现读（D3D9VideoCapsOfDevice）。profile
    * 必须是本适配器报出的（与解码组回答 GUID 的同一份计划，D3D11 一侧
    * CreateVideoDecoder 同一条）：表里有但没报出的行（库未就绪、节点不可用、开关
    * 关）不建，写一行原因与该行的状态短词。 */
   const D3D9VideoCaps *caps = D3D9VideoCapsOfDevice(device);
   if (row) {
      const d3d10umd_vidcaps::ProfilePlan plan = D3D9VideoProfilePlanOf(caps);
      if (d3d10umd_vidcaps::DecoderConfigCount(row->guid, plan) == 0u) {
         D3D9WarnOncef(&s_create_reject[DEC_CREATE_NOT_REPORTED_SLOT],
                       "video: CreateDecodeDevice REJECT object=decode device "
                       "guid=0x%08lX field=pGuid value=%s reason=not-reported "
                       "status=%s -> E_INVALIDARG\n",
                       (unsigned long)data->pGuid->Data1, row->enc,
                       d3d10umd_vidcaps::ProfileReasonText(
                          plan.rows[row->codec].status));
         return E_INVALIDARG;
      }
   }
   const uint32_t dxgi =
      DecodeTargetDxgiOf((uint32_t)data->VideoDesc.Format);
   const DecodeConfig expected_config = DecodeConfigExpected(guid);
   const DecodeConfig given_config = DecodeConfigFromDdi(data->pConfig);
   const char *config_field =
      DecodeConfigFirstDiff(expected_config, given_config);

   DecodeCreateCheck check;
   check.guid_known = row != 0;
   check.size_ok = row != 0 &&
      d3d10umd_vidcaps::DecoderSizeSupportedFor(
         row->codec, data->VideoDesc.SampleWidth, data->VideoDesc.SampleHeight);
   check.format_ok = row != 0 && dxgi != 0 &&
      d3d10umd_vidcaps::ProfileAcceptsOutput(*row, dxgi);
   check.unprotected = data->VideoDesc.UABProtectionLevel == 0;
   check.config_ok = config_field == 0;

   /* 每一类拒绝一行：对象、字段、取值与原因短词。同一类只写第一次。 */
   const unsigned verdict = DecodeCreateVerdictOf(check);
   if (verdict != DEC_CREATE_OK) {
      char line[320];

      switch (verdict) {
      case DEC_CREATE_UNKNOWN_GUID:
         snprintf(line, sizeof line,
                  "guid=0x%08lX field=pGuid", (unsigned long)data->pGuid->Data1);
         break;
      case DEC_CREATE_BAD_SIZE: {
         const d3d10umd_vidcaps::CodecLimits lim =
            d3d10umd_vidcaps::LimitsForCodec(row->codec);
         snprintf(line, sizeof line,
                  "field=size value=%ux%u expected=%u..%ux%u..%u%s profile=%s",
                  data->VideoDesc.SampleWidth, data->VideoDesc.SampleHeight,
                  lim.minWidth, lim.maxWidth, lim.minHeight, lim.maxHeight,
                  lim.evenOnly ? " even" : "", row->enc);
         break;
      }
      case DEC_CREATE_BAD_FORMAT:
         /* 两侧同一单位：value 是 D3DDDIFMT 的原值，expected 写它的十六进制，NV12 与
          * P010 的 FOURCC 即 0x3231564E、0x30313050。DXGI 编号见 dxva2/decode/
          * design.md。 */
         snprintf(line, sizeof line,
                  "field=VideoDesc.Format value=%u(0x%08X) "
                  "expected=NV12(0x3231564E) or P010(0x30313050) profile=%s",
                  (unsigned)data->VideoDesc.Format,
                  (unsigned)data->VideoDesc.Format, row ? row->enc : "?");
         break;
      case DEC_CREATE_PROTECTED:
         snprintf(line, sizeof line,
                  "field=UABProtectionLevel value=%u",
                  data->VideoDesc.UABProtectionLevel);
         break;
      default: {
         /* field 是第一个不同的配置项。字段名是加密 GUID 时写收到的 GUID 的第一个
          * 分量（与 pGuid 同形），应取值是 DXVA_NoEncrypt；其余项写两侧的
          * ConfigBitstreamRaw。 */
         const int encryption = DecodeEncryptionIndexOf(config_field);

         if (encryption >= 0) {
            GUID received;

            memcpy(&received, given_config.encryption[encryption],
                   sizeof received);
            snprintf(line, sizeof line,
                     "field=%s value=0x%08lX expected=NoEncrypt profile=%s",
                     config_field, (unsigned long)received.Data1,
                     row ? row->enc : "?");
         } else {
            snprintf(line, sizeof line,
                     "field=%s config-raw=%u expected-raw=%u "
                     "expected-guids=NoEncrypt profile=%s",
                     config_field, given_config.configBitstreamRaw,
                     expected_config.configBitstreamRaw, row ? row->enc : "?");
         }
         break;
      }
      }
      D3D9WarnOncef(&s_create_reject[verdict],
                    "video: CreateDecodeDevice REJECT object=decode device "
                    "guid=0x%08lX %s reason=%s -> E_INVALIDARG\n",
                    (unsigned long)data->pGuid->Data1, line,
                    DecodeCreateVerdictName(verdict));
      return E_INVALIDARG;
   }

   /* 节点序取自打开适配器时查到的节点映射（上面取回的同一份读数）。主上下文按
    * CodecHomeUnit（旧格式是 VDPU121 本单元，其余格式是 VDPU381）。 */
   const d3d10umd_d9vstate::DecodeNodes nodes_want = d3d10umd_d9vstate::DecodeNodesOf(
      caps && caps->nodes_read ? caps->node_ordinal : NULL, (unsigned)row->codec);
   const unsigned home_index = nodes_want.home_unit - 1u;
   const unsigned node_index = nodes_want.job_unit - 1u;

   if (DecodeNodesAcquireFor(device, nodes_want) != 0)
      return E_FAIL;

   D3D9Object *object = D3D9CreateObject(D3D9_OBJECT_DECODE_DEVICE,
                                         sizeof(D3D9DecodeDevice), NULL);
   if (!object) {
      DecodeNodesReleaseFor(device, home_index, node_index);
      D3D9Warnf("video: CreateDecodeDevice out of memory (object=decode device "
                "field=size value=%u)\n", (unsigned)sizeof(D3D9DecodeDevice));
      return E_OUTOFMEMORY;
   }

   D3D9DecodeDevice *dec = DecodeDeviceCast(object);
   dec->device = device;
   dec->codec = (unsigned)row->codec;
   dec->home = home_index;
   dec->node = node_index;
   dec->width = data->VideoDesc.SampleWidth;
   dec->height = data->VideoDesc.SampleHeight;
   dec->format = (uint32_t)data->VideoDesc.Format;
   dec->frame_open = false;
   dec->frames = 0;
   dec->target = NULL;
   dec->target_sub = 0;
   dec->slices = NULL;
   dec->slice_cap = d3d10umd_d9vstate::DecodeSliceCapForCodec(dec->codec,
                                                              dec->width,
                                                              dec->height);
   dec->slice_unit = d3d10umd_d9vstate::DecodeSliceUnitForCodec(dec->codec);
   dec->slot = 0;
   dec->bitstream_bytes = 0;
   d3d10umd_viddec::FrameBuffersInit(dec->buffers);
   memset(&dec->pic, 0, sizeof dec->pic);
   memset(&dec->qm, 0, sizeof dec->qm);
   memset(&dec->hevc_pic, 0, sizeof dec->hevc_pic);
   memset(&dec->hevc_qm, 0, sizeof dec->hevc_qm);
   memset(&dec->vp9_pic, 0, sizeof dec->vp9_pic);
   memset(&dec->vp9_slice, 0, sizeof dec->vp9_slice);
   memset(&dec->av1_pic, 0, sizeof dec->av1_pic);
   memset(&dec->mpeg_pic, 0, sizeof dec->mpeg_pic);
   memset(&dec->mpeg_qm, 0, sizeof dec->mpeg_qm);
   memset(&dec->mpeg4_pic, 0, sizeof dec->mpeg4_pic);
   memset(&dec->vp8_pic, 0, sizeof dec->vp8_pic);

   /* 片表的副本按每帧片数上限乘一项的字节数分配；解码器级缓冲按编码格式建。
    * 任一失败逆序回退：块、片表、节点计数、对象。 */
   const uint64_t slice_bytes =
      (uint64_t)(dec->slice_cap ? dec->slice_cap : 1u) * dec->slice_unit;
   dec->slices = (uint8_t *)calloc(1, (size_t)slice_bytes);
   if (!dec->slices) {
      DecodeNodesReleaseFor(device, home_index, node_index);
      free(object);
      D3D9Warnf("video: CreateDecodeDevice out of memory (object=decode device "
                "field=slices value=%llu)\n",
                (unsigned long long)slice_bytes);
      return E_OUTOFMEMORY;
   }
   if (DecodeBlocksBuild(device, dec) != 0) {
      DecodeNodesReleaseFor(device, home_index, node_index);
      free(dec->slices);
      free(object);
      return E_FAIL;
   }

   D3D9DecodeNode *node = &((D3D9DecodeNode *)device->video_decode_nodes)[node_index];
   dec->next = node->decoders;
   node->decoders = dec;

   D3D9Tracef("video: CreateDecodeDevice ok object=decode device handle=%p "
              "profile=%s size=%ux%u format=%u node=%u decoder-config-raw=%u\n",
              object, row->enc, dec->width, dec->height, dec->format,
              (unsigned)node->ordinal, data->pConfig->ConfigBitstreamRaw);
   data->hDecode = object;
   return S_OK;
}

/* 拆解码设备：先在 CPU 上等本设备的最后一个作业（码流块与私有表还在被视频单元
 * 读，放之前必须等到），再放解码器级缓冲、片表与对象；本节点计数减一，上下文不
 * 在这里拆（随设备，见文件头）。等待失败且不是设备丢失时公共层不释放块的 32 位
 * 地址（留到分配销毁时由系统收回）；设备丢失经 DecodeLostReport 上报。 */
HRESULT APIENTRY
D3D9DestroyDecodeDevice(HANDLE hDevice, HANDLE hDecode)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   D3D9Tracef("video: DestroyDecodeDevice handle=%p\n", hDecode);
   if (!device)
      return S_OK;

   D3D9PipeLockGuard pipe_lock(device, "DestroyDecodeDevice");
   D3D9DecodeDevice *dec = DecodeDeviceOf(device, hDecode);
   if (!dec) {
      /* 句柄不是本设备的解码设备（别的种类的对象或别的设备的）：不放它，放了会
       * 拆掉别人的对象。这一原因只出在拆除入口，单占一槽。 */
      static volatile LONG logged;
      D3D9WarnOncef(&logged,
                    "video: DestroyDecodeDevice ignored object=decode device "
                    "field=hDecode value=%p kind=%d reason=%s -> S_OK\n",
                    (void *)hDecode,
                    hDecode ? (int)((D3D9Object *)hDecode)->kind : -1,
                    DecodeFrameVerdictName(DEC_FRAME_NO_DEVICE));
      return S_OK;
   }
   /* 公共层先 CPU 等本解码设备最后一个在途作业（AV1 另等作业上下文上的），再解映射
    * 并放掉全部块；等待失败且不是设备丢失时块的 32 位地址不释放。 */
   VideoCoreDecDestroy(&dec->core);
   free(dec->slices);
   dec->slices = NULL;
   DecodeNodeUnlink(device, dec);
   DecodeNodesReleaseFor(device, dec->home, dec->node);
   D3D9Tracef("video: DestroyDecodeDevice object=decode device handle=%p "
              "frames=%u\n", hDecode, dec->frames);
   free(hDecode);
   return S_OK;
}

/* 记下解码目标：资源与子资源号（子资源号即解码目标表面数组的层号）。 */
HRESULT APIENTRY
D3D9SetDecodeRenderTarget(HANDLE hDevice,
                          const D3DDDIARG_SETDECODERENDERTARGET *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "SetDecodeRenderTarget");
   D3D9_STATE_GATE(device, "SetDecodeRenderTarget");

   D3D9DecodeDevice *dec = DecodeDeviceOf(device, data->hDecode);
   D3D9Resource *resource = data->hRenderTarget
      ? D3D9CastResource(data->hRenderTarget) : NULL;
   uint32_t layers = 0;
   const bool is_decode =
      D3D9VideoResourceIsDecodeTarget(resource, &layers);

   const unsigned verdict =
      DecodeTargetVerdictOf(dec != NULL, resource != NULL, is_decode, layers,
                            data->SubResourceIndex, dec && dec->frame_open);
   if (verdict != DEC_TARGET_OK) {
      /* 字段与取值一一对应：解码设备句柄、子资源号、帧状态、资源句柄各写自己的
       * 那一项。 */
      if (verdict == DEC_TARGET_NO_DEVICE) {
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetDecodeRenderTarget REJECT object=decode "
                       "device field=hDecode value=%p reason=%s "
                       "-> E_INVALIDARG\n",
                       (void *)data->hDecode, DecodeTargetVerdictName(verdict));
      } else if (verdict == DEC_TARGET_BAD_SUB) {
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetDecodeRenderTarget REJECT object=decode "
                       "device handle=%p field=SubResourceIndex value=%u "
                       "layers=%u reason=%s -> E_INVALIDARG\n",
                       data->hDecode, data->SubResourceIndex, layers,
                       DecodeTargetVerdictName(verdict));
      } else if (verdict == DEC_TARGET_IN_FRAME) {
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetDecodeRenderTarget REJECT object=decode "
                       "device handle=%p field=frame_open value=1 "
                       "reason=%s -> E_INVALIDARG\n",
                       data->hDecode, DecodeTargetVerdictName(verdict));
      } else {
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetDecodeRenderTarget REJECT object=decode "
                       "device handle=%p field=hRenderTarget value=%p "
                       "reason=%s -> E_INVALIDARG\n",
                       data->hDecode, data->hRenderTarget,
                       DecodeTargetVerdictName(verdict));
      }
      return E_INVALIDARG;
   }

   dec->target = data->hRenderTarget;
   dec->target_sub = data->SubResourceIndex;
   return S_OK;
}

/* 进入一帧：保护密钥非空表示运行时要求加密传输，本驱动不解密，按原因拒绝；
 * 上一帧未结束时不能覆盖它的记账。 */
HRESULT APIENTRY
D3D9DecodeBeginFrame(HANDLE hDevice, D3DDDIARG_DECODEBEGINFRAME *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "DecodeBeginFrame");
   D3D9_STATE_GATE(device, "DecodeBeginFrame");

   D3D9DecodeDevice *dec = DecodeDeviceOf(device, data->hDecode);
   const unsigned verdict =
      DecodeBeginFrameVerdictOf(dec != NULL, data->pPVPSetKey != NULL,
                                dec && dec->frame_open);
   if (verdict != DEC_FRAME_OK) {
      /* 字段与取值一一对应：受保护内容写密钥，其余写解码设备句柄。 */
      if (verdict == DEC_FRAME_PROTECTED_KEY) {
         D3D9WarnOncef(&s_frame_reject[verdict],
                       "video: DecodeBeginFrame REJECT object=decode device "
                       "handle=%p field=pPVPSetKey value=%p reason=%s "
                       "-> E_INVALIDARG\n",
                       data->hDecode, (void *)data->pPVPSetKey,
                       DecodeFrameVerdictName(verdict));
      } else {
         D3D9WarnOncef(&s_frame_reject[verdict],
                       "video: DecodeBeginFrame REJECT object=decode device "
                       "field=hDecode value=%p reason=%s -> E_INVALIDARG\n",
                       (void *)data->hDecode,
                       DecodeFrameVerdictName(verdict));
      }
      return E_INVALIDARG;
   }

   /* 选作业槽，清本帧的状态。槽在写码流之前定下：先按栅栏的当前值回收已完成的
    * 槽；四槽都忙时 CPU 等最早完成的那一槽（那一槽的上一帧还在被视频单元读，
    * 写码流之前必须等到）。解码器级缓冲没建（H.264 以外的格式）时本帧不选槽，
    * 执行阶段按原因返回 E_NOTIMPL。 */
   if (dec->core.built) {
      uint32_t slot = 0;
      uint64_t wait_fence = 0;
      const int wr = VideoCoreDecPickSlot(&dec->core, &slot, &wait_fence);
      if (wr != 0) {
         D3D9WarnOncef(&s_execute_reject[DEC_EXEC_SLOT_WAIT],
                       "video: DecodeBeginFrame FAIL object=decode device "
                       "handle=%p field=jobSlot.Wait value=%llu ret=%d "
                       "(all %u slots busy)\n", data->hDecode,
                       (unsigned long long)wait_fence, wr,
                       (unsigned)d3d10umd_viddec::JOB_SLOT_COUNT);
         /* 设备丢失（-ENODEV）已经 DecodeLostReport 推进了设备状态，按状态回
          * 设备已移除；其它失败返回 E_FAIL。 */
         return wr == -ENODEV
                   ? D3D9DeviceFailureResult(device, E_FAIL, "DecodeBeginFrame")
                   : E_FAIL;
      }
      dec->slot = slot;
      d3d10umd_viddec::FrameBuffersInit(dec->buffers);
      memset(&dec->pic, 0, sizeof dec->pic);
      memset(&dec->qm, 0, sizeof dec->qm);
      memset(&dec->mpeg_pic, 0, sizeof dec->mpeg_pic);
      memset(&dec->mpeg_qm, 0, sizeof dec->mpeg_qm);
      memset(&dec->mpeg4_pic, 0, sizeof dec->mpeg4_pic);
      memset(&dec->vp8_pic, 0, sizeof dec->vp8_pic);
      dec->bitstream_bytes = 0;
   }

   dec->frame_open = true;
   return S_OK;
}

/* 执行一帧的解码：缓冲描述的类型换 DXVA 编号（D3D9VideoState.h 的
 * DecodeBufferTypeOf），数据从压缩缓冲的后备存储里按偏移与长度取，逐条按 D3D11
 * 一侧提交缓冲的同一组判定受理（DecodeExecuteAcceptOf：类型、大小非 0、落点
 * 容量、每帧一份码流，码流份数跨调用累计），都收之后拷进本帧状态与作业槽的码流
 * 块并记账。一帧可以分几次 Execute 交齐，缓冲集合（份数与恰好大小）在结束帧按
 * 记账判。任何一条不收时本次一块缓冲也不收，此前几次收下的照旧留在本帧。 */
HRESULT APIENTRY
D3D9DecodeExecute(HANDLE hDevice, const D3DDDIARG_DECODEEXECUTE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "DecodeExecute");
   D3D9_STATE_GATE(device, "DecodeExecute");

   D3D9DecodeDevice *dec = DecodeDeviceOf(device, data->hDecode);
   const unsigned verdict =
      DecodeExecuteVerdictOf(dec != NULL, dec && dec->frame_open,
                             data->pCompressedBuffers != NULL,
                             data->NumCompBuffers);
   if (verdict != DEC_FRAME_OK) {
      /* 字段与取值一一对应：缓冲个数那一项写个数（连同数组指针），其余写句柄。 */
      if (verdict == DEC_FRAME_NO_BUFFERS) {
         D3D9WarnOncef(&s_frame_reject[verdict],
                       "video: DecodeExecute REJECT object=decode device "
                       "handle=%p field=NumCompBuffers value=%u "
                       "pCompressedBuffers=%p reason=%s -> E_INVALIDARG\n",
                       data->hDecode, data->NumCompBuffers,
                       (void *)data->pCompressedBuffers,
                       DecodeFrameVerdictName(verdict));
      } else {
         D3D9WarnOncef(&s_frame_reject[verdict],
                       "video: DecodeExecute REJECT object=decode device "
                       "field=hDecode value=%p reason=%s -> E_INVALIDARG\n",
                       (void *)data->hDecode,
                       DecodeFrameVerdictName(verdict));
      }
      return E_INVALIDARG;
   }

   /* 解码器级缓冲没建的格式收不到这一帧（建解码设备时就按原因拒绝过；走到这里
    * 说明对象在建块之后被拆坏，按原因回不支持）。 */
   if (!dec->core.built) {
      D3D9WarnOncef(&s_execute_reject[DEC_EXEC_NOT_BUILT],
                    "video: DecodeExecute unsupported object=decode device "
                    "handle=%p field=codec value=%u buffers=%u reason=%s "
                    "-> E_NOTIMPL\n", data->hDecode, dec->codec,
                    data->NumCompBuffers, "codec-not-wired");
      return E_NOTIMPL;
   }
   const unsigned family = d3d10umd_d9vstate::DecodeFamilyOfCodec(dec->codec);
   if (data->NumCompBuffers > (UINT)D3D9_DECODE_MAX_BUFFERS) {
      D3D9WarnOncef(&s_execute_reject[DEC_EXEC_TOO_MANY],
                    "video: DecodeExecute REJECT object=decode device "
                    "handle=%p field=NumCompBuffers value=%u expected<=%u "
                    "-> E_INVALIDARG\n", data->hDecode, data->NumCompBuffers,
                    (unsigned)D3D9_DECODE_MAX_BUFFERS);
      return E_INVALIDARG;
   }

   /* 逐条描述：句柄是压缩缓冲、类型换得出 DXVA 编号、数据落在后备存储里。 */
   d3d10umd_viddec::BufferItem items[D3D9_DECODE_MAX_BUFFERS];
   DecodeExecuteDesc descs[D3D9_DECODE_MAX_BUFFERS];
   const void *data_at[D3D9_DECODE_MAX_BUFFERS];
   const uint64_t stream_capacity = dec->core.slot[dec->slot].bitstream.size;

   for (UINT i = 0; i < data->NumCompBuffers; ++i) {
      const DXVADDI_DECODEBUFFERDESC &d = data->pCompressedBuffers[i];
      const uint32_t format = (uint32_t)d.CompressedBufferType;
      D3D9Resource *resource = d.hBuffer ? D3D9CastResource(d.hBuffer) : NULL;
      size_t backing = 0;
      const void *bytes = D3D9VideoCompressedBufferData(resource, 0, &backing);

      if (!bytes) {
         D3D9WarnOncef(&s_execute_reject[DEC_EXEC_BAD_HANDLE],
                       "video: DecodeExecute REJECT object=decode device "
                       "handle=%p field=pCompressedBuffers[%u].hBuffer "
                       "value=%p format=%u -> E_INVALIDARG (not a compressed "
                       "buffer resource)\n", data->hDecode, i, d.hBuffer,
                       format);
         return E_INVALIDARG;
      }

      const unsigned desc_verdict =
         DecodeDescVerdictOf(format, d.DataOffset, d.DataSize, backing);
      if (desc_verdict != DEC_DESC_OK) {
         D3D9WarnOncef(&s_execute_reject[desc_verdict == DEC_DESC_BAD_TYPE
                                            ? DEC_EXEC_BAD_TYPE
                                            : DEC_EXEC_BAD_RANGE],
                       "video: DecodeExecute REJECT object=decode device "
                       "handle=%p field=pCompressedBuffers[%u] value=%u "
                       "DataOffset=%u DataSize=%u backing=%llu reason=%s "
                       "-> E_INVALIDARG\n", data->hDecode, i, format,
                       d.DataOffset, d.DataSize, (unsigned long long)backing,
                       DecodeDescVerdictName(desc_verdict));
         return E_INVALIDARG;
      }

      const uint32_t type = DecodeBufferTypeOf(format);
      descs[i].format = format;
      descs[i].offset = d.DataOffset;
      descs[i].size = d.DataSize;
      data_at[i] = (const uint8_t *)bytes + d.DataOffset;
      items[i].type = type;
      items[i].size = d.DataSize;
   }

   /* 逐条受理：与 D3D11 一侧 submit_buffers_common 同一组判定，码流份数从本帧
    * 已有的记账起算；落点容量按编码格式（旧格式的六种格式各自的结构大小）。 */
   const d3d10umd_d9vstate::DecodeAcceptCheck accept =
      d3d10umd_d9vstate::DecodeExecuteAcceptForCodec(dec->codec, items,
                                                     data->NumCompBuffers,
                                                     dec->buffers, dec->slice_cap,
                                                     stream_capacity);
   if (accept.verdict != d3d10umd_d9vstate::DEC_ACCEPT_OK) {
      const UINT k = accept.index;
      D3D9WarnOncef(&s_execute_reject[DEC_EXEC_NOT_ACCEPTED],
                    "video: DecodeExecute REJECT object=decode device "
                    "handle=%p field=pCompressedBuffers[%u].%s value=%u "
                    "format=%u capacity=%llu bitstreams=%u codec=%s "
                    "-> E_INVALIDARG\n", data->hDecode, k,
                    d3d10umd_d9vstate::DecodeAcceptVerdictName(accept.verdict),
                    accept.verdict == d3d10umd_d9vstate::DEC_ACCEPT_TYPE
                       ? items[k].type : items[k].size,
                    descs[k].format, (unsigned long long)accept.capacity,
                    dec->buffers.count[d3d10umd_viddec::FRAME_BUF_BITSTREAM],
                    d3d10umd_d9vstate::DecodeFamilyName(family));
      return E_INVALIDARG;
   }

   /* 拷贝：图像参数、量化矩阵与片表进本帧状态（各格式一份图像参数副本，量化
    * 矩阵 H.264、HEVC 与 MPEG 系/MPEG-4，按编码格式取，同一份入口
    * DecodeStoreBufferForCodec），码流进本帧作业槽的码流块。码流块用非丢弃式的
    * 写映射，保住建块时登记过的 32 位地址。HEVC 的图像参数按范围扩展的大小交来
    * 时这里收下、拷进公共结构的大小，结束帧按"范围扩展不支持"拒绝。 */
   DecodeFrameCopies copies;
   copies.pic = &dec->pic;
   copies.qm = &dec->qm;
   copies.hevcPic = &dec->hevc_pic;
   copies.hevcQm = &dec->hevc_qm;
   copies.vp9Pic = &dec->vp9_pic;
   copies.vp9Slice = &dec->vp9_slice;
   copies.av1Pic = &dec->av1_pic;
   copies.mpegPic = &dec->mpeg_pic;
   copies.mpegQm = &dec->mpeg_qm;
   copies.mpeg4Pic = &dec->mpeg4_pic;
   copies.vp8Pic = &dec->vp8_pic;
   copies.slices = dec->slices;
   copies.sliceBytes = (uint64_t)dec->slice_cap * dec->slice_unit;

   for (UINT i = 0; i < data->NumCompBuffers; ++i) {
      if (items[i].type == d3d10umd_viddec::BUFFER_BITSTREAM) {
         struct pipe_transfer *transfer = NULL;
         void *map = DecodeMapRange(device,
                                    (struct pipe_resource *)
                                       dec->core.slot[dec->slot].bitstream.res,
                                    PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                    0u, descs[i].size, &transfer);
         if (!map) {
            D3D9WarnOncef(&s_execute_reject[DEC_EXEC_STREAM_MAP],
                          "video: DecodeExecute FAIL object=decode device "
                          "handle=%p field=bitstream.cpu value=%u slot=%u\n",
                          data->hDecode, descs[i].size, dec->slot);
            return E_FAIL;
         }
         memcpy(map, data_at[i], descs[i].size);
         device->pipe->buffer_unmap(device->pipe, transfer);
         dec->bitstream_bytes = descs[i].size;
      } else {
         const unsigned store =
            DecodeStoreBufferForCodec(copies, dec->codec, items[i].type,
                                      data_at[i], descs[i].size);
         if (store != DEC_STORE_OK) {
            D3D9WarnOncef(&s_execute_reject[DEC_EXEC_STORE],
                          "video: DecodeExecute REJECT object=decode device "
                          "handle=%p field=%s value=%u capacity=%llu codec=%s "
                          "-> E_INVALIDARG\n", data->hDecode,
                          DecodeStoreVerdictName(store), descs[i].size,
                          (unsigned long long)copies.sliceBytes,
                          DecodeFamilyName(family));
            return E_INVALIDARG;
         }
      }
      d3d10umd_viddec::FrameBuffersRecord(dec->buffers, items[i].type,
                                          descs[i].size);
   }
   return S_OK;
}

#ifdef D3D10UMD_HAVE_VCODEC
/* 结束帧交还本侧的五件事（vcore_decode.h 的 VideoCoreFrameSink）：输出目标、
 * P010 转换与目标表面记栅栏值，加旧格式的两个拷贝回调。ctx 指本帧的这一份。 */
struct DecodeFrameSink
{
   D3D9Device       *device;
   D3D9DecodeDevice *dec;
   HANDLE            hDecode;
   D3D9Resource     *target;
   unsigned          codec;   /* 本帧解码设备的编码格式（VideoCaps.h 的 Codec 值） */
};

/* 本帧的输出目标：SetDecodeRenderTarget 设的资源与子资源号，整份分配第一次被解码
 * 时在主上下文（VDPU381）上映射（与 D3D11 一侧同一个上下文）。direct 为 1 时取
 * P010 自己的两个平面（AV1 的后处理器直接写），为 0 时 P010 取紧凑区。 */
static int
DecodeSinkTarget(void *ctx, int direct, uint32_t *log_mask, uint32_t log_bit,
                 const char *tag, VideoCoreTarget *out)
{
   const DecodeFrameSink *fs = (const DecodeFrameSink *)ctx;
   D3D9DecodeNode *nodes = (D3D9DecodeNode *)fs->device->video_decode_nodes;
   D3D9DecodeTargetAddress addr;

   memset(out, 0, sizeof *out);
   if (!nodes || D3D9VideoResourceDecodeTargetAddress(fs->target, fs->dec->target_sub,
                                                     &nodes[D3D9_DECODE_HOME].ctx,
                                                     (unsigned)D3D9_DECODE_HOME, direct,
                                                     &addr) != 0) {
      if (VideoLogOnce(log_mask, log_bit)) {
         DebugPrintf("video: DecodeEndFrame FAIL object=decode device handle=%p "
                     "field=hRenderTarget value=%p SubResourceIndex=%u frame=%u%s "
                     "-> E_FAIL\n", fs->hDecode, fs->dec->target,
                     fs->dec->target_sub, fs->dec->frames, tag);
      }
      return -1;
   }
   out->luma = (uint32_t)addr.va;
   out->chroma = 0u;
   out->stride = (uint32_t)addr.row_pitch;
   out->alignedHeight = addr.aligned_height;
   out->compact = addr.compact ? 1 : 0;
   out->dxgi = DxgiFormatOf(fs->dec->format);
   return 0;
}

/* 视频 → 3D 的等待排上之后，把这一层的紧凑区转成 P010。返回 0 成功，非 0 已写
 * 原因（公共层把这一帧报失败）。 */
static int
DecodeSinkConvert(void *ctx, uint32_t src_bits)
{
   const DecodeFrameSink *fs = (const DecodeFrameSink *)ctx;
   return D3D9VideoResourceB10Convert(fs->device, fs->target, fs->dec->target_sub,
                                      src_bits);
}

/* 旧格式的原生布局拷贝（VideoCoreFrameSink::native_copy）：源是本帧当前号的
 * 原生块（PIPE_BUFFER、R8_UINT，VideoCoreNativeSrc 带布局的 Pitch、
 * ChromaOffset、FrameSize 与本帧宽高），目标是本帧解码目标这一层的 R8 亮度与
 * R8G8 色度平面别名（D3D9VideoResourceNativePlanes：多层数组按层另导的单层
 * 别名，单层资源是资源级别名）。公共层画两次并 flush（排在视频 → 3D 的等待
 * 之后），提交点不留：Lock 的暂存复制与 3D 读取都排在同一 3D 上下文上、在拷贝
 * 之后执行（P010 转换同一口径）。返回 0 成功；非 0 已写原因（结束帧另写一行失败，
 * 应用表面保持旧内容）。 */
static int
DecodeSinkNativeCopy(void *ctx, const VideoCoreNativeSrc *src)
{
   const DecodeFrameSink *fs = (const DecodeFrameSink *)ctx;
   D3D9Device *device = fs->device;
   static volatile LONG s_native_reject[2];

   if (!device || !device->pipe || !fs->target || !src || !src->res) {
      D3D9WarnOncef(&s_native_reject[0],
                    "video: native copy REJECT object=decode device "
                    "handle=%p field=native copy value=%p (needs the device, "
                    "the decode target and the source block)\n",
                    fs->hDecode, fs->target ? (void *)fs->target : NULL);
      return -1;
   }

   struct pipe_resource *planes[2] = { NULL, NULL };
   if (D3D9VideoResourceNativePlanes(device, fs->target, fs->dec->target_sub,
                                     planes) != 0 || !planes[0] || !planes[1]) {
      D3D9WarnOncef(&s_native_reject[1],
                    "video: native copy REJECT object=decode device "
                    "handle=%p field=planeAlias value=%p,%p layer=%u (this "
                    "decode target has no R8 and R8G8 plane aliases for the "
                    "legacy copy)\n", fs->hDecode, (void *)planes[0],
                    (void *)planes[1], fs->dec->target_sub);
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
   desc.dst[0] = planes[0];
   desc.dst[1] = planes[1];

   uint64_t point = 0u;
   return VideoCoreNativeCopy(device->pipe,
                              (struct VideoCoreNative **)&device->video_native,
                              &desc, &point);
}

/* 旧格式的缓冲拷贝（VideoCoreFrameSink::block_copy）：MPEG-4 的 N-VOP 把前向
 * 参考的原生块拷到当前号的原生块（缓冲到缓冲的 resource_copy_region）。它在
 * 同一帧的 native_copy 之前，两次拷贝在 3D 上下文按调用次序执行；提交点同样
 * 不留（拷贝失败时 native_copy 也不会执行，应用表面保持旧内容）。返回 0 成功；
 * 非 0 已写原因。 */
static int
DecodeSinkBlockCopy(void *ctx, const struct VideoCoreBlock *dst,
                    const struct VideoCoreBlock *src, uint64_t bytes)
{
   const DecodeFrameSink *fs = (const DecodeFrameSink *)ctx;
   D3D9Device *device = fs->device;
   static volatile LONG s_block_reject;

   if (!device || !device->pipe || !dst || !src || !dst->res || !src->res ||
       bytes == 0u || bytes > dst->size || bytes > src->size) {
      D3D9WarnOncef(&s_block_reject,
                    "video: block copy REJECT object=decode device "
                    "handle=%p field=block copy value=%llu (needs two native "
                    "blocks and a byte count within both)\n", fs->hDecode,
                    (unsigned long long)bytes);
      return -1;
   }

   struct pipe_box box;
   box.x = 0;
   box.y = 0;
   box.z = 0;
   box.width = (int)bytes;
   box.height = 1;
   box.depth = 1;
   device->pipe->resource_copy_region(device->pipe,
                                      (struct pipe_resource *)dst->res, 0u,
                                      0u, 0u, 0u,
                                      (struct pipe_resource *)src->res, 0u,
                                      &box);
   device->pipe->flush(device->pipe, NULL, 0);
   return 0;
}

/* 目标表面记本帧的视频栅栏（Lock 之前与 3D 读取之前的等待取它）。旧格式的
 * 解码单元不写应用表面（拷贝在 3D 上下文），视频栅栏不记：视频栅栏与 3D 的
 * VM 栅栏是两条时间线，记 3D 的提交点会让视频栅栏等一个到不了的值；应用表面
 * 的 Lock 与 3D 读取排在拷贝所在的同一 3D 上下文上，次序即正确。 */
static void
DecodeSinkRecord(void *ctx, uint64_t fence)
{
   const DecodeFrameSink *fs = (const DecodeFrameSink *)ctx;
   if (d3d10umd_vidcaps::CodecIsVdpu121((d3d10umd_vidcaps::Codec)fs->codec))
      return;
   D3D9VideoResourceRecordFence(fs->target, fence);
}

/* 表面号与子资源号不一致的那一行只写第一次（DecodeNoteSurfaceIndex，随
 * D3D10UMD_HAVE_VCODEC 编）。 */
static uint32_t s_subresource_line;

/* 当前帧的表面号（H.264、HEVC、VP9 取 CurrPic.Index7Bits；AV1 的表面表按纹理号，
 * 不在这里比；旧格式 MPEG 系取 wDecodedPictureIndex、VP8 取 CurrPic.Index7Bits，
 * 都是 DXVA 表面号）。与子资源号相等是程序按数组顺序编号时的情形；不一致时仍按
 * 号查表（参考表里的每一项也是同号制的引用），地址取本帧解进的那一层，并写一行
 * 读数。 */
static void
DecodeNoteSurfaceIndex(const D3D9DecodeDevice *dec, unsigned family)
{
   uint32_t cur;
   const char *codec;
   if (family == d3d10umd_d9vstate::DEC_FAMILY_HEVC) {
      cur = d3d10umd_vidhevc::PicEntryIndex(dec->hevc_pic.CurrPic);
      codec = "hevc";
   } else if (family == d3d10umd_d9vstate::DEC_FAMILY_VP9) {
      cur = d3d10umd_vidvp9::PicEntryIndex(dec->vp9_pic.CurrPic);
      codec = "vp9";
   } else if (family == d3d10umd_d9vstate::DEC_FAMILY_H264) {
      cur = d3d10umd_viddec::PicEntryIndex(dec->pic.CurrPic.bPicEntry);
      codec = "h264";
   } else if (family == d3d10umd_d9vstate::DEC_FAMILY_LEGACY) {
      const d3d10umd_vidcaps::Codec c = (d3d10umd_vidcaps::Codec)dec->codec;
      d3d10umd_vidlegacy::LegacyPicInfo p;
      if (c == d3d10umd_vidcaps::CODEC_VP8) {
         p = d3d10umd_vidlegacy::Vp8PicInfo(dec->vp8_pic);
         codec = "vp8";
      } else if (c == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
                 c == d3d10umd_vidcaps::CODEC_MPEG4_ASP) {
         p = d3d10umd_vidlegacy::Mpeg4PicInfo(dec->mpeg4_pic);
         codec = "mpeg4";
      } else {
         p = d3d10umd_vidlegacy::MpegPicInfo(dec->mpeg_pic);
         codec = "mpeg2";
      }
      cur = p.curr;
   } else {
      return;
   }
   if (cur != dec->target_sub && VideoLogOnce(&s_subresource_line, 1u)) {
      DebugPrintf("video: DecodeEndFrame surface index differs from subresource "
                  "(object=decode device field=CurrPic.Index7Bits value=%u "
                  "SubResourceIndex=%u frame=%u %s)\n", cur, dec->target_sub,
                  dec->frames, codec);
   }
}
#endif

/* 一帧的收尾：本帧收下的缓冲交给解码器公共层（VideoCoreDecEndFrame：缓冲集合、
 * 输出目标、编码尺寸、表面号与 colmv、组库输入、写表、3D → 视频的等待、提交、
 * 视频 → 3D 的等待、P010 转换、目标表面记栅栏值，四种格式与 D3D11 一侧同一份）。
 * 失败时表面号表保持提交前的样子。 */
HRESULT APIENTRY
D3D9DecodeEndFrame(HANDLE hDevice, D3DDDIARG_DECODEENDFRAME *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "DecodeEndFrame");
   D3D9_STATE_GATE(device, "DecodeEndFrame");

   D3D9DecodeDevice *dec = DecodeDeviceOf(device, data->hDecode);
   const unsigned verdict =
      DecodeEndFrameVerdictOf(dec != NULL, dec && dec->frame_open);
   if (verdict != DEC_FRAME_OK) {
      D3D9WarnOncef(&s_frame_reject[verdict],
                    "video: DecodeEndFrame REJECT object=decode device "
                    "handle=%p field=hDecode value=%p reason=%s "
                    "-> E_INVALIDARG\n",
                    data->hDecode, (void *)data->hDecode,
                    DecodeFrameVerdictName(verdict));
      return E_INVALIDARG;
   }

   /* 本帧到此收尾：不论后面哪一步失败，帧都算结束、计数加一（失败帧的缓冲
    * 不被后续帧当参考，表面号表只在提交成功时写回）。 */
   dec->frame_open = false;
   ++dec->frames;

   if (!dec->core.built) {
      D3D9WarnOncef(&s_end_reject[DEC_END_CODEC],
                    "video: DecodeEndFrame unsupported object=decode device "
                    "handle=%p field=codec value=%u reason=%s -> E_NOTIMPL\n",
                    data->hDecode, dec->codec, "codec-not-wired");
      return E_NOTIMPL;
   }

#ifdef D3D10UMD_HAVE_VCODEC
   const unsigned family = d3d10umd_d9vstate::DecodeFamilyOfCodec(dec->codec);
   DecodeNoteSurfaceIndex(dec, family);

   DecodeFrameSink fs;
   fs.device = device;
   fs.dec = dec;
   fs.hDecode = data->hDecode;
   fs.target = dec->target ? D3D9CastResource(dec->target) : NULL;
   fs.codec = dec->codec;

   VideoCoreFrameSink sink;
   sink.ctx = &fs;
   sink.target = DecodeSinkTarget;
   sink.convert = DecodeSinkConvert;
   sink.chroma_fill = NULL;
   sink.record = DecodeSinkRecord;
   sink.native_copy = DecodeSinkNativeCopy;
   sink.block_copy = DecodeSinkBlockCopy;
   sink.lost.report = DecodeLostReport;
   sink.lost.ctx = device;

   const bool has_qm =
      dec->buffers.count[d3d10umd_viddec::FRAME_BUF_QUANT_MATRIX] != 0u;
   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = dec->slot;
   in.frame = dec->frames;
   in.stream_bytes = dec->bitstream_bytes;
   in.slice_cap = dec->slice_cap;
   in.buffers = dec->buffers;
   switch (family) {
   case d3d10umd_d9vstate::DEC_FAMILY_HEVC:
      in.pic = &dec->hevc_pic;
      in.qm = has_qm ? (const void *)&dec->hevc_qm : NULL;
      in.slices = dec->slices;
      break;
   case d3d10umd_d9vstate::DEC_FAMILY_VP9:
      in.pic = &dec->vp9_pic;
      in.qm = NULL;
      in.slices = &dec->vp9_slice;
      break;
   case d3d10umd_d9vstate::DEC_FAMILY_AV1:
      in.pic = &dec->av1_pic;
      in.qm = NULL;
      in.slices = dec->slices;
      break;
   case d3d10umd_d9vstate::DEC_FAMILY_LEGACY:
      /* 旧格式的 pic/qm/slices 按格式取：MPEG 系与 MPEG-4 可缺一份量化矩阵
       * （VP8 没有量化矩阵，交了在受理阶段就拒），片表是公共的那一份副本。 */
      if (dec->codec == (unsigned)d3d10umd_vidcaps::CODEC_VP8) {
         in.pic = &dec->vp8_pic;
         in.qm = NULL;
      } else if (dec->codec == (unsigned)d3d10umd_vidcaps::CODEC_MPEG4_SP ||
                 dec->codec == (unsigned)d3d10umd_vidcaps::CODEC_MPEG4_ASP) {
         in.pic = &dec->mpeg4_pic;
         in.qm = has_qm ? (const void *)&dec->mpeg_qm : NULL;
      } else {
         in.pic = &dec->mpeg_pic;
         in.qm = has_qm ? (const void *)&dec->mpeg_qm : NULL;
      }
      in.slices = dec->slices;
      break;
   default:
      in.pic = &dec->pic;
      in.qm = has_qm ? (const void *)&dec->qm : NULL;
      in.slices = dec->slices;
      break;
   }

   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&dec->core, &in, &sink);
   switch (o.result) {
   case VIDEO_DEC_OK:
      return S_OK;
   case VIDEO_DEC_OUT_OF_MEMORY:
      return E_OUTOFMEMORY;
   case VIDEO_DEC_FAILED:
      return DecodeSubmitResult(device, data->hDecode, VIDEO_OUTCOME_FAILED,
                                o.stage, o.fence);
   case VIDEO_DEC_DEVICE_LOST:
      return DecodeSubmitResult(device, data->hDecode, VIDEO_OUTCOME_DEVICE_LOST,
                                o.stage, o.fence);
   default:
      return E_FAIL;
   }
#else
   return E_NOTIMPL;
#endif /* D3D10UMD_HAVE_VCODEC */
}

/* 扩展执行：不支持。写功能号与三处缓冲长度，同一功能号只写第一次。 */
HRESULT APIENTRY
D3D9DecodeExtensionExecute(HANDLE hDevice,
                           const D3DDDIARG_DECODEEXTENSIONEXECUTE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "DecodeExtensionExecute");
   D3D9_STATE_GATE(device, "DecodeExtensionExecute");

   D3D9DecodeDevice *dec = DecodeDeviceOf(device, data->hDecode);
   if (!dec) {
      D3D9WarnOncef(&s_frame_reject[DEC_FRAME_NO_DEVICE],
                    "video: DecodeExtensionExecute REJECT object=decode device "
                    "field=hDecode value=%p reason=%s -> E_INVALIDARG\n",
                    (void *)data->hDecode,
                    DecodeFrameVerdictName(DEC_FRAME_NO_DEVICE));
      return E_INVALIDARG;
   }

   uint64_t buffer_bytes = 0;
   for (UINT i = 0; i < data->NumBuffers && data->pBuffers; ++i)
      buffer_bytes += data->pBuffers[i].DataSize;

   /* 同一功能号只写第一次：在表里查功能号，新的记进表再写。表满之后新的功能号
    * 不再写（能力查询报 0 个扩展 GUID，正常走不到这里）。 */
   bool first = true;
   while (InterlockedCompareExchange(&s_extension_lock, 1, 0) != 0)
      ;
   for (unsigned i = 0; i < s_extension_count; ++i) {
      if (s_extension_funcs[i] == data->Function) {
         first = false;
         break;
      }
   }
   if (first && s_extension_count < D3D9_EXTENSION_FUNCS_LOGGED)
      s_extension_funcs[s_extension_count++] = data->Function;
   else if (first)
      first = false;
   InterlockedExchange(&s_extension_lock, 0);

   if (first) {
      D3D9Warnf("video: DecodeExtensionExecute unsupported object=decode device "
                "function=%u private-in=%u private-out=%u buffers=%u "
                "buffer-bytes=%llu reason=%s -> E_NOTIMPL\n",
                data->Function,
                data->pPrivateInput ? data->pPrivateInput->DataSize : 0u,
                data->pPrivateOutput ? data->pPrivateOutput->DataSize : 0u,
                data->NumBuffers, (unsigned long long)buffer_bytes,
                "extension-device-not-advertised");
   }
   return E_NOTIMPL;
}

/* DestroyDevice 拆本设备的节点上下文：各单元的作业上下文先拆，VDPU381 的主上下文
 * 最后拆（32 位映射在主上下文的分页队列上），次序与 D3D11 一侧
 * VideoDecoderDestroyDeviceContext 相同。上下文随设备，走到这里拆是
 * 正常路径；计数未归零说明运行时没有先拆解码设备，写一行原因。 */
void
D3D9VideoDecodeDestroyDevice(D3D9Device *device)
{
   if (!device)
      return;
   /* 10 位输出的转换状态随设备：先放它（着色器与状态对象在 pipe 上），再拆
    * 节点上下文。 */
   if (device->video_b10) {
      VideoCoreB10Destroy(device->pipe,
                          (struct VideoCoreB10 **)&device->video_b10);
      device->video_b10 = NULL;
   }
   /* 旧格式原生布局拷贝的状态同样随设备（入口自带空对象检查并置空）。 */
   VideoCoreNativeDestroy(device->pipe,
                          (struct VideoCoreNative **)&device->video_native);
   /* 节点上下文只在有视频编解码的档里建（建设备时那一支随 D3D10UMD_HAVE_VCODEC）：
    * 软件档的 video_decode_nodes 恒空，拆上下文的入口（VideoNodeCtxDestroy）也不编。 */
#ifdef D3D10UMD_HAVE_VCODEC
   if (!device->video_decode_nodes)
      return;
   D3D9DecodeNode *nodes = (D3D9DecodeNode *)device->video_decode_nodes;
   /* 主上下文是下标 0，倒序拆即主上下文最后。 */
   static_assert(D3D9_DECODE_HOME == 0, "home context is torn down last");
   for (int i = D3D9_DECODE_NODES - 1; i >= 0; --i) {
      if (!nodes[i].built)
         continue;
#ifdef D3D10UMD_HAVE_VCODEC
      /* 视频处理（RGA3）的上下文：先 CPU 等它已提交的最后一个作业，再拆。作业可能
       * 还在写表面，上下文一拆就等不到（之后的解映射会仍然走，见
       * D3D9VideoResourceVpHwUnmap）。 */
      if (i == (int)(d3d10umd_vidcaps::VIDEO_UNIT_RGA3 - 1u) &&
          nodes[i].ctx.dev != NULL && nodes[i].ctx.fence.handle != 0 &&
          nodes[i].ctx.fence_value != 0 && nodes[i].ctx.fence_value != UINT64_MAX) {
         VideoCoreLostSink lost;
         lost.report = D3D9VpHwLostReport;
         lost.ctx = device;
         VideoCoreCpuWait(nodes[i].ctx.dev, &nodes[i].ctx.fence,
                          nodes[i].ctx.fence_value, &lost, "rga3-destroy");
      }
#endif
      /* 引用数归零是正常路径（运行时先拆完解码设备），不写；还有引用时写原因。 */
      if (nodes[i].refs) {
         D3D9Warnf("video: DestroyDevice tearing down a context in use "
                   "(object=video context field=NodeOrdinal value=%u unit=%d "
                   "refs=%u)\n", (unsigned)nodes[i].ordinal, i + 1,
                   nodes[i].refs);
      }
      VideoNodeCtxDestroy(&nodes[i].ctx);
      nodes[i].built = false;
      nodes[i].refs = 0;
   }
   free(nodes);
   device->video_decode_nodes = NULL;
#endif
}
