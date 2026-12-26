/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9VideoState_test.cpp --
 *    D3D9 视频格式资源与解码入参的纯逻辑（D3D9VideoState.h）的 PC 单测。
 *    三十三组输入：
 *      1. 四种格式 × 三种用途 × 七种尺寸：D3D9 的形态换算出的布局，与 D3D11
 *         一侧同一个函数（VideoFormatLayout.h 的 vfmtComputeLayout，按 DXGI 格式与
 *         解码绑定直接调）的出参逐值相同；平面尺寸与 vfmtPlaneExtent 相同。
 *      2. 开发板实测的 320×240 设有解码绑定的 NV12：行距 512、色度偏移
 *         131,072、分配 196,608；同尺寸的离屏表面 184,320。P010 解码目标的
 *         紧凑区三点也逐个写死，防止布局函数被改动。
 *      3. 子资源 1、2、17：层距 = 层大小，总大小 = 层距 × 层数，层号即层号对应
 *         的起点（映射的 data 与 uv 偏移）。
 *      4. 共享两侧同布局：建方的形态与打开方按 RKG_SURF_PRIV 的四项还原的形态
 *         出参逐值相同；创建方行距与本节算的行距不同时，色度偏移随行距走。
 *      5. 不受理的组合与原因：带解码位的 YUY2、AYUV、同时置两位、按子采样
 *         不合格的奇数宽高（4:2:0 核宽高、4:2:2 只核宽、4:4:4 不核）、多 mip、
 *         多重采样、立方体与体纹理、层数为 0、非四种格式。
 *      6. 子资源集合的核对：每层同宽高、单面。
 *      7. 格式互换与共享私有数据的核对：双向互换、坏魔数、坏版本、坏布局、
 *         坏几何，以及 SDK 的 D3DDDIFORMAT 全值里只有四种被受理。
 *      8. Lock 的两条路：直接映射（色度平面在 行距 × Height）与解码目标的暂存
 *         复制（暂存按逻辑高度排，单层）；四种格式 × 三种用途 × 七种尺寸的起点、
 *         行距与色度偏移。
 *      9. 只读与可写锁的处置：只读锁不复制回解码目标，可写与缺省锁复制；暂存的
 *         映射 usage 去掉 Discard 一类的丢弃位，读写、不覆盖与不等位保留。
 *     10. 压缩缓冲：九种格式逐值、上下一档不是压缩缓冲、判据要格式与
 *         DecodeCompressedBuffer 位同时成立；宽度即字节数，五个 Pool 与未定的 0
 *         同一处置。
 *     11. 子资源层号：第 k 层的起点是 层距 × k，暂存恒为第 0 层；Lock 返回的
 *         色度偏移相对亮度起点只由行距与 Height 决定。
 *     12. 开发板实测的 320×240 解码目标与同尺寸的离屏表面：直接映射与暂存复制
 *         两条路的行距与色度偏移。
 *     13. NotifyOnly 锁的配对：每层加一、逐层解开，没有待配对的层时解锁被拒，
 *         计数不到负数。
 *     14. 压缩缓冲的锁区：Range 不给时整块；给了按 Offset 起、Size 长，Size 为
 *         0 到后备末尾。整块、末尾、越界一字节，以及偏移越过后备时长度不按
 *         后备 − 偏移 计。锁出的行距与层距：整块锁是后备的字节数，区间锁是
 *         区间长度。
 *     15. 解码设备的建立与一帧的入参核对：配置逐项比较（十二个 UINT、两个
 *         USHORT、三个加密 GUID 各改一处）、建解码设备的五类拒绝与核对次序、
 *         一帧三个入口的核对次序与原因名、解码目标的核对（层数 1、2、17）。
 *     16. 解码执行的描述换算与缓冲集合：D3DDDIFMT 150～158 换 DXVA 1～9，149、
 *         159 与别的格式换不出；偏移与长度落在后备存储里、越界一字节；逐条受理
 *         （落点容量的四类、大小为 0、不收的类型、本帧第二份码流）；一帧分两次
 *         Execute 交齐与跨调用的重复码流；缓冲集合的每类拒绝（份数、大小、片数、
 *         码流为空、不收的类型）；
 *         组库输入的三类拒绝（空 CurrPic、布局、本帧的号）。
 *     17. 真实向量（vdecprobe 的首段 baseline，320×240）前两帧：由 D3D9 的缓冲
 *         描述组出的表面号表、布局项与改排后的码流，与 D3D11 一侧同一份 DXVA
 *         数据、同一组纯函数组出的结果逐字节相同；表面号等于子资源号。
 *     18. 结束帧的编码尺寸核对（与 D3D11 一侧同一入口）：真实向量的第一帧在
 *         320×240 的解码器上收；宽多一个宏块列时按编码宽拒绝并带出取值与界；
 *         场编码的 colmv 字节数超过每号 colmv 块时拒绝，按解码器的块收。
 *     19. HEVC 的真实输入与拒绝：首段前两帧由 D3D9 的缓冲描述组出的库输入与
 *         D3D11 一侧逐字节相同；图像参数按范围扩展的大小交来的拒绝；落点与
 *         后备存储的边界；缓冲集合的每类拒绝。
 *     20. VP9 的真实输入与拒绝：首段前两帧同样两侧并排；量化矩阵与片控制的
 *         每类拒绝、落点与后备存储的边界。
 *     21. 10 位目标与 AV1 建解码设备的入参核对：AV1 Main 与 P010 目标照收，
 *         profile 与输出格式不符时按格式拒绝；编码格式的归类与片数上限。P010
 *         目标要不要转换由解码目标有没有紧凑区（第 28 组的布局）与解码单元写
 *         哪一种起点决定，判定在公共层的结束帧。
 *     22. 同步与出错的状态表：3D 读取解码表面之前的等待（含"已排过等待"的
 *         短路）、Lock 之前的等待（CPU 等到作业完成或设备丢失，不设上限）、读
 *         之后再解码（3D → 视频）、提交之后的上报与设备丢失的发现路径。
 *     23. AV1 的真实输入：首段前两帧由 D3D9 的缓冲描述组出的库输入与 D3D11
 *         一侧（PrepareAv1Build 同一函数、同一向量）逐字节相同，库的写表与
 *         vdecprobe -dump 按码流实际 tile 列数建布局时的写表（数据文件）相同。
 *     24. AV1 输出布局的行距：P010 按后处理器输出平面的行距 align(宽 × 2, 256)
 *         （1920×1080 为 3840、320×240 为 768，与 P010 解码目标的行距同值），库
 *         收下并原样写回；传 10 位紧凑区的行距时按 STRIDE_SMALL 拒绝。
 *     25. 视频处理的入参核对与参数换算：扩展格式的字段位置与颜色空间换算（含
 *         未定的矩阵与范围、没有对应一档的 SMPTE240M 与 48～208）、样本格式的
 *         核对、ProcAmp 的 16.16 定点到滤镜整数取值（含半格与越界）、alpha 的
 *         定点到浮点、RECT 与矩形核对（320×240 的源、640×480 的输出）、建设备
 *         的四类拒绝、声明的子流上限 0～15 收下与 16 拒绝、处理时子流数只与
 *         能力上限比（声明 15 时子流 7 通过 8 拒绝、声明 3 时子流 5 通过）、设
 *         目标的六类拒绝、一次 blt 的六类拒绝、输出状态与流状态
 *         一律取本次的字段（不看 *Changed 位）、格式换算与能力表判据。
 *     26. DXVA-HD 的状态归类与字段核对：blt 状态七类与流状态十九类的归类、每个
 *         状态的合法值与越界值、Private 状态、入口只许回的三种返回码。
 *     27. DXVA-HD 的状态到绘制层处理状态的换算：blt 状态与一路流状态换成
 *         OutputState / StreamState，与 DXVA2 一侧同一组参数算出的处理状态逐
 *         字段相同（含几何、去隔行与 alpha 填充的计划）；blt 状态缺省的背景色
 *         不透明；输入与输出格式的判据。
 *     28. 锁状态按子资源记：两个子资源可以同时锁、同一子资源重复锁被拒；解码
 *         目标销毁时枚举的亮度地址（开发板实测的 320×240 NV12 与 P010 布局，
 *         单层与三层）与结束帧取地址、D3D11 一侧表面号表记的地址逐项相等。
 *     29. 旧格式一族的接线：六个旧格式归旧格式一族（前六个与起点相同）；片单元
 *         与上限 MPEG 系 22、544，VP8 10、1；旧格式的主、作业单元都是 VDPU121
 *         （映射 1 2 3 4 0 时节点序都是 4，1 2 3 0 0 时都是 0）；落点容量按各自
 *         的缓冲规则（图像参数 44/62/1168、量化矩阵 516/0、片控制 22 × 544 /
 *         10 × 1，码流按 1920 × 1088 的上界）；VP8 交量化矩阵按 QUANT_MATRIX 拒、
 *         片控制超过一项拒、本帧第二份码流拒；拷贝落点三种图像参数各进自己的一
 *         份、量化矩阵进共用的一份、片控制进片表副本。
 *     30. DXVA-HD 的隔行输入：两个处理器 × 三种帧格式 × 两个场号 × 有无参考帧，
 *         去隔行计划与 D3D11 一侧同一组输入相同；逐行处理器画隔行帧时写
 *         NOT-APPLIED（按 bob 画，不拒绝）。
 *     31. 设备一侧取视频读数的适配器：两台本驱动渲染侧（LUID 与 0xE08 读数不同）
 *         时按建设备的那台的 LUID 取到它与它的读数；不带 LUID 时取枚举次序的
 *         第一台。
 *     32. 样本数组里选三帧（D3D9PickRefSamples）：DXVA2 示例 3 的三样本
 *         [T−1, T, T+1] 取 cur 1、past 0、future 2（Start 0、333667、667334，
 *         target 333667）；示例 4 的三次调用 past −1/−1/0、future 2/2/2（缺的参考
 *         样本仍占数组位置）；带子流时子流不参与；空数组与只有子流时三项都缺。
 *         DXVA-HD 的参考帧下标（HdPickRefFrames）：2/3 取 1/0、1/1 取 0/0、
 *         0/0 两侧都缺、缺一侧时那一侧缺。
 *     33. DXVA-HD 自适应处理器（guid_index 2，过去 1 帧、将来 1 帧）：128×64 NV12
 *         顶场/底场在前 × 场号 0/1 经 HdPickRefFrames 与 ResolveDeinterlaceHw 走
 *         IEP2（use_iep2=true、past/future 下标 0/0、输出转逐行后不触发
 *         DeinterlaceBeyondCaps）；四类退回 bob（缺参考帧、IEP2 不可用、非 NV12、
 *         超尺寸）按 HdProcessorCapsOf(2)（0xE）判 DeinterlaceBeyondCaps 均为假，
 *         不因 HdVpCapsOf 默认 iep2=false 退回 0 而误报逐行 NOT-APPLIED。
 *
 *    真实输入：第 2 组的 320×240 解码目标取开发板
 *    实测（行距 512、色度偏移 131,072、分配 196,608，
 *    rk3588gpu-win/docs/video/d3d11-video/formats/design.md 的"逻辑高度与对齐高度"）；
 *    第 7 组的格式值取 SDK 头 shared/d3dukmdt.h 的 D3DDDIFORMAT 全值
 *    （含 D3DDDIFMT_UNKNOWN 与 D3DDDIFMT_FORCE_DWORD）；第 22 组的栅栏值取
 *    开发板实测（H.264 第一帧 `fence=4`、共享表面一次等待的视频栅栏 `value=16`、
 *    3D 上下文 VM 栅栏 `point=53 completed=53`），饱和值取 TDR 的
 *    UINT64_MAX，设备状态按 D3D9Lost.h 的三个值各输入一遍。
 *
 *    编译：只包含纯逻辑头（D3D9VideoState.h → VideoFormat.h、D3D9VideoCaps.h、
 *    D3D9Alloc.h），不链接驱动；meson test 名 d3d10umd_d3d9_video_state。
 * 文档：VID-D9V-DEC
 */
/* D3D9VideoState.h 含公共层 VideoDecoderState.h（解码执行的缓冲集合与表面号表
 * 用它的纯函数），它经 dxva.h 用到 windows.h 的基本类型，故先包含 windows.h
 * （与 VideoDecoderState_test.cpp 同一做法）。第 15 组的真实输入取自公共层
 * VideoCaps.h 的同一张 profile 表与同一组判定，包含次序相同。 */
#include <windows.h>

#include "D3D9VideoState.h"
#include "VideoB10State.h"
#include "VideoCaps.h"

/* 第 16、17 组：D3D11 一侧的缓冲集合、表面号表与码流改排的纯逻辑，以及
 * rockchip/vcodec 的向量数据。寄存器库的头是纯 C：包进 extern "C" 引一次，
 * 向量数据头的 <vcodec_h264.h> 由包含卫兵跳过（与 VideoDecoderState_test.cpp
 * 同一做法）。第 19、20 组另引 HEVC 与 VP9 的库头与 D3D11 一侧的纯逻辑头。 */
#include "rk3588gpu_wddm.h"
extern "C" {
#include "vcodec_h264.h"
#include "vcodec_hevc.h"
#include "vcodec_vp9.h"
#include "vcodec_av1.h"
}
#include "VideoHevcState.h"
#include "VideoVp9State.h"
#include "VideoAv1State.h"

/* vdecprobe -dump 的输出，与 vdecprobe 的 H.264 向量同一份：每帧的 DXVA 图像
 * 参数、量化矩阵、片表与码流长度。向量数据不复制，直接用这一份。 */
#include "../../../../rockchip/vcodec/vcodec_h264_vectors_data.h"
/* 第 19、20、23 组：HEVC、VP9 与 AV1 的首段向量（vdecprobe 的同一份数据）。 */
#include "../../../../rockchip/vcodec/vcodec_hevc_vectors_data.h"
#include "../../../../rockchip/vcodec/vcodec_vp9_vectors_data.h"
#include "../../../../rockchip/vcodec/vcodec_av1_vectors_data.h"

/* 第 31 组：设备一侧取视频读数时选哪一台适配器（AdapterPvQuery.h 的
 * AdapterPvPickIndex）。该头不自带依赖，按它的文件头先包含 d3dkmthk.h、
 * UmdPolicy.h 与 Debug.h（VideoCaps.h 与 rk3588gpu_wddm.h 已在上面）；d3dkmthk.h 的
 * NTSTATUS 取自 winddk_compat.h（与 D3D9Private.h 同一做法）。 */
#include <winddk_compat.h>
#include <d3dkmthk.h>
#include "UmdPolicy.h"
#include "Debug.h"
#include "AdapterPvQuery.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <limits>

using namespace d3d10umd_d9vstate;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

#define CHECK_EQ(a, b) \
   do { \
      const unsigned long long _a = (unsigned long long)(a); \
      const unsigned long long _b = (unsigned long long)(b); \
      if (_a != _b) { \
         fprintf(stderr, "FAIL %s:%d: %s = %llu, expected %s = %llu\n", \
                 __FILE__, __LINE__, #a, _a, #b, _b); \
         ++g_failures; \
      } \
   } while (0)

/* 建一个形态。宽高之外的字段取"普通离屏表面"的默认值。 */
static Shape
make_shape(uint32_t format, uint32_t width, uint32_t height, uint32_t layers,
           unsigned purpose)
{
   Shape s;
   memset(&s, 0, sizeof s);
   s.format = format;
   s.width = width;
   s.height = height;
   s.layers = layers;
   s.mip_levels = 1;
   s.sample_count = 1;
   s.decode_rt = purpose == VP_DECODE;
   s.vp_rt = purpose == VP_VIDEO_PROCESS;
   return s;
}

static const uint32_t FORMATS[4] = { FMT_NV12, FMT_P010, FMT_YUY2, FMT_AYUV };

static const struct {
   uint32_t width, height;
} SIZES[] = {
   { 64, 64 },        /* 下限 */
   { 66, 66 },        /* 不是 256 的倍数 */
   { 176, 144 },
   { 320, 240 },      /* 开发板实测的那一档 */
   { 1920, 1080 },
   { 4096, 2304 },
   { 16386, 16386 },  /* 超上限一档（上限 16384，取偶数） */
};

static const unsigned SIZES_COUNT = sizeof(SIZES) / sizeof(SIZES[0]);

/* 1. 四种格式 × 三种用途 × 七种尺寸：与 D3D11 一侧同一个函数的出参逐值相同。 */
static void
test_layout_matches_d3d11(void)
{
   for (unsigned f = 0; f < 4; ++f) {
      for (unsigned size = 0; size < SIZES_COUNT; ++size) {
         for (unsigned purpose = 0; purpose < VP_PURPOSE_COUNT; ++purpose) {
            const Shape s = make_shape(FORMATS[f], SIZES[size].width,
                                       SIZES[size].height, 1, purpose);
            if (CheckShape(s) != SHAPE_OK) {
               /* 解码位只收 NV12 与 P010；其余两种格式只测两种用途。 */
               CHECK(purpose == VP_DECODE);
               CHECK(FORMATS[f] == FMT_YUY2 || FORMATS[f] == FMT_AYUV);
               continue;
            }

            struct VfmtLayout got;
            ComputeLayout(s, &got);

            /* D3D11 一侧的参考：DXGI 格式的元信息 + 解码绑定，同一个函数。 */
            const struct VfmtInfo *info = vfmtGetInfo(DxgiFormatOf(FORMATS[f]));
            CHECK(info != NULL);
            struct VfmtLayout want;
            vfmtComputeLayout(info, s.width, s.height, s.layers,
                              purpose == VP_DECODE, &want);

            CHECK_EQ(got.row_pitch, want.row_pitch);
            CHECK_EQ(got.aligned_height, want.aligned_height);
            CHECK_EQ(got.slice_size, want.slice_size);
            CHECK_EQ(got.plane_offset[0], want.plane_offset[0]);
            CHECK_EQ(got.plane_offset[1], want.plane_offset[1]);
            CHECK_EQ(got.array_stride, want.array_stride);
            CHECK_EQ(got.total_size, want.total_size);
            CHECK_EQ(got.compact_pitch, want.compact_pitch);
            CHECK_EQ(got.compact_offset[0], want.compact_offset[0]);
            CHECK_EQ(got.compact_offset[1], want.compact_offset[1]);

            /* 平面尺寸：与 vfmtPlaneExtent 相同，且按逻辑高度算。 */
            for (unsigned p = 0; p < 2; ++p) {
               uint32_t gw = 0, gh = 0, ww = 0, wh = 0;
               const int gok = PlaneExtent(s, p, &gw, &gh);
               const int wok = vfmtPlaneExtent(info, s.width, s.height, p,
                                               &ww, &wh);
               CHECK_EQ(gok, wok);
               CHECK_EQ(gw, ww);
               CHECK_EQ(gh, wh);
            }

            /* 用途与对齐高度：解码目标按 64 行取整，其余等于 Height。 */
            if (purpose == VP_DECODE) {
               CHECK_EQ(got.aligned_height, (s.height + 63u) & ~63u);
            } else {
               CHECK_EQ(got.aligned_height, s.height);
            }
         }
      }
   }
}

/* 2. 开发板实测的 320×240 解码目标与同尺寸的离屏表面。 */
static void
test_board_320x240(void)
{
   Shape s = make_shape(FMT_NV12, 320, 240, 1, VP_DECODE);
   struct VfmtLayout l;
   ComputeLayout(s, &l);

   /* 开发板实测：行距 512、色度偏移 131,072、分配 196,608。 */
   CHECK_EQ(l.row_pitch, 512);
   CHECK_EQ(l.aligned_height, 256);
   CHECK_EQ(l.plane_offset[1], 131072);
   CHECK_EQ(l.slice_size, 196608);
   CHECK_EQ(l.total_size, 196608);
   CHECK_EQ(l.array_stride, 0);
   CHECK_EQ(l.compact_pitch, 0);

   /* 同尺寸的离屏表面按逻辑高度排：185 页的 4 KiB = 184,320。 */
   Shape off = make_shape(FMT_NV12, 320, 240, 1, VP_OFFSCREEN);
   ComputeLayout(off, &l);
   CHECK_EQ(l.row_pitch, 512);
   CHECK_EQ(l.aligned_height, 240);
   CHECK_EQ(l.plane_offset[1], 122880);
   CHECK_EQ(l.slice_size, 184320);
   CHECK_EQ(l.total_size, 184320);

   /* P010 解码目标带紧凑区：行距 768（320 × 2 取到 256 的倍数）、色度
    * 196,608 起、紧凑行距 512。294,912（两个平面）+ 512 × 256 + 512 × 128 =
    * 491,520。 */
   Shape p10 = make_shape(FMT_P010, 320, 240, 1, VP_DECODE);
   ComputeLayout(p10, &l);
   CHECK_EQ(l.row_pitch, 768);
   CHECK_EQ(l.plane_offset[1], 196608);
   CHECK_EQ(l.compact_pitch, 512);
   CHECK_EQ(l.compact_offset[0], 294912);
   CHECK_EQ(l.compact_offset[1], 294912 + 512 * 256);
   CHECK_EQ(l.slice_size, 491520);
   CHECK_EQ(l.total_size, 491520);

   /* P010 的离屏表面没有紧凑区（vfmtHasCompact 只认解码绑定）。 */
   Shape p10_off = make_shape(FMT_P010, 320, 240, 1, VP_OFFSCREEN);
   ComputeLayout(p10_off, &l);
   CHECK_EQ(l.compact_pitch, 0);
   CHECK_EQ(l.slice_size, 278528);

   /* YUY2、AYUV 打包成单平面：只有一个平面偏移，行距按半个平面宽 × 4 与
    * 整宽 × 4 取 256 的倍数。 */
   Shape yuy2 = make_shape(FMT_YUY2, 320, 240, 1, VP_OFFSCREEN);
   ComputeLayout(yuy2, &l);
   CHECK_EQ(l.row_pitch, 768);
   CHECK_EQ(l.plane_offset[1], 0);
   CHECK_EQ(l.slice_size, 184320);

   Shape ayuv = make_shape(FMT_AYUV, 320, 240, 1, VP_OFFSCREEN);
   ComputeLayout(ayuv, &l);
   CHECK_EQ(l.row_pitch, 1280);
   CHECK_EQ(l.slice_size, 307200);
}

/* 3. 子资源 1、2、17：层距 = 层大小，总大小 = 层距 × 层数，子资源号即层号。 */
static void
test_layers(void)
{
   static const uint32_t LAYERS[] = { 1, 2, 17 };

   for (unsigned i = 0; i < 3; ++i) {
      const Shape s = make_shape(FMT_NV12, 320, 240, LAYERS[i], VP_DECODE);
      struct VfmtLayout l;
      ComputeLayout(s, &l);

      if (LAYERS[i] == 1) {
         CHECK_EQ(l.array_stride, 0);
         CHECK_EQ(l.total_size, 196608);
      } else {
         CHECK_EQ(l.array_stride, 196608);
         CHECK_EQ(l.total_size, 196608ull * LAYERS[i]);
      }

      /* 每层的起点、亮度与色度偏移：色度起点仍是 行距 × 对齐高度。 */
      for (uint32_t layer = 0; layer < LAYERS[i]; ++layer) {
         struct VfmtMapInfo m;
         MapInfoOf(s, l, layer, &m);
         CHECK_EQ(m.data_offset, 196608ull * layer);
         CHECK_EQ(m.row_pitch, 512);
         CHECK_EQ(m.uv_offset, 196608ull * layer + 131072);
         CHECK_EQ(m.depth_pitch, 196608);
         CHECK_EQ(LayerOffset(l, layer), 196608ull * layer);
      }
   }

   /* 离屏表面的多层（视频处理的输入按层取）。 */
   const Shape s = make_shape(FMT_AYUV, 320, 240, 2, VP_OFFSCREEN);
   struct VfmtLayout l;
   ComputeLayout(s, &l);
   CHECK_EQ(l.array_stride, 307200);
   CHECK_EQ(l.total_size, 614400);
}

/* 4. 共享两侧同布局。 */
static void
test_shared_layout(void)
{
   /* 建方的形态：320×240、2 层、带解码绑定。 */
   Shape built = make_shape(FMT_NV12, 320, 240, 2, VP_DECODE);
   struct VfmtLayout a;
   ComputeLayout(built, &a);

   /* 打开方：私有数据里的四项（宽、Height、层数、绑定）。 */
   const Shape opened =
      ShapeFromShared(DxgiFormatOf(FMT_NV12), 320, 240, 2, BIND_DECODER);
   CHECK_EQ(opened.format, FMT_NV12);
   CHECK_EQ(opened.layers, 2);
   CHECK(opened.decode_rt);
   CHECK(!opened.vp_rt);

   struct VfmtLayout b;
   ComputeLayout(opened, &b);
   CHECK_EQ(b.row_pitch, a.row_pitch);
   CHECK_EQ(b.aligned_height, a.aligned_height);
   CHECK_EQ(b.slice_size, a.slice_size);
   CHECK_EQ(b.plane_offset[1], a.plane_offset[1]);
   CHECK_EQ(b.array_stride, a.array_stride);
   CHECK_EQ(b.total_size, a.total_size);

   /* 创建方的行距与本节算的相同：布局不变（本驱动建的资源走这一支）。 */
   struct VfmtLayout same = b;
   const struct VfmtInfo *info = InfoOf(FMT_NV12);
   CHECK(vfmtLayoutWithPitch(info, 320, 2, (uint64_t)b.row_pitch, &same));
   CHECK_EQ(same.row_pitch, b.row_pitch);
   CHECK_EQ(same.total_size, b.total_size);

   /* 创建方的行距不同（别的组件建的共享表面）：按它的行距重排，对齐高度不变，
    * 色度偏移随行距走。 */
   struct VfmtLayout other = b;
   CHECK(vfmtLayoutWithPitch(info, 320, 2, 768, &other));
   CHECK_EQ(other.row_pitch, 768);
   CHECK_EQ(other.aligned_height, 256);
   CHECK_EQ(other.plane_offset[1], 768ull * 256);
   CHECK_EQ(other.slice_size, 294912);
   CHECK_EQ(other.total_size, 589824);

   /* 行距不是 16 的倍数、或小于一行：拒绝（打开方按原因拒绝）。 */
   struct VfmtLayout bad = b;
   CHECK(!vfmtLayoutWithPitch(info, 320, 2, 500, &bad));
   struct VfmtLayout bad2 = b;
   CHECK(!vfmtLayoutWithPitch(info, 320, 2, 300, &bad2));

   /* 没有解码位的共享表面按逻辑高度：打开方与建方仍是同一组布局。 */
   const Shape off_shared =
      ShapeFromShared(DxgiFormatOf(FMT_YUY2), 176, 144, 1, 0);
   CHECK_EQ(off_shared.format, FMT_YUY2);
   CHECK(!off_shared.decode_rt);
   struct VfmtLayout c, d;
   ComputeLayout(make_shape(FMT_YUY2, 176, 144, 1, VP_OFFSCREEN), &c);
   ComputeLayout(off_shared, &d);
   CHECK_EQ(d.row_pitch, c.row_pitch);
   CHECK_EQ(d.total_size, c.total_size);
}

/* 5. 不受理的组合与原因。 */
static void
test_rejects(void)
{
   /* 带解码位的 YUY2、AYUV：VDPU381 只写得出 NV12 与 P010。 */
   for (unsigned f = 2; f < 4; ++f) {
      Shape s = make_shape(FORMATS[f], 320, 240, 1, VP_DECODE);
      CHECK_EQ(CheckShape(s), SHAPE_DECODE_FORMAT);
      CHECK(strcmp(ShapeVerdictName(SHAPE_DECODE_FORMAT),
                   "decode-format") == 0);
   }

   /* 同时置解码位与视频处理渲染目标位。 */
   {
      Shape s = make_shape(FMT_NV12, 320, 240, 1, VP_DECODE);
      s.vp_rt = true;
      CHECK_EQ(CheckShape(s), SHAPE_DECODE_VP);
   }

   /* 奇数宽高按子采样核（与 D3D11 一侧的 vfmtCheckSize 同一口径）：4:2:0 的
    * NV12、P010 核宽与高，4:2:2 的 YUY2 只核宽，4:4:4 的 AYUV 不核。 */
   {
      Shape s = make_shape(FMT_NV12, 321, 240, 1, VP_OFFSCREEN);
      CHECK_EQ(CheckShape(s), SHAPE_ODD_SIZE);
      s = make_shape(FMT_NV12, 320, 241, 1, VP_OFFSCREEN);
      CHECK_EQ(CheckShape(s), SHAPE_ODD_SIZE);
      s = make_shape(FMT_P010, 320, 241, 1, VP_DECODE);
      CHECK_EQ(CheckShape(s), SHAPE_ODD_SIZE);
      s = make_shape(FMT_YUY2, 321, 240, 1, VP_OFFSCREEN);
      CHECK_EQ(CheckShape(s), SHAPE_ODD_SIZE);
      s = make_shape(FMT_YUY2, 320, 241, 1, VP_OFFSCREEN);
      CHECK_EQ(CheckShape(s), SHAPE_OK);
      s = make_shape(FMT_AYUV, 321, 241, 1, VP_OFFSCREEN);
      CHECK_EQ(CheckShape(s), SHAPE_OK);
   }

   /* 多 mip、多重采样、立方体与体纹理、层数 0。 */
   {
      Shape s = make_shape(FMT_NV12, 320, 240, 1, VP_OFFSCREEN);
      s.mip_levels = 2;
      CHECK_EQ(CheckShape(s), SHAPE_MIP);
      s = make_shape(FMT_NV12, 320, 240, 1, VP_OFFSCREEN);
      s.sample_count = 2;
      CHECK_EQ(CheckShape(s), SHAPE_MSAA);
      s = make_shape(FMT_NV12, 320, 240, 1, VP_OFFSCREEN);
      s.cube = true;
      CHECK_EQ(CheckShape(s), SHAPE_DIMENSION);
      s = make_shape(FMT_NV12, 320, 240, 1, VP_OFFSCREEN);
      s.volume = true;
      CHECK_EQ(CheckShape(s), SHAPE_DIMENSION);
      s = make_shape(FMT_NV12, 320, 240, 0, VP_OFFSCREEN);
      CHECK_EQ(CheckShape(s), SHAPE_LAYERS);
   }

   /* 不是四种视频格式：SDK 的 D3DDDIFORMAT 全值里只有四种被受理
    * [SDK: shared/d3dukmdt.h 的 D3DDDIFORMAT，0x16～0x9A 一带]。 */
   for (uint32_t format = 0; format <= 0x9A; ++format) {
      Shape s = make_shape(format, 320, 240, 1, VP_OFFSCREEN);
      const bool is_video = format == FMT_NV12 || format == FMT_P010 ||
                            format == FMT_YUY2 || format == FMT_AYUV;
      CHECK_EQ(CheckShape(s) == SHAPE_OK, is_video);
      CHECK_EQ(InfoOf(format) != NULL, is_video);
   }
   /* D3DDDIFMT_UNKNOWN（0）与 D3DDDIFMT_FORCE_DWORD（0x7FFFFFFF）。 */
   CHECK_EQ(CheckShape(make_shape(0, 320, 240, 1, VP_OFFSCREEN)), SHAPE_FORMAT);
   CHECK_EQ(CheckShape(make_shape(0x7FFFFFFFu, 320, 240, 1, VP_OFFSCREEN)),
            SHAPE_FORMAT);
   CHECK(InfoOf(0) == NULL);
}

/* 6. 子资源集合的核对。 */
static void
test_collection(void)
{
   SurfaceGeometry first = { 320, 240, 1 };
   SurfaceGeometry layer = { 320, 240, 1 };
   CHECK_EQ(CheckCollection(first, layer), COLLECT_OK);

   layer.width = 322;
   CHECK_EQ(CheckCollection(first, layer), COLLECT_LAYER_GEOMETRY);
   CHECK(strcmp(CollectionVerdictName(COLLECT_LAYER_GEOMETRY),
                "layer-geometry") == 0);

   layer.width = 320;
   layer.depth = 2;
   CHECK_EQ(CheckCollection(first, layer), COLLECT_LAYER_DEPTH);

   /* 第 0 层自己也过一遍：单层资源的 depth 不是 1 时同样按原因拒绝。 */
   SurfaceGeometry surface = { 320, 240, 3 };
   CHECK_EQ(CheckCollection(surface, surface), COLLECT_LAYER_DEPTH);
   CHECK_EQ(CheckCollection(first, first), COLLECT_OK);
}

/* 7. 格式互换与共享私有数据的核对。 */
static void
test_formats_and_shared(void)
{
   for (unsigned f = 0; f < 4; ++f) {
      const uint32_t dxgi = DxgiFormatOf(FORMATS[f]);
      CHECK(dxgi != 0);
      CHECK_EQ(FormatOfDxgi(dxgi), FORMATS[f]);
      CHECK(InfoOf(FORMATS[f]) != NULL);
   }
   CHECK_EQ(DxgiFormatOf(0x16), 0);       /* A8R8G8B8 */
   CHECK_EQ(FormatOfDxgi(87), 0);         /* B8G8R8A8_UNORM */

   /* 共享私有数据：正常的一组（建方 320×240、2 层、带解码绑定）。 */
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 1, 2, 1, 0),
            SHARED_OK);
   /* 坏魔数、坏版本、坏布局（单 mip、单采样、恒线性、层数不为 0）、坏几何。 */
   CHECK_EQ(CheckSharedPriv(56, 0x12345678u, 1, 320, 240, 512, 1, 1, 1, 0),
            SHARED_BAD_MAGIC);
   CHECK_EQ(CheckSharedPriv(48, 0x544B4752u, 1, 320, 240, 512, 1, 1, 1, 0),
            SHARED_BAD_MAGIC);
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 2, 320, 240, 512, 1, 1, 1, 0),
            SHARED_BAD_VERSION);
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 2, 1, 1, 0),
            SHARED_BAD_LAYOUT);
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 1, 0, 1, 0),
            SHARED_BAD_LAYOUT);
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 1, 1, 2, 0),
            SHARED_BAD_LAYOUT);
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 1, 1, 1,
                            0x0800000000000051ull),
            SHARED_BAD_LAYOUT);
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 0, 240, 512, 1, 1, 1, 0),
            SHARED_BAD_GEOMETRY);
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 16386, 240, 512, 1, 1, 1, 0),
            SHARED_BAD_GEOMETRY);
   CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 0, 1, 1, 1, 0),
            SHARED_BAD_GEOMETRY);

   /* 用途的名字（日志行用）。 */
   CHECK(strcmp(PurposeName(VP_OFFSCREEN), "offscreen") == 0);
   CHECK(strcmp(PurposeName(VP_VIDEO_PROCESS), "video-process-target") == 0);
   CHECK(strcmp(PurposeName(VP_DECODE), "decode-target") == 0);
   CHECK(strcmp(PurposeName(VP_PURPOSE_COUNT), "unknown") == 0);
}

/* 8. Lock 的两条路：直接映射与暂存复制。前者的色度平面在 行距 × Height（布局
 *    本来就是逻辑高度），后者的暂存也按逻辑高度排，解码目标自己的色度平面在对齐
 *    高度处。四种格式 × 三种用途 × 七种尺寸逐个核对起点、行距与色度偏移。 */
static void
test_lock_paths(void)
{
   for (unsigned f = 0; f < 4; ++f) {
      for (unsigned size = 0; size < SIZES_COUNT; ++size) {
         for (unsigned purpose = 0; purpose < VP_PURPOSE_COUNT; ++purpose) {
            const Shape s = make_shape(FORMATS[f], SIZES[size].width,
                                       SIZES[size].height, 1, purpose);
            if (CheckShape(s) != SHAPE_OK)
               continue;

            const unsigned path = LockPathOf(s);
            CHECK_EQ(path, purpose == VP_DECODE ? LOCK_PATH_STAGING
                                                : LOCK_PATH_DIRECT);
            if (path != LOCK_PATH_DIRECT)
               continue;

            struct VfmtLayout l;
            ComputeLayout(s, &l);
            struct VfmtMapInfo m;
            MapInfoOf(s, l, 0, &m);
            CHECK_EQ(m.data_offset, 0);
            CHECK_EQ(m.row_pitch, l.row_pitch);
            CHECK_EQ(m.depth_pitch, l.slice_size);
            /* 色度平面在 行距 × Height：逻辑高度布局里 plane_offset[1] 就是它。 */
            const struct VfmtInfo *info = InfoOf(s.format);
            CHECK_EQ(m.uv_offset, info->num_planes == 2 ?
                        l.row_pitch * s.height : 0);
            CHECK_EQ(l.aligned_height, s.height);
         }
      }
   }

   /* 暂存：单层、按逻辑高度排，色度平面在 行距 × Height。 */
   for (unsigned f = 0; f < 4; ++f) {
      for (unsigned size = 0; size < SIZES_COUNT; ++size) {
         const Shape s = make_shape(FORMATS[f], SIZES[size].width,
                                    SIZES[size].height, 3, VP_DECODE);
         if (CheckShape(s) != SHAPE_OK)
            continue;

         const Shape st = StagingShapeOf(s);
         CHECK_EQ(st.layers, 1);
         CHECK_EQ(st.decode_rt ? 1 : 0, 0);
         CHECK_EQ(st.vp_rt ? 1 : 0, 0);
         CHECK_EQ(st.width, s.width);
         CHECK_EQ(st.height, s.height);
         CHECK(IsDecoder(st) == false);

         struct VfmtLayout sl;
         ComputeLayout(st, &sl);
         CHECK_EQ(sl.array_stride, 0);            /* 单层：放掉时只有一份分配 */
         CHECK_EQ(sl.total_size, sl.slice_size);
         CHECK_EQ(sl.aligned_height, s.height);

         struct VfmtMapInfo m;
         MapInfoOf(st, sl, 0, &m);
         const struct VfmtInfo *info = InfoOf(st.format);
         CHECK_EQ(m.uv_offset, info->num_planes == 2 ?
                     sl.row_pitch * s.height : 0);

         /* 解码目标自己的色度偏移在对齐高度处：高度不是 64 的倍数时与暂存不同。 */
         struct VfmtLayout dl;
         ComputeLayout(s, &dl);
         struct VfmtMapInfo dm;
         MapInfoOf(s, dl, 0, &dm);
         if (info->num_planes == 2 && (s.height % 64) != 0)
            CHECK(dm.uv_offset != m.uv_offset);
      }
   }

   CHECK(strcmp(LockPathName(LOCK_PATH_DIRECT), "direct") == 0);
   CHECK(strcmp(LockPathName(LOCK_PATH_STAGING), "staging") == 0);
   CHECK(strcmp(LockPathName(LOCK_PATH_COUNT), "unknown") == 0);
}

/* 9. 只读与可写锁：可写锁在 Unlock 时复制回解码目标，只读锁只放掉暂存；
 *    notify-only 既不映射也不复制。映射 usage 里 Discard 一类的丢弃位要去掉
 *    （暂存的内容是先复制进去的），其余位照旧。 */
static void
test_lock_copyback(void)
{
   using namespace d3d10umd_d9lock;

   /* 标志位取 SDK 头的位值：ReadOnly 1、WriteOnly 2、NoOverwrite 4、
    * Discard 8、NotifyOnly 0x80、DoNotWait 0x200。 */
   CHECK(LockCopiesBack(LOCK_READONLY) == false);
   CHECK(LockCopiesBack(LOCK_WRITEONLY) == true);
   CHECK(LockCopiesBack(0) == true);                       /* 缺省锁：读写 */
   CHECK(LockCopiesBack(LOCK_READONLY | LOCK_WRITEONLY) == false);
   CHECK(LockCopiesBack(LOCK_NOTIFY_ONLY) == false);
   CHECK(LockCopiesBack(LOCK_NOTIFY_ONLY | LOCK_WRITEONLY) == false);
   CHECK(LockCopiesBack(LOCK_READONLY | LOCK_DISCARD) == false);

   /* 暂存的映射 usage：丢弃位与不等位去掉，读写与不覆盖保留。 */
   const unsigned discard = PipeMapUsage(LOCK_DISCARD, false);
   CHECK((discard & MAP_DISCARD_RANGE) != 0);
   const unsigned kept = LockUsageKeepContents(discard);
   CHECK((kept & MAP_DISCARD_RANGE) == 0);
   CHECK((kept & MAP_DISCARD_WHOLE_RESOURCE) == 0);
   CHECK((kept & MAP_READ) != 0);
   CHECK((kept & MAP_WRITE) != 0);

   const unsigned full = PipeMapUsage(LOCK_DISCARD | LOCK_NOOVERWRITE |
                                      LOCK_DO_NOT_WAIT, true);
   CHECK((full & MAP_DISCARD_WHOLE_RESOURCE) != 0);
   const unsigned full_kept = LockUsageKeepContents(full);
   CHECK((full_kept & MAP_DISCARD_WHOLE_RESOURCE) == 0);
   CHECK((full_kept & MAP_DISCARD_RANGE) == 0);
   CHECK((full_kept & MAP_UNSYNCHRONIZED) != 0);
   CHECK((full & MAP_DONTBLOCK) != 0);
   CHECK((full_kept & MAP_DONTBLOCK) == 0);
   CHECK((full_kept & MAP_READ) != 0);

   /* 只读加 DoNotWait（轮询读回解码输出的常见写法）：暂存的映射不带 DONTBLOCK，
    * 否则 panfrost 对刚排了复制的暂存每次都回会阻塞。 */
   const unsigned poll = PipeMapUsage(LOCK_READONLY | LOCK_DO_NOT_WAIT, false);
   CHECK(poll == (MAP_READ | MAP_DONTBLOCK));
   CHECK(LockUsageKeepContents(poll) == MAP_READ);
   CHECK((full_kept & MAP_WRITE) != 0);

   /* 直接映射的那条路不改 usage：Discard 位原样交给 panfrost。 */
   const unsigned direct = PipeMapUsage(LOCK_WRITEONLY | LOCK_DISCARD, true);
   CHECK(direct == (MAP_WRITE | MAP_DISCARD_WHOLE_RESOURCE));
}

/* 10. 压缩缓冲：九种格式逐值、上下一档不是压缩缓冲，判据要同时满足格式与
 *     DecodeCompressedBuffer 位；宽度即字节数，与 Pool 无关。 */
static void
test_compressed_buffers(void)
{
   static const uint32_t COMPRESSED[9] = {
      FMT_PICTUREPARAMSDATA, FMT_MACROBLOCKDATA, FMT_RESIDUALDIFFERENCEDATA,
      FMT_DEBLOCKINGDATA, FMT_INVERSEQUANTIZATIONDATA, FMT_SLICECONTROLDATA,
      FMT_BITSTREAMDATA, FMT_MOTIONVECTORBUFFER, FMT_FILMGRAINBUFFER
   };
   static const char *NAMES[9] = {
      "PictureParameters", "MacroblockControl", "ResidualDifference",
      "DeblockingControl", "InverseQuantization", "SliceControl",
      "Bitstream", "MotionVector", "FilmGrain"
   };

   CHECK_EQ(FMT_PICTUREPARAMSDATA, 150);
   CHECK_EQ(FMT_FILMGRAINBUFFER, 158);
   CHECK_EQ(FLAG_DECODE_COMPRESSED_BUFFER, 0x00400000u);

   for (unsigned i = 0; i < 9; ++i) {
      CHECK_EQ(COMPRESSED[i], 150u + i);
      CHECK(IsCompressedFormat(COMPRESSED[i]) == true);
      CHECK(IsCompressedBuffer(COMPRESSED[i], true) == true);
      /* 不带 DecodeCompressedBuffer 位：不按压缩缓冲建。 */
      CHECK(IsCompressedBuffer(COMPRESSED[i], false) == false);
      CHECK(strcmp(CompressedFormatName(COMPRESSED[i]), NAMES[i]) == 0);
   }
   CHECK(IsCompressedFormat(149) == false);   /* D3DDDIFMT_A2B10G10R10_XR_BIAS */
   CHECK(IsCompressedFormat(159) == false);   /* D3DDDIFMT_DXVA_RESERVED9 */
   CHECK(IsCompressedFormat(160) == false);
   CHECK(IsCompressedFormat(0) == false);
   CHECK(IsCompressedFormat(FMT_NV12) == false);
   CHECK(IsCompressedBuffer(159, true) == false);
   CHECK(IsCompressedBuffer(FMT_NV12, true) == false);
   CHECK(strcmp(CompressedFormatName(159), "unknown") == 0);

   /* 宽度即字节数；Pool 的五个取值（SDK 头 1～5）与未定的 0、越界的 6 同一处置。 */
   static const uint32_t POOLS[7] = { 0, 1, 2, 3, 4, 5, 6 };
   static const uint32_t BYTES[5] = { 0, 1, 256, 4096, 1920 * 1088 };
   for (unsigned p = 0; p < 7; ++p) {
      for (unsigned b = 0; b < 5; ++b)
         CHECK_EQ(CompressedBufferBytesForPool(BYTES[b], POOLS[p]), BYTES[b]);
   }
}

/* 11. 子资源层号：解码目标的第 k 层在解码布局里的起点是 层距 × k，暂存恒为第
 *     0 层；Lock 返回的色度偏移相对亮度起点只由行距与 Height 决定，与层号无关。 */
static void
test_lock_layers(void)
{
   static const uint32_t LAYERS[] = { 1, 2, 17 };

   for (unsigned i = 0; i < 3; ++i) {
      const Shape s = make_shape(FMT_NV12, 320, 240, LAYERS[i], VP_DECODE);
      struct VfmtLayout dl;
      ComputeLayout(s, &dl);

      const Shape st = StagingShapeOf(s);
      struct VfmtLayout sl;
      ComputeLayout(st, &sl);
      struct VfmtMapInfo sm;
      MapInfoOf(st, sl, 0, &sm);
      CHECK_EQ(sm.data_offset, 0);
      CHECK_EQ(sm.uv_offset, 512ull * 240);

      for (uint32_t layer = 0; layer < LAYERS[i]; ++layer) {
         struct VfmtMapInfo dm;
         MapInfoOf(s, dl, layer, &dm);
         CHECK_EQ(dm.data_offset, LayerOffset(dl, layer));
         CHECK_EQ(dm.data_offset, 196608ull * layer);
         CHECK_EQ(dm.uv_offset, dm.data_offset + 512ull * 256);
         CHECK_EQ(dm.row_pitch, sm.row_pitch);          /* 两边行距相同 */
         CHECK_EQ(dm.row_pitch, 512);
      }
   }
}

/* 12. 开发板实测的 320×240 解码目标（行距 512、色度偏移 131,072 = 512 × 256、
 *     分配 196,608）：Lock 交给程序的是暂存，行距 512、色度平面在 512 × 240 =
 *     122,880；P010 同尺寸的亮度行距 768，解码目标色度 196,608 = 768 × 256，
 *     暂存 184,320 = 768 × 240。 */
static void
test_lock_board_320x240(void)
{
   const Shape nv12 = make_shape(FMT_NV12, 320, 240, 1, VP_DECODE);
   struct VfmtLayout dl;
   ComputeLayout(nv12, &dl);
   CHECK_EQ(dl.row_pitch, 512);
   CHECK_EQ(dl.aligned_height, 256);
   CHECK_EQ(dl.plane_offset[1], 131072);
   CHECK_EQ(dl.slice_size, 196608);

   const Shape st = StagingShapeOf(nv12);
   struct VfmtLayout sl;
   ComputeLayout(st, &sl);
   CHECK_EQ(sl.row_pitch, 512);
   CHECK_EQ(sl.aligned_height, 240);
   CHECK_EQ(sl.plane_offset[1], 122880);
   CHECK_EQ(sl.slice_size, 184320);

   const Shape p010 = make_shape(FMT_P010, 320, 240, 1, VP_DECODE);
   struct VfmtLayout pl;
   ComputeLayout(p010, &pl);
   CHECK_EQ(pl.row_pitch, 768);
   CHECK_EQ(pl.plane_offset[1], 196608);
   CHECK_EQ(pl.compact_pitch, 512);          /* ceil(3200 / 8) = 400，取 256 的倍数 */

   const Shape pst = StagingShapeOf(p010);
   struct VfmtLayout psl;
   ComputeLayout(pst, &psl);
   CHECK_EQ(psl.row_pitch, 768);
   CHECK_EQ(psl.plane_offset[1], 184320);
   CHECK_EQ(psl.compact_pitch, 0);           /* 暂存不带紧凑区 */

   /* 离屏表面与视频处理的渲染目标同一几何：直接映射，色度在 行距 × Height。 */
   static const unsigned DIRECT_PURPOSES[2] = { VP_OFFSCREEN, VP_VIDEO_PROCESS };
   for (unsigned i = 0; i < 2; ++i) {
      const Shape s = make_shape(FMT_NV12, 320, 240, 1, DIRECT_PURPOSES[i]);
      CHECK_EQ(LockPathOf(s), LOCK_PATH_DIRECT);
      struct VfmtLayout l;
      ComputeLayout(s, &l);
      struct VfmtMapInfo m;
      MapInfoOf(s, l, 0, &m);
      CHECK_EQ(m.row_pitch, 512);
      CHECK_EQ(m.uv_offset, 122880);
      CHECK_EQ(m.depth_pitch, 184320);
   }
}

/* 13. NotifyOnly 锁的配对：每收一层加一，解锁解一层；没有待配对的层时解锁被拒
 *     （调用方回 E_INVALIDARG），计数不被减成负数。 */
static void
test_notify_pairing(void)
{
   unsigned depth = 0;

   /* 没锁过就解锁：回拒绝，计数仍是 0。 */
   CHECK(NotifyUnlockTaken(depth) == false);
   CHECK_EQ(depth, 0);

   /* 两层先锁、后解，次序与成对数无关。 */
   NotifyLockTaken(depth);
   CHECK_EQ(depth, 1);
   NotifyLockTaken(depth);
   CHECK_EQ(depth, 2);
   CHECK(NotifyUnlockTaken(depth) == true);
   CHECK_EQ(depth, 1);
   CHECK(NotifyUnlockTaken(depth) == true);
   CHECK_EQ(depth, 0);

   /* 多解一次：拒绝，计数停在 0。 */
   CHECK(NotifyUnlockTaken(depth) == false);
   CHECK_EQ(depth, 0);

   /* 解完再锁同样成立（同一表面被反复驻留通知）。 */
   NotifyLockTaken(depth);
   CHECK_EQ(depth, 1);
   CHECK(NotifyUnlockTaken(depth) == true);
   CHECK_EQ(depth, 0);
}

/* 28. 锁状态按子资源记（VideoLayerLockVerdictOf）与解码目标的亮度地址
 *     （DecodeSurfaceLumaAt）。
 *     锁：同一资源的两个子资源可以同时锁；同一子资源已有映射或已被通用路径锁着时
 *     再锁被拒；NotifyOnly 在不忙时只记次数，忙时同样被拒。
 *     地址：开发板实测的 320×240 NV12 与 P010 解码目标布局（单层与三层），销毁时
 *     逐层逐种枚举的亮度地址，与结束帧取地址的同一函数逐项相等，也与 D3D11 一侧
 *     表面号表记的地址（VideoB10State.h 的 b10DecodeTarget 与 b10PlaneTarget，
 *     VideoSubmit.cpp 的 output_luma_gpu 用的就是它们）逐项相等。 */
static void
test_layer_lock_and_luma(void)
{
   /* 两个子资源：0 号已映射着，1 号空闲。 */
   struct { bool transfer; bool cpu; } subs[2] = { { true, false }, { false, false } };
   CHECK_EQ(VideoLayerLockVerdictOf(subs[1].transfer, subs[1].cpu, false),
            VIDEO_LOCK_MAP);
   subs[1].transfer = true;
   /* 两个子资源都锁着时，各自再锁都被拒，互不影响对方的状态。 */
   CHECK_EQ(VideoLayerLockVerdictOf(subs[0].transfer, subs[0].cpu, false),
            VIDEO_LOCK_BUSY);
   CHECK_EQ(VideoLayerLockVerdictOf(subs[1].transfer, subs[1].cpu, false),
            VIDEO_LOCK_BUSY);
   /* 0 号解开之后可以再锁，1 号仍忙。 */
   subs[0].transfer = false;
   CHECK_EQ(VideoLayerLockVerdictOf(subs[0].transfer, subs[0].cpu, false),
            VIDEO_LOCK_MAP);
   CHECK_EQ(VideoLayerLockVerdictOf(subs[1].transfer, subs[1].cpu, false),
            VIDEO_LOCK_BUSY);
   /* 通用路径锁着（cpu_locked）同样算忙。 */
   CHECK_EQ(VideoLayerLockVerdictOf(false, true, false), VIDEO_LOCK_BUSY);
   /* NotifyOnly：不忙时只记次数，可以连续收（次数配对见第 13 组）；本子资源有
    * 映射时被拒。 */
   CHECK_EQ(VideoLayerLockVerdictOf(false, false, true), VIDEO_LOCK_NOTIFY);
   CHECK_EQ(VideoLayerLockVerdictOf(true, false, true), VIDEO_LOCK_BUSY);
   CHECK_EQ(VideoLayerLockVerdictOf(false, true, true), VIDEO_LOCK_BUSY);

   /* 地址：一个示例的 32 位映射起点（地址值本身不影响偏移的比较）。 */
   const uint64_t va = 0x01200000ull;
   const uint32_t layer_counts[2] = { 1u, 3u };
   const uint32_t formats[2] = { FMT_NV12, FMT_P010 };
   for (unsigned f = 0; f < 2; ++f) {
      for (unsigned c = 0; c < 2; ++c) {
         Shape s = make_shape(formats[f], 320, 240, layer_counts[c], VP_DECODE);
         struct VfmtLayout l;
         ComputeLayout(s, &l);
         /* 开发板实测的单层布局：NV12 一层 196,608、P010 一层 491,520（紧凑区
          * 从 294,912 起）；多层的层距等于一层的大小，单层的层距为 0。 */
         CHECK_EQ(l.slice_size, formats[f] == FMT_NV12 ? 196608u : 491520u);
         CHECK_EQ(l.array_stride, layer_counts[c] == 1u ? 0u : l.slice_size);
         CHECK_EQ(DecodeSurfaceLumaKinds(l), formats[f] == FMT_NV12 ? 1u : 2u);
         for (uint32_t layer = 0; layer < layer_counts[c]; ++layer) {
            struct B10DecodeTarget written;   /* H.264、HEVC、VP9 写的起点 */
            struct B10DecodeTarget direct;    /* AV1 的后处理器写的起点 */
            b10DecodeTarget(&l, layer, &written);
            b10PlaneTarget(&l, layer, &direct);
            const uint64_t plane = DecodeSurfaceLumaAt(va, l, layer, DEC_LUMA_PLANE);
            CHECK_EQ(plane, va + l.array_stride * layer);
            CHECK_EQ(plane, va + direct.luma_offset);
            /* 销毁时枚举的各种起点里一定有解码单元写的那一个。 */
            bool hit = false;
            for (uint32_t k = 0; k < DecodeSurfaceLumaKinds(l); ++k)
               hit = hit || DecodeSurfaceLumaAt(va, l, layer, k) ==
                               va + written.luma_offset;
            CHECK(hit);
            if (formats[f] == FMT_P010) {
               const uint64_t compact =
                  DecodeSurfaceLumaAt(va, l, layer, DEC_LUMA_COMPACT);
               CHECK_EQ(compact, va + l.array_stride * layer + 294912u);
               CHECK_EQ(compact, va + written.luma_offset);
            } else {
               CHECK_EQ(plane, va + written.luma_offset);
            }
         }
      }
   }
}

/* 14. 压缩缓冲的锁区：`Range` 不给时整块、两个字段不参与；给了按 `Offset` 起、
 *     `Size` 长，`Size` 为 0 到后备末尾。覆盖边界（整块、正好一块、偏移在后备
 *     末尾）与越界一字节，以及偏移越过后备时长度不按 后备 − 偏移 计。锁出的
 *     行距与层距：整块锁是后备的字节数，区间锁是区间长度，越界不给值。 */
static void
test_compressed_lock_span(void)
{
   struct CompressedLockSpan span;

   /* 一行 1920 宽的压缩参数缓冲：宽度即字节数。 */
   const size_t backing = 1920;

   /* 不给 Range：整块；两个字段这时不参与。 */
   CHECK(CompressedLockSpanOf(false, 0, 0, backing, &span) == true);
   CHECK_EQ(span.offset, 0);
   CHECK_EQ(span.size, backing);
   CHECK_EQ(span.pitch, backing);
   CHECK_EQ(span.slice_pitch, backing);
   CHECK(CompressedLockSpanOf(false, 0xFFFFFFFFu, 0xFFFFFFFFu, backing, &span) ==
         true);
   CHECK_EQ(span.offset, 0);
   CHECK_EQ(span.size, backing);
   CHECK_EQ(span.pitch, backing);
   CHECK_EQ(span.slice_pitch, backing);

   /* 边界：整块、正好一块、末尾起 0 长、最后一个字节。 */
   CHECK(CompressedLockSpanOf(true, 0, 0, backing, &span) == true);
   CHECK_EQ(span.offset, 0);
   CHECK_EQ(span.size, backing);
   CHECK_EQ(span.pitch, backing);
   CHECK(CompressedLockSpanOf(true, 0, (uint32_t)backing, backing, &span) == true);
   CHECK_EQ(span.size, backing);
   CHECK_EQ(span.pitch, backing);
   CHECK(CompressedLockSpanOf(true, (uint32_t)backing, 0, backing, &span) == true);
   CHECK_EQ(span.offset, (unsigned long long)backing);
   CHECK_EQ(span.size, 0);
   CHECK_EQ(span.pitch, 0);
   CHECK(CompressedLockSpanOf(true, (uint32_t)backing - 1, 1, backing, &span) ==
         true);
   CHECK_EQ(span.offset, (unsigned long long)backing - 1);
   CHECK_EQ(span.size, 1);
   CHECK_EQ(span.pitch, 1);

   /* 越界一字节：长度多一、偏移后移一位而长度不减、偏移越过后备。 */
   CHECK(CompressedLockSpanOf(true, 0, (uint32_t)backing + 1, backing, &span) ==
         false);
   CHECK(CompressedLockSpanOf(true, 1, (uint32_t)backing, backing, &span) ==
         false);
   CHECK(CompressedLockSpanOf(true, (uint32_t)backing + 1, 0, backing, &span) ==
         false);
   CHECK(CompressedLockSpanOf(true, (uint32_t)backing + 1, 1, backing, &span) ==
         false);

   /* 防下溢：偏移越过后备且长度为 0 时，不按 后备 − 偏移 计出一个巨大的长度。 */
   CHECK(CompressedLockSpanOf(true, 0xFFFFFFFFu, 0, backing, &span) == false);
   CHECK(CompressedLockSpanOf(true, 0xFFFFFFFFu, 0xFFFFFFFFu, backing, &span) ==
         false);

   /* 空后备：只要偏移为 0 且长度为 0 就算在块内，其余一律越界。 */
   CHECK(CompressedLockSpanOf(true, 0, 0, 0, &span) == true);
   CHECK_EQ(span.size, 0);
   CHECK_EQ(span.pitch, 0);
   CHECK(CompressedLockSpanOf(true, 0, 1, 0, &span) == false);
   CHECK(CompressedLockSpanOf(true, 1, 0, 0, &span) == false);

   /* 锁出的行距与层距：压缩缓冲建成 宽 W × 高 1 的表面，调用方（DXVA2 运行时的
    * GetBuffer）按"行距 × 高 1"得可读写的字节数，行距即本次锁出的字节数；区间
    * 锁不能越过区间报出后备的长度。208 与 1040 是开发板实测的两个图像参数缓冲
    * （VP9 与 H.264）：解码设备建成后运行时各整块锁一次，
    * 用户态日志 `video compressed buffer lock … format=150 bytes=208 flags=0x00000208
    * offset=0 size=208`、`… bytes=1040 … offset=0 size=1040`，DXVA2 探针要交的
    * 长度同为 208 与 1040。 */
   CHECK(CompressedLockSpanOf(false, 0, 0, 208, &span) == true);
   CHECK_EQ(span.offset, 0);
   CHECK_EQ(span.size, 208);
   CHECK_EQ(span.pitch, 208);
   CHECK_EQ(span.slice_pitch, 208);
   CHECK(CompressedLockSpanOf(false, 0, 0, 1040, &span) == true);
   CHECK_EQ(span.offset, 0);
   CHECK_EQ(span.size, 1040);
   CHECK_EQ(span.pitch, 1040);
   CHECK_EQ(span.slice_pitch, 1040);

   /* 区间锁按区间长度回行距与层距：Offset 16、Size 64 时是 64；Size 为 0 到
    * 后备末尾时 16 起到 208 是 192。 */
   CHECK(CompressedLockSpanOf(true, 16, 64, 208, &span) == true);
   CHECK_EQ(span.offset, 16);
   CHECK_EQ(span.size, 64);
   CHECK_EQ(span.pitch, 64);
   CHECK_EQ(span.slice_pitch, 64);
   CHECK(CompressedLockSpanOf(true, 16, 0, 208, &span) == true);
   CHECK_EQ(span.offset, 16);
   CHECK_EQ(span.size, 192);
   CHECK_EQ(span.pitch, 192);
   CHECK_EQ(span.slice_pitch, 192);

   /* 越界回 false，行距与层距不给值。 */
   CHECK(CompressedLockSpanOf(true, 0, 209, 208, &span) == false);
   CHECK_EQ(span.pitch, 0);
   CHECK_EQ(span.slice_pitch, 0);
}

/* 15. 解码设备的建立与一帧的入参核对：配置逐项比较、建解码设备的五类拒绝、
 *    一帧三个入口的核对次序与解码目标的核对。输入取真实值：三个加密 GUID 取
 *    dxva.h 的 DXVA_NoEncrypt（1b81bed0-a0c7-11d3-b984-00c04f2e73c5）经公共层
 *    GUID_NO_ENCRYPT 给、ConfigBitstreamRaw 取公共层 ConfigBitstreamRawForCodec
 *    的 H.264 = 2 与 HEVC = 1；尺寸取单测要求列的六个值与各格式的上限一档；
 *    格式取解码目标的四个取值（NV12、P010、YUY2、AYUV）与两种 profile 的收法；
 *    缓冲个数取 H.264 一帧的四类（图像参数、量化矩阵、片控制、码流）。 */
static void
test_decode_entries(void)
{
   using namespace d3d10umd_vidcaps;

   /* 能力表为 H.264 报出的配置：三个 GUID 为 NoEncrypt，ConfigBitstreamRaw 2，
    * 其余项清 0（与 D3D9Adapter.cpp 写 GETDECODECONFIGURATIONS 同一份取值）。 */
   uint8_t no_encrypt[3][16];
   memcpy(no_encrypt[0], &GUID_NO_ENCRYPT, 16);
   memcpy(no_encrypt[1], &GUID_NO_ENCRYPT, 16);
   memcpy(no_encrypt[2], &GUID_NO_ENCRYPT, 16);
   const d3d10umd_d9vcaps::DecodeConfig h264_config =
      d3d10umd_d9vcaps::DecodeConfigOf(no_encrypt, CONFIG_BITSTREAM_RAW_H264);
   CHECK_EQ(h264_config.configBitstreamRaw, 2);
   CHECK(DecodeConfigFirstDiff(h264_config, h264_config) == NULL);

   /* 十二个 UINT 逐个改一位：报出的是第一个不同的字段名。 */
   {
      static const char *const word_names[12] = {
         "ConfigBitstreamRaw", "ConfigMBcontrolRasterOrder",
         "ConfigResidDiffHost", "ConfigSpatialResid8", "ConfigResid8Subtraction",
         "ConfigSpatialHost8or9Clipping", "ConfigSpatialResidInterleaved",
         "ConfigIntraResidUnsigned", "ConfigResidDiffAccelerator",
         "ConfigHostInverseScan", "ConfigSpecificIDCT", "Config4GroupedCoefs"
      };
      for (unsigned i = 0; i < 12; ++i) {
         d3d10umd_d9vcaps::DecodeConfig given = h264_config;
         uint32_t *words = &given.configBitstreamRaw;

         words[i] = 1u;
         const char *diff = DecodeConfigFirstDiff(h264_config, given);
         CHECK(diff != NULL);
         CHECK(strcmp(diff, word_names[i]) == 0);
      }

      d3d10umd_d9vcaps::DecodeConfig given = h264_config;
      given.configMinRenderTargetBuffCount = 3;
      CHECK(strcmp(DecodeConfigFirstDiff(h264_config, given),
                   "ConfigMinRenderTargetBuffCount") == 0);
      given = h264_config;
      given.configDecoderSpecific = 1;
      CHECK(strcmp(DecodeConfigFirstDiff(h264_config, given),
                   "ConfigDecoderSpecific") == 0);
      /* 三个加密 GUID 各改一个字节：报的是各自的名字（运行时要 NoEncrypt）。 */
      given = h264_config;
      given.encryption[0][15] ^= 1u;
      CHECK(strcmp(DecodeConfigFirstDiff(h264_config, given),
                   "ConfigBitstreamEncryption") == 0);
      given = h264_config;
      given.encryption[1][0] ^= 1u;
      CHECK(strcmp(DecodeConfigFirstDiff(h264_config, given),
                   "ConfigMBcontrolEncryption") == 0);
      given = h264_config;
      given.encryption[2][7] ^= 1u;
      CHECK(strcmp(DecodeConfigFirstDiff(h264_config, given),
                   "ConfigResidDiffEncryption") == 0);
   }

   /* 建解码设备的核对：判定次序 GUID → 尺寸 → 格式 → 保护级别 → 配置。 */
   {
      const ProfileRow *h264 = &PROFILE_TABLE[CODEC_H264];
      const ProfileRow *hevc10 = &PROFILE_TABLE[CODEC_HEVC_MAIN10];
      const ProfileRow *av1 = &PROFILE_TABLE[CODEC_AV1_MAIN];

      /* 五类拒绝与通过的组合各走一遍；布尔由公共层的同一组判定算出。 */
      struct Case {
         const ProfileRow *row;
         bool guid_known;
         uint32_t width;
         uint32_t height;
         uint32_t format;      /* D3DDDIFORMAT（FOURCC） */
         uint32_t uab_level;
         uint32_t config_raw;
         bool extra_byte_ok;   /* 配置里另有一项不同 */
         unsigned verdict;
      };
      const struct Case cases[] = {
         /* H.264：六个尺寸都为偶数且在 64～16384 里，NV12 收。 */
         { h264, true, 64, 64, FMT_NV12, 0, 2, true, DEC_CREATE_OK },
         { h264, true, 66, 66, FMT_NV12, 0, 2, true, DEC_CREATE_OK },
         { h264, true, 176, 144, FMT_NV12, 0, 2, true, DEC_CREATE_OK },
         { h264, true, 320, 240, FMT_NV12, 0, 2, true, DEC_CREATE_OK },
         { h264, true, 1920, 1080, FMT_NV12, 0, 2, true, DEC_CREATE_OK },
         { h264, true, 4096, 2304, FMT_NV12, 0, 2, true, DEC_CREATE_OK },
         { h264, true, 16384, 16384, FMT_NV12, 0, 2, true, DEC_CREATE_OK },
         /* 超上限一档、低一档与奇数（H.264 只收偶数）。 */
         { h264, true, 16386, 64, FMT_NV12, 0, 2, true, DEC_CREATE_BAD_SIZE },
         { h264, true, 62, 64, FMT_NV12, 0, 2, true, DEC_CREATE_BAD_SIZE },
         { h264, true, 65, 64, FMT_NV12, 0, 2, true, DEC_CREATE_BAD_SIZE },
         /* HEVC Main10 只收 P010：NV12 与 YUY2 都不是它的解码目标。 */
         { hevc10, true, 1920, 1080, FMT_P010, 0, 1, true, DEC_CREATE_OK },
         { hevc10, true, 8192, 4352, FMT_P010, 0, 1, true, DEC_CREATE_OK },
         { hevc10, true, 8194, 1080, FMT_P010, 0, 1, true, DEC_CREATE_BAD_SIZE },
         { hevc10, true, 1920, 1080, FMT_NV12, 0, 1, true, DEC_CREATE_BAD_FORMAT },
         { hevc10, true, 1920, 1080, FMT_YUY2, 0, 1, true, DEC_CREATE_BAD_FORMAT },
         /* H.264 与 AV1 同一做法：10 位码流走同一个 VLD GUID，应用按位深挑输出
          * 纹理的格式，故 P010 也是它的解码目标；AYUV 没有解码路径，按格式拒绝。 */
         { h264, true, 1920, 1080, FMT_P010, 0, 2, true, DEC_CREATE_OK },
         { h264, true, 1920, 1080, FMT_AYUV, 0, 2, true, DEC_CREATE_BAD_FORMAT },
         /* AV1 收 NV12 与 P010，宽到 4096。 */
         { av1, true, 4096, 2304, FMT_NV12, 0, 1, true, DEC_CREATE_OK },
         { av1, true, 4096, 2304, FMT_P010, 0, 1, true, DEC_CREATE_OK },
         { av1, true, 4098, 2304, FMT_NV12, 0, 1, true, DEC_CREATE_BAD_SIZE },
         /* 保护级别非零（UAB）：其余都合也不收。 */
         { h264, true, 1920, 1080, FMT_NV12, 1, 2, true, DEC_CREATE_PROTECTED },
         /* 配置不符：ConfigBitstreamRaw 不是 2，或另一项不同。 */
         { h264, true, 1920, 1080, FMT_NV12, 0, 1, true, DEC_CREATE_BAD_CONFIG },
         { h264, true, 1920, 1080, FMT_NV12, 0, 2, false, DEC_CREATE_BAD_CONFIG },
         /* GUID 不受理：GUID 先判，尺寸与格式再坏也报 GUID。 */
         { h264, false, 1, 1, 0, 0, 9, false, DEC_CREATE_UNKNOWN_GUID },
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
         const struct Case &c = cases[i];
         DecodeCreateCheck check;
         check.guid_known = c.guid_known;
         check.size_ok = c.guid_known &&
            DecoderSizeSupportedFor(c.row->codec, c.width, c.height);
         check.format_ok = c.guid_known &&
            d3d10umd_d9vcaps::DecodeTargetDxgiOf(c.format) != 0 &&
            ProfileAcceptsOutput(*c.row, d3d10umd_d9vcaps::DecodeTargetDxgiOf(c.format));
         check.unprotected = c.uab_level == 0;
         check.config_ok = c.config_raw == ConfigBitstreamRawForCodec(c.row->codec) &&
                           c.extra_byte_ok;

         const unsigned verdict = DecodeCreateVerdictOf(check);
         if (verdict != c.verdict) {
            fprintf(stderr, "case %u: expected %s, got %s\n", i,
                    DecodeCreateVerdictName(c.verdict),
                    DecodeCreateVerdictName(verdict));
            ++g_failures;
         }
      }
   }

   /* 一帧的三个入口：核对次序与原因名。 */
   {
      CHECK_EQ(DecodeBeginFrameVerdictOf(true, false, false), DEC_FRAME_OK);
      CHECK_EQ(DecodeBeginFrameVerdictOf(true, true, false),
               DEC_FRAME_PROTECTED_KEY);
      CHECK_EQ(DecodeBeginFrameVerdictOf(true, false, true),
               DEC_FRAME_PREVIOUS_OPEN);
      CHECK_EQ(DecodeBeginFrameVerdictOf(false, true, true), DEC_FRAME_NO_DEVICE);

      /* H.264 一帧四类缓冲。 */
      CHECK_EQ(DecodeExecuteVerdictOf(true, true, true, 4), DEC_FRAME_OK);
      CHECK_EQ(DecodeExecuteVerdictOf(true, false, true, 4), DEC_FRAME_NOT_OPEN);
      CHECK_EQ(DecodeExecuteVerdictOf(true, true, false, 4), DEC_FRAME_NO_BUFFERS);
      CHECK_EQ(DecodeExecuteVerdictOf(true, true, true, 0), DEC_FRAME_NO_BUFFERS);
      CHECK_EQ(DecodeExecuteVerdictOf(false, true, true, 4), DEC_FRAME_NO_DEVICE);

      CHECK_EQ(DecodeEndFrameVerdictOf(true, true), DEC_FRAME_OK);
      CHECK_EQ(DecodeEndFrameVerdictOf(true, false), DEC_FRAME_NOT_OPEN);
      CHECK_EQ(DecodeEndFrameVerdictOf(false, false), DEC_FRAME_NO_DEVICE);

      CHECK(strcmp(DecodeFrameVerdictName(DEC_FRAME_PROTECTED_KEY),
                   "protected-key") == 0);
      CHECK(strcmp(DecodeFrameVerdictName(DEC_FRAME_PREVIOUS_OPEN),
                   "previous-frame-open") == 0);
      CHECK(strcmp(DecodeFrameVerdictName(DEC_FRAME_OK), "ok") == 0);
   }

   /* 解码目标：解码设备、资源、解码位、子资源号（层号）与一帧之外。层数取单测
    * 要求列的边界值 1、2、17。 */
   {
      CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 17, 0, false),
               DEC_TARGET_OK);
      CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 17, 16, false),
               DEC_TARGET_OK);
      CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 17, 17, false),
               DEC_TARGET_BAD_SUB);
      CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 1, 0, false),
               DEC_TARGET_OK);
      CHECK_EQ(DecodeTargetVerdictOf(true, false, false, 0, 0, false),
               DEC_TARGET_NO_HANDLE);
      CHECK_EQ(DecodeTargetVerdictOf(true, true, false, 0, 0, false),
               DEC_TARGET_NOT_DECODE);
      CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 2, 0, true),
               DEC_TARGET_IN_FRAME);
      /* hDecode 不是本设备的解码设备：资源与子资源号都合法时也拒绝，且排在
       * 第一项（否则会把目标写进空的解码设备）。 */
      CHECK_EQ(DecodeTargetVerdictOf(false, true, true, 17, 0, false),
               DEC_TARGET_NO_DEVICE);
      CHECK_EQ(DecodeTargetVerdictOf(false, false, false, 0, 0, false),
               DEC_TARGET_NO_DEVICE);
      CHECK(strcmp(DecodeTargetVerdictName(DEC_TARGET_BAD_SUB), "subresource") == 0);
      CHECK(strcmp(DecodeTargetVerdictName(DEC_TARGET_NO_DEVICE), "no-device") == 0);
   }
}

/* 把 D3D9 的缓冲描述换算成缓冲项（与 DecodeExecute 同一做法：类型换 DXVA
 * 编号，大小取 DataSize），回条数。D3D9 一侧的缓冲集合核对因此走的是描述 → 编号
 * → 同一份规则的整条路。 */
static uint32_t
items_from_descs(const DecodeExecuteDesc *descs, uint32_t count,
                 d3d10umd_viddec::BufferItem *items)
{
   for (uint32_t i = 0; i < count; ++i) {
      items[i].type = DecodeBufferTypeOf(descs[i].format);
      items[i].size = descs[i].size;
   }
   return count;
}

/* 一帧缓冲集合的结论：状态、日志的字段名与取值、HEVC 的图像参数是否按范围扩展
 * 的大小交来、成立时片控制的项数。 */
struct FrameSet {
   unsigned    status;
   const char *field;
   uint32_t    value;
   bool        rangeExt;
   uint32_t    sliceCount;
};

/* 一帧的缓冲集合按公共层各格式结束帧调用的同一个判定核对（vcore_decode_<格式>.cpp：
 * H.264 的 CheckFrameBuffersFor 与 H264BufferSetRule，HEVC 的
 * PrepareHevcFrame 里的 CheckHevcFrameBuffers，VP9 的 PrepareFrame 里的
 * CheckVp9FrameBuffers，AV1 的 CheckAv1FrameBuffers）；字段名取
 * BufferSetFieldText，与拒绝行同一个短词。 */
static FrameSet
frame_set_of(unsigned family, const d3d10umd_viddec::FrameBuffers &fb,
             uint32_t slice_cap)
{
   using namespace d3d10umd_viddec;
   FrameSet v;
   memset(&v, 0, sizeof v);
   if (family == DEC_FAMILY_HEVC) {
      const d3d10umd_vidhevc::HevcFrameBufferCheck c =
         d3d10umd_vidhevc::CheckHevcFrameBuffers(fb, slice_cap);
      v.status = c.check.status;
      v.value = c.value;
      v.rangeExt = c.rangeExt;
      v.sliceCount = c.check.sliceCount;
   } else {
      const FrameBufferCheck c =
         family == DEC_FAMILY_VP9 ? d3d10umd_vidvp9::CheckVp9FrameBuffers(fb)
         : family == DEC_FAMILY_AV1
            ? d3d10umd_vidav1::CheckAv1FrameBuffers(fb)
            : CheckFrameBuffersFor(fb, H264BufferSetRule(slice_cap));
      v.status = c.check.status;
      v.value = c.value;
      v.sliceCount = c.check.sliceCount;
   }
   v.field = BufferSetFieldText((BufferSetStatus)v.status);
   return v;
}

/* 一帧走一遍生产路径的判定：每次 Execute 的描述交 DecodeExecuteAcceptOf（码流
 * 份数从本帧的记账起算），都收时记账（FrameBuffersRecord，与 DecodeExecute 相同），
 * 交齐之后按公共层结束帧的同一个判定核对一帧的集合（frame_set_of）。
 * calls 次 Execute 依次交 items 的前 split[0] 条、接着 split[1] 条……；有一次不收
 * 时停下，accept 带出那一次的判定。 */
struct ExecFrame {
   DecodeAcceptCheck accept;
   uint32_t          call;   /* 不收的那一次的序号 */
   FrameSet          set;
   d3d10umd_viddec::FrameBuffers buffers;
};

static ExecFrame
exec_frame_split(unsigned family, const d3d10umd_viddec::BufferItem *items,
                 const uint32_t *split, uint32_t calls, uint32_t slice_cap,
                 uint64_t stream_bytes)
{
   ExecFrame r;
   memset(&r, 0, sizeof r);
   d3d10umd_viddec::FrameBuffersInit(r.buffers);
   uint32_t at = 0;
   for (uint32_t k = 0; k < calls; ++k) {
      r.call = k;
      r.accept = DecodeExecuteAcceptOf(family, items + at, split[k], r.buffers,
                                       slice_cap, stream_bytes);
      if (r.accept.verdict != DEC_ACCEPT_OK)
         return r;
      for (uint32_t i = 0; i < split[k]; ++i)
         d3d10umd_viddec::FrameBuffersRecord(r.buffers, items[at + i].type,
                                             items[at + i].size);
      at += split[k];
   }
   r.set = frame_set_of(family, r.buffers, slice_cap);
   return r;
}

/* 一次 Execute 交齐一帧。 */
static ExecFrame
exec_frame(unsigned family, const d3d10umd_viddec::BufferItem *items,
           uint32_t count, uint32_t slice_cap, uint64_t stream_bytes = 1u << 20)
{
   return exec_frame_split(family, items, &count, 1u, slice_cap, stream_bytes);
}

/* 16. 解码执行的描述换算与缓冲集合的每类拒绝。 */
static void
test_decode_execute(void)
{
   using namespace d3d10umd_viddec;

   /* 类型换算：150～158 换 1～9，与 D3D11 一侧的 DXVA 编号逐个对齐；149、159
    * 与别的格式换不出（回 0）。 */
   CHECK_EQ(DecodeBufferTypeOf(149), 0);
   CHECK_EQ(DecodeBufferTypeOf(150), BUFFER_PICTURE_PARAMETERS);
   CHECK_EQ(DecodeBufferTypeOf(151), BUFFER_MACROBLOCK_CONTROL);
   CHECK_EQ(DecodeBufferTypeOf(152), BUFFER_RESIDUAL_DIFFERENCE);
   CHECK_EQ(DecodeBufferTypeOf(153), BUFFER_DEBLOCKING_CONTROL);
   CHECK_EQ(DecodeBufferTypeOf(154), BUFFER_INVERSE_QUANTIZATION_MATRIX);
   CHECK_EQ(DecodeBufferTypeOf(155), BUFFER_SLICE_CONTROL);
   CHECK_EQ(DecodeBufferTypeOf(156), BUFFER_BITSTREAM);
   CHECK_EQ(DecodeBufferTypeOf(157), BUFFER_MOTION_VECTOR);
   CHECK_EQ(DecodeBufferTypeOf(158), BUFFER_FILM_GRAIN);
   CHECK_EQ(DecodeBufferTypeOf(159), 0);
   CHECK_EQ(DecodeBufferTypeOf(0), 0);
   CHECK_EQ(DecodeBufferTypeOf(0xFFFFFFFFu), 0);
   CHECK(strcmp(DecodeDescVerdictName(DEC_DESC_BAD_TYPE), "buffer-type") == 0);

   /* 偏移与长度落在后备存储里：整块、末尾、越界一字节、偏移越过后备，以及
    * 偏移加长度按 64 位相加（不溢出、照判越界）。 */
   CHECK_EQ(DecodeDescVerdictOf(150, 0, 1040, 1040), DEC_DESC_OK);
   CHECK_EQ(DecodeDescVerdictOf(150, 0, 1041, 1040), DEC_DESC_BAD_RANGE);
   CHECK_EQ(DecodeDescVerdictOf(150, 1040, 0, 1040), DEC_DESC_OK);
   CHECK_EQ(DecodeDescVerdictOf(150, 1041, 0, 1040), DEC_DESC_BAD_RANGE);
   CHECK_EQ(DecodeDescVerdictOf(150, 0xFFFFFFF0u, 0x20u, 4096),
            DEC_DESC_BAD_RANGE);
   CHECK_EQ(DecodeDescVerdictOf(149, 0, 0, 4096), DEC_DESC_BAD_TYPE);
   CHECK_EQ(DecodeDescVerdictOf(159, 0, 0, 4096), DEC_DESC_BAD_TYPE);

   /* 逐条受理：与 D3D11 一侧提交缓冲同一组判定。四类各不超过落点容量（图像参数
    * 与量化矩阵是结构的大小，执行阶段不判恰好大小，小一字节也收，结束帧再判）；
    * 不是四类之一的类型、大小为 0、本帧已有一份码流时不收。 */
   {
      const uint32_t slice_max = d3d10umd_vidcaps::SliceControlCap(320, 240);
      const uint32_t pic = (uint32_t)sizeof(DXVA_PicParams_H264);
      const uint32_t qm = (uint32_t)sizeof(DXVA_Qmatrix_H264);
      const uint32_t unit = (uint32_t)sizeof(DXVA_Slice_H264_Short);
#define CAP_H264(type)    DecodeSubmitCapacityOf(DEC_FAMILY_H264, (type), slice_max, 4096u)

      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_PICTURE_PARAMETERS, pic,
                                     CAP_H264(BUFFER_PICTURE_PARAMETERS), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_PICTURE_PARAMETERS, pic - 1u,
                                     CAP_H264(BUFFER_PICTURE_PARAMETERS), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_PICTURE_PARAMETERS, pic + 1u,
                                     CAP_H264(BUFFER_PICTURE_PARAMETERS), 0u),
               DEC_ACCEPT_PIC_SIZE);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_INVERSE_QUANTIZATION_MATRIX, qm,
                                     CAP_H264(BUFFER_INVERSE_QUANTIZATION_MATRIX),
                                     0u), DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_INVERSE_QUANTIZATION_MATRIX, qm + 1u,
                                     CAP_H264(BUFFER_INVERSE_QUANTIZATION_MATRIX),
                                     0u), DEC_ACCEPT_QUANT_SIZE);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_SLICE_CONTROL, slice_max * unit,
                                     CAP_H264(BUFFER_SLICE_CONTROL), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_SLICE_CONTROL, slice_max * unit + 1u,
                                     CAP_H264(BUFFER_SLICE_CONTROL), 0u),
               DEC_ACCEPT_SLICE_SIZE);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_BITSTREAM, 4096u,
                                     CAP_H264(BUFFER_BITSTREAM), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_BITSTREAM, 4097u,
                                     CAP_H264(BUFFER_BITSTREAM), 0u),
               DEC_ACCEPT_STREAM_SIZE);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_BITSTREAM, 16u,
                                     CAP_H264(BUFFER_BITSTREAM), 1u),
               DEC_ACCEPT_DUP_STREAM);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_BITSTREAM, 0u,
                                     CAP_H264(BUFFER_BITSTREAM), 0u),
               DEC_ACCEPT_SIZE_ZERO);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_MACROBLOCK_CONTROL, 128u,
                                     CAP_H264(BUFFER_MACROBLOCK_CONTROL), 0u),
               DEC_ACCEPT_TYPE);
      CHECK_EQ(DecodeAcceptVerdictOf(BUFFER_FILM_GRAIN, 128u,
                                     CAP_H264(BUFFER_FILM_GRAIN), 0u),
               DEC_ACCEPT_TYPE);
#undef CAP_H264
      CHECK(strcmp(DecodeAcceptVerdictName(DEC_ACCEPT_STREAM_SIZE),
                   "bitstream.size") == 0);
      CHECK(strcmp(DecodeAcceptVerdictName(DEC_ACCEPT_DUP_STREAM),
                   "bitstream.count") == 0);
   }

   /* 一帧分两次 Execute 交齐：第一次交图像参数与量化矩阵，第二次交片控制与码流。
    * 两次都收，结束帧按记账判一帧的集合成立；同样四份一次交齐的结果相同。 */
   {
      const uint32_t slice_max = d3d10umd_vidcaps::SliceControlCap(320, 240);
      const DecodeExecuteDesc d[4] = {
         { FMT_PICTUREPARAMSDATA, 0, (uint32_t)sizeof(DXVA_PicParams_H264) },
         { FMT_INVERSEQUANTIZATIONDATA, 0, (uint32_t)sizeof(DXVA_Qmatrix_H264) },
         { FMT_SLICECONTROLDATA, 0, 2u * (uint32_t)sizeof(DXVA_Slice_H264_Short) },
         { FMT_BITSTREAMDATA, 0, 1024u },
      };
      BufferItem items[4];
      items_from_descs(d, 4, items);
      const uint32_t split[2] = { 2u, 2u };
      const ExecFrame two = exec_frame_split(DEC_FAMILY_H264, items, split, 2u,
                                             slice_max, 4096u);
      CHECK_EQ(two.accept.verdict, DEC_ACCEPT_OK);
      CHECK_EQ(two.set.status, BUFFERSET_OK);
      const ExecFrame one = exec_frame(DEC_FAMILY_H264, items, 4, slice_max, 4096u);
      CHECK_EQ(one.accept.verdict, DEC_ACCEPT_OK);
      CHECK_EQ(one.set.status, BUFFERSET_OK);
      CHECK(memcmp(&one.buffers, &two.buffers, sizeof one.buffers) == 0);
      /* 只交了第一次就结束帧：缺片控制与码流，结束帧拒绝。 */
      const ExecFrame half = exec_frame(DEC_FAMILY_H264, items, 2, slice_max, 4096u);
      CHECK_EQ(half.accept.verdict, DEC_ACCEPT_OK);
      CHECK(half.set.status != BUFFERSET_OK);
   }

   /* 重复码流：第一次 Execute 交齐一帧，第二次再交一份码流，第二次不收（第一次
    * 收下的照旧留在本帧）；同一次交两份码流时第二份不收，下标指向第二份。 */
   {
      const uint32_t slice_max = d3d10umd_vidcaps::SliceControlCap(320, 240);
      const DecodeExecuteDesc d[5] = {
         { FMT_PICTUREPARAMSDATA, 0, (uint32_t)sizeof(DXVA_PicParams_H264) },
         { FMT_SLICECONTROLDATA, 0, (uint32_t)sizeof(DXVA_Slice_H264_Short) },
         { FMT_BITSTREAMDATA, 0, 1024u },
         { FMT_BITSTREAMDATA, 0, 512u },
         { FMT_BITSTREAMDATA, 0, 256u },
      };
      BufferItem items[5];
      items_from_descs(d, 5, items);
      const uint32_t split[2] = { 3u, 1u };
      const ExecFrame cross = exec_frame_split(DEC_FAMILY_H264, items, split, 2u,
                                               slice_max, 4096u);
      CHECK_EQ(cross.call, 1u);
      CHECK_EQ(cross.accept.verdict, DEC_ACCEPT_DUP_STREAM);
      CHECK_EQ(cross.accept.index, 0u);
      CHECK_EQ(cross.buffers.count[FRAME_BUF_BITSTREAM], 1u);
      CHECK_EQ(cross.buffers.size[FRAME_BUF_BITSTREAM], 1024u);
      const ExecFrame same = exec_frame(DEC_FAMILY_H264, items, 4, slice_max, 4096u);
      CHECK_EQ(same.accept.verdict, DEC_ACCEPT_DUP_STREAM);
      CHECK_EQ(same.accept.index, 3u);
      CHECK_EQ(same.buffers.count[FRAME_BUF_BITSTREAM], 0u);
   }

   /* 缓冲集合的每类拒绝：描述先换算，再按 H.264 的规则判（与 D3D11 一侧同一份
    * 规则）。每一类各一例，核对状态与带出的取值。 */
   {
      const uint32_t pic = (uint32_t)sizeof(DXVA_PicParams_H264);
      const uint32_t qm = (uint32_t)sizeof(DXVA_Qmatrix_H264);
      const uint32_t unit = (uint32_t)sizeof(DXVA_Slice_H264_Short);
      const uint32_t slice_max = d3d10umd_vidcaps::SliceControlCap(320, 240);
      BufferItem items[6];
      BufferSetCheck c;

      /* 合格的一份：片控制两项。 */
      {
         const DecodeExecuteDesc d[4] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_INVERSEQUANTIZATIONDATA, 0, qm },
            { FMT_SLICECONTROLDATA, 0, 2u * unit },
            { FMT_BITSTREAMDATA, 0, 1024u },
         };
         c = CheckBufferSet(items, items_from_descs(d, 4, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_OK);
         CHECK_EQ(c.sliceCount, 2);
      }
      /* 图像参数不是恰好一份。 */
      {
         const DecodeExecuteDesc d[3] = {
            { FMT_SLICECONTROLDATA, 0, unit },
            { FMT_BITSTREAMDATA, 0, 1024u },
            { FMT_INVERSEQUANTIZATIONDATA, 0, qm },
         };
         c = CheckBufferSet(items, items_from_descs(d, 3, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_PIC_PARAMS_MISSING);
         const DecodeExecuteDesc two[5] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_SLICECONTROLDATA, 0, unit },
            { FMT_BITSTREAMDATA, 0, 1024u },
            { FMT_PICTUREPARAMSDATA, 0, pic },
         };
         c = CheckBufferSet(items, items_from_descs(two, 5, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_PIC_PARAMS_MISSING);
      }
      /* 图像参数的大小差一字节。 */
      {
         const DecodeExecuteDesc d[3] = {
            { FMT_PICTUREPARAMSDATA, 0, pic - 1u },
            { FMT_SLICECONTROLDATA, 0, unit },
            { FMT_BITSTREAMDATA, 0, 1024u },
         };
         c = CheckBufferSet(items, items_from_descs(d, 3, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_PIC_PARAMS_SIZE);
         CHECK_EQ(c.offendingSize, pic - 1u);
      }
      /* 量化矩阵多于一份、大小不对。 */
      {
         const DecodeExecuteDesc many[5] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_INVERSEQUANTIZATIONDATA, 0, qm },
            { FMT_INVERSEQUANTIZATIONDATA, 0, qm },
            { FMT_SLICECONTROLDATA, 0, unit },
            { FMT_BITSTREAMDATA, 0, 1024u },
         };
         c = CheckBufferSet(items, items_from_descs(many, 5, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_QUANT_MATRIX_MANY);

         const DecodeExecuteDesc bad[4] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_INVERSEQUANTIZATIONDATA, 0, qm - 1u },
            { FMT_SLICECONTROLDATA, 0, unit },
            { FMT_BITSTREAMDATA, 0, 1024u },
         };
         c = CheckBufferSet(items, items_from_descs(bad, 4, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_QUANT_MATRIX_SIZE);
      }
      /* 片控制：缺、大小不是一项的整数倍、项数为 0、超过片数上限。 */
      {
         const DecodeExecuteDesc missing[2] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_BITSTREAMDATA, 0, 1024u },
         };
         c = CheckBufferSet(items, items_from_descs(missing, 2, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_SLICE_CONTROL_MISSING);

         const DecodeExecuteDesc bad[3] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_SLICECONTROLDATA, 0, unit + 3u },
            { FMT_BITSTREAMDATA, 0, 1024u },
         };
         c = CheckBufferSet(items, items_from_descs(bad, 3, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_SLICE_CONTROL_SIZE);

         const DecodeExecuteDesc zero[3] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_SLICECONTROLDATA, 0, 0u },
            { FMT_BITSTREAMDATA, 0, 1024u },
         };
         c = CheckBufferSet(items, items_from_descs(zero, 3, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_SLICE_CONTROL_SIZE);

         const DecodeExecuteDesc over[3] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_SLICECONTROLDATA, 0, (slice_max + 1u) * unit },
            { FMT_BITSTREAMDATA, 0, 1024u },
         };
         c = CheckBufferSet(items, items_from_descs(over, 3, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_SLICE_CONTROL_COUNT);
         CHECK_EQ(c.offendingSize, (slice_max + 1u) * unit);
      }
      /* 码流：缺、为空。 */
      {
         const DecodeExecuteDesc missing[2] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_SLICECONTROLDATA, 0, unit },
         };
         c = CheckBufferSet(items, items_from_descs(missing, 2, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_BITSTREAM_MISSING);

         const DecodeExecuteDesc empty[3] = {
            { FMT_PICTUREPARAMSDATA, 0, pic },
            { FMT_SLICECONTROLDATA, 0, unit },
            { FMT_BITSTREAMDATA, 0, 0u },
         };
         c = CheckBufferSet(items, items_from_descs(empty, 3, items), H264BufferSetRule(slice_max));
         CHECK_EQ(c.status, BUFFERSET_BITSTREAM_EMPTY);
      }
      /* 不收的类型：宏块控制、残差细节、去块控制、运动矢量、胶片颗粒各一例，
       * 带出的类型值是换算之后的 DXVA 编号。 */
      {
         const uint32_t fmt[5] = { FMT_MACROBLOCKDATA,
                                   FMT_RESIDUALDIFFERENCEDATA,
                                   FMT_DEBLOCKINGDATA,
                                   FMT_MOTIONVECTORBUFFER,
                                   FMT_FILMGRAINBUFFER };
         const uint32_t want[5] = { BUFFER_MACROBLOCK_CONTROL,
                                    BUFFER_RESIDUAL_DIFFERENCE,
                                    BUFFER_DEBLOCKING_CONTROL,
                                    BUFFER_MOTION_VECTOR,
                                    BUFFER_FILM_GRAIN };
         for (unsigned i = 0; i < 5; ++i) {
            const DecodeExecuteDesc d[2] = {
               { FMT_PICTUREPARAMSDATA, 0, pic },
               { fmt[i], 0, 64u },
            };
            c = CheckBufferSet(items, items_from_descs(d, 2, items), H264BufferSetRule(slice_max));
            CHECK_EQ(c.status, BUFFERSET_TYPE_UNSUPPORTED);
            CHECK_EQ(c.offendingType, want[i]);
         }
      }
   }

   /* 组库输入的三类拒绝：空的 CurrPic、布局的两项、以及合格的一帧（表面号表
    * 与布局项）。 */
   {
      SurfaceTable table;
      SurfaceTableInit(table);

      DXVA_PicParams_H264 pic;
      memset(&pic, 0, sizeof pic);
      pic.CurrPic.bPicEntry = 0xFF;   /* DXVA 约定的空项 */
      DXVA_Slice_H264_Short slices[4];
      memset(slices, 0, sizeof slices);
      uint8_t stream[64];
      memset(stream, 0, sizeof stream);

      H264FrameBuild build = BuildH264FrameInput(pic, slices, 0, stream, 0,
                                                 sizeof stream, 0x20011000u,
                                                 0x2002D200u, table, 320u,
                                                 240u);
      CHECK_EQ(build.verdict, H264_BUILD_EMPTY_CURR);
      CHECK(strcmp(H264BuildVerdictName(H264_BUILD_EMPTY_CURR),
                   "curr-pic-empty") == 0);

      /* 合格的当前帧号 0。行距不是 16 的倍数、对齐高度不是 16 的倍数各一例。 */
      pic.CurrPic.bPicEntry = 0;
      build = BuildH264FrameInput(pic, slices, 0, stream, 0, sizeof stream,
                                  0x20011000u, 0x2002D200u, table, 321u, 240u);
      CHECK_EQ(build.verdict, H264_BUILD_LAYOUT);
      CHECK_EQ(build.layoutField, d3d10umd_viddec::LIBBUILD_STRIDE);
      build = BuildH264FrameInput(pic, slices, 0, stream, 0, sizeof stream,
                                  0x20011000u, 0x2002D200u, table, 320u, 241u);
      CHECK_EQ(build.verdict, H264_BUILD_LAYOUT);
      CHECK_EQ(build.layoutField, d3d10umd_viddec::LIBBUILD_HEIGHT);

      build = BuildH264FrameInput(pic, slices, 0, stream, 0, sizeof stream,
                                  0x20011000u, 0x2002D200u, table, 320u, 240u);
      CHECK_EQ(build.verdict, H264_BUILD_OK);
      CHECK_EQ(build.entries[0].lumaGpu, 0x20011000u);
      CHECK_EQ(build.entries[0].colmvGpu, 0x2002D200u);
      CHECK_EQ(build.layout.output_stride, 320u);
      CHECK_EQ(build.layout.output_height, 240u);
      CHECK_EQ(build.layout.resv_start, 0u);
      CHECK_EQ(build.layout.resv_size, 0u);
   }
}

/* 17. 真实向量的首段前两帧：D3D9 一侧与 D3D11 一侧逐字节相同。 */
static void
test_vector_frame_input(void)
{
   using namespace d3d10umd_viddec;

   const uint32_t width = 320u;
   const uint32_t height = 240u;
   const uint32_t stride = k_dump_h264_baseline_stride;
   const uint32_t aligned = k_dump_h264_baseline_output_height;
   const uint32_t slice_max = d3d10umd_vidcaps::SliceControlCap(width, height);

   /* 两侧各一份表面号表，按提交成功写回（两帧都成功，直接写回）。 */
   SurfaceTable d3d9_table;
   SurfaceTable d3d11_table;
   SurfaceTableInit(d3d9_table);
   SurfaceTableInit(d3d11_table);

   /* 压缩缓冲的后备存储：四类数据按描述给的偏移排进一块，偏移之间留出间隔
    * （程序的偏移不一定是 0）。 */
   enum {
      OFF_PIC = 0,
      OFF_QM = 2048,
      OFF_SLICE = 4096,
      OFF_STREAM = 6144,
      BACKING_BYTES = 20480
   };
   uint8_t backing[BACKING_BYTES];

   for (unsigned f = 0; f < 2; ++f) {
      const uint32_t slice_count = (uint32_t)k_dump_h264_baseline_slice_count[f];
      const uint32_t slices_bytes =
         slice_count * (uint32_t)sizeof(DXVA_Slice_H264_Short);
      const uint32_t stream_bytes = k_dump_h264_baseline_stream_bytes[f];
      const uint32_t stream_capacity = (stream_bytes + 15u) & ~15u;

      memset(backing, 0, sizeof backing);
      memcpy(backing + OFF_PIC, k_dump_h264_baseline_pic[f],
             sizeof(DXVA_PicParams_H264));
      memcpy(backing + OFF_QM, k_dump_h264_baseline_qm[f],
             sizeof(DXVA_Qmatrix_H264));
      memcpy(backing + OFF_SLICE, k_dump_h264_baseline_slices[f],
             slices_bytes);
      /* 码流的字节不在数据头里（只记长度）。按确定的花样填一块，并在每片的
       * BSNALunitDataLocation 处写三字节起始码，让片数据的改排真的走一遍；两侧
       * 读的是同一份字节，改排的结果因此可比。 */
      for (uint32_t i = 0; i < stream_bytes; ++i)
         backing[OFF_STREAM + i] = (uint8_t)(i * 7u + f);
      for (uint32_t s = 0; s < slice_count; ++s) {
         DXVA_Slice_H264_Short slice;
         memcpy(&slice, backing + OFF_SLICE + s * sizeof slice, sizeof slice);
         if (slice.BSNALunitDataLocation + 3u <= stream_bytes) {
            backing[OFF_STREAM + slice.BSNALunitDataLocation + 0u] = 0x00;
            backing[OFF_STREAM + slice.BSNALunitDataLocation + 1u] = 0x00;
            backing[OFF_STREAM + slice.BSNALunitDataLocation + 2u] = 0x01;
         }
      }

      /* D3D9 一侧：四条描述（图像参数、量化矩阵、片控制、码流）逐条核对偏移与
       * 长度、落点容量，再换算成缓冲项。 */
      const DecodeExecuteDesc descs[4] = {
         { FMT_PICTUREPARAMSDATA, OFF_PIC,
           (uint32_t)sizeof(DXVA_PicParams_H264) },
         { FMT_INVERSEQUANTIZATIONDATA, OFF_QM,
           (uint32_t)sizeof(DXVA_Qmatrix_H264) },
         { FMT_SLICECONTROLDATA, OFF_SLICE, slices_bytes },
         { FMT_BITSTREAMDATA, OFF_STREAM, stream_bytes },
      };
      BufferItem items[4];
      for (unsigned i = 0; i < 4; ++i) {
         CHECK_EQ(DecodeDescVerdictOf(descs[i].format, descs[i].offset,
                                      descs[i].size, sizeof backing),
                  DEC_DESC_OK);
      }
      const uint32_t count = items_from_descs(descs, 4, items);
      const ExecFrame ef =
         exec_frame(DEC_FAMILY_H264, items, count, slice_max, stream_capacity);
      CHECK_EQ(ef.accept.verdict, DEC_ACCEPT_OK);
      CHECK_EQ(ef.set.status, BUFFERSET_OK);
      const BufferSetCheck set = CheckBufferSet(items, count, H264BufferSetRule(slice_max));
      CHECK_EQ(set.status, BUFFERSET_OK);
      CHECK_EQ(set.sliceCount, slice_count);

      /* D3D9 一侧的拷贝与组库输入（与 DecodeExecute、DecodeEndFrame 同一入口）：
       * 图像参数、量化矩阵与片表经 DecodeStoreBuffer 拷进本帧副本，码流单独拷进
       * 码流块。 */
      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      uint8_t stream9[BACKING_BYTES];
      memset(&pic, 0, sizeof pic);
      memset(&qm, 0, sizeof qm);
      memset(slices, 0, sizeof slices);
      DecodeFrameCopies copies;
      memset(&copies, 0, sizeof copies);
      copies.pic = &pic;
      copies.qm = &qm;
      copies.slices = (uint8_t *)slices;
      copies.sliceBytes = (uint64_t)sizeof slices;
      for (unsigned i = 0; i < 3; ++i) {
         CHECK_EQ(DecodeStoreBuffer(copies, DEC_FAMILY_H264, items[i].type,
                                    backing + descs[i].offset, descs[i].size),
                  DEC_STORE_OK);
      }
      memset(stream9, 0, sizeof stream9);
      memcpy(stream9, backing + descs[3].offset, stream_bytes);
      CHECK_EQ(memcmp(&pic, backing + OFF_PIC, sizeof pic), 0);
      CHECK_EQ(memcmp(&qm, backing + OFF_QM, sizeof qm), 0);
      CHECK_EQ(memcmp(slices, backing + OFF_SLICE, slices_bytes), 0);

      /* 表面号等于子资源号：这一帧解进第 f 层，号取自向量的 CurrPic。 */
      const uint32_t index = PicEntryIndex(pic.CurrPic.bPicEntry);
      CHECK_EQ(index, f);

      const H264FrameBuild build = BuildH264FrameInput(
         pic, slices, set.sliceCount, stream9, stream_bytes, stream_capacity,
         k_dump_h264_baseline_luma_gpu[index],
         k_dump_h264_baseline_colmv_gpu[index], d3d9_table, stride, aligned);
      CHECK_EQ(build.verdict, H264_BUILD_OK);

      /* D3D11 一侧的参考：同一份 DXVA 数据，用 D3D11 的缓冲项、同一个缓冲集合
       * 规则、表面号表与码流改排（D3D11 的结束帧在同一组输入上调的就是这三步）。 */
      const BufferItem items11[4] = {
         { BUFFER_PICTURE_PARAMETERS, (uint32_t)sizeof(DXVA_PicParams_H264) },
         { BUFFER_INVERSE_QUANTIZATION_MATRIX, (uint32_t)sizeof(DXVA_Qmatrix_H264) },
         { BUFFER_SLICE_CONTROL, slices_bytes },
         { BUFFER_BITSTREAM, stream_bytes },
      };
      const BufferSetCheck set11 = CheckBufferSet(items11, 4, H264BufferSetRule(slice_max));
      CHECK_EQ(set11.status, BUFFERSET_OK);
      CHECK_EQ(set11.sliceCount, set.sliceCount);

      SurfaceTable ref_table = d3d11_table;
      (void)SurfaceUpdateCurrent(ref_table, pic,
                                 k_dump_h264_baseline_luma_gpu[index],
                                 k_dump_h264_baseline_colmv_gpu[index]);
      const LibSurfaceBuild ref_surfaces = BuildLibrarySurfaces(ref_table, pic);
      CHECK(ref_surfaces.ok);

      LibBuildLayout ref_layout;
      CHECK_EQ(BuildLibraryLayout(stride, aligned, ref_layout), LIBBUILD_OK);

      uint8_t stream11[BACKING_BYTES];
      DXVA_Slice_H264_Short slices11[4];
      memcpy(stream11, stream9, sizeof stream11);
      memcpy(slices11, slices, sizeof slices11);
      const SlicePack ref_pack = PackSliceData(stream11, stream_bytes,
                                               stream_capacity, slices11,
                                               set11.sliceCount);

      /* 逐字节比较：128 项表面表、布局项、改排后的码流与它的长度。 */
      CHECK(memcmp(build.entries, ref_surfaces.surfaces,
                   sizeof ref_surfaces.surfaces) == 0);
      CHECK_EQ(build.layout.output_stride, ref_layout.output_stride);
      CHECK_EQ(build.layout.output_height, ref_layout.output_height);
      CHECK_EQ(build.layout.resv_start, ref_layout.resv_start);
      CHECK_EQ(build.layout.resv_size, ref_layout.resv_size);
      CHECK_EQ(build.packedBytes, ref_pack.bytes);
      CHECK_EQ(ref_pack.status, SLICE_PACK_OK);
      CHECK(memcmp(stream9, stream11, stream_capacity) == 0);
      CHECK_EQ(build.missingRefCount, ref_surfaces.missingRefCount);

      /* 片表与图像参数的副本也逐字节相同（两侧读的是同一份后备存储）。 */
      CHECK(memcmp(slices, slices11, sizeof slices) == 0);
      CHECK(memcmp(&pic, k_dump_h264_baseline_pic[f], sizeof pic) == 0);

      /* 提交成功：两侧的表都写回并记本帧已提交。 */
      d3d9_table = build.surfaces;
      SurfaceMarkCommitted(d3d9_table, index);
      d3d11_table = ref_table;
      SurfaceMarkCommitted(d3d11_table, index);
      CHECK(memcmp(d3d9_table.entry, d3d11_table.entry,
                   sizeof d3d11_table.entry) == 0);
   }
}

/* 18. 结束帧的编码尺寸核对：结束帧在取 colmv 块之前调 D3D11 一侧同一入口
 * （VideoDecoderState.h 的 CheckCodedSize），输入是真实向量的图像参数与按解码
 * 器尺寸建的块。两例拒绝：编码宽超一个宏块列、场编码的 colmv 字节数超过块。 */
static void
test_coded_size(void)
{
   const uint32_t width = 320u;
   const uint32_t height = 240u;

   /* 解码器按 320×240 建时的两种 colmv 布局：帧编码的一份与场编码、MBAFF 的一份
    * （与 DecodeBlocksBuildH264 同一算式，块取较大的一份）。按寄存器库的算式
    * （vcodec_layout.h 的 vcodec_layout_colmv_size，与 MPP 的
    * vdpu34x_get_colmv_size 相同）：帧编码按 320×256 的压缩布局，段头 16 × 16、
    * 载荷 5 × 16 × 1024，共 82,176 字节；场编码取场高 128，按 4×4 块布局
    * 80 × 32 × 16 = 40,960 字节再乘 2，共 81,920 字节。这一尺寸上场编码的一份
    * 较小，块取帧编码的 82,176。 */
   VCODEC_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   CHECK_EQ(vcodec_layout(width, height, (width + 15u) & ~15u, 1u,
                          d3d10umd_vidcaps::BitstreamBufferSize(width, height),
                          &layout, &lerr), VCODEC_LAYOUT_OK);
   const uint64_t field = vcodec_layout_colmv_size(width, height, 16u, 0u);
   const uint64_t block =
      d3d10umd_viddec::H264ColmvBlockBytes(layout.ColmvSize, field);
   CHECK_EQ(layout.ColmvSize, 82176u);
   CHECK_EQ(field, 81920u);
   CHECK_EQ(block, 82176u);
   CHECK(block >= field);

   /* 真实输入：向量的第一帧（320×240，帧编码）在按它建的解码器上收。 */
   DXVA_PicParams_H264 pic;
   memcpy(&pic, k_dump_h264_baseline_pic[0], sizeof pic);
   CHECK_EQ(pic.wFrameWidthInMbsMinus1, 19u);
   CHECK_EQ(pic.wFrameHeightInMbsMinus1, 14u);
   CHECK_EQ(pic.frame_mbs_only_flag, 1u);
   d3d10umd_viddec::CodedSizeCheck cs =
      d3d10umd_viddec::CheckCodedSize(pic, width, height, field, block);
   CHECK(cs.ok);

   /* 码流尺寸超一档：宽多一个宏块列（336），界是解码器宽按 64 取整的 320。 */
   pic.wFrameWidthInMbsMinus1 = 20u;
   cs = d3d10umd_viddec::CheckCodedSize(pic, width, height, field, block);
   CHECK(!cs.ok);
   CHECK(strcmp(cs.field, "coded width") == 0);
   CHECK_EQ(cs.value, 336u);
   CHECK_EQ(cs.limit, 320u);

   /* 场编码 colmv 超块：编码尺寸仍在界内，块比场编码所需少一个 128 字节的对齐
    * 单位时按字节数拒绝（模拟块大小与库的算式不一致）。 */
   memcpy(&pic, k_dump_h264_baseline_pic[0], sizeof pic);
   pic.frame_mbs_only_flag = 0u;
   const uint64_t short_block = field - 128u;
   cs = d3d10umd_viddec::CheckCodedSize(pic, width, height, field, short_block);
   CHECK(!cs.ok);
   CHECK(cs.field != NULL && strcmp(cs.field, "colmv bytes") == 0);
   CHECK_EQ(cs.value, field);
   CHECK_EQ(cs.limit, short_block);
   CHECK(d3d10umd_viddec::CheckCodedSize(pic, width, height, field, block).ok);
}

/* 19. HEVC 的首段两帧：由 D3D9 缓冲描述（150～158）组出的库输入与 D3D11 一侧
 * 同一份向量的结果逐字节相同，库的写表与私有表三段与数据文件的 D3D11 输出逐
 * 字节相同。另加一例格式相关的拒绝：图像参数按范围扩展的大小交来时，执行阶段
 * 按图像参数的大小拒绝（D3D11 一侧相反：执行阶段收下、结束帧按范围扩展拒绝）。 */
static void
test_hevc_vector_frame_input(void)
{
   using namespace d3d10umd_viddec;
   namespace hevc = d3d10umd_vidhevc;

   const uint32_t width = k_dump_hevc_main_320x240_width;
   const uint32_t height = k_dump_hevc_main_320x240_height;
   const uint32_t stride = k_dump_hevc_main_320x240_stride;
   const uint32_t aligned = k_dump_hevc_main_320x240_height_aligned;
   const uint32_t slice_cap =
      d3d10umd_vidcaps::HevcSliceControlCap(width, height);

   hevc::SurfaceTable d3d9_table, d3d11_table;
   hevc::SurfaceTableInit(d3d9_table);
   hevc::SurfaceTableInit(d3d11_table);
   hevc::RecoveryWait d3d9_wait, d3d11_wait;
   RecoveryWaitInit(d3d9_wait);
   RecoveryWaitInit(d3d11_wait);

   enum {
      OFF_PIC = 0,
      OFF_QM = 1024,
      OFF_SLICE = 3000,
      OFF_STREAM = 4096,
      BACKING_BYTES = 8192
   };
   static uint8_t backing[BACKING_BYTES];
   static uint8_t stream9[BACKING_BYTES];
   static uint8_t stream11[BACKING_BYTES];
   static uint8_t priv9[VCODEC_HEVC_PRIV_SIZE];
   static uint8_t priv11[VCODEC_HEVC_PRIV_SIZE];

   for (uint32_t f = 0; f < 2; ++f) {
      const uint32_t slice_count = k_dump_hevc_main_320x240_slice_count[f];
      const uint32_t slice_bytes =
         slice_count * (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
      const uint32_t stream_bytes = k_dump_hevc_main_320x240_stream_bytes[f];

      memset(backing, 0, sizeof backing);
      memcpy(backing + OFF_PIC, k_dump_hevc_main_320x240_pic[f],
             sizeof(DXVA_PicParams_HEVC));
      memcpy(backing + OFF_QM, k_dump_hevc_main_320x240_qm[f],
             sizeof(DXVA_Qmatrix_HEVC));
      memcpy(backing + OFF_SLICE, k_dump_hevc_main_320x240_slices[f],
             slice_bytes);
      memcpy(backing + OFF_STREAM,
             k_dump_hevc_main_320x240_stream_data +
                k_dump_hevc_main_320x240_stream_off[f],
             stream_bytes);

      /* D3D9 一侧：四条描述逐条核对，再按 HEVC 的容量与规则核对。 */
      const DecodeExecuteDesc descs[4] = {
         { FMT_PICTUREPARAMSDATA, OFF_PIC,
           (uint32_t)sizeof(DXVA_PicParams_HEVC) },
         { FMT_INVERSEQUANTIZATIONDATA, OFF_QM,
           (uint32_t)sizeof(DXVA_Qmatrix_HEVC) },
         { FMT_SLICECONTROLDATA, OFF_SLICE, slice_bytes },
         { FMT_BITSTREAMDATA, OFF_STREAM, stream_bytes },
      };
      BufferItem items[4];
      for (unsigned i = 0; i < 4; ++i)
         CHECK_EQ(DecodeDescVerdictOf(descs[i].format, descs[i].offset,
                                      descs[i].size, sizeof backing),
                  DEC_DESC_OK);
      items_from_descs(descs, 4, items);
      const ExecFrame ef =
         exec_frame(DEC_FAMILY_HEVC, items, 4, slice_cap, BACKING_BYTES);
      CHECK_EQ(ef.accept.verdict, DEC_ACCEPT_OK);
      CHECK_EQ(ef.set.status, BUFFERSET_OK);
      CHECK(!ef.set.rangeExt);
      CHECK_EQ(ef.buffers.size[FRAME_BUF_SLICE_CONTROL] /
                  (uint32_t)sizeof(DXVA_Slice_HEVC_Short), slice_count);

      /* 拷贝按 DecodeExecute 的做法（DecodeStoreBuffer，与 H.264 同一入口）：
       * 图像参数、量化矩阵与片表进本帧副本。 */
      DXVA_PicParams_HEVC pic;
      DXVA_Qmatrix_HEVC qm;
      DXVA_Slice_HEVC_Short slices[2];
      memset(&pic, 0, sizeof pic);
      memset(&qm, 0, sizeof qm);
      memset(slices, 0, sizeof slices);
      DecodeFrameCopies copies;
      memset(&copies, 0, sizeof copies);
      copies.hevcPic = &pic;
      copies.hevcQm = &qm;
      copies.slices = (uint8_t *)slices;
      copies.sliceBytes = (uint64_t)sizeof slices;
      for (unsigned i = 0; i < 3; ++i) {
         CHECK_EQ(DecodeStoreBuffer(copies, DEC_FAMILY_HEVC, items[i].type,
                                    backing + descs[i].offset, descs[i].size),
                  DEC_STORE_OK);
      }
      memset(stream9, 0, sizeof stream9);
      memcpy(stream9, backing + OFF_STREAM, stream_bytes);
      CHECK(memcmp(&pic, k_dump_hevc_main_320x240_pic[f], sizeof pic) == 0);

      const uint32_t index = hevc::PicEntryIndex(pic.CurrPic);
      CHECK_EQ(index, f);

      hevc::BuildResources res;
      memset(&res, 0, sizeof res);
      res.streamCpu = stream9;
      res.streamGpu = k_dump_hevc_main_320x240_stream_gpu;
      res.streamCapacity = k_dump_hevc_main_320x240_stream_size;
      res.privCpu = priv9;
      res.privGpu = k_dump_hevc_main_320x240_priv_gpu;
      res.rcbGpu = k_dump_hevc_main_320x240_rcb_gpu;
      hevc::OutputTarget t;
      t.lumaGpu = k_dump_hevc_main_320x240_luma_gpu[index];
      t.colmvGpu = k_dump_hevc_main_320x240_colmv_gpu[index];
      t.stride = stride;
      t.heightAligned = aligned;
      t.bitDepth = 0u;

      hevc::FramePrepare prep9;
      memset(&prep9, 0, sizeof prep9);
      const hevc::FramePrepareStatus ps9 = hevc::PrepareHevcFrame(
         d3d9_wait, d3d9_table, pic,
         k_dump_hevc_main_320x240_qm_present[f] ? &qm : NULL, slices, ef.buffers,
         slice_cap, stream_bytes, res, t, false, &prep9);
      CHECK(ps9 == hevc::FRAME_PREPARE_OK);
      if (ps9 != hevc::FRAME_PREPARE_OK) {
         fprintf(stderr, "  hevc frame %u: prepare %d field=%s value=%u\n", f,
                 (int)ps9, prep9.field ? prep9.field : "?", prep9.value);
         continue;
      }

      /* D3D11 一侧的参考：同一份数据、D3D11 的缓冲清单与同一份规则。 */
      const BufferItem items11[4] = {
         { BUFFER_PICTURE_PARAMETERS, (uint32_t)sizeof(DXVA_PicParams_HEVC) },
         { BUFFER_INVERSE_QUANTIZATION_MATRIX, (uint32_t)sizeof(DXVA_Qmatrix_HEVC) },
         { BUFFER_SLICE_CONTROL, slice_bytes },
         { BUFFER_BITSTREAM, stream_bytes },
      };
      const BufferSetCheck set11 =
         CheckBufferSet(items11, 4, hevc::HevcBufferSetRule(slice_cap));
      CHECK_EQ(set11.status, BUFFERSET_OK);
      FrameBuffers buffers11;
      FrameBuffersInit(buffers11);
      for (unsigned i = 0; i < 4; ++i)
         FrameBuffersRecord(buffers11, items11[i].type, items11[i].size);

      DXVA_PicParams_HEVC pic11 = pic;
      DXVA_Qmatrix_HEVC qm11 = qm;
      DXVA_Slice_HEVC_Short slices11[2];
      memcpy(slices11, slices, sizeof slices11);
      memcpy(stream11, stream9, sizeof stream11);
      hevc::BuildResources res11 = res;
      res11.streamCpu = stream11;
      res11.privCpu = priv11;
      memset(priv11, 0, sizeof priv11);

      hevc::FramePrepare prep11;
      memset(&prep11, 0, sizeof prep11);
      const hevc::FramePrepareStatus ps11 = hevc::PrepareHevcFrame(
         d3d11_wait, d3d11_table, pic11,
         k_dump_hevc_main_320x240_qm_present[f] ? &qm11 : NULL, slices11,
         buffers11, slice_cap, stream_bytes, res11, t, false, &prep11);
      CHECK(ps11 == hevc::FRAME_PREPARE_OK);

      /* 逐字节比较两侧组出的库输入：图像参数、片表、改排后的码流、128 项表面
       * 表与库输入里的标量。 */
      CHECK(memcmp(&prep9.pic, &prep11.pic, sizeof prep9.pic) == 0);
      CHECK(memcmp(&prep9.qm, &prep11.qm, sizeof prep9.qm) == 0);
      CHECK(memcmp(prep9.slices, prep11.slices,
                   prep9.sliceCount * sizeof(DXVA_Slice_HEVC_Short)) == 0);
      CHECK(memcmp(stream9, stream11, sizeof stream9) == 0);
      CHECK(memcmp(prep9.lib.surfaces, prep11.lib.surfaces,
                   sizeof prep9.lib.surfaces) == 0);
      CHECK_EQ(prep9.in.StreamGpu, prep11.in.StreamGpu);
      CHECK_EQ(prep9.in.StreamLength, prep11.in.StreamLength);
      CHECK_EQ(prep9.in.StreamCapacity, prep11.in.StreamCapacity);
      CHECK_EQ(prep9.in.SliceCount, prep11.in.SliceCount);
      CHECK_EQ(prep9.in.OutputStride, prep11.in.OutputStride);
      CHECK_EQ(prep9.in.OutputHeight, prep11.in.OutputHeight);
      CHECK_EQ(prep9.in.PrivGpu, prep11.in.PrivGpu);
      CHECK_EQ(prep9.in.RcbGpu, prep11.in.RcbGpu);
      CHECK_EQ(prep9.streamBytes, k_dump_hevc_main_320x240_stream_bytes[f]);

      /* 库的写表与私有表三段：与数据文件（D3D11 一侧的产出）逐字节相同。 */
      RKG_VID_SUB_PRIV wt9, wt11;
      VCODEC_HEVC_BUILD_OUT out9, out11;
      VCODEC_HEVC_ERROR err9, err11;
      memset(&wt9, 0, sizeof wt9);
      memset(&wt11, 0, sizeof wt11);
      memset(&out9, 0, sizeof out9);
      memset(&out11, 0, sizeof out11);
      memset(&err9, 0, sizeof err9);
      memset(&err11, 0, sizeof err11);
      CHECK_EQ(vcodec_hevc_build(&prep9.in, &wt9, &out9, &err9),
               VCODEC_HEVC_OK);
      CHECK_EQ(vcodec_hevc_build(&prep11.in, &wt11, &out11, &err11),
               VCODEC_HEVC_OK);
      CHECK(memcmp(&wt9, &wt11, sizeof wt9) == 0);
      CHECK(memcmp(&wt9, k_dump_hevc_main_320x240_table[f],
                   RKG_VID_SUB_PRIV_SIZE) == 0);
      CHECK(memcmp(priv9 + VCODEC_HEVC_PRIV_SPSPPS_OFFSET,
                   k_dump_hevc_main_320x240_spspps[f],
                   VCODEC_HEVC_PRIV_SPSPPS_SIZE) == 0);
      CHECK(memcmp(priv9 + VCODEC_HEVC_PRIV_RPS_OFFSET,
                   k_dump_hevc_main_320x240_rps[f],
                   VCODEC_HEVC_PRIV_RPS_SIZE) == 0);
      CHECK(memcmp(priv9 + VCODEC_HEVC_PRIV_SCALING_OFFSET,
                   k_dump_hevc_main_320x240_scaling[f],
                   VCODEC_HEVC_SCL_SIZE) == 0);
      CHECK_EQ(out9.PpsId, k_dump_hevc_main_320x240_out_pps_id[f]);
      CHECK_EQ(out9.SliceCount, k_dump_hevc_main_320x240_out_slice_count[f]);

      /* 提交成功：两侧的表都写回并记已提交。 */
      d3d9_table = prep9.tableAfter;
      CHECK(hevc::SurfaceMarkCommitted(d3d9_table, index));
      d3d11_table = prep11.tableAfter;
      CHECK(hevc::SurfaceMarkCommitted(d3d11_table, index));
      CHECK(memcmp(d3d9_table.entry, d3d11_table.entry,
                   sizeof d3d11_table.entry) == 0);
   }

   /* 图像参数按范围扩展的大小交来：落点容量按范围扩展结构的大小算，执行阶段
    * 收下；结束帧按本帧的记账复核，按公共结构的大小拒绝并标出范围扩展一项。
    * 与 D3D11 一侧相同：执行阶段收下，结束帧按范围扩展拒绝。 */
   {
      BufferItem items[3];
      items[0].type = BUFFER_PICTURE_PARAMETERS;
      items[0].size = (uint32_t)sizeof(DXVA_PicParams_HEVC_RangeExt);
      items[1].type = BUFFER_SLICE_CONTROL;
      items[1].size = (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
      items[2].type = BUFFER_BITSTREAM;
      items[2].size = 128u;
      const ExecFrame ef =
         exec_frame(DEC_FAMILY_HEVC, items, 3, slice_cap, BACKING_BYTES);
      CHECK_EQ(ef.accept.verdict, DEC_ACCEPT_OK);
      CHECK_EQ(ef.set.status, BUFFERSET_PIC_PARAMS_SIZE);
      CHECK(ef.set.rangeExt);
      CHECK(strcmp(ef.set.field, "pictureParameters.size") == 0);
      /* 比范围扩展再大一档：执行阶段就按大小拒绝。 */
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_PICTURE_PARAMETERS,
                  (uint32_t)sizeof(DXVA_PicParams_HEVC_RangeExt) + 1u,
                  DecodeSubmitCapacityOf(DEC_FAMILY_HEVC,
                                         BUFFER_PICTURE_PARAMETERS, slice_cap,
                                         BACKING_BYTES), 0u),
               DEC_ACCEPT_PIC_SIZE);
   }

   /* 落点与后备存储的边界：码流恰为本帧的容量时收、多一字节按大小拒绝；片控制
    * 恰为片数上限乘一项时收、多一字节拒绝；量化矩阵少一字节在执行阶段收（恰好
    * 大小由结束帧判）、多一字节拒绝；偏移加长度越过后备一字节拒绝，恰好到末尾
    * 收。 */
   {
      const uint32_t slice_bytes =
         slice_cap * (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
      const uint32_t qm_bytes = (uint32_t)sizeof(DXVA_Qmatrix_HEVC);

      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_BITSTREAM, BACKING_BYTES,
                  DecodeSubmitCapacityOf(DEC_FAMILY_HEVC, BUFFER_BITSTREAM,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_BITSTREAM, BACKING_BYTES + 1u,
                  DecodeSubmitCapacityOf(DEC_FAMILY_HEVC, BUFFER_BITSTREAM,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_STREAM_SIZE);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_SLICE_CONTROL, slice_bytes,
                  DecodeSubmitCapacityOf(DEC_FAMILY_HEVC, BUFFER_SLICE_CONTROL,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_SLICE_CONTROL, slice_bytes + 1u,
                  DecodeSubmitCapacityOf(DEC_FAMILY_HEVC, BUFFER_SLICE_CONTROL,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_SLICE_SIZE);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_INVERSE_QUANTIZATION_MATRIX, qm_bytes - 1u,
                  DecodeSubmitCapacityOf(DEC_FAMILY_HEVC,
                                         BUFFER_INVERSE_QUANTIZATION_MATRIX,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_INVERSE_QUANTIZATION_MATRIX, qm_bytes + 1u,
                  DecodeSubmitCapacityOf(DEC_FAMILY_HEVC,
                                         BUFFER_INVERSE_QUANTIZATION_MATRIX,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_QUANT_SIZE);
      /* 图像参数恰好是 HEVC 的结构（不是范围扩展）时收。 */
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_PICTURE_PARAMETERS, (uint32_t)sizeof(DXVA_PicParams_HEVC),
                  DecodeSubmitCapacityOf(DEC_FAMILY_HEVC,
                                         BUFFER_PICTURE_PARAMETERS, slice_cap,
                                         BACKING_BYTES), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeDescVerdictOf(FMT_BITSTREAMDATA, BACKING_BYTES - 128u, 128u,
                                   BACKING_BYTES),
               DEC_DESC_OK);
      CHECK_EQ(DecodeDescVerdictOf(FMT_BITSTREAMDATA, BACKING_BYTES - 128u, 129u,
                                   BACKING_BYTES),
               DEC_DESC_BAD_RANGE);
      CHECK_EQ(DecodeDescVerdictOf(FMT_BITSTREAMDATA, BACKING_BYTES + 1u, 0u,
                                   BACKING_BYTES),
               DEC_DESC_BAD_RANGE);
   }

   /* 一帧缓冲的每类拒绝（HEVC 的规则，描述经同一换算，走 DecodeExecute 与
    * DecodeEndFrame 的同一组判定）：结束帧拒绝图像参数缺与多、图像参数大小、量化
    * 矩阵多与大小、片控制份数（HEVC 交多份按缺报）、片控制大小不是一项的整数倍、
    * 码流缺；执行阶段拒绝片控制大小为 0 与超上限、码流为空、不收的类型。 */
   {
      const uint32_t pic = (uint32_t)sizeof(DXVA_PicParams_HEVC);
      const uint32_t qm = (uint32_t)sizeof(DXVA_Qmatrix_HEVC);
      const uint32_t unit = (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
      BufferItem items[6];
      ExecFrame c;

      /* 图像参数缺、多。 */
      const DecodeExecuteDesc no_pic[3] = {
         { FMT_INVERSEQUANTIZATIONDATA, 0, qm },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(no_pic, 3, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 3, slice_cap);
      CHECK_EQ(c.set.status, BUFFERSET_PIC_PARAMS_MISSING);
      const DecodeExecuteDesc two_pic[4] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(two_pic, 4, items);
      CHECK_EQ(exec_frame(DEC_FAMILY_HEVC, items, 4, slice_cap).set.status,
               BUFFERSET_PIC_PARAMS_MISSING);

      /* 图像参数大小差一字节。 */
      const DecodeExecuteDesc bad_pic[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic + 1u },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(bad_pic, 3, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 3, slice_cap);
      CHECK_EQ(c.set.status, BUFFERSET_PIC_PARAMS_SIZE);
      CHECK_EQ(c.set.value, pic + 1u);

      /* 量化矩阵多一份、大小差一字节。 */
      const DecodeExecuteDesc two_qm[5] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_INVERSEQUANTIZATIONDATA, 0, qm },
         { FMT_INVERSEQUANTIZATIONDATA, 0, qm },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(two_qm, 5, items);
      CHECK_EQ(exec_frame(DEC_FAMILY_HEVC, items, 5, slice_cap).set.status,
               BUFFERSET_QUANT_MATRIX_MANY);
      const DecodeExecuteDesc bad_qm[4] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_INVERSEQUANTIZATIONDATA, 0, qm - 1u },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(bad_qm, 4, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 4, slice_cap);
      CHECK_EQ(c.set.status, BUFFERSET_QUANT_MATRIX_SIZE);
      CHECK_EQ(c.set.value, qm - 1u);

      /* 片控制交两份：HEVC 的口径按"缺"报（一份片控制带 n 项）。 */
      const DecodeExecuteDesc two_slices[4] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(two_slices, 4, items);
      CHECK_EQ(exec_frame(DEC_FAMILY_HEVC, items, 4, slice_cap).set.status,
               BUFFERSET_SLICE_CONTROL_MISSING);

      /* 片控制大小：不是一项的整数倍、为零、超上限一项。 */
      const DecodeExecuteDesc odd_slice[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, unit + 1u },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(odd_slice, 3, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 3, slice_cap);
      CHECK_EQ(c.set.status, BUFFERSET_SLICE_CONTROL_SIZE);
      CHECK_EQ(c.set.value, unit + 1u);
      const DecodeExecuteDesc no_slice_bytes[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, 0u },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      /* 大小为 0 与超上限一项在执行阶段就不收（与 D3D11 一侧提交缓冲相同）。 */
      items_from_descs(no_slice_bytes, 3, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 3, slice_cap);
      CHECK_EQ(c.accept.verdict, DEC_ACCEPT_SIZE_ZERO);
      CHECK_EQ(c.accept.index, 1u);
      const DecodeExecuteDesc many_slices[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, (slice_cap + 1u) * unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(many_slices, 3, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 3, slice_cap);
      CHECK_EQ(c.accept.verdict, DEC_ACCEPT_SLICE_SIZE);
      CHECK_EQ(c.accept.capacity, (uint64_t)slice_cap * unit);

      /* 码流缺、为空。 */
      const DecodeExecuteDesc no_stream[2] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, unit },
      };
      items_from_descs(no_stream, 2, items);
      CHECK_EQ(exec_frame(DEC_FAMILY_HEVC, items, 2, slice_cap).set.status,
               BUFFERSET_BITSTREAM_MISSING);
      const DecodeExecuteDesc empty_stream[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 0u },
      };
      items_from_descs(empty_stream, 3, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 3, slice_cap);
      CHECK_EQ(c.accept.verdict, DEC_ACCEPT_SIZE_ZERO);
      CHECK_EQ(c.accept.index, 2u);

      /* 不收的类型：宏块控制与胶片颗粒在执行阶段不收，下标指向那一条。 */
      const DecodeExecuteDesc mb_ctrl[4] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_MACROBLOCKDATA, 0, 128u },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(mb_ctrl, 4, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 4, slice_cap);
      CHECK_EQ(c.accept.verdict, DEC_ACCEPT_TYPE);
      CHECK_EQ(c.accept.index, 1u);
      CHECK_EQ(items[c.accept.index].type, BUFFER_MACROBLOCK_CONTROL);
      const DecodeExecuteDesc film_grain[4] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_FILMGRAINBUFFER, 0, 128u },
         { FMT_SLICECONTROLDATA, 0, unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(film_grain, 4, items);
      c = exec_frame(DEC_FAMILY_HEVC, items, 4, slice_cap);
      CHECK_EQ(c.accept.verdict, DEC_ACCEPT_TYPE);
      CHECK_EQ(c.accept.index, 1u);
      CHECK_EQ(items[c.accept.index].type, BUFFER_FILM_GRAIN);
   }
}

/* 20. VP9 的首段两帧：由 D3D9 缓冲描述组出的库输入与 D3D11 一侧逐字节相同，
 * 写表与每帧块的差分表与数据文件逐字节相同。另加格式相关的拒绝与拷贝：量化矩阵
 * 这一类 VP9 没有、片控制在 VP9 恰一项；片控制经同一拷贝入口进 vp9_slice（结束
 * 帧读的就是它），片表副本放不下时回截断。 */
static void
test_vp9_vector_frame_input(void)
{
   using namespace d3d10umd_viddec;
   namespace vp9 = d3d10umd_vidvp9;

   const uint32_t slice_cap = 1u;
   const uint32_t slice_unit = (uint32_t)sizeof(DXVA_Slice_VPx_Short);

   /* 量化矩阵：VP9 没有这一类缓冲，落点容量为 0，执行阶段不收。 */
   {
      const BufferItem items[2] = {
         { BUFFER_PICTURE_PARAMETERS, (uint32_t)sizeof(DXVA_PicParams_VP9) },
         { BUFFER_INVERSE_QUANTIZATION_MATRIX, 128u },
      };
      ExecFrame e = exec_frame(DEC_FAMILY_VP9, items, 2, slice_cap);
      CHECK_EQ(e.accept.verdict, DEC_ACCEPT_QUANT_SIZE);
      CHECK_EQ(e.accept.index, 1u);
      CHECK_EQ(e.accept.capacity, 0u);
      /* 片控制要恰一项：两项超过落点容量，执行阶段不收。 */
      const BufferItem many[3] = {
         { BUFFER_PICTURE_PARAMETERS, (uint32_t)sizeof(DXVA_PicParams_VP9) },
         { BUFFER_SLICE_CONTROL, 2u * slice_unit },
         { BUFFER_BITSTREAM, 128u },
      };
      e = exec_frame(DEC_FAMILY_VP9, many, 3, slice_cap);
      CHECK_EQ(e.accept.verdict, DEC_ACCEPT_SLICE_SIZE);
      CHECK_EQ(e.accept.capacity, (uint64_t)slice_unit);
      /* H.264 的规则收量化矩阵：同一份清单在 H.264 上按图像参数的大小拒绝，
       * 不按类型拒绝。 */
      CHECK_EQ(exec_frame(DEC_FAMILY_H264, items, 2, 4096u).set.status,
               BUFFERSET_PIC_PARAMS_SIZE);
   }

   /* 片控制经同一拷贝入口进 vp9_slice：结束帧组库输入读的是它，拷不到时那一帧
    * 的字节数为 0。片表副本只有一项，交来两项按截断拒绝、一个字节也不拷。 */
   {
      DXVA_Slice_VPx_Short want;
      DXVA_Slice_VPx_Short slice;
      DXVA_Slice_VPx_Short table[1];
      DXVA_Slice_H264_Short two[2];
      DXVA_Slice_H264_Short one[1];
      memcpy(&want, k_dump_vp9_conf_lf_deltas_slice[0], sizeof want);
      memset(&slice, 0, sizeof slice);
      memset(table, 0, sizeof table);
      memset(two, 0x5A, sizeof two);
      memset(one, 0, sizeof one);

      DecodeFrameCopies copies;
      memset(&copies, 0, sizeof copies);
      copies.vp9Slice = &slice;
      copies.slices = (uint8_t *)table;
      copies.sliceBytes = sizeof table;

      CHECK_EQ(DecodeStoreBuffer(copies, DEC_FAMILY_VP9, BUFFER_SLICE_CONTROL,
                                 k_dump_vp9_conf_lf_deltas_slice[0],
                                 slice_unit),
               DEC_STORE_OK);
      CHECK_EQ(slice.SliceBytesInBuffer, want.SliceBytesInBuffer);
      CHECK(slice.SliceBytesInBuffer != 0u);
      CHECK_EQ(slice.BSNALunitDataLocation, want.BSNALunitDataLocation);
      /* VP9 的片控制不进片表副本。 */
      CHECK_EQ(table[0].SliceBytesInBuffer, 0u);

      copies.slices = (uint8_t *)one;
      copies.sliceBytes = sizeof one;
      CHECK_EQ(DecodeStoreBuffer(copies, DEC_FAMILY_H264, BUFFER_SLICE_CONTROL,
                                 two, (uint32_t)sizeof two),
               DEC_STORE_SLICE_TRUNCATED);
      CHECK_EQ(one[0].SliceBytesInBuffer, 0u);
      CHECK_EQ(DecodeStoreBuffer(copies, DEC_FAMILY_H264, BUFFER_SLICE_CONTROL,
                                 two, (uint32_t)sizeof one),
               DEC_STORE_OK);
      CHECK_EQ(one[0].SliceBytesInBuffer, two[0].SliceBytesInBuffer);
   }

   vp9::SurfaceTable d3d9_table, d3d11_table;
   vp9::SurfaceTableInit(d3d9_table);
   vp9::SurfaceTableInit(d3d11_table);
   vp9::RecoveryWait d3d9_wait, d3d11_wait;
   RecoveryWaitInit(d3d9_wait);
   RecoveryWaitInit(d3d11_wait);
   VCODEC_VP9_STATE state9, state11;
   CHECK(vcodec_vp9_state_init(&state9) == VCODEC_VP9_STATE_OK);
   CHECK(vcodec_vp9_state_init(&state11) == VCODEC_VP9_STATE_OK);

   const uint32_t stride = k_dump_vp9_conf_lf_deltas_stride;
   const uint32_t aligned = k_dump_vp9_conf_lf_deltas_height_aligned;

   enum {
      OFF_PIC = 0,
      OFF_SLICE = 512,
      OFF_STREAM = 1024,
      BACKING_BYTES = 32768
   };
   static uint8_t backing[BACKING_BYTES];
   static uint8_t stream9[BACKING_BYTES];
   static uint8_t stream11[BACKING_BYTES];
   static uint8_t per_frame9[VCODEC_VP9_PERFRAME_SIZE];
   static uint8_t per_frame11[VCODEC_VP9_PERFRAME_SIZE];

   for (uint32_t f = 0; f < 2; ++f) {
      const uint32_t stream_bytes = k_dump_vp9_conf_lf_deltas_stream_bytes[f];

      memset(backing, 0, sizeof backing);
      memcpy(backing + OFF_PIC, k_dump_vp9_conf_lf_deltas_pic[f],
             sizeof(DXVA_PicParams_VP9));
      memcpy(backing + OFF_SLICE, k_dump_vp9_conf_lf_deltas_slice[f],
             sizeof(DXVA_Slice_VPx_Short));
      memcpy(backing + OFF_STREAM,
             k_dump_vp9_conf_lf_deltas_stream_data +
                k_dump_vp9_conf_lf_deltas_stream_off[f],
             stream_bytes);

      const DecodeExecuteDesc descs[3] = {
         { FMT_PICTUREPARAMSDATA, OFF_PIC,
           (uint32_t)sizeof(DXVA_PicParams_VP9) },
         { FMT_SLICECONTROLDATA, OFF_SLICE, slice_unit },
         { FMT_BITSTREAMDATA, OFF_STREAM, stream_bytes },
      };
      BufferItem items[3];
      for (unsigned i = 0; i < 3; ++i) {
         CHECK_EQ(DecodeDescVerdictOf(descs[i].format, descs[i].offset,
                                      descs[i].size, sizeof backing),
                  DEC_DESC_OK);
      }
      items_from_descs(descs, 3, items);
      const ExecFrame ef =
         exec_frame(DEC_FAMILY_VP9, items, 3, slice_cap, BACKING_BYTES);
      CHECK_EQ(ef.accept.verdict, DEC_ACCEPT_OK);
      CHECK_EQ(ef.buffers.size[FRAME_BUF_SLICE_CONTROL] / (uint32_t)sizeof(DXVA_Slice_VPx_Short),
               1u);
      const FrameBuffers buffers = ef.buffers;
      CHECK_EQ(ef.set.status, BUFFERSET_OK);

      /* 拷贝按 DecodeExecute 的做法（DecodeStoreBuffer，与 H.264、HEVC 同一入口）：
       * 图像参数进本帧副本，片控制恰一项、直接进 vp9Slice。 */
      DXVA_PicParams_VP9 pic;
      DXVA_Slice_VPx_Short slice;
      memset(&pic, 0, sizeof pic);
      memset(&slice, 0, sizeof slice);
      DecodeFrameCopies copies;
      memset(&copies, 0, sizeof copies);
      copies.vp9Pic = &pic;
      copies.vp9Slice = &slice;
      for (unsigned i = 0; i < 2; ++i) {
         CHECK_EQ(DecodeStoreBuffer(copies, DEC_FAMILY_VP9, items[i].type,
                                    backing + descs[i].offset, descs[i].size),
                  DEC_STORE_OK);
      }
      memset(stream9, 0, sizeof stream9);
      memcpy(stream9, backing + descs[2].offset, stream_bytes);
      CHECK(memcmp(&pic, k_dump_vp9_conf_lf_deltas_pic[f], sizeof pic) == 0);
      CHECK_EQ(slice.SliceBytesInBuffer, stream_bytes);
      CHECK_EQ(slice.BSNALunitDataLocation, 0u);

      const uint32_t index = vp9::PicEntryIndex(pic.CurrPic);

      vp9::BuildResources res;
      memset(&res, 0, sizeof res);
      res.streamCpu = stream9;
      res.streamGpu = k_dump_vp9_conf_lf_deltas_stream_gpu;
      res.streamCapacity = k_dump_vp9_conf_lf_deltas_stream_size;
      res.perFrameCpu = per_frame9;
      res.perFrameGpu = k_dump_vp9_conf_lf_deltas_perframe_gpu;
      res.ctxGpu = k_dump_vp9_conf_lf_deltas_ctx_gpu;
      res.segMapGpu = k_dump_vp9_conf_lf_deltas_segmap_gpu;
      res.rcbGpu = k_dump_vp9_conf_lf_deltas_rcb_gpu;
      res.outputStride = stride;
      res.outputHeight = aligned;

      vp9::FramePrepare prep9;
      memset(&prep9, 0, sizeof prep9);
      const vp9::FramePrepareStatus ps9 = vp9::PrepareFrame(
         d3d9_wait, d3d9_table, pic, slice, buffers, stream_bytes, res,
         k_dump_vp9_conf_lf_deltas_luma_gpu[index],
         k_dump_vp9_conf_lf_deltas_colmv_gpu[index], stride, aligned,
         k_dump_vp9_conf_lf_deltas_bit_depth, &prep9);
      CHECK(ps9 == vp9::FRAME_PREPARE_OK);
      if (ps9 != vp9::FRAME_PREPARE_OK) {
         fprintf(stderr, "  vp9 frame %u: prepare %d field=%s value=%u\n", f,
                 (int)ps9, prep9.field ? prep9.field : "?", prep9.value);
         continue;
      }
      memset(per_frame9, 0, sizeof per_frame9);

      /* D3D11 一侧的参考。 */
      const BufferItem items11[3] = {
         { BUFFER_PICTURE_PARAMETERS, (uint32_t)sizeof(DXVA_PicParams_VP9) },
         { BUFFER_SLICE_CONTROL, slice_unit },
         { BUFFER_BITSTREAM, stream_bytes },
      };
      const BufferSetCheck set11 = vp9::CheckVp9BufferSet(items11, 3);
      CHECK_EQ(set11.status, BUFFERSET_OK);
      FrameBuffers buffers11;
      FrameBuffersInit(buffers11);
      for (unsigned i = 0; i < 3; ++i)
         FrameBuffersRecord(buffers11, items11[i].type, items11[i].size);

      DXVA_PicParams_VP9 pic11 = pic;
      DXVA_Slice_VPx_Short slice11 = slice;
      memcpy(stream11, stream9, sizeof stream11);
      vp9::BuildResources res11 = res;
      res11.streamCpu = stream11;
      res11.perFrameCpu = per_frame11;
      memset(per_frame11, 0, sizeof per_frame11);

      vp9::FramePrepare prep11;
      memset(&prep11, 0, sizeof prep11);
      const vp9::FramePrepareStatus ps11 = vp9::PrepareFrame(
         d3d11_wait, d3d11_table, pic11, slice11, buffers11, stream_bytes, res11,
         k_dump_vp9_conf_lf_deltas_luma_gpu[index],
         k_dump_vp9_conf_lf_deltas_colmv_gpu[index], stride, aligned,
         k_dump_vp9_conf_lf_deltas_bit_depth, &prep11);
      CHECK(ps11 == vp9::FRAME_PREPARE_OK);

      CHECK(memcmp(&prep9.pic, &prep11.pic, sizeof prep9.pic) == 0);
      CHECK(memcmp(&prep9.slice, &prep11.slice, sizeof prep9.slice) == 0);
      CHECK(memcmp(stream9, stream11, sizeof stream9) == 0);
      CHECK(memcmp(prep9.lib.surfaces, prep11.lib.surfaces,
                   sizeof prep9.lib.surfaces) == 0);
      CHECK_EQ(prep9.in.StreamGpu, prep11.in.StreamGpu);
      CHECK_EQ(prep9.in.StreamCapacity, prep11.in.StreamCapacity);
      CHECK_EQ(prep9.in.OutputStride, prep11.in.OutputStride);
      CHECK_EQ(prep9.in.OutputHeight, prep11.in.OutputHeight);
      CHECK_EQ(prep9.in.CtxGpu, prep11.in.CtxGpu);
      CHECK_EQ(prep9.in.SegMapGpu, prep11.in.SegMapGpu);
      CHECK_EQ(prep9.in.RcbGpu, prep11.in.RcbGpu);
      CHECK_EQ(prep9.in.PerFrameGpu, prep11.in.PerFrameGpu);
      CHECK_EQ(prep9.frameBytes, stream_bytes);

      RKG_VID_SUB_PRIV wt9, wt11;
      VCODEC_VP9_BUILD_OUT out9, out11;
      VCODEC_VP9_ERROR err9, err11;
      memset(&wt9, 0, sizeof wt9);
      memset(&wt11, 0, sizeof wt11);
      memset(&out9, 0, sizeof out9);
      memset(&out11, 0, sizeof out11);
      memset(&err9, 0, sizeof err9);
      memset(&err11, 0, sizeof err11);
      CHECK_EQ(vcodec_vp9_build(&prep9.in, &state9, &wt9, &out9, &err9),
               VCODEC_VP9_OK);
      CHECK_EQ(vcodec_vp9_build(&prep11.in, &state11, &wt11, &out11, &err11),
               VCODEC_VP9_OK);
      CHECK(memcmp(&wt9, &wt11, sizeof wt9) == 0);
      CHECK(memcmp(&wt9, k_dump_vp9_conf_lf_deltas_table[f],
                   RKG_VID_SUB_PRIV_SIZE) == 0);
      CHECK(memcmp(per_frame9, k_dump_vp9_conf_lf_deltas_delta[f],
                   VCODEC_VP9_DELTA_SIZE) == 0);
      CHECK(memcmp(per_frame9, per_frame11, VCODEC_VP9_DELTA_SIZE) == 0);
      CHECK_EQ(out9.Ctx, k_dump_vp9_conf_lf_deltas_out_ctx[f]);
      CHECK_EQ(out9.CtxValid, k_dump_vp9_conf_lf_deltas_out_ctx_valid[f]);
      CHECK_EQ(out9.SegRotate, k_dump_vp9_conf_lf_deltas_out_seg_rotate[f]);
      CHECK_EQ(out9.MissingMask, k_dump_vp9_conf_lf_deltas_out_missing_mask[f]);

      d3d9_table = prep9.tableAfter;
      d3d11_table = prep11.tableAfter;
      CHECK(memcmp(d3d9_table.entry, d3d11_table.entry,
                   sizeof d3d11_table.entry) == 0);
   }

   /* 落点与后备存储的边界：码流恰为本帧的容量时收、多一字节按大小拒绝；片控制
    * 恰一项时收、两项按大小拒绝（VP9 的片控制只有一项）；图像参数差一字节拒绝；
    * 偏移加长度越过后备一字节拒绝，恰好到末尾收。 */
   {
      const uint32_t pic_bytes = (uint32_t)sizeof(DXVA_PicParams_VP9);

      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_BITSTREAM, BACKING_BYTES,
                  DecodeSubmitCapacityOf(DEC_FAMILY_VP9, BUFFER_BITSTREAM,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_BITSTREAM, BACKING_BYTES + 1u,
                  DecodeSubmitCapacityOf(DEC_FAMILY_VP9, BUFFER_BITSTREAM,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_STREAM_SIZE);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_SLICE_CONTROL, slice_unit,
                  DecodeSubmitCapacityOf(DEC_FAMILY_VP9, BUFFER_SLICE_CONTROL,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_SLICE_CONTROL, 2u * slice_unit,
                  DecodeSubmitCapacityOf(DEC_FAMILY_VP9, BUFFER_SLICE_CONTROL,
                                         slice_cap, BACKING_BYTES), 0u),
               DEC_ACCEPT_SLICE_SIZE);
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_PICTURE_PARAMETERS, pic_bytes + 1u,
                  DecodeSubmitCapacityOf(DEC_FAMILY_VP9,
                                         BUFFER_PICTURE_PARAMETERS, slice_cap,
                                         BACKING_BYTES), 0u),
               DEC_ACCEPT_PIC_SIZE);
      /* 少一字节在执行阶段收，恰好大小由结束帧判（见下一段的 bad_pic）。 */
      CHECK_EQ(DecodeAcceptVerdictOf(
                  BUFFER_PICTURE_PARAMETERS, pic_bytes - 1u,
                  DecodeSubmitCapacityOf(DEC_FAMILY_VP9,
                                         BUFFER_PICTURE_PARAMETERS, slice_cap,
                                         BACKING_BYTES), 0u),
               DEC_ACCEPT_OK);
      CHECK_EQ(DecodeDescVerdictOf(FMT_PICTUREPARAMSDATA, BACKING_BYTES - pic_bytes,
                                   pic_bytes, BACKING_BYTES),
               DEC_DESC_OK);
      CHECK_EQ(DecodeDescVerdictOf(FMT_PICTUREPARAMSDATA,
                                   BACKING_BYTES - pic_bytes, pic_bytes + 1u,
                                   BACKING_BYTES),
               DEC_DESC_BAD_RANGE);
   }

   /* 一帧缓冲的每类拒绝（VP9 的规则，走 DecodeExecute 与 DecodeEndFrame 的同一组
    * 判定）：结束帧拒绝图像参数缺与大小、码流缺；执行阶段拒绝片控制为 0 与两项、
    * 码流为空、不收的类型；量化矩阵在函数开头已各一例。 */
   {
      const uint32_t pic = (uint32_t)sizeof(DXVA_PicParams_VP9);
      BufferItem items[5];
      ExecFrame c;

      const DecodeExecuteDesc no_pic[2] = {
         { FMT_SLICECONTROLDATA, 0, slice_unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(no_pic, 2, items);
      CHECK_EQ(exec_frame(DEC_FAMILY_VP9, items, 2, slice_cap).set.status,
               BUFFERSET_PIC_PARAMS_MISSING);
      const DecodeExecuteDesc bad_pic[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic - 1u },
         { FMT_SLICECONTROLDATA, 0, slice_unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(bad_pic, 3, items);
      c = exec_frame(DEC_FAMILY_VP9, items, 3, slice_cap);
      CHECK_EQ(c.set.status, BUFFERSET_PIC_PARAMS_SIZE);
      CHECK_EQ(c.set.value, pic - 1u);

      /* 片控制的项数：为零与两项（VP9 恰一项）都在执行阶段不收。 */
      const DecodeExecuteDesc zero_slice[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, 0u },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(zero_slice, 3, items);
      CHECK_EQ(exec_frame(DEC_FAMILY_VP9, items, 3, slice_cap).accept.verdict,
               DEC_ACCEPT_SIZE_ZERO);
      const DecodeExecuteDesc two_slice_items[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, 2u * slice_unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(two_slice_items, 3, items);
      c = exec_frame(DEC_FAMILY_VP9, items, 3, slice_cap);
      CHECK_EQ(c.accept.verdict, DEC_ACCEPT_SLICE_SIZE);
      CHECK_EQ(c.accept.index, 1u);

      /* 码流缺、为空。 */
      const DecodeExecuteDesc no_stream[2] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, slice_unit },
      };
      items_from_descs(no_stream, 2, items);
      CHECK_EQ(exec_frame(DEC_FAMILY_VP9, items, 2, slice_cap).set.status,
               BUFFERSET_BITSTREAM_MISSING);
      const DecodeExecuteDesc empty_stream[3] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_SLICECONTROLDATA, 0, slice_unit },
         { FMT_BITSTREAMDATA, 0, 0u },
      };
      items_from_descs(empty_stream, 3, items);
      CHECK_EQ(exec_frame(DEC_FAMILY_VP9, items, 3, slice_cap).accept.verdict,
               DEC_ACCEPT_SIZE_ZERO);

      /* 不收的类型：宏块控制（DXVA 编号 2）在执行阶段不收。 */
      const DecodeExecuteDesc mb_ctrl[4] = {
         { FMT_PICTUREPARAMSDATA, 0, pic },
         { FMT_MACROBLOCKDATA, 0, 128u },
         { FMT_SLICECONTROLDATA, 0, slice_unit },
         { FMT_BITSTREAMDATA, 0, 128u },
      };
      items_from_descs(mb_ctrl, 4, items);
      c = exec_frame(DEC_FAMILY_VP9, items, 4, slice_cap);
      CHECK_EQ(c.accept.verdict, DEC_ACCEPT_TYPE);
      CHECK_EQ(items[c.accept.index].type, BUFFER_MACROBLOCK_CONTROL);
   }
}

/* 23. AV1 的首段两帧：由 D3D9 缓冲描述（150～158）组出的图像参数、tile 表与
 * 码流，经 AV1 的缓冲集合规则核对、拷贝走 DecodeStoreBuffer，再用公共层的
 * PrepareAv1Build 组库输入；D3D11 一侧用同一份向量、同一组纯函数并排组一遍。
 * 两侧的库输入（图像参数、tile 表、128 项表面表、标量与写表）逐字节相同，库的
 * 写表与数据文件相同。数据文件由 vdecprobe -dump 生成，它按码流里实际出现的
 * 最大 tile 列数建解码器级布局；与数据文件比较的布局也按数据文件的 tile 列数建：
 * 写表里的全局运动、环路恢复、tile 信息、颗粒与 MC 同步等地址是解码器级块地址
 * 加段偏移，段偏移随 tile 列数变。驱动建解码器时码流未知，按宽度允许的上限
 * MaxTileCols(width) 建布局，这里另核这个上限不小于码流的列数（库只要求本帧的
 * 列数不超过布局的列数）。 */
static void
test_av1_vector_frame_input(void)
{
   using namespace d3d10umd_viddec;
   namespace av1 = d3d10umd_vidav1;

   const uint32_t width = k_dump_av1_1_b8_01_size_66x66_width;
   const uint32_t height = k_dump_av1_1_b8_01_size_66x66_height;
   const uint32_t stride = k_dump_av1_1_b8_01_size_66x66_stride;
   const uint32_t aligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
   const uint32_t stream_size = k_dump_av1_1_b8_01_size_66x66_stream_size;
   const uint32_t slice_cap = DecodeSliceCapOf(DEC_FAMILY_AV1, width, height);

   /* 解码器级布局：除 tile 列数取数据文件的值外，与 D3D9VideoDecode.cpp 建块
    * 同一组入参；大小与数据文件的解码器级块相同。 */
   CHECK(av1::MaxTileCols(width) >= k_dump_av1_1_b8_01_size_66x66_tile_cols);
   VCODEC_AV1_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   CHECK_EQ(vcodec_av1_layout(
               width, height, k_dump_av1_1_b8_01_size_66x66_bit_depth,
               k_dump_av1_1_b8_01_size_66x66_tile_cols,
               av1::PpFormatForOutput(DXGIF_NV12), stride, aligned,
               stream_size, &layout, &lerr),
            VCODEC_AV1_LAYOUT_OK);
   CHECK_EQ(layout.Dec.Size, k_dump_av1_1_b8_01_size_66x66_dec_size);

   enum {
      OFF_PIC = 0,
      OFF_TILE = 1024,
      OFF_STREAM = 3072,
      BACKING_BYTES = 8192
   };
   static uint8_t backing[BACKING_BYTES];
   static uint8_t stream9[BACKING_BYTES];
   static uint8_t stream11[BACKING_BYTES];
   /* 解码器级块按数据文件的大小分配（66×66、一列 tile 为 69,632 字节，含与 mv
    * 区等大的全 0 段图区）。 */
   static uint8_t dec9[k_dump_av1_1_b8_01_size_66x66_dec_size];
   static uint8_t dec11[k_dump_av1_1_b8_01_size_66x66_dec_size];
   static uint8_t job9[25000];
   static uint8_t job11[25000];
   /* 库按解码器布局的偏移写解码器级块（DecoderLayout 交给库），块要装得下它。 */
   CHECK((uint64_t)layout.Dec.Size <= (uint64_t)sizeof dec9);
   if ((uint64_t)layout.Dec.Size > (uint64_t)sizeof dec9)
      return;

   VCODEC_AV1_SURFACE surfaces9[VCODEC_AV1_SURFACE_COUNT];
   VCODEC_AV1_SURFACE surfaces11[VCODEC_AV1_SURFACE_COUNT];
   memset(surfaces9, 0, sizeof surfaces9);
   memset(surfaces11, 0, sizeof surfaces11);
   static uint8_t cdf9[VCODEC_AV1_SURFACE_COUNT][VCODEC_AV1_CDF_COPY_SIZE];
   memset(cdf9, 0, sizeof cdf9);

   for (uint32_t f = 0; f < 2; ++f) {
      const uint32_t tile_count = k_dump_av1_1_b8_01_size_66x66_tile_count[f];
      const uint32_t tile_bytes =
         tile_count * (uint32_t)sizeof(DXVA_Tile_AV1);
      const uint32_t stream_bytes =
         k_dump_av1_1_b8_01_size_66x66_stream_bytes[f];

      memset(backing, 0, sizeof backing);
      memcpy(backing + OFF_PIC, k_dump_av1_1_b8_01_size_66x66_pic[f],
             sizeof(DXVA_PicParams_AV1));
      memcpy(backing + OFF_TILE, k_dump_av1_1_b8_01_size_66x66_tiles[f],
             tile_bytes);
      memcpy(backing + OFF_STREAM,
             k_dump_av1_1_b8_01_size_66x66_stream_data +
                k_dump_av1_1_b8_01_size_66x66_stream_off[f],
             stream_bytes);

      /* D3D9 一侧：三条描述逐条核对，再按 AV1 的容量与规则核对。 */
      const DecodeExecuteDesc descs[3] = {
         { FMT_PICTUREPARAMSDATA, OFF_PIC,
           (uint32_t)sizeof(DXVA_PicParams_AV1) },
         { FMT_SLICECONTROLDATA, OFF_TILE, tile_bytes },
         { FMT_BITSTREAMDATA, OFF_STREAM, stream_bytes },
      };
      BufferItem items[3];
      for (unsigned i = 0; i < 3; ++i) {
         CHECK_EQ(DecodeDescVerdictOf(descs[i].format, descs[i].offset,
                                      descs[i].size, sizeof backing),
                  DEC_DESC_OK);
      }
      items_from_descs(descs, 3, items);
      const ExecFrame ef =
         exec_frame(DEC_FAMILY_AV1, items, 3, slice_cap, stream_size);
      CHECK_EQ(ef.accept.verdict, DEC_ACCEPT_OK);
      CHECK_EQ(ef.buffers.size[FRAME_BUF_SLICE_CONTROL] / (uint32_t)sizeof(DXVA_Tile_AV1),
               tile_count);
      const FrameSet fsv = ef.set;
      CHECK_EQ(fsv.status, BUFFERSET_OK);

      /* 拷贝按 DecodeExecute 的做法：图像参数进 av1Pic，tile 表进片表副本。 */
      DXVA_PicParams_AV1 pic;
      DXVA_Tile_AV1 tiles[av1::TILE_MAX];
      memset(&pic, 0, sizeof pic);
      memset(tiles, 0, sizeof tiles);
      DecodeFrameCopies copies;
      memset(&copies, 0, sizeof copies);
      copies.av1Pic = &pic;
      copies.slices = (uint8_t *)tiles;
      copies.sliceBytes = sizeof tiles;
      for (unsigned i = 0; i < 2; ++i) {
         CHECK_EQ(DecodeStoreBuffer(copies, DEC_FAMILY_AV1, items[i].type,
                                    backing + descs[i].offset, descs[i].size),
                  DEC_STORE_OK);
      }
      memset(stream9, 0, sizeof stream9);
      memcpy(stream9, backing + OFF_STREAM, stream_bytes);
      CHECK(memcmp(&pic, k_dump_av1_1_b8_01_size_66x66_pic[f], sizeof pic) ==
            0);
      CHECK(memcmp(tiles, k_dump_av1_1_b8_01_size_66x66_tiles[f],
                   tile_bytes) == 0);

      /* 表面表按向量里的纹理号与内部参考地址填（两侧各一份）。 */
      const uint32_t surf = k_dump_av1_1_b8_01_size_66x66_surface[f];
      for (unsigned s = 0; s < 2; ++s) {
         const uint32_t tex = k_dump_av1_1_b8_01_size_66x66_surface[s];
         surfaces9[tex].LumaAddr =
            k_dump_av1_1_b8_01_size_66x66_luma_gpu[tex];
         surfaces9[tex].ChromaAddr =
            k_dump_av1_1_b8_01_size_66x66_chroma_gpu[tex];
         surfaces9[tex].MvAddr = k_dump_av1_1_b8_01_size_66x66_mv_gpu[tex];
         surfaces9[tex].Cdf = cdf9[tex];
         surfaces11[tex] = surfaces9[tex];
      }

      av1::BuildResources res;
      memset(&res, 0, sizeof res);
      res.streamGpu = k_dump_av1_1_b8_01_size_66x66_stream_gpu;
      res.streamCpu = stream9;
      res.streamLength = stream_bytes;
      res.streamCapacity = stream_size;
      res.decGpu = k_dump_av1_1_b8_01_size_66x66_dec_gpu;
      res.decCpu = dec9;
      memset(dec9, 0, sizeof dec9);
      res.cdfInGpu = k_dump_av1_1_b8_01_size_66x66_cdf_in_gpu;
      res.cdfOutGpu = k_dump_av1_1_b8_01_size_66x66_cdf_out_gpu;
      res.outputAddr = k_dump_av1_1_b8_01_size_66x66_output_gpu[surf];
      res.outputStride = stride;
      res.outputHeightAligned = aligned;
      res.outputFormat = av1::PpFormatForOutput(DXGIF_NV12);
      res.decoderLayout = &layout;
      memset(job9, 0, sizeof job9);
      vcodec_av1_cdf_prepare(&pic, NULL, job9 + layout.Job.CdfIn.Offset);
      av1::FrameBuild build9;
      av1::PrepareAv1Build(pic, tiles, tile_count, surfaces9, res, &build9);

      /* D3D11 一侧：同一份数据、D3D11 的缓冲清单与同一组纯函数。 */
      const BufferItem items11[3] = {
         { BUFFER_PICTURE_PARAMETERS, (uint32_t)sizeof(DXVA_PicParams_AV1) },
         { BUFFER_SLICE_CONTROL, tile_bytes },
         { BUFFER_BITSTREAM, stream_bytes },
      };
      const BufferSetCheck set11 =
         CheckBufferSet(items11, 3, av1::Av1BufferSetRule());
      CHECK_EQ(set11.status, BUFFERSET_OK);
      CHECK_EQ(set11.sliceCount, tile_count);
      FrameBuffers buffers11;
      FrameBuffersInit(buffers11);
      for (unsigned i = 0; i < 3; ++i)
         FrameBuffersRecord(buffers11, items11[i].type, items11[i].size);
      CHECK_EQ(av1::CheckAv1FrameBuffers(buffers11).check.status,
               BUFFERSET_OK);

      DXVA_PicParams_AV1 pic11 = pic;
      DXVA_Tile_AV1 tiles11[av1::TILE_MAX];
      memcpy(tiles11, tiles, sizeof tiles11);
      memcpy(stream11, stream9, sizeof stream11);
      av1::BuildResources res11 = res;
      res11.streamCpu = stream11;
      res11.decCpu = dec11;
      memset(dec11, 0, sizeof dec11);
      memset(job11, 0, sizeof job11);
      vcodec_av1_cdf_prepare(&pic11, NULL, job11 + layout.Job.CdfIn.Offset);
      av1::FrameBuild build11;
      av1::PrepareAv1Build(pic11, tiles11, tile_count, surfaces11, res11,
                           &build11);

      /* 库输入逐字节比较：图像参数、tile 表、128 项表面表与各标量。 */
      CHECK(memcmp(&build9.bin.Pp[0], &build11.bin.Pp[0], sizeof pic) == 0);
      CHECK(memcmp(build9.bin.Tiles, build11.bin.Tiles, tile_bytes) == 0);
      CHECK(memcmp(build9.bin.Surfaces, build11.bin.Surfaces,
                   sizeof surfaces9) == 0);
      CHECK_EQ(build9.bin.TileCount, build11.bin.TileCount);
      CHECK_EQ(build9.bin.StreamGpu, build11.bin.StreamGpu);
      CHECK_EQ(build9.bin.StreamLength, build11.bin.StreamLength);
      CHECK_EQ(build9.bin.StreamCapacity, build11.bin.StreamCapacity);
      CHECK_EQ(build9.bin.OutputAddr, build11.bin.OutputAddr);
      CHECK_EQ(build9.bin.OutputStride, build11.bin.OutputStride);
      CHECK_EQ(build9.bin.OutputHeightAligned,
               build11.bin.OutputHeightAligned);
      CHECK_EQ(build9.bin.OutputFormat, build11.bin.OutputFormat);
      CHECK_EQ(build9.bin.DecGpu, build11.bin.DecGpu);
      CHECK_EQ(build9.bin.CdfInGpu, build11.bin.CdfInGpu);
      CHECK_EQ(build9.bin.CdfOutGpu, build11.bin.CdfOutGpu);
      CHECK_EQ(build9.bin.ResvStart, build11.bin.ResvStart);
      CHECK_EQ(build9.bin.ResvSize, build11.bin.ResvSize);
      CHECK_EQ(build9.bin.TimeoutThreshold,
               build11.bin.TimeoutThreshold);
      CHECK(memcmp(&build9.table, &build11.table, sizeof build9.table) == 0);

      /* 库的写表：与数据文件（vdecprobe -dump 的写表）逐字节相同。 */
      VCODEC_AV1_BUILD_OUT bo9, bo11;
      VCODEC_AV1_ERROR berr9, berr11;
      VCODEC_LAYOUT_ERROR err9, err11;
      memset(&bo9, 0, sizeof bo9);
      memset(&bo11, 0, sizeof bo11);
      memset(&berr9, 0, sizeof berr9);
      memset(&berr11, 0, sizeof berr11);
      memset(&err9, 0, sizeof err9);
      memset(&err11, 0, sizeof err11);
      CHECK(build9.bin.DecoderLayout == &layout &&
            build11.bin.DecoderLayout == &layout);
      CHECK_EQ(vcodec_av1_build_ex(&build9.bin, &bo9, &berr9),
               VCODEC_AV1_BUILD_OK);
      CHECK_EQ(vcodec_av1_build_ex(&build11.bin, &bo11, &berr11),
               VCODEC_AV1_BUILD_OK);
      CHECK(memcmp(&build9.table, k_dump_av1_1_b8_01_size_66x66_table[f],
                   RKG_VID_SUB_PRIV_SIZE) == 0);
      CHECK_EQ(bo9.TileCount,
               k_dump_av1_1_b8_01_size_66x66_out_tile_count[f]);
      CHECK_EQ(bo9.DefaultCdf,
               k_dump_av1_1_b8_01_size_66x66_out_default_cdf[f]);

      /* 提交成功：两侧的表都写当前帧的元数据（下一帧的跨帧推导读它）。 */
      VCODEC_AV1_FRAME fr9, fr11;
      memset(&fr9, 0, sizeof fr9);
      memset(&fr11, 0, sizeof fr11);
      CHECK_EQ(vcodec_av1_state_derive(&pic, surfaces9, &fr9, &err9),
               VCODEC_AV1_STATE_OK);
      CHECK_EQ(vcodec_av1_state_derive(&pic11, surfaces11, &fr11, &err11),
               VCODEC_AV1_STATE_OK);
      vcodec_av1_surface_commit(&pic, surfaces9, &fr9, surfaces9[surf].LumaAddr,
                                surfaces9[surf].ChromaAddr,
                                surfaces9[surf].MvAddr, cdf9[surf]);
      vcodec_av1_surface_commit(&pic11, surfaces11, &fr11,
                                surfaces11[surf].LumaAddr,
                                surfaces11[surf].ChromaAddr,
                                surfaces11[surf].MvAddr, cdf9[surf]);
      CHECK(memcmp(surfaces9, surfaces11, sizeof surfaces9) == 0);
   }
}

/* 24. AV1 输出布局的行距：P010 按后处理器输出平面的行距 align(宽 × 2, 256)，不是
 * 10 位紧凑区的行距。1920×1080 与 320×240 两档取开发板上的常见尺寸，锁行距算式
 * 与库的回答（vcodec_av1_layout 收下这个行距并原样写回 Pp.Stride）；传紧凑区的
 * 行距时库按 STRIDE_SMALL 拒绝。行距与对齐高度取自 VideoFormatLayout.h 给解码目标的
 * 布局（vfmtComputeLayout），建解码器同一调用（320×240 的 320 × 2 取到 256 的
 * 倍数得 768）。 */
static void
test_av1_layout_stride(void)
{
   namespace av1 = d3d10umd_vidav1;

   /* 前两行是 P010，后两行是 NV12；行距都是 align(宽 × 每样本字节数, 256)。 */
   static const struct {
      uint32_t width, height, bit_depth, output, stride;
   } rows[] = {
      { 320, 240, 10, DXGIF_P010, 768 },
      { 1920, 1080, 10, DXGIF_P010, 3840 },
      { 320, 240, 8, DXGIF_NV12, 512 },
      { 1920, 1080, 8, DXGIF_NV12, 2048 },
   };
   for (unsigned i = 0; i < ARRAYSIZE(rows); ++i) {
      /* 建解码器取输出纹理的布局（vfmtComputeLayout，带 BIND_DECODER）的平面行距
       * 与对齐高度，与这里同一个调用。 */
      struct VfmtLayout surf;
      vfmtComputeLayout(vfmtGetInfo(rows[i].output), rows[i].width,
                        rows[i].height, 1, 1, &surf);
      const uint32_t stride = (uint32_t)surf.row_pitch;
      CHECK_EQ(stride, rows[i].stride);
      CHECK_EQ(surf.aligned_height, (uint32_t)vfmtAlignUp(rows[i].height, 64));
      CHECK_EQ(av1::BitDepthForOutput(rows[i].output), rows[i].bit_depth);

      VCODEC_AV1_LAYOUT layout;
      VCODEC_LAYOUT_ERROR lerr;
      memset(&layout, 0, sizeof layout);
      memset(&lerr, 0, sizeof lerr);
      CHECK_EQ(vcodec_av1_layout(
                  rows[i].width, rows[i].height, rows[i].bit_depth,
                  av1::MaxTileCols(rows[i].width), av1::PpFormatForOutput(rows[i].output),
                  stride, surf.aligned_height,
                  d3d10umd_vidcaps::BitstreamBufferSize(rows[i].width,
                                                        rows[i].height),
                  &layout, &lerr),
               VCODEC_AV1_LAYOUT_OK);
      /* 库把交来的行距原样写回后处理器的输出布局。 */
      CHECK_EQ(layout.Pp.Stride, stride);
   }

   /* 传 10 位紧凑区的行距（宽 × 10 / 8 取到 256 的倍数）：320×240 是 512、1920×1080
    * 是 2560，都小于 P010 平面行距（768 / 3840），库按 STRIDE_SMALL 拒绝。 */
   static const struct {
      uint32_t width, height, compact;
   } small[] = {
      { 320, 240, 512 },
      { 1920, 1080, 2560 },
   };
   for (unsigned i = 0; i < ARRAYSIZE(small); ++i) {
      VCODEC_LAYOUT_ERROR lerr;
      memset(&lerr, 0, sizeof lerr);
      CHECK_EQ(vcodec_av1_layout(
                  small[i].width, small[i].height, 10u,
                  av1::MaxTileCols(small[i].width),
                  av1::PpFormatForOutput(DXGIF_P010), small[i].compact,
                  (uint32_t)vfmtAlignUp(small[i].height, 64),
                  d3d10umd_vidcaps::BitstreamBufferSize(small[i].width,
                                                        small[i].height),
                  NULL, &lerr),
               VCODEC_AV1_LAYOUT_REJ_STRIDE_SMALL);
   }
}

/* 21. 10 位目标与 AV1 建解码设备的入参核对：能力表与建解码设备用同一组判定，
 * AV1 Main 与 P010 目标照收，profile 与输出格式不符时按格式拒绝；编码格式的
 * 归类与片数上限。 */
static void
test_create_rejects(void)
{
   using namespace d3d10umd_vidcaps;

   /* 建解码设备的核对（五个布尔，次序 GUID → 尺寸 → 格式 → 保护级别 → 配置）：
    * 每一行都只让格式这一项不同，判定与能力表一致。 */
   struct FormatCase {
      unsigned codec;
      uint32_t width;
      uint32_t height;
      uint32_t format;
      unsigned verdict;
   };
   const struct FormatCase cases[] = {
      { (unsigned)CODEC_AV1_MAIN, 4096, 2304, FMT_NV12, DEC_CREATE_OK },
      { (unsigned)CODEC_AV1_MAIN, 4096, 2304, FMT_P010, DEC_CREATE_OK },
      { (unsigned)CODEC_HEVC_MAIN10, 1920, 1080, FMT_P010, DEC_CREATE_OK },
      { (unsigned)CODEC_VP9_PROFILE2, 1920, 1080, FMT_P010, DEC_CREATE_OK },
      { (unsigned)CODEC_HEVC_MAIN10, 1920, 1080, FMT_NV12,
        DEC_CREATE_BAD_FORMAT },
      { (unsigned)CODEC_VP9_PROFILE2, 1920, 1080, FMT_NV12,
        DEC_CREATE_BAD_FORMAT },
      { (unsigned)CODEC_H264, 1920, 1080, FMT_P010, DEC_CREATE_OK },
      { (unsigned)CODEC_AV1_MAIN, 4096, 2304, FMT_YUY2, DEC_CREATE_BAD_FORMAT },
   };
   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
      const ProfileRow *row = &PROFILE_TABLE[cases[i].codec];
      DecodeCreateCheck check;
      check.guid_known = true;
      check.size_ok = DecoderSizeSupportedFor((Codec)cases[i].codec,
                                              cases[i].width, cases[i].height);
      check.format_ok =
         d3d10umd_d9vcaps::DecodeTargetDxgiOf(cases[i].format) != 0 &&
         ProfileAcceptsOutput(*row,
            d3d10umd_d9vcaps::DecodeTargetDxgiOf(cases[i].format));
      check.unprotected = true;
      check.config_ok = true;
      const unsigned verdict = DecodeCreateVerdictOf(check);
      if (verdict != cases[i].verdict) {
         fprintf(stderr, "format case %u: expected %s, got %s\n", i,
                 DecodeCreateVerdictName(cases[i].verdict),
                 DecodeCreateVerdictName(verdict));
         ++g_failures;
      }
   }

   /* 四种格式的归类与片数上限（AV1 的 tile 表 1～128 项，一项 16 字节）。 */
   CHECK_EQ(DecodeFamilyOfCodec((unsigned)CODEC_H264), DEC_FAMILY_H264);
   CHECK_EQ(DecodeFamilyOfCodec((unsigned)CODEC_HEVC_MAIN10), DEC_FAMILY_HEVC);
   CHECK_EQ(DecodeFamilyOfCodec((unsigned)CODEC_VP9_PROFILE2), DEC_FAMILY_VP9);
   CHECK_EQ(DecodeFamilyOfCodec((unsigned)CODEC_AV1_MAIN), DEC_FAMILY_AV1);
   CHECK_EQ(DecodeSliceCapOf(DEC_FAMILY_VP9, 320, 240), 1u);
   CHECK_EQ(DecodeSliceCapOf(DEC_FAMILY_AV1, 320, 240), 128u);
   CHECK_EQ(DecodeSliceCapOf(DEC_FAMILY_HEVC, 320, 240),
            HevcSliceControlCap(320, 240));
   CHECK_EQ(DecodeSliceUnitOf(DEC_FAMILY_HEVC),
            (uint32_t)sizeof(DXVA_Slice_HEVC_Short));
   CHECK_EQ(DecodeSliceUnitOf(DEC_FAMILY_AV1),
            (uint32_t)sizeof(DXVA_Tile_AV1));
}

/* 解码设备的两份节点上下文（DecodeNodesOf）：三种内核节点表下的节点映射（按单元号
 * 存的节点序；内核把起来了的单元按 VDPU381、VDPU981、VEPU580 的次序从节点序 1 起
 * 连续编号），H.264 与 AV1 各取一次：
 *   · VideoAv1=1、VideoEnc=1（开发板现行设置）：节点 1 VDPU381、2 VDPU981、
 *     3 VEPU580，映射 1 2 3 0 0；
 *   · VideoAv1=0、VideoEnc=1：节点 1 VDPU381、2 VEPU580（编码节点前移到 2），映射
 *     1 0 2 0 0，AV1 的作业单元没有节点；
 *   · VideoAv1=1、VideoEnc=1 但 VDPU381 的上电链失败（VDPU981 随之不上电）：只剩
 *     节点 1 VEPU580，映射 0 0 1 0 0。
 * 作业上下文的节点序另与公共层 CodecNodeOrdinal 对一遍，两侧口径相同。 */
static void
test_decode_nodes(void)
{
   using namespace d3d10umd_vidcaps;
   static const struct {
      uint32_t    ordinal[VIDEO_UNIT_COUNT];
      uint32_t    h264_job;  /* H.264 的作业（= 主）上下文节点序 */
      uint32_t    av1_home;  /* AV1 的主上下文节点序 */
      uint32_t    av1_job;   /* AV1 的作业上下文节点序 */
   } cases[] = {
      { /* VideoAv1=1、VideoEnc=1 */ { 1u, 2u, 3u, 0u, 0u }, 1u, 1u, 2u },
      { /* VideoAv1=0、VideoEnc=1 */ { 1u, 0u, 2u, 0u, 0u }, 1u, 1u, 0u },
      { /* VDPU381 没有起来 */ { 0u, 0u, 1u, 0u, 0u }, 0u, 0u, 0u },
   };

   for (const auto &c : cases) {
      VideoNodeMap map = VideoNodeMapEmpty();
      for (int u = 0; u < VIDEO_UNIT_COUNT; ++u)
         map.ordinal[u] = c.ordinal[u];

      const DecodeNodes h = DecodeNodesOf(c.ordinal, (unsigned)CODEC_H264);
      CHECK_EQ(h.home_unit, (uint32_t)VIDEO_UNIT_VDPU381);
      CHECK_EQ(h.job_unit, (uint32_t)VIDEO_UNIT_VDPU381);
      CHECK_EQ(h.home_ordinal, c.h264_job);
      CHECK_EQ(h.job_ordinal, c.h264_job);
      CHECK_EQ(h.job_ordinal, CodecNodeOrdinal(map, CODEC_H264));

      const DecodeNodes a = DecodeNodesOf(c.ordinal, (unsigned)CODEC_AV1_MAIN);
      CHECK_EQ(a.home_unit, (uint32_t)VIDEO_UNIT_VDPU381);
      CHECK_EQ(a.job_unit, (uint32_t)VIDEO_UNIT_VDPU981);
      CHECK_EQ(a.home_ordinal, c.av1_home);
      CHECK_EQ(a.job_ordinal, c.av1_job);
      CHECK_EQ(a.job_ordinal, CodecNodeOrdinal(map, CODEC_AV1_MAIN));
   }

   /* 没有查过节点映射（传空）：单元正常给出，两项节点序都为 0，建解码设备时按
    * "映射里没有该单元"拒绝。 */
   const DecodeNodes none = DecodeNodesOf(NULL, (unsigned)CODEC_AV1_MAIN);
   CHECK_EQ(none.home_unit, (uint32_t)VIDEO_UNIT_VDPU381);
   CHECK_EQ(none.home_ordinal, 0u);
   CHECK_EQ(none.job_unit, (uint32_t)VIDEO_UNIT_VDPU981);
   CHECK_EQ(none.job_ordinal, 0u);

   /* 单元表八项：映射里单元 7（RGA3）、单元 8（IEP2）有节点（节点序 6、7，五个
    * 视频单元之后的节点）时，两个解码设备的两份节点上下文不变——解码设备只用单元
    * 1～5 的项。 */
   {
      const uint32_t with_rga3[VIDEO_UNIT_COUNT] = { 1u, 2u, 3u, 4u, 5u, 0u, 6u, 7u };
      const DecodeNodes h = DecodeNodesOf(with_rga3, (unsigned)CODEC_H264);
      const DecodeNodes a = DecodeNodesOf(with_rga3, (unsigned)CODEC_AV1_MAIN);

      CHECK_EQ((uint32_t)VIDEO_UNIT_COUNT, 8u);
      CHECK_EQ(h.home_ordinal, 1u);
      CHECK_EQ(h.job_ordinal, 1u);
      CHECK_EQ(a.home_ordinal, 1u);
      CHECK_EQ(a.job_ordinal, 2u);
   }
}

/* 29. 旧格式一族的接线（DecodeFamilyOfCodec、片单元与上限、DecodeNodesOf、
 * 落点容量与逐条受理、拷贝落点）：六个旧格式归旧格式一族，前六个与起点相同；
 * 片单元与上限 MPEG 系 22、544，VP8 10、1；旧格式的主、作业单元都是 VDPU121；
 * 落点容量按各自的缓冲规则（图像参数 44/62/1168、量化矩阵 516/0、片控制
 * 22 × 544 = 11,968 / 10，码流按 1920 × 1088 的上界，与 D3D11 一侧同一算式）；
 * VP8 交量化矩阵按 QUANT_MATRIX 拒（容量 0），片控制超过一项拒。 */
static void
test_legacy_wiring(void)
{
   using namespace d3d10umd_vidcaps;
   static const Codec LEGACY[6] = {
      CODEC_MPEG2, CODEC_MPEG1, CODEC_MPEG2AND1,
      CODEC_MPEG4_SP, CODEC_MPEG4_ASP, CODEC_VP8,
   };

   /* 归类：六个旧格式一族；前六个与起点相同。 */
   for (int k = 0; k < 6; ++k) {
      CHECK_EQ(DecodeFamilyOfCodec((unsigned)LEGACY[k]), DEC_FAMILY_LEGACY);
      CHECK(strcmp(DecodeFamilyName(DEC_FAMILY_LEGACY), "legacy") == 0);
      CHECK(d3d10umd_vidcaps::CodecIsVdpu121(LEGACY[k]));
   }
   CHECK_EQ(DecodeFamilyOfCodec((unsigned)CODEC_H264), DEC_FAMILY_H264);
   CHECK_EQ(DecodeFamilyOfCodec((unsigned)CODEC_HEVC_MAIN), DEC_FAMILY_HEVC);
   CHECK_EQ(DecodeFamilyOfCodec((unsigned)CODEC_VP9_PROFILE0), DEC_FAMILY_VP9);
   CHECK_EQ(DecodeFamilyOfCodec((unsigned)CODEC_AV1_MAIN), DEC_FAMILY_AV1);

   /* 片单元与上限：MPEG 系 22、544；VP8 10、1。已上板格式按 codec 与按族一致。 */
   for (int k = 0; k < 5; ++k) {
      CHECK_EQ(DecodeSliceUnitForCodec((unsigned)LEGACY[k]),
               (uint32_t)sizeof(DXVA_SliceInfo));
      CHECK_EQ(DecodeSliceCapForCodec((unsigned)LEGACY[k], 48, 48), 544u);
      CHECK_EQ(DecodeSliceCapForCodec((unsigned)LEGACY[k], 1920, 1088), 544u);
   }
   CHECK_EQ(DecodeSliceUnitForCodec((unsigned)CODEC_VP8),
            (uint32_t)sizeof(DXVA_Slice_VPx_Short));
   CHECK_EQ(DecodeSliceCapForCodec((unsigned)CODEC_VP8, 48, 48), 1u);
   CHECK_EQ(DecodeSliceCapForCodec((unsigned)CODEC_VP8, 1920, 1088), 1u);
   CHECK_EQ(DecodeSliceUnitForCodec((unsigned)CODEC_H264), DecodeSliceUnitOf(DEC_FAMILY_H264));
   CHECK_EQ(DecodeSliceCapForCodec((unsigned)CODEC_HEVC_MAIN10, 320, 240),
            DecodeSliceCapOf(DEC_FAMILY_HEVC, 320, 240));
   CHECK_EQ(DecodeSliceCapForCodec((unsigned)CODEC_VP9_PROFILE2, 320, 240), 1u);
   CHECK_EQ(DecodeSliceCapForCodec((unsigned)CODEC_AV1_MAIN, 320, 240), 128u);

   /* 节点上下文：旧格式的主、作业单元都是 4（同一个对象）；映射 1 2 3 4 0（
    * VDPU121 上电）时两项节点序都是 4，映射 1 2 3 0 0（开发板现行设置）时都是 0
    * （建解码设备按"映射里没有该单元"拒绝）。 */
   {
      const uint32_t c1ord[VIDEO_UNIT_COUNT] = { 1u, 2u, 3u, 0u, 0u };
      const uint32_t c4ord[VIDEO_UNIT_COUNT] = { 1u, 2u, 3u, 4u, 0u };
      for (int k = 0; k < 6; ++k) {
         const DecodeNodes n1 = DecodeNodesOf(c1ord, (unsigned)LEGACY[k]);
         CHECK_EQ(n1.home_unit, (uint32_t)VIDEO_UNIT_VDPU121);
         CHECK_EQ(n1.job_unit, (uint32_t)VIDEO_UNIT_VDPU121);
         CHECK_EQ(n1.home_ordinal, 0u);
         CHECK_EQ(n1.job_ordinal, 0u);
         const DecodeNodes n4 = DecodeNodesOf(c4ord, (unsigned)LEGACY[k]);
         CHECK_EQ(n4.home_unit, (uint32_t)VIDEO_UNIT_VDPU121);
         CHECK_EQ(n4.job_unit, (uint32_t)VIDEO_UNIT_VDPU121);
         CHECK_EQ(n4.home_ordinal, 4u);
         CHECK_EQ(n4.job_ordinal, 4u);
         /* 与公共层的按单元查表同一口径。 */
         VideoNodeMap m4 = VideoNodeMapEmpty();
         for (int u = 0; u < VIDEO_UNIT_COUNT; ++u)
            m4.ordinal[u] = c4ord[u];
         CHECK_EQ(n4.job_ordinal, CodecNodeOrdinal(m4, LEGACY[k]));
      }
      /* vdec0 关掉（VideoEnable = 0、映射 0 0 0 1 0）：旧格式的主上下文正常取
       * VDPU121 本单元（DecodeNodesOf 只管单元与节点序，可用性判定在公共层）。 */
      const uint32_t legacy_only[VIDEO_UNIT_COUNT] = { 0u, 0u, 0u, 1u, 0u };
      const DecodeNodes lo = DecodeNodesOf(legacy_only, (unsigned)CODEC_MPEG2);
      CHECK_EQ(lo.home_ordinal, 1u);
      CHECK_EQ(lo.job_ordinal, 1u);
      const DecodeNodes none_m = DecodeNodesOf(NULL, (unsigned)CODEC_MPEG2);
      CHECK_EQ(none_m.home_unit, (uint32_t)VIDEO_UNIT_VDPU121);
      CHECK_EQ(none_m.home_ordinal, 0u);
   }

   /* 落点容量按格式：图像参数、量化矩阵、片控制与码流各按各自的规则（与
    * D3D11 一侧 LegacyBufferSetRule 同值）；码流取 1920 × 1088 的上界算式。 */
   const uint64_t stream = d3d10umd_vidcaps::BitstreamBufferSize(1920, 1088);
   for (int k = 0; k < 5; ++k) {
      const uint32_t pic = (k < 3) ? (uint32_t)sizeof(DXVA_PictureParameters)
                                   : (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2);
      CHECK_EQ(DecodeSubmitCapacityForCodec((unsigned)LEGACY[k],
                                            BUFFER_PICTURE_PARAMETERS, 544u, stream),
               (uint64_t)pic);
      CHECK_EQ(DecodeSubmitCapacityForCodec((unsigned)LEGACY[k],
                                            BUFFER_INVERSE_QUANTIZATION_MATRIX,
                                            544u, stream),
               (uint64_t)sizeof(DXVA_QmatrixData));
      CHECK_EQ(DecodeSubmitCapacityForCodec((unsigned)LEGACY[k],
                                            BUFFER_SLICE_CONTROL, 544u, stream),
               (uint64_t)sizeof(DXVA_SliceInfo) * 544u);
      CHECK_EQ(DecodeSubmitCapacityForCodec((unsigned)LEGACY[k],
                                            BUFFER_BITSTREAM, 544u, stream),
               stream);
   }
   CHECK_EQ(DecodeSubmitCapacityForCodec((unsigned)CODEC_VP8,
                                         BUFFER_PICTURE_PARAMETERS, 1u, stream),
            (uint64_t)sizeof(DXVA_PicParams_VP8));
   /* VP8 没有量化矩阵：容量 0，交了按 QUANT_MATRIX 拒。 */
   CHECK_EQ(DecodeSubmitCapacityForCodec((unsigned)CODEC_VP8,
                                         BUFFER_INVERSE_QUANTIZATION_MATRIX,
                                         1u, stream), 0u);
   CHECK_EQ(DecodeSubmitCapacityForCodec((unsigned)CODEC_VP8,
                                         BUFFER_SLICE_CONTROL, 1u, stream),
            (uint64_t)sizeof(DXVA_Slice_VPx_Short));
   CHECK_EQ(DecodeSubmitCapacityForCodec((unsigned)CODEC_VP8,
                                         BUFFER_BITSTREAM, 1u, stream), stream);

   /* 逐条受理：MPEG-2 一帧（图像参数、量化矩阵、片控制、码流一次交齐）收下；
    * VP8 一帧收下，交量化矩阵的那一条按 QUANT_MATRIX 拒（带出容量 0），片控制
    * 超过一项、本帧第二份码流也拒。 */
   {
      d3d10umd_viddec::BufferItem items[5];
      uint32_t n = 0;
      items[n].type = BUFFER_PICTURE_PARAMETERS;
      items[n].size = (uint32_t)sizeof(DXVA_PictureParameters);
      ++n;
      items[n].type = BUFFER_INVERSE_QUANTIZATION_MATRIX;
      items[n].size = (uint32_t)sizeof(DXVA_QmatrixData);
      ++n;
      items[n].type = BUFFER_SLICE_CONTROL;
      items[n].size = (uint32_t)sizeof(DXVA_SliceInfo) * 4u;
      ++n;
      items[n].type = BUFFER_BITSTREAM;
      items[n].size = 4096u;
      ++n;
      d3d10umd_viddec::FrameBuffers fb;
      d3d10umd_viddec::FrameBuffersInit(fb);
      const DecodeAcceptCheck m =
         DecodeExecuteAcceptForCodec((unsigned)CODEC_MPEG2, items, n, fb, 544u, stream);
      CHECK_EQ(m.verdict, DEC_ACCEPT_OK);

      d3d10umd_viddec::BufferItem vp[4];
      vp[0].type = BUFFER_PICTURE_PARAMETERS;
      vp[0].size = (uint32_t)sizeof(DXVA_PicParams_VP8);
      vp[1].type = BUFFER_SLICE_CONTROL;
      vp[1].size = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
      vp[2].type = BUFFER_BITSTREAM;
      vp[2].size = 2048u;
      d3d10umd_viddec::FrameBuffersInit(fb);
      const DecodeAcceptCheck v =
         DecodeExecuteAcceptForCodec((unsigned)CODEC_VP8, vp, 3u, fb, 1u, stream);
      CHECK_EQ(v.verdict, DEC_ACCEPT_OK);

      vp[1].type = BUFFER_INVERSE_QUANTIZATION_MATRIX;
      vp[1].size = 4u;
      vp[2].type = BUFFER_SLICE_CONTROL;
      vp[2].size = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
      d3d10umd_viddec::FrameBuffersInit(fb);
      const DecodeAcceptCheck vq =
         DecodeExecuteAcceptForCodec((unsigned)CODEC_VP8, vp, 3u, fb, 1u, stream);
      CHECK_EQ(vq.verdict, DEC_ACCEPT_QUANT_SIZE);
      CHECK_EQ(vq.index, 1u);
      CHECK_EQ(vq.capacity, 0u);

      vp[1].type = BUFFER_SLICE_CONTROL;
      vp[1].size = (uint32_t)sizeof(DXVA_Slice_VPx_Short) + 1u;
      d3d10umd_viddec::FrameBuffersInit(fb);
      const DecodeAcceptCheck vs =
         DecodeExecuteAcceptForCodec((unsigned)CODEC_VP8, vp, 3u, fb, 1u, stream);
      CHECK_EQ(vs.verdict, DEC_ACCEPT_SLICE_SIZE);

      /* 本帧第二份码流（跨两次 Execute 的记账）。 */
      vp[2].type = BUFFER_BITSTREAM;
      vp[2].size = 2048u;
      d3d10umd_viddec::FrameBuffersInit(fb);
      d3d10umd_viddec::FrameBuffersRecord(fb, BUFFER_BITSTREAM, 1024u);
      const DecodeAcceptCheck vd =
         DecodeExecuteAcceptForCodec((unsigned)CODEC_VP8, vp + 2, 1u, fb, 1u, stream);
      CHECK_EQ(vd.verdict, DEC_ACCEPT_DUP_STREAM);
   }

   /* 拷贝落点：MPEG 系、MPEG-4 与 VP8 的图像参数各进自己的一份副本，量化矩阵
    * 进共用的一份，片控制进片表副本。DXVA 里"未定/未指定"的取值各输一遍：
    * MPEG 系的 bPicStructure 0、MPEG-4 的 vop_coding_type 3（S-VOP）、VP8 的
    * CurrPic.Index7Bits 0x7F（无效号），片控制的 wBadSliceChopping 1～3。 */
   {
      DecodeFrameCopies copies;
      DXVA_PictureParameters mpeg;
      DXVA_QmatrixData qm;
      DXVA_PicParams_MPEG4_PART2 mpeg4;
      DXVA_PicParams_VP8 vp8;
      uint8_t slices[sizeof(DXVA_SliceInfo) * 4u];
      memset(&copies, 0, sizeof copies);
      memset(&mpeg, 0, sizeof mpeg);
      memset(&qm, 0, sizeof qm);
      memset(&mpeg4, 0, sizeof mpeg4);
      memset(&vp8, 0, sizeof vp8);
      memset(slices, 0, sizeof slices);
      copies.mpegPic = &mpeg;
      copies.mpegQm = &qm;
      copies.mpeg4Pic = &mpeg4;
      copies.vp8Pic = &vp8;
      copies.slices = slices;
      copies.sliceBytes = sizeof slices;

      DXVA_PictureParameters mpeg_in;
      memset(&mpeg_in, 0, sizeof mpeg_in);
      mpeg_in.bPicStructure = 0u;   /* DXVA：0 = 未指定（逐帧结构由库按场图解释） */
      mpeg_in.wDecodedPictureIndex = 3u;
      CHECK_EQ(DecodeStoreBufferForCodec(copies, (unsigned)CODEC_MPEG2,
                                         BUFFER_PICTURE_PARAMETERS,
                                         &mpeg_in, (uint32_t)sizeof mpeg_in),
               DEC_STORE_OK);
      CHECK(memcmp(&mpeg, &mpeg_in, sizeof mpeg_in) == 0);

      DXVA_QmatrixData qm_in;
      memset(&qm_in, 0, sizeof qm_in);
      qm_in.bNewQmatrix[0] = 1u;
      qm_in.Qmatrix[0][0] = 0x40u;
      CHECK_EQ(DecodeStoreBufferForCodec(copies, (unsigned)CODEC_MPEG4_SP,
                                         BUFFER_INVERSE_QUANTIZATION_MATRIX,
                                         &qm_in, (uint32_t)sizeof qm_in),
               DEC_STORE_OK);
      CHECK(memcmp(&qm, &qm_in, sizeof qm_in) == 0);

      DXVA_PicParams_MPEG4_PART2 mpeg4_in;
      memset(&mpeg4_in, 0, sizeof mpeg4_in);
      mpeg4_in.vop_coding_type = 3u;   /* DXVA：3 = S-VOP（Sprites），不是关键帧 */
      CHECK_EQ(DecodeStoreBufferForCodec(copies, (unsigned)CODEC_MPEG4_ASP,
                                         BUFFER_PICTURE_PARAMETERS,
                                         &mpeg4_in, (uint32_t)sizeof mpeg4_in),
               DEC_STORE_OK);
      CHECK(memcmp(&mpeg4, &mpeg4_in, sizeof mpeg4_in) == 0);
      CHECK(mpeg.bPicStructure == 0u);   /* MPEG 系的副本没有被动过 */

      DXVA_PicParams_VP8 vp8_in;
      memset(&vp8_in, 0, sizeof vp8_in);
      vp8_in.CurrPic.Index7Bits = 0x7Fu;   /* DXVA：127 = 无效表面号 */
      vp8_in.frame_type = 1u;
      CHECK_EQ(DecodeStoreBufferForCodec(copies, (unsigned)CODEC_VP8,
                                         BUFFER_PICTURE_PARAMETERS,
                                         &vp8_in, (uint32_t)sizeof vp8_in),
               DEC_STORE_OK);
      CHECK(memcmp(&vp8, &vp8_in, sizeof vp8_in) == 0);

      for (uint32_t bad = 1u; bad <= 3u; ++bad) {
         DXVA_SliceInfo slice_in;
         memset(&slice_in, 0, sizeof slice_in);
         slice_in.wBadSliceChopping = (WORD)bad;   /* DXVA：1～3 = 越界的方式 */
         CHECK_EQ(DecodeStoreBufferForCodec(copies, (unsigned)CODEC_MPEG2,
                                            BUFFER_SLICE_CONTROL,
                                            &slice_in, (uint32_t)sizeof slice_in),
                  DEC_STORE_OK);
         /* 片控制整表一份缓冲：每次拷进片表副本的起点（与 H.264、与生产路径同
          * 一做法），下一次覆盖上一次。 */
         CHECK(memcmp(slices, &slice_in, sizeof slice_in) == 0);
      }
      /* 片表放不下：按 SLICE_TRUNCATED 拒且不拷。 */
      CHECK_EQ(DecodeStoreBufferForCodec(copies, (unsigned)CODEC_MPEG2,
                                         BUFFER_SLICE_CONTROL, slices,
                                         (uint32_t)sizeof slices + 1u),
               DEC_STORE_SLICE_TRUNCATED);
   }
}

/* 22. 同步与出错的状态表：3D 读取解码表面之前的 GPU 等待、Lock 之前的 CPU 等待、
 * 读之后再解码（3D → 视频，公共层同一入口）与提交之后的上报。真实输入取开发板
 * 实测的栅栏值与设备状态（见各行注释）。 */
static void
test_sync_and_report(void)
{
   using namespace d3d10umd_d9lost;

   /* 3D 读取之前：surface_fence / video_now / 已排过等待的值 / 设备状态 →
    * 等不等、等哪个值、要不要上报设备丢失。await 一列是"已经排过等待的值"。
    * 真实输入：栅栏 4 是开发板实测的 H.264 第一帧（
    * rk3588gpu-win/docs/video/d3d11-video/submit/design.md 的结束帧日志例子），16 是开发板
    * 日志里一次共享表面等待的视频栅栏值（rk3588gpu-win/docs/d3d-umd/gallium/device-lost/
    * troubleshooting.md 的 SharedSync 行），UINT64_MAX 是 TDR 饱和值。 */
   static const struct {
      uint64_t surface_fence;
      uint64_t video_now;
      uint64_t awaited;
      unsigned device_state;
      bool     wait;
      uint64_t value;
      bool     lost;
   } read_rows[] = {
      /* 解码之后读、视频单元已经做完：不必等。 */
      { 4, 4, 0, DEVICE_OK, false, 0, false },
      /* 解码之后读、还没做完：等 4（等于、差一、差很远都等同一个值）。 */
      { 4, 0, 0, DEVICE_OK, true, 4, false },
      { 4, 3, 0, DEVICE_OK, true, 4, false },
      /* 读之后再解码、这一帧的等待已经排过：同一个值不再排一次。 */
      { 4, 3, 4, DEVICE_OK, false, 0, false },
      /* 又解了一帧（栅栏 16）：值变了要再排；排过之后不再排。 */
      { 16, 4, 4, DEVICE_OK, true, 16, false },
      { 16, 4, 16, DEVICE_OK, false, 0, false },
      { 16, 16, 4, DEVICE_OK, false, 0, false },
      /* 没有解码写过它（离屏表面、纹理）。 */
      { 0, 0, 0, DEVICE_OK, false, 0, false },
      { 0, 16, 0, DEVICE_OK, false, 0, false },
      /* 栅栏读回饱和值：设备已走，不等、上报一次。 */
      { 4, UINT64_MAX, 0, DEVICE_OK, false, 0, true },
      { UINT64_MAX, 4, 0, DEVICE_OK, false, 0, true },
      /* 入口已被状态门挡下的两种状态：不在这里重复上报。 */
      { 4, 0, 0, DEVICE_LOST, false, 0, false },
      { 4, 0, 0, DEVICE_REMOVED, false, 0, false },
   };
   for (unsigned i = 0; i < ARRAYSIZE(read_rows); ++i) {
      const VideoWaitPlan plan =
         VideoSyncBefore3DRead(read_rows[i].surface_fence,
                               read_rows[i].video_now,
                               read_rows[i].device_state,
                               read_rows[i].awaited);
      CHECK_EQ(plan.wait, read_rows[i].wait);
      CHECK_EQ(plan.value, read_rows[i].value);
      CHECK_EQ(plan.deviceLost, read_rows[i].lost);
   }

   /* Lock 之前：同一组输入，CPU 等到完成或设备丢失（不设上限）；"已经排过等待"
    * 不影响 CPU 的判定（CPU 等的是当前值，不是已经排上的队列）。 */
   static const struct {
      uint64_t surface_fence;
      uint64_t video_now;
      unsigned device_state;
      bool     wait;
      uint64_t value;
      bool     lost;
   } lock_rows[] = {
      { 4, 4, DEVICE_OK, false, 0, false },
      { 4, 0, DEVICE_OK, true, 4, false },
      { 4, 3, DEVICE_OK, true, 4, false },
      { 16, 4, DEVICE_OK, true, 16, false },
      { 16, 16, DEVICE_OK, false, 0, false },
      { 0, 16, DEVICE_OK, false, 0, false },
      { 4, UINT64_MAX, DEVICE_OK, false, 0, true },
      { UINT64_MAX, 16, DEVICE_OK, false, 0, true },
      { 4, 0, DEVICE_LOST, false, 0, false },
      { 4, 0, DEVICE_REMOVED, false, 0, false },
   };
   for (unsigned i = 0; i < ARRAYSIZE(lock_rows); ++i) {
      const VideoWaitPlan plan =
         VideoSyncBeforeCpuLock(lock_rows[i].surface_fence,
                                lock_rows[i].video_now,
                                lock_rows[i].device_state);
      CHECK_EQ(plan.wait, lock_rows[i].wait);
      CHECK_EQ(plan.value, lock_rows[i].value);
      CHECK_EQ(plan.deviceLost, lock_rows[i].lost);
   }

   /* 读之后再解码（3D → 视频）：提交解码之前等 3D 上下文的 VM 栅栏到提交点，
    * 判定用公共层的同一入口（VideoCore.cpp 的 VideoCoreSyncBeforeDecode 取它）。
    * 真实输入：提交点 53、已完成 53 是开发板日志的一次读数（rk3588gpu-win/docs/d3d-umd/
    * gallium/device-lost/troubleshooting.md 的 SharedSync 行），16 同。 */
   static const struct {
      uint64_t submit_point;
      uint64_t completed;
      bool     wait;
      bool     lost;
   } submit_rows[] = {
      { 0, 0, false, false },        /* 3D 上下文还没提交过 */
      { 53, 53, false, false },      /* 已完成值到了提交点 */
      { 53, 16, true, false },       /* 还要等 */
      { 16, 0, true, false },
      { 53, UINT64_MAX, false, true },
      { UINT64_MAX, 16, false, true },
   };
   for (unsigned i = 0; i < ARRAYSIZE(submit_rows); ++i) {
      const d3d10umd_viddec::VideoSyncStep step =
         d3d10umd_viddec::VideoSyncBeforeDecode(submit_rows[i].submit_point,
                                                submit_rows[i].completed);
      CHECK_EQ(step.wait, submit_rows[i].wait);
      CHECK_EQ(step.deviceLost, submit_rows[i].lost);
   }

   /* 提交之后的上报：结果 × 设备状态。已提交不写；提交失败写一行、回 E_FAIL；
    * 设备丢失写一行并按设备丢失处理；状态不是 OK 时不再写（进入 LOST/REMOVED
    * 的那一次已经写过）。 */
   static const struct {
      unsigned outcome;
      unsigned device_state;
      unsigned report;
   } report_rows[] = {
      { VIDEO_OUTCOME_OK, DEVICE_OK, VIDEO_REPORT_NONE },
      { VIDEO_OUTCOME_OK, DEVICE_LOST, VIDEO_REPORT_NONE },
      { VIDEO_OUTCOME_OK, DEVICE_REMOVED, VIDEO_REPORT_NONE },
      { VIDEO_OUTCOME_FAILED, DEVICE_OK, VIDEO_REPORT_FAILED },
      { VIDEO_OUTCOME_FAILED, DEVICE_LOST, VIDEO_REPORT_NONE },
      { VIDEO_OUTCOME_FAILED, DEVICE_REMOVED, VIDEO_REPORT_NONE },
      { VIDEO_OUTCOME_DEVICE_LOST, DEVICE_OK, VIDEO_REPORT_DEVICE_LOST },
      { VIDEO_OUTCOME_DEVICE_LOST, DEVICE_LOST, VIDEO_REPORT_NONE },
      { VIDEO_OUTCOME_DEVICE_LOST, DEVICE_REMOVED, VIDEO_REPORT_NONE },
   };
   for (unsigned i = 0; i < ARRAYSIZE(report_rows); ++i) {
      CHECK_EQ(VideoSubmitReportOf(report_rows[i].outcome,
                                   report_rows[i].device_state),
               report_rows[i].report);
   }
   CHECK(strcmp(VideoOutcomeName(VIDEO_OUTCOME_OK), "ok") == 0);
   CHECK(strcmp(VideoOutcomeName(VIDEO_OUTCOME_FAILED), "failed") == 0);
   CHECK(strcmp(VideoOutcomeName(VIDEO_OUTCOME_DEVICE_LOST), "device-lost") == 0);

   /* 设备丢失的发现路径：公共层 VideoCore.h 的五个 reason 短词各一位，认不出
    * 的归 other；认得的短词与名字双向对得上，认不出的写 "other"。 */
   static const struct {
      const char *reason;
      unsigned    path;
      const char *name;
   } path_rows[] = {
      { "vm-fence", VIDEO_LOST_VM_FENCE, "vm-fence" },
      { "vm-fence-wait", VIDEO_LOST_VM_FENCE_WAIT, "vm-fence-wait" },
      { "video-fence", VIDEO_LOST_VIDEO_FENCE, "video-fence" },
      { "video-fence-wait", VIDEO_LOST_VIDEO_FENCE_WAIT, "video-fence-wait" },
      { "submit", VIDEO_LOST_SUBMIT, "submit" },
      { "unknown", VIDEO_LOST_OTHER, "other" },
      { "", VIDEO_LOST_OTHER, "other" },
      { NULL, VIDEO_LOST_OTHER, "other" },
   };
   unsigned all_bits = 0;
   for (unsigned i = 0; i < ARRAYSIZE(path_rows); ++i) {
      const unsigned path = VideoLostPathOf(path_rows[i].reason);
      CHECK_EQ(path, path_rows[i].path);
      CHECK(strcmp(VideoLostPathName(path), path_rows[i].name) == 0);
      /* 每一位只由一行占，位值不重叠。 */
      if (i < 5u) {
         CHECK_EQ(all_bits & path, 0u);
         all_bits |= path;
      }
   }
   /* 五个短词占满前五位，other 在第六位（不重叠）。 */
   CHECK_EQ(all_bits, (1u << 5) - 1u);
   CHECK_EQ(all_bits & VIDEO_LOST_OTHER, 0u);
}

/* 25. 视频处理的入参核对与参数换算：扩展格式的字段位置与颜色空间换算、样本
 *     格式的核对、子流的核对、场序与按场取行的换算、ProcAmp 的 16.16 定点到
 *     滤镜整数取值、alpha 的定点到浮点、RECT 与矩形核对、建设备/设目标/一次
 *     blt 的每类拒绝、格式换算。
 *
 *     真实输入：扩展格式的字段位置取 SDK 头的
 *     位域布局 [SDK: um/d3dumddi.h 的扩展格式位域布局]，逐项填 SDK 的枚举值（含未定值
 *     DXVADDI_SampleUnknown、DXVADDI_VideoTransferMatrix_Unknown、
 *     DXVADDI_NominalRange_Unknown 与表外的 1、8、255）；ProcAmp 与 alpha 的
 *     16.16 取值按 DXVADDI_FIXED32 的定义（低 16 位小数）取 0、±1.0、0.5、
 *     半格与越界值；格式值取 SDK 头的 D3DDDIFORMAT 原值。探针在电脑两块显卡
 *     上收到的入参原文还没有取回。 */
static void
test_video_process(void)
{
   using namespace d3d10umd_vidvp;

   /* 扩展格式的字段位置：按 SDK 的枚举值拼一个字，逐项取回。 */
   const uint32_t ext = 2u | (0x8u << 8) | (2u << 12) | (1u << 15) |
                        (3u << 18) | (5u << 22) | (4u << 27);
   CHECK_EQ(VpExtSampleFormat(ext), 2u);        /* DXVADDI_SampleProgressiveFrame */
   CHECK_EQ(VpExtChromaSubsampling(ext), 0x8u); /* ProgressiveChroma */
   CHECK_EQ(VpExtNominalRange(ext), 2u);        /* 16～235 */
   CHECK_EQ(VpExtTransferMatrix(ext), 1u);      /* BT709 */
   CHECK_EQ(VpExtLighting(ext), 3u);            /* dim */
   CHECK_EQ(VpExtPrimaries(ext), 5u);           /* SMPTE170M */
   CHECK_EQ(VpExtTransferFunction(ext), 4u);    /* 22 */

   /* 颜色空间：矩阵与范围逐值，含未定值与两个没有对应一档的值。 */
   static const struct {
      uint32_t value;
      bool     valid;
      unsigned verdict;
      uint32_t bits;
   } cs_rows[] = {
      /* 全 0：未定矩阵取 BT.601、未定范围取 16～235。 */
      { 0u,                                  true,  VP_EXT_OK,         0x10u },
      { (1u << 15),                          true,  VP_EXT_OK,         0x14u },
      { (2u << 15),                          true,  VP_EXT_OK,         0x10u },
      { (3u << 15),                          false, VP_EXT_BAD_MATRIX, 0u },
      { (1u << 12),                          true,  VP_EXT_OK,         0x20u },
      { (2u << 12),                          true,  VP_EXT_OK,         0x10u },
      { (3u << 12),                          false, VP_EXT_BAD_RANGE,  0u },
      { (1u << 15) | (1u << 12),             true,  VP_EXT_OK,         0x24u },
      { (2u << 15) | (2u << 12),             true,  VP_EXT_OK,         0x10u },
      /* 光照、原色与传输特性不参与换算：只填这三项时仍是 BT.601 限范围。 */
      { (4u << 18) | (2u << 22) | (4u << 27), true, VP_EXT_OK,         0x10u },
   };
   for (unsigned i = 0; i < sizeof(cs_rows) / sizeof(cs_rows[0]); ++i) {
      const VpExtColorSpace cs = VpExtColorSpaceOf(cs_rows[i].value);
      CHECK_EQ(cs.valid, cs_rows[i].valid);
      CHECK_EQ(cs.verdict, cs_rows[i].verdict);
      CHECK_EQ(cs.color_space11, cs_rows[i].bits);
   }

   /* 换算出的字交给绘制层的同一份对照：BT.709 全范围与 BT.601 限范围。 */
   {
      ColorSpace11 raw;
      raw.bits = VpExtColorSpaceOf((1u << 15) | (1u << 12)).color_space11;
      VlColorSpace map = MapColorSpace11(raw, DxgiNv12);
      CHECK(map.valid);
      CHECK_EQ(map.matrix, kVlMatrixBt709);
      CHECK_EQ(map.range, kVlRangeFull);
      raw.bits = VpExtColorSpaceOf(0u).color_space11;
      map = MapColorSpace11(raw, DxgiNv12);
      CHECK(map.valid);
      CHECK_EQ(map.matrix, kVlMatrixSmpte170m);
      CHECK_EQ(map.range, kVlRangeReduced);
      /* RGB 输出：同一份字按 RGB 格式对照，范围取 RGB_Range 位（0 = 全范围）。 */
      map = MapColorSpace11(raw, DxgiB8G8R8A8Unorm);
      CHECK(map.valid);
      CHECK_EQ(map.matrix, kVlMatrixRgb);
      CHECK_EQ(map.range, kVlRangeFull);
   }

   /* 主流样本格式：未定、逐行与隔行的四种都收（隔行由 bob 设备按场取行），
    * 子流与表外值各一类。 */
   CHECK_EQ(VpSampleVerdictOf(0u), VP_SAMPLE_OK);
   CHECK_EQ(VpSampleVerdictOf(2u), VP_SAMPLE_OK);
   for (uint32_t v = 3; v <= 6; ++v)
      CHECK_EQ(VpSampleVerdictOf(v), VP_SAMPLE_OK);
   CHECK_EQ(VpSampleVerdictOf(7u), VP_SAMPLE_SUBSTREAM);
   CHECK_EQ(VpSampleVerdictOf(1u), VP_SAMPLE_UNKNOWN_VALUE);
   CHECK_EQ(VpSampleVerdictOf(8u), VP_SAMPLE_UNKNOWN_VALUE);
   CHECK_EQ(VpSampleVerdictOf(255u), VP_SAMPLE_UNKNOWN_VALUE);
   CHECK_EQ(VpFrameFormatOf(0u), (uint32_t)kFrameFormatProgressive);
   CHECK_EQ(VpFrameFormatOf(2u), (uint32_t)kFrameFormatProgressive);
   CHECK_EQ(VpFrameFormatOf(3u), (uint32_t)kFrameFormatInterlacedTopFieldFirst);
   CHECK_EQ(VpFrameFormatOf(4u), (uint32_t)kFrameFormatInterlacedBottomFieldFirst);
   CHECK_EQ(VpFrameFormatOf(5u), (uint32_t)kFrameFormatInterlacedTopFieldFirst);
   CHECK_EQ(VpFrameFormatOf(6u), (uint32_t)kFrameFormatInterlacedBottomFieldFirst);

   /* 子流：样本格式只收 7；格式是能力表报的九种；建设备收下 0～15 的声明
    * 上限，处理时样本数按能力上限核对。 */
   CHECK(VpSubStreamSampleOk(7u));
   for (uint32_t v = 0; v <= 6; ++v)
      CHECK(!VpSubStreamSampleOk(v));
   CHECK(!VpSubStreamSampleOk(8u));
   CHECK(VpSubStreamFormatAccepted(FMT_NV12));
   CHECK(VpSubStreamFormatAccepted(FMT_P010));
   CHECK(VpSubStreamFormatAccepted(FMT_YUY2));
   CHECK(VpSubStreamFormatAccepted(FMT_AYUV));
   CHECK(VpSubStreamFormatAccepted(d3d10umd_d9caps::FMT_A8R8G8B8));
   CHECK(VpSubStreamFormatAccepted(d3d10umd_d9caps::FMT_X8R8G8B8));
   CHECK(VpSubStreamFormatAccepted(d3d10umd_d9caps::FMT_A8B8G8R8));
   CHECK(VpSubStreamFormatAccepted(d3d10umd_d9caps::FMT_A2B10G10R10));
   CHECK(VpSubStreamFormatAccepted(d3d10umd_d9caps::FMT_A16B16G16R16F));
   CHECK(!VpSubStreamFormatAccepted(0u));
   CHECK(!VpSubStreamFormatAccepted(99u));
   CHECK(!VpSubStreamCountOk(0u, 7u));
   CHECK(VpSubStreamCountOk(1u, 7u));
   CHECK(VpSubStreamCountOk(2u, 7u));
   CHECK(VpSubStreamCountOk(8u, 7u));
   CHECK(!VpSubStreamCountOk(9u, 7u));
   CHECK(VpSubStreamCountOk(1u, 0u));
   CHECK(!VpSubStreamCountOk(2u, 0u));
   CHECK(VpSubStreamCountOk(7u, 6u));
   CHECK(!VpSubStreamCountOk(8u, 6u));

   /* 建立核对：声明的上限 0～15 收下，16 与更大拒绝（拒绝行写取值与上限
    * 15）。15 是增强型视频渲染器建设备时声明的实际取值（开发板实测，
    * wmplayer.exe 的入参）。 */
   CHECK(VpCreateMaxSubStreamsOk(0u));
   CHECK(VpCreateMaxSubStreamsOk(7u));
   CHECK(VpCreateMaxSubStreamsOk(8u));
   CHECK(VpCreateMaxSubStreamsOk(15u));
   CHECK(!VpCreateMaxSubStreamsOk(16u));
   CHECK(!VpCreateMaxSubStreamsOk(255u));

   /* 处理核对只与能力上限比：声明 15 时本次子流数 7 通过、8 拒绝（拒绝行
    * 写本次子流数与能力上限 7）；声明 3 时子流 5 同样通过（声明值不参与，
    * 每次处理的子流数可以不同）。 */
   CHECK(VpSubStreamCountOk(8u, VP_CAP_SUBSTREAMS));
   CHECK(!VpSubStreamCountOk(9u, VP_CAP_SUBSTREAMS));
   CHECK(VpSubStreamCountOk(6u, VP_CAP_SUBSTREAMS));

   /* 子流样本的四类拒绝。 */
   {
      VpSubStreamCheck check;
      check.resource = true;
      check.format_ok = true;
      check.sub_ok = true;
      check.sample_ok = true;
      CHECK_EQ(VpSubStreamVerdictOf(check), (unsigned)VP_SUBSTREAM_OK);
      check.resource = false;
      CHECK_EQ(VpSubStreamVerdictOf(check), (unsigned)VP_SUBSTREAM_NO_RESOURCE);
      check.resource = true;
      check.format_ok = false;
      CHECK_EQ(VpSubStreamVerdictOf(check), (unsigned)VP_SUBSTREAM_BAD_FORMAT);
      check.format_ok = true;
      check.sub_ok = false;
      CHECK_EQ(VpSubStreamVerdictOf(check), (unsigned)VP_SUBSTREAM_BAD_SUB);
      check.sub_ok = true;
      check.sample_ok = false;
      CHECK_EQ(VpSubStreamVerdictOf(check), (unsigned)VP_SUBSTREAM_BAD_SAMPLE);
   }

   /* 场序与按场取行：逐行设备拒绝隔行样本；bob 设备按样本的时刻选一场；
    * 单场样本只有一场；表外值单独一类。 */
   {
      /* 逐行样本：不取场，场号 0。 */
      VpFieldPlan p = VpFieldOf(0u, false, 0, 0, 0);
      CHECK(p.valid);
      CHECK(!p.interlaced);
      CHECK_EQ(p.frame_format, (uint32_t)kFrameFormatProgressive);
      CHECK_EQ(p.output_index, 0u);
      p = VpFieldOf(2u, true, 0, 100, 50);
      CHECK(p.valid);
      CHECK(!p.interlaced);

      /* 逐行设备收到隔行样本：拒绝，原因 interlaced。 */
      for (uint32_t v = 3; v <= 6; ++v) {
         p = VpFieldOf(v, false, 0, 100, 0);
         CHECK(!p.valid);
         CHECK_EQ(p.verdict, (unsigned)VP_FIELD_PROGRESSIVE_DEVICE);
      }

      /* bob 设备、顶场在前：TargetFrame 早于中点取第一场（顶场），否则取
       * 第二场（底场）。 */
      p = VpFieldOf(3u, true, 1000, 2000, 1000);
      CHECK(p.valid);
      CHECK(p.interlaced);
      CHECK(p.interleaved);
      CHECK_EQ(p.frame_format, (uint32_t)kFrameFormatInterlacedTopFieldFirst);
      CHECK_EQ(p.output_index, 0u);
      CHECK_EQ(BobField(ResolveDeinterlace(p.frame_format, p.output_index, 0).mode),
               0u);
      p = VpFieldOf(3u, true, 1000, 2000, 1500);
      CHECK_EQ(p.output_index, 1u);
      CHECK_EQ(BobField(ResolveDeinterlace(p.frame_format, p.output_index, 0).mode),
               1u);

      /* 底场在前：第一场是底场，第二场是顶场。 */
      p = VpFieldOf(4u, true, 1000, 2000, 1000);
      CHECK_EQ(p.frame_format, (uint32_t)kFrameFormatInterlacedBottomFieldFirst);
      CHECK_EQ(p.output_index, 0u);
      CHECK_EQ(BobField(ResolveDeinterlace(p.frame_format, p.output_index, 0).mode),
               1u);
      p = VpFieldOf(4u, true, 1000, 2000, 1999);
      CHECK_EQ(p.output_index, 1u);
      CHECK_EQ(BobField(ResolveDeinterlace(p.frame_format, p.output_index, 0).mode),
               0u);

      /* 单场样本：只有一场，第一场。 */
      p = VpFieldOf(5u, true, 1000, 2000, 1999);
      CHECK(p.valid);
      CHECK(p.interlaced);
      CHECK(!p.interleaved);
      CHECK_EQ(p.output_index, 0u);
      CHECK_EQ(BobField(ResolveDeinterlace(p.frame_format, p.output_index, 0).mode),
               0u);
      p = VpFieldOf(6u, true, 1000, 2000, 1999);
      CHECK_EQ(p.output_index, 0u);
      CHECK_EQ(BobField(ResolveDeinterlace(p.frame_format, p.output_index, 0).mode),
               1u);

      /* 时长不大于 0：取第一场并记下。 */
      p = VpFieldOf(3u, true, 1000, 1000, 1000);
      CHECK(p.valid);
      CHECK(p.no_duration);
      CHECK_EQ(p.output_index, 0u);
      p = VpFieldOf(3u, true, 2000, 1000, 1000);
      CHECK(p.no_duration);
      CHECK_EQ(p.output_index, 0u);

      /* 表外值：拒绝，原因 sample-format。 */
      p = VpFieldOf(1u, true, 0, 100, 0);
      CHECK(!p.valid);
      CHECK_EQ(p.verdict, (unsigned)VP_FIELD_BAD_SAMPLE_FORMAT);
      p = VpFieldOf(7u, true, 0, 100, 0);
      CHECK(!p.valid);
      CHECK_EQ(p.verdict, (unsigned)VP_FIELD_BAD_SAMPLE_FORMAT);
   }

   /* 场序提示：RFF 与 TFF 在 SampleData 的高 16 位；TFF 与样本格式的场序
    * 一致。 */
   {
      const uint32_t rff = VP_SAMPLEDATA_RFF;
      const uint32_t tff = VP_SAMPLEDATA_TFF;
      const uint32_t present = VP_SAMPLEDATA_RFF_TFF_PRESENT;
      CHECK_EQ(VpSampleData(0u), 0u);
      CHECK_EQ(VpSampleData(rff << 16), rff);
      CHECK_EQ(VpSampleData(tff << 16), tff);
      CHECK_EQ(VpSampleData(0xFFFFFFFFu), 0xFFFFu);
      /* RFF 与 TFF 只在 RFF_TFF_PRESENT 置位时有效。 */
      CHECK(!VpSampleDataPresent(0u));
      CHECK(!VpSampleDataPresent(rff | tff));
      CHECK(VpSampleDataPresent(present));
      CHECK(VpSampleDataPresent(present | rff | tff));
      CHECK(VpSampleDataRepeat(rff));
      CHECK(!VpSampleDataRepeat(tff));
      CHECK(VpSampleDataAgrees(tff, (uint32_t)kFrameFormatInterlacedTopFieldFirst));
      CHECK(!VpSampleDataAgrees(0u, (uint32_t)kFrameFormatInterlacedTopFieldFirst));
      CHECK(VpSampleDataAgrees(0u, (uint32_t)kFrameFormatInterlacedBottomFieldFirst));
      CHECK(!VpSampleDataAgrees(tff, (uint32_t)kFrameFormatInterlacedBottomFieldFirst));
      CHECK(VpSampleDataAgrees(tff, (uint32_t)kFrameFormatProgressive));
   }

   /* 按场取行的换算：64 行的帧一比一输出，第 4 行（帧行坐标 4.5）顶场取第 4
    * 行（后一行权重 0），底场取第 3、5 行各一半；色度平面 32 行时 2.25 顶场
    * 取第 0、2 行，底场取第 1、3 行。1080 行的内容放在 1088 行的解码表面里：
    * 最后一行输出时顶场停在第 1078 行，底场停在第 1079 行。 */
   {
      BobRows rows = BobRowsAt(4.5f / 64.0f, 64.0f, 64.0f, 0u);
      CHECK_EQ(rows.row0, 4u);
      CHECK_EQ(rows.row1, 6u);
      CHECK(rows.weight < 0.01f);
      rows = BobRowsAt(4.5f / 64.0f, 64.0f, 64.0f, 1u);
      CHECK_EQ(rows.row0, 3u);
      CHECK_EQ(rows.row1, 5u);
      CHECK(rows.weight > 0.49f && rows.weight < 0.51f);
      rows = BobRowsAt(2.25f / 32.0f, 32.0f, 32.0f, 0u);
      CHECK_EQ(rows.row0, 0u);
      CHECK_EQ(rows.row1, 2u);
      rows = BobRowsAt(2.25f / 32.0f, 32.0f, 32.0f, 1u);
      CHECK_EQ(rows.row0, 1u);
      CHECK_EQ(rows.row1, 3u);
      rows = BobRowsAt(1079.5f / 1088.0f, 1088.0f, 1080.0f, 0u);
      CHECK_EQ(rows.row1, 1078u);
      rows = BobRowsAt(1079.5f / 1088.0f, 1088.0f, 1080.0f, 1u);
      CHECK_EQ(rows.row1, 1079u);
   }

   /* RGB 子流：范围按标称范围折成 RGB 范围，矩阵位不参与（SMPTE240M 照收）。 */
   {
      VpExtColorSpace cs = VpExtColorSpaceOf(0u, true);
      CHECK(cs.valid);
      CHECK_EQ(cs.color_space11, 0u);
      cs = VpExtColorSpaceOf(1u << 12, true);       /* 0～255 → 全范围 */
      CHECK(cs.valid);
      CHECK_EQ(cs.color_space11, 0u);
      cs = VpExtColorSpaceOf(2u << 12, true);       /* 16～235 → 限范围 */
      CHECK(cs.valid);
      CHECK_EQ(cs.color_space11, 0x2u);
      cs = VpExtColorSpaceOf(3u << 15, true);       /* 矩阵位不参与 */
      CHECK(cs.valid);
      cs = VpExtColorSpaceOf(3u << 12, true);       /* 48～208 仍拒绝 */
      CHECK(!cs.valid);
      CHECK_EQ(cs.verdict, (unsigned)VP_EXT_BAD_RANGE);

      /* 交给绘制层的同一份对照：RGB 格式取 RGB 矩阵。 */
      ColorSpace11 raw;
      raw.bits = VpExtColorSpaceOf(0u, true).color_space11;
      VlColorSpace map = MapColorSpace11(raw, DxgiB8G8R8A8Unorm);
      CHECK(map.valid);
      CHECK_EQ(map.matrix, kVlMatrixRgb);
      CHECK_EQ(map.range, kVlRangeFull);
      raw.bits = VpExtColorSpaceOf(2u << 12, true).color_space11;
      map = MapColorSpace11(raw, DxgiB8G8R8A8Unorm);
      CHECK(map.valid);
      CHECK_EQ(map.range, kVlRangeReduced);
   }

   /* ProcAmp：16.16 定点换成滤镜的整数取值。中性取值不裁、两端不裁、
    * 越界裁到范围、半格取最近的整数。 */
   {
      ProcAmpFixed fixed;
      fixed.brightness = 0;
      fixed.contrast = 65536;
      fixed.hue = 0;
      fixed.saturation = 65536;
      VpProcAmp procamp = VpProcAmpOf(fixed);
      CHECK_EQ(procamp.brightness, 0);
      CHECK_EQ(procamp.contrast, 100);
      CHECK_EQ(procamp.hue, 0);
      CHECK_EQ(procamp.saturation, 100);
      CHECK(!procamp.clamped);

      fixed.brightness = 65536;         /* 1.0 → 100 */
      fixed.contrast = 0;               /* 0 → 0 */
      fixed.hue = 180 * 65536;          /* 180 度 → 180 */
      fixed.saturation = 2 * 65536;     /* 2.0 → 200 */
      procamp = VpProcAmpOf(fixed);
      CHECK_EQ(procamp.brightness, 100);
      CHECK_EQ(procamp.contrast, 0);
      CHECK_EQ(procamp.hue, 180);
      CHECK_EQ(procamp.saturation, 200);
      CHECK(!procamp.clamped);

      fixed.brightness = -65536;        /* -1.0 → -100 */
      fixed.contrast = 2 * 65536;
      fixed.hue = -180 * 65536;
      fixed.saturation = 0;
      procamp = VpProcAmpOf(fixed);
      CHECK_EQ(procamp.brightness, -100);
      CHECK_EQ(procamp.contrast, 200);
      CHECK_EQ(procamp.hue, -180);
      CHECK_EQ(procamp.saturation, 0);
      CHECK(!procamp.clamped);

      fixed.brightness = 2 * 65536;     /* 2.0 越界 → 100 */
      fixed.contrast = -65536;          /* -1.0 越界 → 0 */
      fixed.hue = 200 * 65536;          /* 200 度越界 → 180 */
      fixed.saturation = 3 * 65536;     /* 3.0 越界 → 200 */
      procamp = VpProcAmpOf(fixed);
      CHECK_EQ(procamp.brightness, 100);
      CHECK_EQ(procamp.contrast, 0);
      CHECK_EQ(procamp.hue, 180);
      CHECK_EQ(procamp.saturation, 200);
      CHECK(procamp.clamped);

      /* 半格：0.005 是亮度的一个步长的一半，取最近的整数 1；负的同理。 */
      fixed.brightness = 328;
      fixed.contrast = 65536;
      fixed.hue = 0;
      fixed.saturation = 65536;
      CHECK_EQ(VpProcAmpOf(fixed).brightness, 1);
      fixed.brightness = -328;
      CHECK_EQ(VpProcAmpOf(fixed).brightness, -1);
   }

   /* alpha：16.16 定点换成浮点，越界裁到 [0, 1]。 */
   CHECK(VpFixedToFloat(0) == 0.0f);
   CHECK(VpFixedToFloat(65536) == 1.0f);
   CHECK(VpFixedToFloat(32768) == 0.5f);
   CHECK(ClampAlpha(VpFixedToFloat(-65536)) == 0.0f);
   CHECK(ClampAlpha(VpFixedToFloat(2 * 65536)) == 1.0f);
   CHECK_EQ(CheckAlpha(VpFixedToFloat(2 * 65536)), (uint32_t)kAlphaAbove);

   /* RECT 换成矩形：四个边原样，单位像素。 */
   {
      const Rect r = VpRectOf(0, 0, 320, 240);
      CHECK_EQ(r.left, 0);
      CHECK_EQ(r.top, 0);
      CHECK_EQ(r.right, 320);
      CHECK_EQ(r.bottom, 240);
      CHECK_EQ(RectWidth(r), 320);
      CHECK_EQ(RectHeight(r), 240);
   }

   /* 矩形核对：源矩形按输入的逻辑尺寸（探针的 320×240），目标矩形按输出的
    * 逻辑尺寸（640×480），未启用时读整幅/写整幅，越界与反向按原因拒绝。 */
   {
      const LayerPlan plan =
         PlanLayer(true, VpRectOf(0, 0, 320, 240), 320, 240,
                   true, VpRectOf(0, 0, 640, 480), 640, 480,
                   false, kRotationIdentity, false, false, false);
      CHECK(plan.valid);
      CHECK(plan.draw);
      CHECK_EQ(plan.src.right, 320);
      CHECK_EQ(plan.dst.right, 640);

      /* 源矩形越过输入：拒绝。 */
      const LayerPlan bad =
         PlanLayer(true, VpRectOf(0, 0, 322, 240), 320, 240,
                   true, VpRectOf(0, 0, 640, 480), 640, 480,
                   false, kRotationIdentity, false, false, false);
      CHECK(!bad.valid);
      CHECK_EQ(bad.status, (uint32_t)kRectOutside);

      /* 反向的矩形：拒绝。 */
      const LayerPlan inverted =
         PlanLayer(true, VpRectOf(320, 240, 0, 0), 320, 240,
                   true, VpRectOf(0, 0, 640, 480), 640, 480,
                   false, kRotationIdentity, false, false, false);
      CHECK(!inverted.valid);
      CHECK_EQ(inverted.status, (uint32_t)kRectInverted);

      /* 目标矩形未启用：不向输出写数据（draw 为假）。 */
      const LayerPlan no_dst =
         PlanLayer(false, VpRectOf(0, 0, 320, 240), 320, 240,
                   false, VpRectOf(0, 0, 0, 0), 640, 480,
                   false, kRotationIdentity, false, false, false);
      CHECK(no_dst.valid);
      CHECK(!no_dst.draw);

      /* 输出目标矩形：未启用时整幅，启用时裁到表面内，空与整块在外。 */
      RectResult target = TargetRect(false, VpRectOf(0, 0, 0, 0), 640, 480);
      CHECK(target.valid);
      CHECK_EQ(target.rect.right, 640);
      CHECK_EQ(target.rect.bottom, 480);
      target = TargetRect(true, VpRectOf(0, 0, 1000, 1000), 640, 480);
      CHECK(target.valid);
      CHECK_EQ(target.status, (uint32_t)kRectClipped);
      CHECK_EQ(target.rect.right, 640);
      CHECK_EQ(target.rect.bottom, 480);
      target = TargetRect(true, VpRectOf(0, 0, 0, 0), 640, 480);
      CHECK(!target.valid);
      CHECK(!target.draw);
      target = TargetRect(true, VpRectOf(700, 500, 800, 600), 640, 480);
      CHECK(!target.draw);
      CHECK_EQ(target.status, (uint32_t)kRectOutside);
   }

   /* 建视频处理设备的四类拒绝：GUID、主流格式、目标格式、子流数。 */
   {
      VpDeviceCheck check;
      check.guid_known = true;
      check.format_ok = true;
      check.rt_ok = true;
      check.substreams_ok = true;
      CHECK_EQ(VpDeviceVerdictOf(check), (unsigned)VP_DEVICE_OK);

      check.guid_known = false;
      CHECK_EQ(VpDeviceVerdictOf(check), (unsigned)VP_DEVICE_UNKNOWN_GUID);
      check.guid_known = true;
      check.format_ok = false;
      CHECK_EQ(VpDeviceVerdictOf(check), (unsigned)VP_DEVICE_BAD_FORMAT);
      check.format_ok = true;
      check.rt_ok = false;
      CHECK_EQ(VpDeviceVerdictOf(check), (unsigned)VP_DEVICE_BAD_RT_FORMAT);
      check.rt_ok = true;
      check.substreams_ok = false;
      CHECK_EQ(VpDeviceVerdictOf(check), (unsigned)VP_DEVICE_TOO_MANY_SUBSTREAMS);
   }

   /* 设渲染目标的六类拒绝。 */
   {
      VpTargetCheck check;
      check.device = true;
      check.frame_open = false;
      check.resource = true;
      check.format_ok = true;
      check.usage_ok = true;
      check.sub_ok = true;
      CHECK_EQ(VpTargetVerdictOf(check), (unsigned)VP_TARGET_OK);

      check.device = false;
      CHECK_EQ(VpTargetVerdictOf(check), (unsigned)VP_TARGET_NO_DEVICE);
      check.device = true;
      check.frame_open = true;
      CHECK_EQ(VpTargetVerdictOf(check), (unsigned)VP_TARGET_IN_FRAME);
      check.frame_open = false;
      check.resource = false;
      CHECK_EQ(VpTargetVerdictOf(check), (unsigned)VP_TARGET_NO_RESOURCE);
      check.resource = true;
      check.format_ok = false;
      CHECK_EQ(VpTargetVerdictOf(check), (unsigned)VP_TARGET_BAD_FORMAT);
      check.format_ok = true;
      check.usage_ok = false;
      CHECK_EQ(VpTargetVerdictOf(check), (unsigned)VP_TARGET_BAD_USAGE);
      check.usage_ok = true;
      check.sub_ok = false;
      CHECK_EQ(VpTargetVerdictOf(check), (unsigned)VP_TARGET_BAD_SUB);
   }

   /* 一次 blt 的七类拒绝。句柄不是本设备的视频处理设备时排第一，不按帧未开
    * 判（原先会写成 field=frame_open）。 */
   {
      VpBltCheck check;
      check.device = true;
      check.frame_open = true;
      check.target = true;
      check.sources = true;
      check.source_ok = true;
      check.source_sub_ok = true;
      check.substreams = true;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_OK);

      check.device = false;
      check.frame_open = false;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_NO_DEVICE);
      CHECK(strcmp(VpBltVerdictName(VP_BLT_NO_DEVICE), "no-device") == 0);
      check.device = true;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_NO_FRAME);
      check.frame_open = false;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_NO_FRAME);
      check.frame_open = true;
      check.target = false;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_NO_TARGET);
      check.target = true;
      check.sources = false;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_NO_SOURCE);
      check.sources = true;
      check.source_ok = false;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_SOURCE);
      check.source_ok = true;
      check.source_sub_ok = false;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_SOURCE_SUB);
      check.source_sub_ok = true;
      check.substreams = false;
      CHECK_EQ(VpBltVerdictOf(check), (unsigned)VP_BLT_SUBSTREAMS);
   }

   /* 输出状态与流状态一律取本次的字段：两个函数不收 *Changed 位，首次 blt 位为
    * 0 时给的矩形同样生效（子流的 DstRect 不会被当成整幅输出，TargetRect 不会被
    * 忽略）。输入取 640×480 的输出、320×240 的源、8 位视频黑放大到 16 位的背景色
    * （Y 0x1000、Cb 与 Cr 0x8000）与 16.16 定点的 alpha。 */
   {
      VpBltOutputFields f;
      f.colorSpace = 0u;
      f.targetRect = VpRectOf(0, 0, 640, 480);
      f.backgroundY = 0x1000u;
      f.backgroundCb = 0x8000u;
      f.backgroundCr = 0x8000u;
      f.alpha = 0x10000;   /* 1.0 */
      OutputState out;
      InitOutputState(&out);
      CHECK(!VpOutputStateOf(f, &out));
      CHECK(out.target_rect_enable);
      CHECK_EQ(out.target_rect.right, 640);
      CHECK_EQ(out.target_rect.bottom, 480);
      CHECK(out.background_valid);
      CHECK(out.background_ycbcr);
      CHECK(out.background_color.r == (float)0x1000 / 65535.0f);
      CHECK(out.background_color.g == (float)0x8000 / 65535.0f);
      CHECK(out.background_color.a == 1.0f);
      CHECK_EQ(out.alpha_fill_mode, (uint32_t)kAlphaFillBackground);
      /* 0.5 照收；1.5 与 -0.5 裁到 [0, 1] 并回真。 */
      f.alpha = 0x8000;
      InitOutputState(&out);
      CHECK(!VpOutputStateOf(f, &out));
      CHECK(out.background_color.a == 0.5f);
      f.alpha = 0x18000;
      InitOutputState(&out);
      CHECK(VpOutputStateOf(f, &out));
      CHECK(out.background_color.a == 1.0f);
      f.alpha = -0x8000;
      InitOutputState(&out);
      CHECK(VpOutputStateOf(f, &out));
      CHECK(out.background_color.a == 0.0f);

      /* 子流：源 160×240 画到输出的右半幅，平面 alpha 0.5。目标矩形按本次的
       * 字段启用，绘制层给出右半幅的几何。 */
      StreamState ss;
      InitStreamState(&ss);
      CHECK(!VpSampleStreamStateOf(kFrameFormatProgressive, 0u,
                                   VpRectOf(0, 0, 160, 240),
                                   VpRectOf(160, 0, 320, 240), 0x8000, &ss));
      CHECK(ss.source_rect_enable);
      CHECK(ss.dest_rect_enable);
      CHECK_EQ(ss.dest_rect.left, 160);
      CHECK(ss.alpha_enable);
      CHECK(ss.alpha == 0.5f);
      CHECK_EQ(ss.frame_format, (uint32_t)kFrameFormatProgressive);
      const LayerPlan g =
         PlanLayer(ss.source_rect_enable, ss.source_rect, 160, 240,
                   ss.dest_rect_enable, ss.dest_rect, 320, 240, false,
                   kRotationIdentity, false, false, false);
      CHECK(g.valid);
      CHECK(g.draw);
      /* 平面 alpha 越界：裁到 1 并回真。 */
      InitStreamState(&ss);
      CHECK(VpSampleStreamStateOf(kFrameFormatProgressive, 0u,
                                  VpRectOf(0, 0, 160, 240),
                                  VpRectOf(160, 0, 320, 240), 0x20000, &ss));
      CHECK(ss.alpha == 1.0f);
   }

   /* 原因短词两两不同（日志按它判读）。 */
   for (unsigned i = 0; i < (unsigned)VP_DEVICE_VERDICT_COUNT; ++i) {
      for (unsigned j = i + 1; j < (unsigned)VP_DEVICE_VERDICT_COUNT; ++j)
         CHECK(strcmp(VpDeviceVerdictName(i), VpDeviceVerdictName(j)) != 0);
   }
   for (unsigned i = 0; i < (unsigned)VP_TARGET_VERDICT_COUNT; ++i) {
      for (unsigned j = i + 1; j < (unsigned)VP_TARGET_VERDICT_COUNT; ++j)
         CHECK(strcmp(VpTargetVerdictName(i), VpTargetVerdictName(j)) != 0);
   }
   for (unsigned i = 0; i < (unsigned)VP_BLT_VERDICT_COUNT; ++i) {
      for (unsigned j = i + 1; j < (unsigned)VP_BLT_VERDICT_COUNT; ++j)
         CHECK(strcmp(VpBltVerdictName(i), VpBltVerdictName(j)) != 0);
   }
   for (unsigned i = 0; i < (unsigned)VP_SUBSTREAM_VERDICT_COUNT; ++i) {
      for (unsigned j = i + 1; j < (unsigned)VP_SUBSTREAM_VERDICT_COUNT; ++j)
         CHECK(strcmp(VpSubStreamVerdictName(i), VpSubStreamVerdictName(j)) != 0);
   }
   for (unsigned i = 0; i < (unsigned)VP_FIELD_VERDICT_COUNT; ++i) {
      for (unsigned j = i + 1; j < (unsigned)VP_FIELD_VERDICT_COUNT; ++j)
         CHECK(strcmp(VpFieldVerdictName(i), VpFieldVerdictName(j)) != 0);
   }

   /* 格式换算：四种视频格式与五种 RGB 格式，其余回 0。 */
   CHECK_EQ(VpDxgiFormatOf(FMT_NV12), (uint32_t)DxgiNv12);
   CHECK_EQ(VpDxgiFormatOf(FMT_P010), (uint32_t)DxgiP010);
   CHECK_EQ(VpDxgiFormatOf(FMT_YUY2), (uint32_t)DxgiYuy2);
   CHECK_EQ(VpDxgiFormatOf(FMT_AYUV), (uint32_t)DxgiAyuv);
   CHECK_EQ(VpDxgiFormatOf(d3d10umd_d9caps::FMT_A8R8G8B8),
            (uint32_t)DxgiB8G8R8A8Unorm);
   CHECK_EQ(VpDxgiFormatOf(d3d10umd_d9caps::FMT_X8R8G8B8),
            (uint32_t)DxgiB8G8R8X8Unorm);
   CHECK_EQ(VpDxgiFormatOf(d3d10umd_d9caps::FMT_A8B8G8R8),
            (uint32_t)DxgiR8G8B8A8Unorm);
   CHECK_EQ(VpDxgiFormatOf(d3d10umd_d9caps::FMT_A2B10G10R10),
            (uint32_t)DxgiR10G10B10A2Unorm);
   CHECK_EQ(VpDxgiFormatOf(d3d10umd_d9caps::FMT_A16B16G16R16F),
            (uint32_t)DxgiR16G16B16A16Float);
   CHECK_EQ(VpDxgiFormatOf(0u), 0u);
   CHECK_EQ(VpDxgiFormatOf(99u), 0u);

   /* 建设备用的能力表判据：两个设备 GUID、四种主流格式、六个目标格式。 */
   CHECK_EQ(d3d10umd_d9vcaps::VpGuidIndex(
               d3d10umd_d9vcaps::VpDeviceGuidAt(0)), 0);
   CHECK_EQ(d3d10umd_d9vcaps::VpGuidIndex(
               d3d10umd_d9vcaps::VpDeviceGuidAt(1)), 1);
   {
      const uint8_t unknown[16] = { 0 };
      CHECK_EQ(d3d10umd_d9vcaps::VpGuidIndex(unknown), -1);
   }
   CHECK(d3d10umd_d9vcaps::VpFormatAccepted(FMT_NV12));
   CHECK(d3d10umd_d9vcaps::VpFormatAccepted(FMT_P010));
   CHECK(d3d10umd_d9vcaps::VpFormatAccepted(FMT_YUY2));
   CHECK(d3d10umd_d9vcaps::VpFormatAccepted(FMT_AYUV));
   CHECK(!d3d10umd_d9vcaps::VpFormatAccepted(
            d3d10umd_d9caps::FMT_A8R8G8B8));
   CHECK_EQ(d3d10umd_d9vcaps::VpRtFormatIndex(
               d3d10umd_d9caps::FMT_A8R8G8B8), 0);
   CHECK_EQ(d3d10umd_d9vcaps::VpRtFormatIndex(FMT_NV12), 5);
   CHECK_EQ(d3d10umd_d9vcaps::VpRtFormatIndex(FMT_P010), -1);
}

/* 26. DXVA-HD 的状态归类与字段核对：blt 状态七类与流状态十九类的归类、每类状态
 *     的合法值与越界值、Private 状态、入口只许回的三种返回码。
 *
 *     真实输入：状态值取 SDK 头 um/d3dumddi.h 的
 *     DXVAHDDDI_BLT_STATE 与 DXVAHDDDI_STREAM_STATE 原值（0～4、1000 与 1～10、
 *     100～106、1000），含 Nominal_Range 的未定值 0 与四个 ProcAmp 滤镜的未定
 *     取值；矩形与尺寸的上限取驱动报的 MaxTextureWidth 与 MaxTextureHeight
 *     （16384，D3D9Adapter.cpp 的 D3D9FillCaps）；滤镜范围取能力表报的四组。
 *     开发板上运行时实际传入的状态次序与取值还没有取回。 */
static void
test_dxvahd_states(void)
{
   using namespace d3d10umd_d9vcaps;
   const float nan_value = std::numeric_limits<float>::quiet_NaN();
   const float inf_value = std::numeric_limits<float>::infinity();

   /* 状态值与 SDK 头的枚举同值（应用层多一个 DXVAHD_STREAM_STATE_D3DFORMAT，
    * DDI 没有对应值）。 */
   CHECK_EQ(HD_BLT_STATE_TARGET_RECT, 0u);
   CHECK_EQ(HD_BLT_STATE_BACKGROUND_COLOR, 1u);
   CHECK_EQ(HD_BLT_STATE_OUTPUT_COLOR_SPACE, 2u);
   CHECK_EQ(HD_BLT_STATE_ALPHA_FILL, 3u);
   CHECK_EQ(HD_BLT_STATE_CONSTRICTION, 4u);
   CHECK_EQ(HD_BLT_STATE_PRIVATE, 1000u);
   CHECK_EQ(HD_STREAM_STATE_FRAME_FORMAT, 1u);
   CHECK_EQ(HD_STREAM_STATE_INPUT_COLOR_SPACE, 2u);
   CHECK_EQ(HD_STREAM_STATE_OUTPUT_RATE, 3u);
   CHECK_EQ(HD_STREAM_STATE_SOURCE_RECT, 4u);
   CHECK_EQ(HD_STREAM_STATE_DESTINATION_RECT, 5u);
   CHECK_EQ(HD_STREAM_STATE_ALPHA, 6u);
   CHECK_EQ(HD_STREAM_STATE_PALETTE, 7u);
   CHECK_EQ(HD_STREAM_STATE_LUMA_KEY, 8u);
   CHECK_EQ(HD_STREAM_STATE_ASPECT_RATIO, 9u);
   CHECK_EQ(HD_STREAM_STATE_ROTATION, 10u);
   CHECK_EQ(HD_STREAM_STATE_FILTER_BRIGHTNESS, 100u);
   CHECK_EQ(HD_STREAM_STATE_FILTER_ANAMORPHIC_SCALING, 106u);
   CHECK_EQ(HD_STREAM_STATE_PRIVATE, 1000u);

   /* blt 状态的七类：五个枚举值、Private、枚举以外的值。 */
   CHECK_EQ(HD_BLT_CLASS_COUNT, 7u);
   CHECK_EQ(HdBltStateClassOf(0u), (unsigned)HD_BLT_TARGET_RECT);
   CHECK_EQ(HdBltStateClassOf(1u), (unsigned)HD_BLT_BACKGROUND_COLOR);
   CHECK_EQ(HdBltStateClassOf(2u), (unsigned)HD_BLT_OUTPUT_COLOR_SPACE);
   CHECK_EQ(HdBltStateClassOf(3u), (unsigned)HD_BLT_ALPHA_FILL);
   CHECK_EQ(HdBltStateClassOf(4u), (unsigned)HD_BLT_CONSTRICTION);
   CHECK_EQ(HdBltStateClassOf(1000u), (unsigned)HD_BLT_PRIVATE);
   static const uint32_t blt_outside[] = { 5u, 6u, 999u, 1001u, 0xffffffffu };
   for (unsigned i = 0; i < sizeof(blt_outside) / sizeof(blt_outside[0]); ++i)
      CHECK_EQ(HdBltStateClassOf(blt_outside[i]), (unsigned)HD_BLT_UNKNOWN);

   /* 流状态的十九类：十七个枚举值、Private、枚举以外的值。 */
   CHECK_EQ(HD_STREAM_CLASS_COUNT, 19u);
   for (uint32_t v = 1u; v <= 10u; ++v)
      CHECK_EQ(HdStreamStateClassOf(v), (unsigned)(HD_STREAM_FRAME_FORMAT + v - 1u));
   for (uint32_t v = 100u; v <= 106u; ++v)
      CHECK_EQ(HdStreamStateClassOf(v),
               (unsigned)(HD_STREAM_FILTER_BRIGHTNESS + v - 100u));
   CHECK_EQ(HdStreamStateClassOf(1000u), (unsigned)HD_STREAM_PRIVATE);
   static const uint32_t stream_outside[] = {
      0u, 11u, 99u, 107u, 999u, 1001u, 0xffffffffu
   };
   for (unsigned i = 0; i < sizeof(stream_outside) / sizeof(stream_outside[0]);
        ++i)
      CHECK_EQ(HdStreamStateClassOf(stream_outside[i]),
               (unsigned)HD_STREAM_UNKNOWN);

   /* 类别的名字两两不同、都不为空（日志按它判读）。 */
   for (unsigned i = 0; i < (unsigned)HD_BLT_CLASS_COUNT; ++i) {
      CHECK(HdBltStateName(i)[0] != '\0');
      for (unsigned j = i + 1; j < (unsigned)HD_BLT_CLASS_COUNT; ++j)
         CHECK(strcmp(HdBltStateName(i), HdBltStateName(j)) != 0);
   }
   for (unsigned i = 0; i < (unsigned)HD_STREAM_CLASS_COUNT; ++i) {
      CHECK(HdStreamStateName(i)[0] != '\0');
      for (unsigned j = i + 1; j < (unsigned)HD_STREAM_CLASS_COUNT; ++j)
         CHECK(strcmp(HdStreamStateName(i), HdStreamStateName(j)) != 0);
   }
   CHECK(strcmp(HdBltStateName(HD_BLT_PRIVATE), "private") == 0);
   CHECK(strcmp(HdStreamStateName(HD_STREAM_PRIVATE), "private") == 0);

   /* 矩形状态：不启用时收；启用时四个边非负、非空、不超过上限。 */
   CHECK_EQ(HdRectVerdictOf(false, 0, 0, 0, 0), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdRectVerdictOf(true, 0, 0, 1, 1), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdRectVerdictOf(true, 0, 0, 640, 480), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdRectVerdictOf(true, 0, 0, HD_MAX_EXTENT, HD_MAX_EXTENT),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdRectVerdictOf(true, -1, 0, 640, 480), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdRectVerdictOf(true, 0, -1, 640, 480), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdRectVerdictOf(true, 0, 0, 0, 480), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdRectVerdictOf(true, 0, 0, 640, 0), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdRectVerdictOf(true, 640, 0, 0, 480), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdRectVerdictOf(true, 0, 0, HD_MAX_EXTENT + 1, 480),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdRectVerdictOf(true, 0, 0, 640, HD_MAX_EXTENT + 1),
            (unsigned)HD_STATE_BAD_VALUE);

   /* 背景色：RGB 与 YCbCr 的四个分量都在 0～1（Cb、Cr 的中点 0.5）；NaN 与无穷
    * 按越界。8 位视频黑 (16/255, 128/255, 128/255) 收；负的 Cb、Cr 不收。 */
   CHECK_EQ(HdBackgroundColorVerdictOf(0.0f, 0.0f, 0.0f, 1.0f),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdBackgroundColorVerdictOf(1.0f, 1.0f, 1.0f, 1.0f),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdBackgroundColorVerdictOf(16.0f / 255.0f, 128.0f / 255.0f,
                                       128.0f / 255.0f, 1.0f),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdBackgroundColorVerdictOf(0.5f, 0.5f, 0.5f, 0.0f),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdBackgroundColorVerdictOf(1.1f, 0.0f, 0.0f, 1.0f),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdBackgroundColorVerdictOf(0.0f, -0.1f, 0.0f, 1.0f),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdBackgroundColorVerdictOf(0.5f, 0.5f, -0.25f, 1.0f),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdBackgroundColorVerdictOf(0.0f, 0.0f, 0.0f, 1.5f),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdBackgroundColorVerdictOf(nan_value, 0.0f, 0.0f, 1.0f),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdBackgroundColorVerdictOf(inf_value, 0.0f, 0.0f, 1.0f),
            (unsigned)HD_STATE_BAD_VALUE);

   /* 两个颜色空间字：未定的矩阵与范围（全 0）收；xvYCC、Nominal_Range 的 3 与
    * 保留位不受理。 */
   CHECK_EQ(HdColorSpaceVerdictOf(0u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdColorSpaceVerdictOf(0x1u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdColorSpaceVerdictOf(0x2u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdColorSpaceVerdictOf(0x4u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdColorSpaceVerdictOf(0x10u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdColorSpaceVerdictOf(0x20u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdColorSpaceVerdictOf(0x27u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdColorSpaceVerdictOf(0x8u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdColorSpaceVerdictOf(0x30u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdColorSpaceVerdictOf(0x40u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdColorSpaceVerdictOf(0x80000000u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdColorSpaceVerdictOf(0xffffffffu), (unsigned)HD_STATE_BAD_VALUE);

   /* alpha 填充：本驱动报 ALPHA_FILL，四种模式都收；取某一路流的 alpha 时流号在
    * 8 路之内。不报 ALPHA_FILL 时只收不透明（0），其余三种回 not-reported。 */
   const uint32_t caps = HD_FEATURE_CAPS;
   CHECK((caps & HD_FEATURE_ALPHA_FILL) != 0u);
   for (uint32_t m = 0; m <= 3u; ++m)
      CHECK_EQ(HdAlphaFillVerdictOf(caps, m, 0u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAlphaFillVerdictOf(caps, 3u, 7u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAlphaFillVerdictOf(caps, 3u, 8u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdAlphaFillVerdictOf(caps, 4u, 0u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdAlphaFillVerdictOf(caps, 0xffffffffu, 0u),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdAlphaFillVerdictOf(0u, 0u, 0u), (unsigned)HD_STATE_OK);
   for (uint32_t m = 1u; m <= 3u; ++m)
      CHECK_EQ(HdAlphaFillVerdictOf(0u, m, 0u), (unsigned)HD_STATE_NOT_REPORTED);
   CHECK_EQ(HdAlphaFillVerdictOf(0u, 4u, 0u), (unsigned)HD_STATE_BAD_VALUE);

   /* 收缩：本驱动不报 CONSTRICTION。不启用时收（取值不看）；启用时一律
    * not-reported。设备报了 CONSTRICTION 时启用的尺寸要非空且不超过上限。 */
   CHECK((caps & HD_FEATURE_CONSTRICTION) == 0u);
   CHECK_EQ(HdConstrictionVerdictOf(caps, false, 0, 0), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdConstrictionVerdictOf(caps, false, -1, 240), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdConstrictionVerdictOf(caps, true, 320, 240),
            (unsigned)HD_STATE_NOT_REPORTED);
   CHECK_EQ(HdConstrictionVerdictOf(caps, true, 0, 240),
            (unsigned)HD_STATE_NOT_REPORTED);
   const uint32_t with_constriction = caps | HD_FEATURE_CONSTRICTION;
   CHECK_EQ(HdConstrictionVerdictOf(with_constriction, true, 320, 240),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdConstrictionVerdictOf(with_constriction, true, HD_MAX_EXTENT,
                                    HD_MAX_EXTENT), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdConstrictionVerdictOf(with_constriction, true, 0, 240),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdConstrictionVerdictOf(with_constriction, true, 320, 0),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdConstrictionVerdictOf(with_constriction, true, -1, 240),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdConstrictionVerdictOf(with_constriction, true, HD_MAX_EXTENT + 1,
                                    240), (unsigned)HD_STATE_BAD_VALUE);

   /* 帧格式：0、1、2 三档，其余不受理。 */
   for (uint32_t v = 0; v <= 2u; ++v)
      CHECK_EQ(HdFrameFormatVerdictOf(v), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFrameFormatVerdictOf(3u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdFrameFormatVerdictOf(0xffffffffu), (unsigned)HD_STATE_BAD_VALUE);

   /* 输出速率：三档都收；自定时两个项都要非 0。 */
   CHECK_EQ(HdOutputRateVerdictOf(0u, 0u, 0u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdOutputRateVerdictOf(1u, 0u, 0u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdOutputRateVerdictOf(2u, 30000u, 1001u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdOutputRateVerdictOf(2u, 0u, 1001u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdOutputRateVerdictOf(2u, 30000u, 0u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdOutputRateVerdictOf(3u, 0u, 0u), (unsigned)HD_STATE_BAD_VALUE);

   /* 平面 alpha：不启用时取值不看；启用时在 0～1。 */
   CHECK_EQ(HdAlphaVerdictOf(false, -5.0f), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAlphaVerdictOf(true, 0.0f), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAlphaVerdictOf(true, 0.5f), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAlphaVerdictOf(true, 1.0f), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAlphaVerdictOf(true, -0.1f), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdAlphaVerdictOf(true, 1.1f), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdAlphaVerdictOf(true, nan_value), (unsigned)HD_STATE_BAD_VALUE);

   /* 调色板：项数上限 256；项数非 0 时指针非空。 */
   CHECK_EQ(HdPaletteVerdictOf(0u, false), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdPaletteVerdictOf(1u, true), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdPaletteVerdictOf(HD_PALETTE_ENTRIES, true),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdPaletteVerdictOf(HD_PALETTE_ENTRIES + 1u, true),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdPaletteVerdictOf(1u, false), (unsigned)HD_STATE_BAD_VALUE);

   /* 调色板各项的 alpha：本驱动不报 ALPHA_PALETTE。全部 0xFF 的收；有一项
    * alpha 是 0x80 的回 not-reported 并给出项号；报了 ALPHA_PALETTE 时同一张照收。
    * 项数为 0 或指针为空不看各项。 */
   CHECK((caps & HD_FEATURE_ALPHA_PALETTE) == 0u);
   const uint32_t opaque_palette[4] = { 0xFF000000u, 0xFFFFFFFFu, 0xFF108080u,
                                        0xFFEB8080u };
   const uint32_t mixed_palette[4] = { 0xFF000000u, 0xFFFFFFFFu, 0x80108080u,
                                       0x00EB8080u };
   uint32_t bad = 99u;
   CHECK_EQ(HdPaletteAlphaVerdictOf(caps, opaque_palette, 4u, &bad),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(bad, 0u);
   CHECK_EQ(HdPaletteAlphaVerdictOf(caps, mixed_palette, 4u, &bad),
            (unsigned)HD_STATE_NOT_REPORTED);
   CHECK_EQ(bad, 2u);
   CHECK_EQ(HdPaletteAlphaVerdictOf(caps, mixed_palette, 2u, &bad),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdPaletteAlphaVerdictOf(caps | HD_FEATURE_ALPHA_PALETTE, mixed_palette,
                                    4u, &bad), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdPaletteAlphaVerdictOf(caps, mixed_palette, 0u, &bad),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdPaletteAlphaVerdictOf(caps, NULL, 4u, &bad), (unsigned)HD_STATE_OK);

   /* 亮度键：本驱动不报 LUMA_KEY。不启用时收（取值不看）；启用时一律
    * not-reported。设备报了 LUMA_KEY 时下界不大于上界、两者在 0～1。 */
   CHECK((caps & HD_FEATURE_LUMA_KEY) == 0u);
   CHECK_EQ(HdLumaKeyVerdictOf(caps, false, 1.0f, 0.0f), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdLumaKeyVerdictOf(caps, true, 0.0f, 1.0f),
            (unsigned)HD_STATE_NOT_REPORTED);
   CHECK_EQ(HdLumaKeyVerdictOf(caps, true, 0.8f, 0.2f),
            (unsigned)HD_STATE_NOT_REPORTED);
   const uint32_t with_luma = caps | HD_FEATURE_LUMA_KEY;
   CHECK_EQ(HdLumaKeyVerdictOf(with_luma, true, 0.0f, 1.0f), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdLumaKeyVerdictOf(with_luma, true, 0.5f, 0.5f), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdLumaKeyVerdictOf(with_luma, true, 0.8f, 0.2f),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdLumaKeyVerdictOf(with_luma, true, -0.1f, 1.0f),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdLumaKeyVerdictOf(with_luma, true, 0.0f, 1.1f),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdLumaKeyVerdictOf(with_luma, true, nan_value, 1.0f),
            (unsigned)HD_STATE_BAD_VALUE);

   /* 像素宽高比：不启用时收；启用时两个比式的分子与分母都非 0。 */
   CHECK_EQ(HdAspectRatioVerdictOf(false, 0u, 0u, 0u, 0u),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAspectRatioVerdictOf(true, 1u, 1u, 1u, 1u),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAspectRatioVerdictOf(true, 4u, 3u, 16u, 9u),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdAspectRatioVerdictOf(true, 0u, 1u, 1u, 1u),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdAspectRatioVerdictOf(true, 1u, 0u, 1u, 1u),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdAspectRatioVerdictOf(true, 1u, 1u, 1u, 0u),
            (unsigned)HD_STATE_BAD_VALUE);

   /* 旋转：四档都收，其余不受理。 */
   for (uint32_t v = 0; v <= 3u; ++v)
      CHECK_EQ(HdRotationVerdictOf(true, v), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdRotationVerdictOf(false, 4u), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdRotationVerdictOf(true, 4u), (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdRotationVerdictOf(true, 0xffffffffu),
            (unsigned)HD_STATE_BAD_VALUE);

   /* 七个滤镜：前四个按能力表报的范围核取值（亮度 -128～128、对比度 0～256、
    * 色调 -180～180、饱和度 0～256，乘数 1/128 与 1）；不报的三种取值照收。 */
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_BRIGHTNESS, true, 0), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_BRIGHTNESS, true, 128), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_BRIGHTNESS, true, -128), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_BRIGHTNESS, true, 129),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_BRIGHTNESS, true, -129),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_BRIGHTNESS, false, 129),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_CONTRAST, true, 0), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_CONTRAST, true, 256), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_CONTRAST, true, 257),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_HUE, true, -180), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_HUE, true, 180), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_HUE, true, 181),
            (unsigned)HD_STATE_BAD_VALUE);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_SATURATION, true, 0), (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_SATURATION, true, 256),
            (unsigned)HD_STATE_OK);
   CHECK_EQ(HdFilterVerdictOf(HD_FILTER_SATURATION, true, 257),
            (unsigned)HD_STATE_BAD_VALUE);

   /* 级数换算：两边的级数乘各自的乘数是同一个实际取值。亮度 ±128（±1.0）换成
    * ±100、64（0.5）换成 50、1（1/128）换成最近的 1；对比度与饱和度的缺省 128
    * 换成绘制层的缺省 100、256 换成 200；色调两边乘数都是 1，不变。 */
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_BRIGHTNESS, 128), 100);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_BRIGHTNESS, -128), -100);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_BRIGHTNESS, 64), 50);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_BRIGHTNESS, 1), 1);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_BRIGHTNESS, 0), 0);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_CONTRAST, 128), d3d10umd_vidvp::GetFilterRange(1).def);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_CONTRAST, 256), 200);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_HUE, -180), -180);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_HUE, 37), 37);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_SATURATION, 128), d3d10umd_vidvp::GetFilterRange(3).def);
   CHECK_EQ(HdFilterLevelToDraw(HD_FILTER_SATURATION, 192), 150);
   for (uint32_t f = 4u; f < HD_FILTER_COUNT; ++f) {
      CHECK_EQ(HdFilterVerdictOf(f, true, -1000000), (unsigned)HD_STATE_OK);
      CHECK_EQ(HdFilterVerdictOf(f, true, 1000000), (unsigned)HD_STATE_OK);
   }

   /* Private 状态与枚举外的值各有一类结论，原因短词与别的类不同。 */
   CHECK(strcmp(HdStateVerdictName(HD_STATE_PRIVATE), "private") == 0);
   CHECK(strcmp(HdStateVerdictName(HD_STATE_UNKNOWN_STATE), "state") == 0);
   CHECK(strcmp(HdStateVerdictName(HD_STATE_BAD_SIZE), "bad-size") == 0);
   CHECK(strcmp(HdStateVerdictName(HD_STATE_BAD_VALUE), "value") == 0);
   CHECK(strcmp(HdStateVerdictName(HD_STATE_OK), "ok") == 0);
   CHECK(strcmp(HdStateVerdictName(HD_STATE_NOT_REPORTED), "not-reported") == 0);
   for (unsigned i = 0; i < (unsigned)HD_STATE_VERDICT_COUNT; ++i) {
      for (unsigned j = i + 1; j < (unsigned)HD_STATE_VERDICT_COUNT; ++j)
         CHECK(strcmp(HdStateVerdictName(i), HdStateVerdictName(j)) != 0);
   }
   CHECK_EQ(HD_STATE_VERDICT_COUNT, 6u);

   /* 返回码只有三种：S_OK、E_INVALIDARG、E_OUTOFMEMORY；每个状态的结论都映到
    * 这三种之一，只有通过是 S_OK。 */
   CHECK_EQ(HdHrValue(HD_HR_OK), 0x00000000u);
   CHECK_EQ(HdHrValue(HD_HR_INVALIDARG), 0x80070057u);
   CHECK_EQ(HdHrValue(HD_HR_OUTOFMEMORY), 0x8007000eu);
   CHECK(HdHrValue(HD_HR_OK) != HdHrValue(HD_HR_INVALIDARG));
   CHECK(HdHrValue(HD_HR_INVALIDARG) != HdHrValue(HD_HR_OUTOFMEMORY));
   CHECK(HdHrValue(HD_HR_OK) != HdHrValue(HD_HR_OUTOFMEMORY));
   CHECK_EQ(HD_HR_COUNT, 3u);
   for (unsigned v = 0; v < (unsigned)HD_STATE_VERDICT_COUNT; ++v) {
      const unsigned hr = HdStateHrOf(v);
      CHECK(hr == (unsigned)HD_HR_OK || hr == (unsigned)HD_HR_INVALIDARG ||
            hr == (unsigned)HD_HR_OUTOFMEMORY);
      CHECK_EQ(hr == (unsigned)HD_HR_OK, v == (unsigned)HD_STATE_OK);
   }
}

/* 27. DXVA-HD 的状态到绘制层处理状态的换算：blt 状态与一路流状态换成
 *     OutputState / StreamState，与 DXVA2 一侧同一组参数算出的处理状态逐字段
 *     相同（YCbCr 背景与 DXVA2 的 AYUV 同一颜色逐字段相同）；
 *     缺省的背景色不透明；输入与输出格式的判据。 */
static void
test_dxvahd_blt(void)
{
   using namespace d3d10umd_vidvp;

   /* blt 状态的缺省值：目标矩形不启用、背景色黑色不透明、颜色空间全 0、
    * alpha 填充不透明、收缩不启用。应用未设 BACKGROUND_COLOR 时背景不透明。 */
   HdBltState blt;
   HdInitBltState(&blt);
   CHECK(!blt.target_rect_enable);
   CHECK(!blt.background_ycbcr);
   CHECK(blt.background[0] == 0.0f);
   CHECK(blt.background[1] == 0.0f);
   CHECK(blt.background[2] == 0.0f);
   CHECK(blt.background[3] == 1.0f);
   CHECK_EQ(blt.output_color_space, 0u);
   CHECK_EQ(blt.alpha_fill_mode, (uint32_t)kAlphaFillOpaque);
   CHECK_EQ(blt.alpha_fill_stream, 0u);
   CHECK(!blt.constriction_enable);

   /* 流状态的缺省值：逐行、正常速率、矩形与 alpha 不启用、四个滤镜取范围的
    * 缺省值、旋转恒等，与 InitStreamState 同一组。 */
   HdStreamState st;
   HdInitStreamState(&st);
   StreamState ref;
   InitStreamState(&ref);
   CHECK_EQ(st.frame_format, ref.frame_format);
   CHECK_EQ(st.output_rate, ref.output_rate);
   CHECK(st.alpha == ref.alpha);
   CHECK(st.luma_upper == ref.luma_upper);
   CHECK_EQ(st.rotation, ref.rotation);
   CHECK_EQ(st.source_aspect_num, ref.source_aspect.numerator);
   CHECK_EQ(st.source_aspect_den, ref.source_aspect.denominator);
   CHECK_EQ(st.dest_aspect_num, ref.dest_aspect.numerator);
   CHECK_EQ(st.dest_aspect_den, ref.dest_aspect.denominator);
   for (uint32_t f = 0; f < 4u; ++f) {
      CHECK_EQ(st.filter_level[f], d3d10umd_d9vcaps::HdFilterRangeOf(f).default_value);
      CHECK_EQ(HdFilterLevelToDraw(f, st.filter_level[f]), ref.filters[f].level);
   }

   /* 应用未设 BACKGROUND_COLOR 时背景不透明：缺省的 blt 状态换出的输出状态是
    * 黑色不透明，与 D3D11 一侧未设背景色时的 ResolveBackgroundColor 同值。 */
   {
      HdBltState b;
      HdInitBltState(&b);
      OutputState out;
      InitOutputState(&out);
      HdOutputStateOf(b, &out);
      CHECK(out.background_valid);
      CHECK(!out.background_ycbcr);
      CHECK(out.background_color.r == 0.0f);
      CHECK(out.background_color.g == 0.0f);
      CHECK(out.background_color.b == 0.0f);
      CHECK(out.background_color.a == 1.0f);
      const Color bg = ResolveBackgroundColor(out);
      CHECK(bg.r == 0.0f);
      CHECK(bg.g == 0.0f);
      CHECK(bg.b == 0.0f);
      CHECK(bg.a == 1.0f);
      /* 缺省的 alpha 填充是不透明：输出 alpha 写 1.0。 */
      StreamState streams[kMaxStreams];
      for (uint32_t i = 0; i < (uint32_t)kMaxStreams; ++i)
         InitStreamState(&streams[i]);
      const AlphaPlan plan = ResolveAlphaFill(out, streams);
      CHECK(plan.valid);
      CHECK_EQ(plan.mode, (uint32_t)kAlphaFillOpaque);
      CHECK(plan.write_alpha);
      CHECK(plan.alpha == 1.0f);
   }

   /* blt 状态换成输出状态：目标矩形、背景色、颜色空间、alpha 填充与收缩逐字段
    * 写进处理状态，其余字段保持 InitOutputState 的缺省值。 */
   {
      HdBltState b;
      HdInitBltState(&b);
      b.target_rect_enable = true;
      b.target_rect = MakeRect(0, 0, 640, 480);
      b.background_ycbcr = false;
      b.background[0] = 0.25f;
      b.background[1] = 0.5f;
      b.background[2] = 0.75f;
      b.background[3] = 0.5f;
      b.output_color_space = MakeColorSpace11(0u, 1u, 0u, 0u, 2u).bits;
      b.alpha_fill_mode = (uint32_t)kAlphaFillBackground;
      b.alpha_fill_stream = 0u;
      b.constriction_enable = true;
      b.constriction_width = 320u;
      b.constriction_height = 240u;

      OutputState out;
      InitOutputState(&out);
      HdOutputStateOf(b, &out);

      CHECK(out.target_rect_enable);
      CHECK_EQ(out.target_rect.left, 0);
      CHECK_EQ(out.target_rect.right, 640);
      CHECK_EQ(out.target_rect.bottom, 480);
      CHECK(out.background_valid);
      CHECK(!out.background_ycbcr);
      CHECK(out.background_color.r == 0.25f);
      CHECK(out.background_color.g == 0.5f);
      CHECK(out.background_color.b == 0.75f);
      CHECK(out.background_color.a == 0.5f);
      CHECK_EQ(out.color_space, MakeColorSpace11(0u, 1u, 0u, 0u, 2u).bits);
      CHECK_EQ(out.alpha_fill_mode, (uint32_t)kAlphaFillBackground);
      CHECK_EQ(out.alpha_fill_stream, 0u);
      CHECK(out.constriction_enable);
      CHECK_EQ(out.constriction_width, 320u);
      CHECK_EQ(out.constriction_height, 240u);
      /* 两版颜色空间之外的字段不写：2.0 的色彩空间与立体保持缺省。 */
      CHECK_EQ(out.color_space1, (uint32_t)kDxgiColorSpaceRgbFullG22NoneP709);
      CHECK(!out.stereo_enable);
   }

   /* 与 DXVA2 一侧同一组参数算出的输出状态逐字段相同：DXVA2 的扩展格式
    * （BT.709、全范围）与 DXVA-HD 的颜色空间字是同一套位布局，背景色都是
    * 0～1 的浮点，alpha 填充的模式同值。 */
   {
      /* DXVA2：D3D9VideoProcessBlt 的换算（D3D9VideoProcess.cpp）。 */
      OutputState dv;
      InitOutputState(&dv);
      dv.color_space = VpExtColorSpaceOf((1u << 15) | (1u << 12)).color_space11;
      dv.target_rect_enable = true;
      dv.target_rect = VpRectOf(16, 16, 624, 464);
      dv.background_valid = true;
      dv.background_ycbcr = false;
      dv.background_color.r = 0.25f;
      dv.background_color.g = 0.5f;
      dv.background_color.b = 0.75f;
      dv.alpha_fill_mode = kAlphaFillBackground;
      dv.background_color.a = ClampAlpha(VpFixedToFloat(32768));

      /* DXVA-HD：同一组参数的 blt 状态。 */
      HdBltState b;
      HdInitBltState(&b);
      b.target_rect_enable = true;
      b.target_rect = VpRectOf(16, 16, 624, 464);
      b.background_ycbcr = false;
      b.background[0] = 0.25f;
      b.background[1] = 0.5f;
      b.background[2] = 0.75f;
      b.background[3] = ClampAlpha(VpFixedToFloat(32768));
      b.output_color_space = MakeColorSpace11(0u, 0u, 1u, 0u, 2u).bits;
      b.alpha_fill_mode = (uint32_t)kAlphaFillBackground;

      OutputState hd;
      InitOutputState(&hd);
      HdOutputStateOf(b, &hd);

      CHECK_EQ(hd.target_rect_enable, dv.target_rect_enable);
      CHECK_EQ(hd.target_rect.left, dv.target_rect.left);
      CHECK_EQ(hd.target_rect.top, dv.target_rect.top);
      CHECK_EQ(hd.target_rect.right, dv.target_rect.right);
      CHECK_EQ(hd.target_rect.bottom, dv.target_rect.bottom);
      CHECK_EQ(hd.background_ycbcr, dv.background_ycbcr);
      CHECK(hd.background_color.r == dv.background_color.r);
      CHECK(hd.background_color.g == dv.background_color.g);
      CHECK(hd.background_color.b == dv.background_color.b);
      CHECK(hd.background_color.a == dv.background_color.a);
      CHECK_EQ(hd.color_space, dv.color_space);
      CHECK_EQ(hd.alpha_fill_mode, dv.alpha_fill_mode);
      CHECK_EQ(hd.alpha_fill_stream, dv.alpha_fill_stream);
      CHECK_EQ(hd.constriction_enable, dv.constriction_enable);

      /* 同一份字交给绘制层的同一份对照：矩阵与范围相同。 */
      ColorSpace11 raw;
      raw.bits = hd.color_space;
      const VlColorSpace hd_map = MapColorSpace11(raw, DxgiB8G8R8A8Unorm);
      raw.bits = dv.color_space;
      const VlColorSpace dv_map = MapColorSpace11(raw, DxgiB8G8R8A8Unorm);
      CHECK(hd_map.valid);
      CHECK_EQ(hd_map.matrix, dv_map.matrix);
      CHECK_EQ(hd_map.range, dv_map.range);

      /* alpha 填充：同一模式与同一背景 alpha 算出同一份计划。 */
      StreamState streams[kMaxStreams];
      for (uint32_t i = 0; i < (uint32_t)kMaxStreams; ++i)
         InitStreamState(&streams[i]);
      const AlphaPlan hd_plan = ResolveAlphaFill(hd, streams);
      const AlphaPlan dv_plan = ResolveAlphaFill(dv, streams);
      CHECK(hd_plan.valid);
      CHECK_EQ(hd_plan.valid, dv_plan.valid);
      CHECK_EQ(hd_plan.write_alpha, dv_plan.write_alpha);
      CHECK_EQ(hd_plan.mode, dv_plan.mode);
      CHECK(hd_plan.alpha == dv_plan.alpha);
   }

   /* YCbCr 背景与 DXVA2 AYUV16 同一颜色逐字段相同：两侧都按 0～1 交给绘制层
    * （DXVA2 一侧 16 位值除以 65535，D3D9VideoProcessBlt 的换算）。取 8 位视频
    * 黑在 16 位上的值 (Y, Cb, Cr) = (0x1000, 0x8000, 0x8000)：DXVA-HD 的程序给
    * 同一组 0～1 的浮点，绘制层收到的四个分量相同，色度在中点附近（黑色）。 */
   {
      const uint16_t y16 = 0x1000u, cb16 = 0x8000u, cr16 = 0x8000u;
      OutputState dv;
      InitOutputState(&dv);
      dv.background_valid = true;
      dv.background_ycbcr = true;
      dv.background_color.r = (float)y16 / 65535.0f;
      dv.background_color.g = (float)cb16 / 65535.0f;
      dv.background_color.b = (float)cr16 / 65535.0f;
      dv.background_color.a = 1.0f;

      HdBltState b;
      HdInitBltState(&b);
      b.background_ycbcr = true;
      b.background[0] = (float)y16 / 65535.0f;
      b.background[1] = (float)cb16 / 65535.0f;
      b.background[2] = (float)cr16 / 65535.0f;
      b.background[3] = 1.0f;
      CHECK_EQ(HdBackgroundColorVerdictOf(b.background[0], b.background[1],
                                          b.background[2], b.background[3]),
               (unsigned)HD_STATE_OK);

      OutputState hd;
      InitOutputState(&hd);
      HdOutputStateOf(b, &hd);

      CHECK(hd.background_ycbcr);
      CHECK(hd.background_color.r == dv.background_color.r);
      CHECK(hd.background_color.g == dv.background_color.g);
      CHECK(hd.background_color.b == dv.background_color.b);
      CHECK(hd.background_color.a == dv.background_color.a);
      /* 色度在中点：与 0.5 相差不到一个 16 位步长。 */
      CHECK(hd.background_color.g > 0.5f - 1.0f / 65535.0f &&
            hd.background_color.g < 0.5f + 1.0f / 65535.0f);

      /* 程序给 0.5（色度中点）时原样交出，不再被换成 1.0。 */
      b.background[1] = 0.5f;
      b.background[2] = 0.5f;
      InitOutputState(&hd);
      HdOutputStateOf(b, &hd);
      CHECK(hd.background_color.g == 0.5f);
      CHECK(hd.background_color.b == 0.5f);
   }

   /* 一路流状态换成输入状态：帧格式、颜色空间、两个矩形、平面 alpha、四项
    * 滤镜与旋转写进处理状态；输出速率、调色板、亮度键与像素宽高比不写。 */
   {
      HdStreamState s;
      HdInitStreamState(&s);
      s.frame_format = (uint32_t)kFrameFormatInterlacedTopFieldFirst;
      s.input_color_space = MakeColorSpace11(0u, 0u, 1u, 0u, 1u).bits;
      s.source_rect_enable = true;
      s.source_rect = MakeRect(0, 0, 320, 240);
      s.dest_rect_enable = true;
      s.dest_rect = MakeRect(0, 0, 640, 480);
      s.alpha_enable = true;
      s.alpha = 0.5f;
      s.rotation_enable = true;
      s.rotation = (uint32_t)kRotation90;
      s.filter_enable[0] = true;
      s.filter_level[0] = 64;    /* 亮度 0.5，绘制层 50 */
      s.filter_enable[1] = true;
      s.filter_level[1] = 192;   /* 对比度 1.5，绘制层 150 */
      s.output_rate = (uint32_t)kOutputRateHalf;
      s.output_rate_repeat = true;
      s.palette_count = 16u;
      s.luma_key_enable = true;
      s.luma_lower = 0.1f;
      s.luma_upper = 0.9f;
      s.aspect_ratio_enable = true;
      s.source_aspect_num = 4u;
      s.source_aspect_den = 3u;

      StreamState out;
      InitStreamState(&out);
      HdStreamStateOf(s, &out);

      CHECK_EQ(out.frame_format, (uint32_t)kFrameFormatInterlacedTopFieldFirst);
      CHECK_EQ(out.color_space, s.input_color_space);
      CHECK(out.source_rect_enable);
      CHECK_EQ(out.source_rect.right, 320);
      CHECK(out.dest_rect_enable);
      CHECK_EQ(out.dest_rect.right, 640);
      CHECK(out.alpha_enable);
      CHECK(out.alpha == 0.5f);
      CHECK(out.filters[0].enable);
      CHECK_EQ(out.filters[0].level, 50);
      CHECK(out.filters[1].enable);
      CHECK_EQ(out.filters[1].level, 150);
      CHECK(!out.filters[2].enable);
      CHECK_EQ(out.filters[2].level, GetFilterRange(2).def);
      CHECK(out.rotation_enable);
      CHECK_EQ(out.rotation, (uint32_t)kRotation90);
      /* 不参与绘制的四项不写进处理状态。 */
      CHECK_EQ(out.output_rate, (uint32_t)kOutputRateNormal);
      CHECK(!out.repeat_frame);
      CHECK_EQ(out.palette_count, 0u);
      CHECK(!out.luma_key_enable);
      CHECK(!out.pixel_aspect_enable);
   }

   /* 与 DXVA2 一侧同一组参数算出的输入状态逐字段相同：隔行顶场在前、BT.709
    * 限范围、320×240 的源与 640×480 的目标、平面 alpha 0.5、四项 ProcAmp 的
    * 中性取值不启用滤镜。 */
   {
      /* DXVA2：VpFrameFormatOf、VpExtColorSpaceOf、VpRectOf、VpFixedToFloat 与
       * VpProcAmpOf 的换算（D3D9VideoProcessBlt 的同一组）。 */
      StreamState dv;
      InitStreamState(&dv);
      dv.frame_format = VpFrameFormatOf(3u);
      dv.color_space = VpExtColorSpaceOf((1u << 15) | (2u << 12)).color_space11;
      dv.source_rect_enable = true;
      dv.source_rect = VpRectOf(0, 0, 320, 240);
      dv.dest_rect_enable = true;
      dv.dest_rect = VpRectOf(0, 0, 640, 480);
      dv.alpha_enable = true;
      dv.alpha = ClampAlpha(VpFixedToFloat(32768));
      ProcAmpFixed fixed;
      fixed.brightness = 0;
      fixed.contrast = 65536;
      fixed.hue = 0;
      fixed.saturation = 65536;
      const VpProcAmp procamp = VpProcAmpOf(fixed);
      if (procamp.brightness != 0)
         dv.filters[kFilterIndexBrightness] = { true, procamp.brightness };
      if (procamp.contrast != 100)
         dv.filters[kFilterIndexContrast] = { true, procamp.contrast };
      if (procamp.hue != 0)
         dv.filters[kFilterIndexHue] = { true, procamp.hue };
      if (procamp.saturation != 100)
         dv.filters[kFilterIndexSaturation] = { true, procamp.saturation };

      /* DXVA-HD：同一组参数的流状态。颜色空间字与 DXVA2 换算出的字同值，
       * 帧格式与 VpFrameFormatOf 的结论同值，滤镜的整数取值与 VpProcAmpOf
       * 的结论同值。 */
      HdStreamState s;
      HdInitStreamState(&s);
      s.frame_format = (uint32_t)kFrameFormatInterlacedTopFieldFirst;
      s.input_color_space = dv.color_space;
      s.source_rect_enable = true;
      s.source_rect = VpRectOf(0, 0, 320, 240);
      s.dest_rect_enable = true;
      s.dest_rect = VpRectOf(0, 0, 640, 480);
      s.alpha_enable = true;
      s.alpha = ClampAlpha(VpFixedToFloat(32768));
      /* DXVA-HD 的级数按 1/128 一级：绘制层的级数（0.01 一级）乘 128/100。 */
      s.filter_enable[kFilterIndexBrightness] = procamp.brightness != 0;
      s.filter_level[kFilterIndexBrightness] = procamp.brightness * 128 / 100;
      s.filter_enable[kFilterIndexContrast] = procamp.contrast != 100;
      s.filter_level[kFilterIndexContrast] = procamp.contrast * 128 / 100;
      s.filter_enable[kFilterIndexHue] = procamp.hue != 0;
      s.filter_level[kFilterIndexHue] = procamp.hue;
      s.filter_enable[kFilterIndexSaturation] = procamp.saturation != 100;
      s.filter_level[kFilterIndexSaturation] = procamp.saturation * 128 / 100;

      StreamState hd;
      InitStreamState(&hd);
      HdStreamStateOf(s, &hd);

      CHECK_EQ(hd.frame_format, dv.frame_format);
      CHECK_EQ(hd.color_space, dv.color_space);
      CHECK_EQ(hd.source_rect_enable, dv.source_rect_enable);
      CHECK_EQ(hd.source_rect.left, dv.source_rect.left);
      CHECK_EQ(hd.source_rect.right, dv.source_rect.right);
      CHECK_EQ(hd.source_rect.bottom, dv.source_rect.bottom);
      CHECK_EQ(hd.dest_rect_enable, dv.dest_rect_enable);
      CHECK_EQ(hd.dest_rect.right, dv.dest_rect.right);
      CHECK_EQ(hd.dest_rect.bottom, dv.dest_rect.bottom);
      CHECK_EQ(hd.alpha_enable, dv.alpha_enable);
      CHECK(hd.alpha == dv.alpha);
      for (uint32_t f = 0; f < 4u; ++f) {
         CHECK_EQ(hd.filters[f].enable, dv.filters[f].enable);
         CHECK_EQ(hd.filters[f].level, dv.filters[f].level);
      }
      /* 中性取值不启用滤镜：四项都是缺省的"不启用"。 */
      for (uint32_t f = 0; f < 4u; ++f)
         CHECK(!hd.filters[f].enable);

      /* 几何与去隔行：同一份状态算出同一份计划（DXVA2 的旋转恒等）。 */
      const LayerPlan hd_geom = PlanLayer(
         hd.source_rect_enable, hd.source_rect, 320, 240, hd.dest_rect_enable,
         hd.dest_rect, 640, 480, hd.rotation_enable, hd.rotation, false, false,
         false);
      const LayerPlan dv_geom = PlanLayer(
         dv.source_rect_enable, dv.source_rect, 320, 240, dv.dest_rect_enable,
         dv.dest_rect, 640, 480, dv.rotation_enable, dv.rotation, false, false,
         false);
      CHECK(hd_geom.valid);
      CHECK_EQ(hd_geom.valid, dv_geom.valid);
      CHECK_EQ(hd_geom.draw, dv_geom.draw);
      CHECK_EQ(hd_geom.src.left, dv_geom.src.left);
      CHECK_EQ(hd_geom.src.right, dv_geom.src.right);
      CHECK_EQ(hd_geom.dst.right, dv_geom.dst.right);
      CHECK_EQ(hd_geom.rotation, dv_geom.rotation);

      const DeinterlacePlan hd_deint =
         ResolveDeinterlace(hd.frame_format, 0u, 0u);
      const DeinterlacePlan dv_deint =
         ResolveDeinterlace(dv.frame_format, 0u, 0u);
      CHECK(hd_deint.valid);
      CHECK_EQ(hd_deint.mode, dv_deint.mode);
      CHECK_EQ(hd_deint.interlaced, dv_deint.interlaced);
   }

   /* 输入与输出格式的判据：能力表报的六种输入与两种输出，其余不受理。 */
   CHECK(HdInputFormatAccepted(FMT_NV12));
   CHECK(HdInputFormatAccepted(FMT_P010));
   CHECK(HdInputFormatAccepted(FMT_YUY2));
   CHECK(HdInputFormatAccepted(FMT_AYUV));
   CHECK(HdInputFormatAccepted(d3d10umd_d9caps::FMT_A8R8G8B8));
   CHECK(HdInputFormatAccepted(d3d10umd_d9caps::FMT_X8R8G8B8));
   CHECK(!HdInputFormatAccepted(d3d10umd_d9caps::FMT_A8B8G8R8));
   CHECK(!HdInputFormatAccepted(d3d10umd_d9caps::FMT_A2B10G10R10));
   CHECK(!HdInputFormatAccepted(0u));
   CHECK(HdOutputFormatAccepted(d3d10umd_d9caps::FMT_A8R8G8B8));
   CHECK(HdOutputFormatAccepted(d3d10umd_d9caps::FMT_X8R8G8B8));
   CHECK(HdOutputFormatAccepted(FMT_NV12));
   CHECK(HdOutputFormatAccepted(d3d10umd_d9caps::FMT_A8B8G8R8));
   CHECK(HdOutputFormatAccepted(d3d10umd_d9caps::FMT_A2B10G10R10));
   CHECK(HdOutputFormatAccepted(d3d10umd_d9caps::FMT_A16B16G16R16F));
   CHECK(!HdOutputFormatAccepted(FMT_P010));
   CHECK(!HdOutputFormatAccepted(FMT_YUY2));
   CHECK(!HdOutputFormatAccepted(0u));
   /* 六种输入与六种输出与能力表的项数一致。 */
   CHECK_EQ(d3d10umd_d9vcaps::HdInputFormatCount(), 6u);
   CHECK_EQ(d3d10umd_d9vcaps::HdOutputFormatCount(), 6u);
}

/* 28. 视频格式表面的通用 Blt 与 ColorFill：ColorFill 的填充值按 BT.601 限范围
 *     换算、按格式的通道次序排；Blt 只收同格式、不缩放、对齐子采样的拷贝。
 *     ColorFill 的输入取不透明的黑与白、Wine 的 yuv_layout_test 交给 ColorFill
 *     的一个值（0x00EB8080，按 YUV 打包，本驱动按 RGB 解释）与半透明的值。 */
static void
test_video_blt_and_fill(void)
{
   using d3d10umd_d9vcaps::FMT_NV12;
   using d3d10umd_d9vcaps::FMT_P010;
   using d3d10umd_d9vcaps::FMT_YUY2;
   using d3d10umd_d9vcaps::FMT_AYUV;
   uint8_t b[8];

   /* 黑：Y 16、Cb 128、Cr 128；白：Y 235，色度 128。 */
   memset(b, 0xCC, sizeof b);
   CHECK_EQ(VideoFillPattern(FMT_NV12, 0u, 0xFF000000u, b), 1u);
   CHECK_EQ(b[0], 16u);
   CHECK_EQ(VideoFillPattern(FMT_NV12, 1u, 0xFF000000u, b), 2u);
   CHECK(b[0] == 128u && b[1] == 128u);
   CHECK_EQ(VideoFillPattern(FMT_NV12, 0u, 0xFFFFFFFFu, b), 1u);
   CHECK_EQ(b[0], 235u);
   CHECK_EQ(VideoFillPattern(FMT_NV12, 2u, 0xFFFFFFFFu, b), 0u);

   /* 红（BT.601 限范围）：Y 81、Cb 90、Cr 240。 */
   CHECK_EQ(VideoFillPattern(FMT_NV12, 0u, 0xFFFF0000u, b), 1u);
   CHECK(b[0] >= 81u && b[0] <= 82u);
   CHECK_EQ(VideoFillPattern(FMT_NV12, 1u, 0xFFFF0000u, b), 2u);
   CHECK(b[0] >= 90u && b[0] <= 91u);
   CHECK(b[1] >= 239u && b[1] <= 240u);

   /* P010：10 位在高位，黑的 Y 是 64 << 6、白的 Y 是 940 << 6，色度 512 << 6。 */
   CHECK_EQ(VideoFillPattern(FMT_P010, 0u, 0xFF000000u, b), 2u);
   CHECK_EQ((unsigned)(b[0] | (b[1] << 8)), 64u << 6);
   CHECK_EQ(VideoFillPattern(FMT_P010, 0u, 0xFFFFFFFFu, b), 2u);
   CHECK_EQ((unsigned)(b[0] | (b[1] << 8)), 940u << 6);
   CHECK_EQ(VideoFillPattern(FMT_P010, 1u, 0xFFFFFFFFu, b), 4u);
   CHECK_EQ((unsigned)(b[0] | (b[1] << 8)), 512u << 6);
   CHECK_EQ((unsigned)(b[2] | (b[3] << 8)), 512u << 6);

   /* YUY2 一个纹素是 Y0 U Y1 V；AYUV 是 V U Y A，A 取 D3DCOLOR 的 alpha。 */
   CHECK_EQ(VideoFillPattern(FMT_YUY2, 0u, 0xFFFFFFFFu, b), 4u);
   CHECK(b[0] == 235u && b[1] == 128u && b[2] == 235u && b[3] == 128u);
   CHECK_EQ(VideoFillPattern(FMT_YUY2, 1u, 0xFFFFFFFFu, b), 0u);
   CHECK_EQ(VideoFillPattern(FMT_AYUV, 0u, 0x80FF0000u, b), 4u);
   CHECK(b[0] >= 239u && b[1] >= 90u && b[1] <= 91u && b[2] >= 81u && b[2] <= 82u);
   CHECK_EQ(b[3], 0x80u);
   CHECK_EQ(VideoFillPattern(FMT_AYUV, 0u, 0x00EB8080u, b), 4u);
   CHECK_EQ(b[3], 0x00u);
   CHECK_EQ(VideoFillPattern(d3d10umd_d9caps::FMT_A8R8G8B8, 0u, 0xFFFFFFFFu, b), 0u);
   CHECK_EQ(VideoFillPattern(0u, 0u, 0u, b), 0u);

   /* Blt：两端 NV12 320×240、同一矩形 → 收；缩放、跨格式、一端是 RGB、矩形越界
    * 或落在奇数位置 → 按原因拒绝。YUY2 只要求 x 与宽为偶数。 */
   VideoBltSide s;
   s.video = true;
   s.format = FMT_NV12;
   s.width = 320u;
   s.height = 240u;
   s.rect[0] = 0; s.rect[1] = 0; s.rect[2] = 320; s.rect[3] = 240;
   VideoBltSide d = s;
   CHECK_EQ(VideoBltVerdictOf(s, d), (unsigned)VIDEO_BLT_OK);
   d.rect[0] = 16; d.rect[1] = 8; d.rect[2] = 336; d.rect[3] = 248;
   d.width = 640u; d.height = 480u;
   CHECK_EQ(VideoBltVerdictOf(s, d), (unsigned)VIDEO_BLT_OK);
   d = s;
   d.rect[2] = 160;
   CHECK_EQ(VideoBltVerdictOf(s, d), (unsigned)VIDEO_BLT_STRETCH);
   d = s;
   d.video = false;
   d.format = d3d10umd_d9caps::FMT_X8R8G8B8;
   CHECK_EQ(VideoBltVerdictOf(s, d), (unsigned)VIDEO_BLT_PAIR);
   CHECK_EQ(VideoBltVerdictOf(d, s), (unsigned)VIDEO_BLT_PAIR);
   d = s;
   d.format = FMT_P010;
   CHECK_EQ(VideoBltVerdictOf(s, d), (unsigned)VIDEO_BLT_FORMAT);
   d = s;
   d.rect[0] = 1; d.rect[2] = 321; d.width = 640u;
   CHECK_EQ(VideoBltVerdictOf(s, d), (unsigned)VIDEO_BLT_RECT);
   d = s;
   d.rect[1] = 2; d.rect[3] = 242;
   CHECK_EQ(VideoBltVerdictOf(s, d), (unsigned)VIDEO_BLT_RECT);
   VideoBltSide y = s;
   y.format = FMT_YUY2;
   VideoBltSide y2 = y;
   y.rect[1] = 1; y.rect[3] = 101; y.rect[0] = 2; y.rect[2] = 102;
   y2.rect[1] = 3; y2.rect[3] = 103; y2.rect[0] = 0; y2.rect[2] = 100;
   CHECK_EQ(VideoBltVerdictOf(y, y2), (unsigned)VIDEO_BLT_OK);
   y2.rect[0] = 1; y2.rect[2] = 101;
   CHECK_EQ(VideoBltVerdictOf(y, y2), (unsigned)VIDEO_BLT_RECT);
   for (unsigned v = 0; v <= (unsigned)VIDEO_BLT_RECT; ++v)
      CHECK(VideoBltVerdictName(v)[0] != '\0');
}

/* 30. DXVA-HD 的隔行输入：两个处理器（0 逐行、1 bob）× 帧格式（逐行、顶场在前、
 *     底场在前）× 输出场号（0、1）× 参考帧（无、过去 1 帧、将来 1 帧、过去 1 帧与
 *     将来 0xFFFFFFFF 帧）。DXVA-HD、D3D11 与 D3D12 三个入口都经
 *     DeinterlaceRefFrames 把参考帧数换成交给公共层的值（D3D9VideoProcess.cpp 的
 *     VpPrepareLayer、VideoProcessorBlt.cpp、d3d12_video_vp_state.cpp），最后一组的
 *     两数直接相加回绕成 0，换算后仍按多帧去隔行拒绝。去隔行计划不因处理器的能力
 *     另行拒绝，只有逐行处理器画隔行帧时写一行 NOT-APPLIED。D3D11 唯一的一项速率
 *     转换报 bob，恒不写。 */
static void
test_dxvahd_interlaced(void)
{
   using namespace d3d10umd_vidvp;
   static const uint32_t formats[3] = {
      kFrameFormatProgressive, kFrameFormatInterlacedTopFieldFirst,
      kFrameFormatInterlacedBottomFieldFirst,
   };
   static const uint32_t refs[4][2] = {
      { 0u, 0u }, { 1u, 0u }, { 0u, 1u }, { 1u, 0xFFFFFFFFu },
   };
   const uint32_t d3d11_caps = GetRateConversionCaps().conversion_caps;

   /* 换算：有任一项参考帧为 1，都没有为 0；最后一组直接相加是 0。 */
   CHECK_EQ(DeinterlaceRefFrames(0u, 0u), 0u);
   CHECK_EQ(DeinterlaceRefFrames(1u, 0u), 1u);
   CHECK_EQ(DeinterlaceRefFrames(0u, 1u), 1u);
   CHECK_EQ(DeinterlaceRefFrames(0xFFFFFFFFu, 0xFFFFFFFFu), 1u);
   CHECK_EQ(DeinterlaceRefFrames(1u, 0xFFFFFFFFu), 1u);
   CHECK_EQ((uint32_t)(1u + 0xFFFFFFFFu), 0u);

   /* 两个处理器报的能力：逐行 0，bob 0x2（DXVAHDDDI_PROCESSOR_CAPS_DEINTERLACE_BOB）。 */
   CHECK_EQ(d3d10umd_d9vcaps::HdVpCapsOf(0u).processor_caps, 0u);
   CHECK_EQ(d3d10umd_d9vcaps::HdVpCapsOf(1u).processor_caps, 0x2u);
   CHECK_EQ(d3d11_caps, (uint32_t)kConversionBob);

   for (unsigned proc = 0; proc < 2u; ++proc) {
      const uint32_t caps = d3d10umd_d9vcaps::HdVpCapsOf(proc).processor_caps;
      for (unsigned f = 0; f < 3u; ++f) {
         for (uint32_t oi = 0; oi < 2u; ++oi) {
            for (unsigned r = 0; r < 4u; ++r) {
               const uint32_t past = refs[r][0], future = refs[r][1];
               const bool has_refs = past != 0u || future != 0u;
               /* 三个入口交公共层的是同一个换算值，计划因此逐项相同。 */
               const DeinterlacePlan hd = ResolveDeinterlace(
                  formats[f], oi, DeinterlaceRefFrames(past, future));

               /* 有参考帧一律拒绝；逐行帧只收场号 0；隔行帧收场号 0、1。 */
               const bool interlaced = formats[f] != kFrameFormatProgressive;
               const bool want_valid = !has_refs && (interlaced || oi == 0u);
               CHECK_EQ(hd.valid, want_valid);
               if (has_refs) {
                  CHECK_EQ(hd.status, (uint32_t)kDeinterlaceExtraFrames);
                  CHECK(!strcmp(DeinterlaceStatusName(hd.status), "ref-frames"));
               } else if (!want_valid) {
                  CHECK_EQ(hd.status, (uint32_t)kDeinterlaceBadOutputIndex);
                  CHECK(!strcmp(DeinterlaceStatusName(hd.status), "output-index"));
               }

               const bool not_applied = DeinterlaceBeyondCaps(hd, caps);
               CHECK_EQ(not_applied, proc == 0u && interlaced && want_valid);
               CHECK(!DeinterlaceBeyondCaps(hd, d3d11_caps));
            }
         }
      }
   }

   /* 隔行帧按 bob 取场：顶场在前 0 → 顶场、1 → 底场；底场在前相反。 */
   CHECK_EQ(ResolveDeinterlace(kFrameFormatInterlacedTopFieldFirst, 0u, 0u).mode,
            (uint32_t)kBltDeinterlaceBobTop);
   CHECK_EQ(ResolveDeinterlace(kFrameFormatInterlacedTopFieldFirst, 1u, 0u).mode,
            (uint32_t)kBltDeinterlaceBobBottom);
   CHECK_EQ(ResolveDeinterlace(kFrameFormatInterlacedBottomFieldFirst, 0u, 0u).mode,
            (uint32_t)kBltDeinterlaceBobBottom);
   CHECK_EQ(ResolveDeinterlace(kFrameFormatInterlacedBottomFieldFirst, 1u, 0u).mode,
            (uint32_t)kBltDeinterlaceBobTop);
   /* 能力位里只有帧率转换或逆电视电影、没有去隔行方式时同样写 NOT-APPLIED。 */
   const DeinterlacePlan tff =
      ResolveDeinterlace(kFrameFormatInterlacedTopFieldFirst, 0u, 0u);
   CHECK(DeinterlaceBeyondCaps(tff, kConversionFrameRateConversion));
   CHECK(DeinterlaceBeyondCaps(tff, kConversionInverseTelecine));
   CHECK(!DeinterlaceBeyondCaps(tff, kConversionBlend));
   CHECK(!DeinterlaceBeyondCaps(tff, kConversionAdaptive));
   CHECK(!DeinterlaceBeyondCaps(tff, kConversionMotionCompensation));

   /* 拒绝行的 reason= 按 DeinterlaceStatus 分三种，每种各有说明；帧格式不在三个
    * 值之内（例如 3）回 frame-format。 */
   CHECK_EQ(ResolveDeinterlace(3u, 0u, 0u).status,
            (uint32_t)kDeinterlaceBadFrameFormat);
   CHECK(!strcmp(DeinterlaceStatusName(kDeinterlaceBadFrameFormat), "frame-format"));
   CHECK(!strcmp(DeinterlaceStatusName(kDeinterlaceBadOutputIndex), "output-index"));
   CHECK(!strcmp(DeinterlaceStatusName(kDeinterlaceExtraFrames), "ref-frames"));
   CHECK(!strcmp(DeinterlaceStatusName(99u), "unknown"));
   CHECK(strcmp(DeinterlaceStatusText(kDeinterlaceBadFrameFormat),
                DeinterlaceStatusText(kDeinterlaceBadOutputIndex)) != 0);
   CHECK(strcmp(DeinterlaceStatusText(kDeinterlaceBadOutputIndex),
                DeinterlaceStatusText(kDeinterlaceExtraFrames)) != 0);
}

/* 一项适配器枚举的读数：luid 与适配器类型取开发板与来宾实测的行
 * （rk3588gpu-win/docs/virtualization/umd-guest/d3d/README.md 的 pv adapter scan 表），应答头按
 * 本驱动（'QKGR'）或别的驱动给。 */
static d3d10umd_policy::PvAdapterEntry
make_adapter(unsigned luid_low, unsigned type_value, bool render, bool display,
             unsigned magic)
{
   d3d10umd_policy::PvAdapterEntry e;
   memset(&e, 0, sizeof e);
   e.luid_high = 0u;
   e.luid_low = luid_low;
   e.type_nt = 0;
   e.type_value = type_value;
   e.render_supported = render;
   e.display_supported = display;
   e.priv_nt = 0;
   e.priv_magic = magic;
   return e;
}

/* 31. 设备一侧取视频读数的选法：枚举里有本驱动的显示侧、两台本驱动的渲染侧
 *     （LUID 不同，0xE08 读数不同）与一台别的驱动。设备建在第二台渲染侧上时，按
 *     建设备时拷入的 LUID（D3D9VideoCapsOfDevice 交给 D3D9VideoCapsAcquire）取到的
 *     是第二台，读数是第二台的；不带 LUID（改前设备一侧的做法）取到的是枚举次序
 *     的第一台渲染侧，读数是第一台的；LUID 不在枚举里时一台也不取。 */
static void
test_device_adapter_by_luid(void)
{
   using d3d10umd_policy::PV_ADAPTER_QKGR_MAGIC;
   const d3d10umd_policy::PvAdapterEntry list[4] = {
      /* [0] 本驱动的显示侧：luid 0001f471、type 0x10a、render=0（来宾实测行） */
      make_adapter(0x0001f471u, 0x10au, false, true, PV_ADAPTER_QKGR_MAGIC),
      /* [1] 本驱动的渲染侧甲：luid 0042a1f1、type 0x10b（宿主实测行） */
      make_adapter(0x0042a1f1u, 0x10bu, true, true, PV_ADAPTER_QKGR_MAGIC),
      /* [2] 别的驱动：luid 0001f52a、应答魔数 2（来宾实测行） */
      make_adapter(0x0001f52au, 0x105u, true, false, 2u),
      /* [3] 本驱动的渲染侧乙：luid 0001f619、type 0x181（来宾实测行） */
      make_adapter(0x0001f619u, 0x181u, true, false, PV_ADAPTER_QKGR_MAGIC),
   };
   /* 两台渲染侧的 0xE08 出参（版本 1，64 字节）：甲 6 个节点、视频开；乙 7 个
    * 节点、视频关。 */
   const d3d10umd_vidcaps::VideoState e08[4] = {
      d3d10umd_vidcaps::VideoStateFromE08(false, 0u, 0u, 0u, 0u, 0u, 0u),
      d3d10umd_vidcaps::VideoStateFromE08(true, 64u, 1u, 6u, 1u, 1u, 64u),
      d3d10umd_vidcaps::VideoStateFromE08(false, 0u, 0u, 0u, 0u, 0u, 0u),
      d3d10umd_vidcaps::VideoStateFromE08(true, 64u, 1u, 7u, 0u, 1u, 64u),
   };

   CHECK_EQ(d3d10umd_policy::ClassifyPvAdapterEntry(list[0]),
            (unsigned)d3d10umd_policy::PV_ENTRY_OURS_DISPLAY);
   CHECK_EQ(d3d10umd_policy::ClassifyPvAdapterEntry(list[1]),
            (unsigned)d3d10umd_policy::PV_ENTRY_OURS);
   CHECK_EQ(d3d10umd_policy::ClassifyPvAdapterEntry(list[2]),
            (unsigned)d3d10umd_policy::PV_ENTRY_NOT_OURS);
   CHECK_EQ(d3d10umd_policy::ClassifyPvAdapterEntry(list[3]),
            (unsigned)d3d10umd_policy::PV_ENTRY_OURS);

   /* 设备建在乙上：建设备时从适配器拷入的三个字段。 */
   AdapterPvLuid device_luid;
   device_luid.valid = true;
   device_luid.high = list[3].luid_high;
   device_luid.low = list[3].luid_low;
   const unsigned on_b = AdapterPvPickIndex(list, 4u, device_luid);
   CHECK_EQ(on_b, 3u);
   CHECK_EQ(e08[on_b].Nodes, 7u);
   CHECK_EQ(e08[on_b].VideoEnable, 0u);

   /* 设备建在甲上。 */
   device_luid.high = list[1].luid_high;
   device_luid.low = list[1].luid_low;
   const unsigned on_a = AdapterPvPickIndex(list, 4u, device_luid);
   CHECK_EQ(on_a, 1u);
   CHECK_EQ(e08[on_a].Nodes, 6u);
   CHECK_EQ(e08[on_a].VideoEnable, 1u);

   /* 不带 LUID：枚举次序的第一台渲染侧（显示侧跳过），即甲。 */
   AdapterPvLuid none;
   none.valid = false;
   none.high = 0u;
   none.low = 0u;
   CHECK_EQ(AdapterPvPickIndex(list, 4u, none), 1u);

   /* LUID 是显示侧或别的驱动的、或不在枚举里：一台也不取（回项数）。 */
   device_luid.high = 0u;
   device_luid.low = list[0].luid_low;
   CHECK_EQ(AdapterPvPickIndex(list, 4u, device_luid), 4u);
   device_luid.low = list[2].luid_low;
   CHECK_EQ(AdapterPvPickIndex(list, 4u, device_luid), 4u);
   device_luid.low = 0x12345678u;
   CHECK_EQ(AdapterPvPickIndex(list, 4u, device_luid), 4u);
   /* LUID 的高半不同也不取。 */
   device_luid.high = 1u;
   device_luid.low = list[3].luid_low;
   CHECK_EQ(AdapterPvPickIndex(list, 4u, device_luid), 4u);
   /* 空枚举。 */
   CHECK_EQ(AdapterPvPickIndex(list, 0u, none), 0u);
}

/* 第 32 组：样本数组里选当前帧与过去、将来帧（D3D9PickRefSamples）。
 * 示例 3 与示例 4 的样本值与时刻取 DXVA2 原文
 * [参考: ext-src/ms-win32-medfound/desktop-src/medfound/dxva-video-processing.md]：
 * 主流的样本按时间次序排在数组前部，缺的参考样本仍占数组位置并标 SampleUnknown
 * （0），子流排在主流之后。 */
static void
test_deint_pick()
{
   const int64_t t = 333667;
   const int64_t t_next = 667334;
   const int64_t t_after = 1001001;
   D3D9DeintPick p;

   /* 示例 3：三样本 [T−1, T, T+1]（Start 0、333667、667334），target = T。 */
   {
      const D3D9SampleView s[3] = {
         { 3u, 0, t }, { 3u, t, t_next }, { 3u, t_next, t_after },
      };

      p = D3D9PickRefSamples(s, 3u, t);
      CHECK_EQ(p.cur, 1);
      CHECK_EQ(p.past, 0);
      CHECK_EQ(p.future, 2);
      /* target 落在当前样本的中间仍取同一个样本：三帧的选取只看样本区间，
       * 场号另由 VpFieldOf 算。 */
      p = D3D9PickRefSamples(s, 3u, t + (t_next - t) / 2);
      CHECK_EQ(p.cur, 1);
      CHECK_EQ(p.past, 0);
      CHECK_EQ(p.future, 2);
      /* target 早于第一个样本：取第 0 个，过去帧缺、将来帧是第 1 个。 */
      p = D3D9PickRefSamples(s, 3u, -1);
      CHECK_EQ(p.cur, 0);
      CHECK_EQ(p.past, -1);
      CHECK_EQ(p.future, 1);
      CHECK_EQ(D3D9MainStreamCount(s, 3u), 3u);
   }

   /* 示例 4 的三次调用：开头两次的 Unknown 样本 Start 与 End 都是 0。 */
   {
      const D3D9SampleView first[3] = {
         { 0u, 0, 0 }, { 0u, 0, 0 }, { 3u, t_next, t_after },
      };
      const D3D9SampleView second[3] = {
         { 0u, 0, 0 }, { 3u, t, t_next }, { 3u, t_next, t_after },
      };
      const D3D9SampleView third[3] = {
         { 3u, 0, t }, { 3u, t, t_next }, { 3u, t_next, t_after },
      };

      p = D3D9PickRefSamples(first, 3u, t);
      CHECK_EQ(p.cur, 1);   /* 没有样本覆盖 t：取起点不晚于它的最后一个 */
      CHECK_EQ(p.past, -1); /* 前一个是 Unknown（缺） */
      CHECK_EQ(p.future, 2);
      p = D3D9PickRefSamples(second, 3u, t);
      CHECK_EQ(p.cur, 1);
      CHECK_EQ(p.past, -1);
      CHECK_EQ(p.future, 2);
      p = D3D9PickRefSamples(third, 3u, t);
      CHECK_EQ(p.cur, 1);
      CHECK_EQ(p.past, 0);
      CHECK_EQ(p.future, 2);
   }

   /* 带子流：三个主流样本后接两个子流样本（SampleFormat 7），子流不参与。 */
   {
      const D3D9SampleView s[5] = {
         { 3u, 0, t }, { 3u, t, t_next }, { 3u, t_next, t_after },
         { 7u, 0, 0 }, { 7u, 0, 0 },
      };

      CHECK_EQ(D3D9MainStreamCount(s, 5u), 3u);
      p = D3D9PickRefSamples(s, 5u, t);
      CHECK_EQ(p.cur, 1);
      CHECK_EQ(p.past, 0);
      CHECK_EQ(p.future, 2);
      /* 只取前四个（三个主流加一个子流）时结论相同。 */
      p = D3D9PickRefSamples(s, 4u, t);
      CHECK_EQ(p.cur, 1);
      CHECK_EQ(p.past, 0);
      CHECK_EQ(p.future, 2);
      /* 只有主流一个样本：前后参考帧都缺。 */
      p = D3D9PickRefSamples(s, 1u, t);
      CHECK_EQ(p.cur, 0);
      CHECK_EQ(p.past, -1);
      CHECK_EQ(p.future, -1);
   }

   /* 空数组、空指针与只有子流：一个主流样本都没有，三项都缺。 */
   {
      const D3D9SampleView subs[2] = { { 7u, 0, 0 }, { 7u, 0, 0 } };

      p = D3D9PickRefSamples(NULL, 0u, t);
      CHECK_EQ(p.cur, -1);
      CHECK_EQ(p.past, -1);
      CHECK_EQ(p.future, -1);
      CHECK_EQ(D3D9MainStreamCount(subs, 2u), 0u);
      p = D3D9PickRefSamples(subs, 2u, t);
      CHECK_EQ(p.cur, -1);
      CHECK_EQ(p.past, -1);
      CHECK_EQ(p.future, -1);
   }

   /* DXVA-HD 的参考帧下标（HdPickRefFrames）：过去取最后一项、将来取第一项，
    * 帧数为 0 的一侧记 missing、回假；缺一侧也算缺（调用方按参考帧不够退回 bob）。 */
   {
      uint32_t pi = 0xDEADu;
      uint32_t fi = 0xDEADu;

      CHECK(HdPickRefFrames(2u, 3u, &pi, &fi));
      CHECK_EQ(pi, 1u);
      CHECK_EQ(fi, 0u);
      CHECK(HdPickRefFrames(1u, 1u, &pi, &fi));
      CHECK_EQ(pi, 0u);
      CHECK_EQ(fi, 0u);
      CHECK(!HdPickRefFrames(0u, 0u, &pi, &fi));
      CHECK_EQ(pi, (uint32_t)kHdRefMissing);
      CHECK_EQ(fi, (uint32_t)kHdRefMissing);
      CHECK(!HdPickRefFrames(0u, 1u, &pi, &fi));
      CHECK_EQ(pi, (uint32_t)kHdRefMissing);
      CHECK_EQ(fi, 0u);
      CHECK(!HdPickRefFrames(1u, 0u, &pi, &fi));
      CHECK_EQ(pi, 0u);
      CHECK_EQ(fi, (uint32_t)kHdRefMissing);
   }
}

/* 第 33 组：DXVA-HD 自适应去隔行处理器（guid_index 2，过去 1 帧、将来 1 帧，
 * ProcessorCaps 0xE）。覆盖 hd_deint_adaptive 的 128×64 NV12 顶/底场在前 × 场号 0/1
 * 的 IEP2 判定与四类退回 bob 的能力核对（HdProcessorCapsOf(2u) == 0xE，不误报逐行
 * NOT-APPLIED；与逐行处理器 guid_index 0 对照）。 */
static void
test_dxvahd_adaptive_deint(void)
{
   using namespace d3d10umd_vidvp;
   const uint32_t prog_caps = d3d10umd_d9vcaps::HdProcessorCapsOf(0u);
   const uint32_t bob_caps = d3d10umd_d9vcaps::HdProcessorCapsOf(1u);
   const uint32_t adapt_caps = d3d10umd_d9vcaps::HdProcessorCapsOf(2u);

   CHECK_EQ(prog_caps, 0u);
   CHECK_EQ(bob_caps, 0x2u);
   CHECK_EQ(adapt_caps, 0xEu);
   CHECK_EQ(d3d10umd_d9vcaps::HdProcessorCapsOf(3u), 0u);

   /* 1. 过去 1 帧、将来 1 帧、128×64 NV12、IEP2 可用：顶场/底场在前 × 场号 0/1 全部走 IEP2，
    *    参考帧下标取 past=0、future=0，送往逐层准备的计划按逐行不触发 DeinterlaceBeyondCaps。 */
   static const uint32_t fmts[2] = {
      kFrameFormatInterlacedTopFieldFirst,
      kFrameFormatInterlacedBottomFieldFirst,
   };
   for (unsigned f = 0; f < 2u; ++f) {
      for (uint32_t oi = 0; oi < 2u; ++oi) {
         DeinterlaceHwRequest req;
         memset(&req, 0, sizeof req);
         req.kind = (uint32_t)kRateKindAdaptive;
         req.frame_format = fmts[f];
         req.output_index = oi;
         req.past_frames = 1u;
         req.future_frames = 1u;
         req.input_format = (uint32_t)DxgiNv12;
         req.width = 128u;
         req.height = 64u;
         req.hw_available = true;
         const DeinterlaceHwPlan plan = ResolveDeinterlaceHw(req);

         uint32_t pi = kHdRefMissing, fi = kHdRefMissing;
         CHECK(HdPickRefFrames(req.past_frames, req.future_frames, &pi, &fi));
         CHECK_EQ(pi, 0u);
         CHECK_EQ(fi, 0u);
         CHECK(plan.use_iep2);
         CHECK_EQ(plan.fallback, (uint32_t)kFallbackNone);
         CHECK_EQ(plan.past_index, pi);
         CHECK_EQ(plan.future_index, fi);
         CHECK_EQ(plan.field_order, f == 0u ? 0u : 1u);
         CHECK_EQ(plan.use_dst, f == 0u ? oi : (1u - oi));
         CHECK(!plan.base.interlaced);
         CHECK(!DeinterlaceBeyondCaps(plan.base, adapt_caps));
      }
   }

   /* 2. 自适应处理器四类退回 bob（缺参考帧、IEP2 不可用、非 NV12、超尺寸）：
    *    绘制层按 bob 取场，HdProcessorCapsOf(2u) = 0xE 包含 bob，不触发 NOT-APPLIED；
    *    对照逐行处理器（0x0）同输入必须触发 NOT-APPLIED。 */
   struct FallbackCase {
      uint32_t past;
      uint32_t future;
      uint32_t fmt;
      uint32_t w;
      uint32_t h;
      bool     hw;
      uint32_t want_fb;
   };
   static const FallbackCase fb_cases[4] = {
      { 0u, 1u, (uint32_t)DxgiNv12, 128u, 64u, true,  (uint32_t)kFallbackRefsMissing },
      { 1u, 1u, (uint32_t)DxgiNv12, 128u, 64u, false, (uint32_t)kFallbackHwUnavailable },
      { 1u, 1u, (uint32_t)DxgiYuy2, 128u, 64u, true,  (uint32_t)kFallbackFormat },
      { 1u, 1u, (uint32_t)DxgiNv12, 1922u, 1088u, true, (uint32_t)kFallbackSize },
   };
   for (unsigned k = 0; k < 4u; ++k) {
      DeinterlaceHwRequest req;
      memset(&req, 0, sizeof req);
      req.kind = (uint32_t)kRateKindAdaptive;
      req.frame_format = kFrameFormatInterlacedTopFieldFirst;
      req.output_index = 0u;
      req.past_frames = fb_cases[k].past;
      req.future_frames = fb_cases[k].future;
      req.input_format = fb_cases[k].fmt;
      req.width = fb_cases[k].w;
      req.height = fb_cases[k].h;
      req.hw_available = fb_cases[k].hw;
      const DeinterlaceHwPlan plan = ResolveDeinterlaceHw(req);

      CHECK(!plan.use_iep2);
      CHECK_EQ(plan.fallback, fb_cases[k].want_fb);
      CHECK(plan.base.valid && plan.base.interlaced);
      CHECK_EQ(plan.base.mode, (uint32_t)kBltDeinterlaceBobTop);
      CHECK(!DeinterlaceBeyondCaps(plan.base, adapt_caps));
      CHECK(DeinterlaceBeyondCaps(plan.base, prog_caps));
   }
}

/* 34. 状态机与布局的边界输入：非法格式（含 D3DDDIFORMAT 范围外与 FOURCC 之外的
 *     保留值）、奇数宽高（4:2:0/4:2:2/4:4:4 三档）、超限数组层数（64 位总大小不
 *     回绕、DecodeTarget 与 b10 规划的层号上界）、空指针入参与 10 位紧凑区开关
 *     组合（P010 解码目标 vs 非解码目标/NV12，8 位与 10 位源位深）。 */
static void
test_state_boundaries(void)
{
   /* 1. 非法格式：SDK 视频格式之外的值、边界值与 FOURCC 之外的枚举，拒收为
    *    SHAPE_FORMAT；格式查询返回空/0。 */
   static const uint32_t BAD_FORMATS[] = {
      0u, 1u, 0x15u, 0x9Bu, 0x9Cu, 0xFFu, 0x100u, 0xFFFFu,
      0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu,
   };
   for (unsigned i = 0; i < ARRAYSIZE(BAD_FORMATS); ++i) {
      const uint32_t f = BAD_FORMATS[i];
      CHECK_EQ(CheckShape(make_shape(f, 320, 240, 1, VP_OFFSCREEN)),
               SHAPE_FORMAT);
      CHECK_EQ(CheckShape(make_shape(f, 320, 240, 1, VP_VIDEO_PROCESS)),
               SHAPE_FORMAT);
      CHECK_EQ(CheckShape(make_shape(f, 320, 240, 1, VP_DECODE)),
               SHAPE_FORMAT);
      CHECK(InfoOf(f) == NULL);
      CHECK_EQ(DxgiFormatOf(f), 0u);
      CHECK_EQ(FormatOfDxgi(f), 0u);
      CHECK_EQ(InfoOf(f) == NULL, true);
      /* 未知格式的平面尺寸查询按不成立回 0，两个出参保持调用方的哨兵值。 */
      uint32_t pw = 0x1234u, ph = 0x5678u;
      CHECK_EQ(PlaneExtent(make_shape(f, 320, 240, 1, VP_OFFSCREEN), 0,
                           &pw, &ph), 0);
      CHECK_EQ(pw, 0x1234u);
      CHECK_EQ(ph, 0x5678u);
      /* ShapeFromShared 对非法 DXGI 格式得 0，CheckShape 同样拒收。 */
      const Shape shared = ShapeFromShared(f, 320, 240, 1, 0);
      CHECK_EQ(shared.format, 0u);
      CHECK_EQ(CheckShape(shared), SHAPE_FORMAT);
   }
   /* DXGI_FORMAT 的未知值也不映射到 D3D9 视频格式。 */
   for (uint32_t dxgi = 0; dxgi <= 0x100u; ++dxgi) {
      const uint32_t want =
         dxgi == DXGIF_NV12 ? FMT_NV12 :
         dxgi == DXGIF_P010 ? FMT_P010 :
         dxgi == DXGIF_YUY2 ? FMT_YUY2 :
         dxgi == DXGIF_AYUV ? FMT_AYUV : 0u;
      CHECK_EQ(FormatOfDxgi(dxgi), want);
   }

   /* 2. 奇数宽高：4:2:0（NV12/P010）宽高都核；4:2:2（YUY2）只核宽；4:4:4
    *    （AYUV）不核。三种用途同口径（与 vfmtCheckSize 一致）。 */
   for (unsigned purpose = 0; purpose < VP_PURPOSE_COUNT; ++purpose) {
      static const struct {
         uint32_t fmt, w, h;
         unsigned verdict;
      } rows[] = {
         { FMT_NV12, 321, 240, SHAPE_ODD_SIZE },
         { FMT_NV12, 320, 241, SHAPE_ODD_SIZE },
         { FMT_NV12, 321, 241, SHAPE_ODD_SIZE },
         { FMT_NV12, 320, 240, SHAPE_OK },
         { FMT_P010, 321, 240, SHAPE_ODD_SIZE },
         { FMT_P010, 320, 241, SHAPE_ODD_SIZE },
         { FMT_P010, 320, 240, SHAPE_OK },
         { FMT_YUY2, 321, 240, SHAPE_ODD_SIZE },
         { FMT_YUY2, 321, 241, SHAPE_ODD_SIZE },
         { FMT_YUY2, 320, 241, SHAPE_OK },
         { FMT_AYUV, 321, 241, SHAPE_OK },
         { FMT_AYUV, 321, 240, SHAPE_OK },
      };
      for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
         const Shape s = make_shape(rows[i].fmt, rows[i].w, rows[i].h, 1,
                                    purpose);
         const unsigned expected =
            purpose == VP_DECODE && rows[i].fmt != FMT_NV12 &&
            rows[i].fmt != FMT_P010 ? SHAPE_DECODE_FORMAT : rows[i].verdict;
         CHECK_EQ(CheckShape(s), expected);
      }
      /* 合法但奇数高的 4:2:2 与奇数的 4:4:4 布局不变量：对齐高度与用途一致，
       * 行距按格式字节宽取 256 的倍数。 */
      const Shape yuy2 = make_shape(FMT_YUY2, 320, 241, 1, purpose);
      if (purpose != VP_DECODE) {
         struct VfmtLayout yl;
         ComputeLayout(yuy2, &yl);
         CHECK_EQ(CheckShape(yuy2), SHAPE_OK);
         CHECK_EQ(yl.aligned_height, 241u);
         CHECK_EQ(yl.row_pitch % 256u, 0u);
         CHECK_EQ(yl.row_pitch, 768u);
         CHECK_EQ(yl.slice_size,
                  vfmtAlignUp(yl.row_pitch * yl.aligned_height, 4096));
      }
      const Shape ayuv = make_shape(FMT_AYUV, 321, 241, 1, purpose);
      if (purpose != VP_DECODE) {
         struct VfmtLayout al;
         ComputeLayout(ayuv, &al);
         CHECK_EQ(CheckShape(ayuv), SHAPE_OK);
         CHECK_EQ(al.row_pitch % 256u, 0u);
         CHECK_EQ(al.aligned_height, 241u);
         CHECK_EQ(al.slice_size,
                  vfmtAlignUp(al.row_pitch * al.aligned_height, 4096));
      }
      /* 奇数宽高的解码目标保持原来的拒收原因。 */
      if (purpose == VP_DECODE) {
         CHECK_EQ(CheckShape(make_shape(FMT_NV12, 321, 240, 1, purpose)),
                  SHAPE_ODD_SIZE);
         CHECK_EQ(CheckShape(make_shape(FMT_P010, 320, 241, 1, purpose)),
                  SHAPE_ODD_SIZE);
      }
   }

   /* 3. 超限数组层数：布局总大小按 64 位乘层数，不回绕到 32 位；超过 32 位可
    *    寻址上界时创建方按 total-size 拒绝，纯计算的乘积与层部分不变。 */
   {
      const Shape max_shape = make_shape(FMT_NV12, 16384, 16384, 17,
                                         VP_DECODE);
      CHECK_EQ(CheckShape(max_shape), SHAPE_OK);   /* 纯逻辑只拒 0 层 */
      CHECK_EQ(CheckShape(make_shape(FMT_NV12, 16384, 16384, 0, VP_DECODE)),
               SHAPE_LAYERS);
      struct VfmtLayout l;
      ComputeLayout(max_shape, &l);
      CHECK_EQ(l.row_pitch, 16384u);
      CHECK_EQ(l.aligned_height, 16384u);
      CHECK_EQ(l.plane_offset[1], 16384ull * 16384u);
      CHECK_EQ(l.array_stride, l.slice_size);
      CHECK_EQ(l.total_size, l.slice_size * 17ull);
      CHECK(l.total_size > 0xFFFFFFFFull);
      /* 层号 16 的起点仍在 64 位内，层偏移 = 层距 × 层号。 */
      CHECK_EQ(LayerOffset(l, 16u), l.slice_size * 16ull);
      CHECK_EQ(LayerOffset(l, 0u), 0u);
      /* 单层（32 位内可寻址）总大小与层距为 0 的既有语义。 */
      const Shape one = make_shape(FMT_NV12, 16384, 16384, 1, VP_DECODE);
      ComputeLayout(one, &l);
      CHECK_EQ(l.array_stride, 0u);
      CHECK_EQ(l.total_size, l.slice_size);

      /* 层数 0xFFFFFFFF 的 64 位乘积同样不回绕。 */
      const Shape huge = make_shape(FMT_NV12, 320, 240, 0xFFFFFFFFu,
                                    VP_DECODE);
      ComputeLayout(huge, &l);
      CHECK_EQ(l.array_stride, 196608ull);
      CHECK_EQ(l.total_size, 196608ull * 0xFFFFFFFFull);
      CHECK(l.total_size > 0xFFFFFFFFull);
   }
   /* 目标子资源上界：层数 0 时任何子资源号都越界；层数 1、17 与最大 32 位
    * 层数逐边界；与 b10 的层号/数组大小边界一致。 */
   CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 0u, 0u, false),
            DEC_TARGET_BAD_SUB);
   CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 1u, 0u, false),
            DEC_TARGET_OK);
   CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 1u, 1u, false),
            DEC_TARGET_BAD_SUB);
   CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 17u, 16u, false),
            DEC_TARGET_OK);
   CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 17u, 17u, false),
            DEC_TARGET_BAD_SUB);
   CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 0xFFFFFFFFu,
                                  0xFFFFFFFEu, false),
            DEC_TARGET_OK);
   CHECK_EQ(DecodeTargetVerdictOf(true, true, true, 0xFFFFFFFFu,
                                  0xFFFFFFFFu, false),
            DEC_TARGET_BAD_SUB);
   CHECK_EQ(DecodeTargetVerdictOf(false, true, true, 0xFFFFFFFFu, 0u, false),
            DEC_TARGET_NO_DEVICE);

   /* 4. 空指针入参：取样参考帧、主流计数与格式查询空指针安全。 */
   {
      const D3D9DeintPick pick =
         D3D9PickRefSamples(NULL, 3u, 333667);
      CHECK_EQ(pick.cur, -1);
      CHECK_EQ(pick.past, -1);
      CHECK_EQ(pick.future, -1);
      CHECK_EQ(D3D9MainStreamCount(NULL, 0u), 0u);
      CHECK(InfoOf(0u) == NULL);
      CHECK(vfmtGetInfo(0u) == NULL);
   }

   /* 5. 共享私有数据的几何与布局边界：最大尺寸 16384 与最大行距收下，越一档
    *    拒为 SHAPE_BAD_GEOMETRY；结构大小、魔数、版本、mip、层数、采样数与
    *    修饰符各拒自己的原因。 */
   {
      const uint32_t max_pitch = 16384u * 16u;
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 16384, 16384, max_pitch,
                               1, 1, 1, 0), SHARED_OK);
      CHECK_EQ(CheckSharedPriv(55, 0x544B4752u, 1, 320, 240, 512, 1, 1, 1, 0),
               SHARED_BAD_MAGIC);
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 16385, 240, 512, 1, 1, 1, 0),
               SHARED_BAD_GEOMETRY);
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 16385, 512, 1, 1, 1, 0),
               SHARED_BAD_GEOMETRY);
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, max_pitch + 1u,
                               1, 1, 1, 0), SHARED_BAD_GEOMETRY);
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 0, 320, 240, 512, 1, 1, 1, 0),
               SHARED_BAD_VERSION);
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 0, 1, 1, 0),
               SHARED_BAD_LAYOUT);
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 1, 0, 1, 0),
               SHARED_BAD_LAYOUT);
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 1, 1, 0, 0),
               SHARED_BAD_LAYOUT);
      CHECK_EQ(CheckSharedPriv(56, 0x544B4752u, 1, 320, 240, 512, 1, 1, 1,
                               1), SHARED_BAD_LAYOUT);
   }

   /* 6. 10 位紧凑区开关组合：紧凑区只在 P010 + 解码目标出现；NV12 解码目标、
    *    P010 离屏/视频处理目标与 NV12 离屏均无紧凑区。b10DecodeTarget 按紧凑区
    *    开关选偏移与行距，b10PlaneTarget 恒选平面；b10PlanLayer 只在有紧凑区时
    *    成立，并按 8/10 位源位深给出移位与源行字节数，层号与数组大小逐边界。 */
   {
      const Shape p010_dec = make_shape(FMT_P010, 320, 240, 2, VP_DECODE);
      const Shape nv12_dec = make_shape(FMT_NV12, 320, 240, 2, VP_DECODE);
      const Shape p010_off = make_shape(FMT_P010, 320, 240, 2, VP_OFFSCREEN);
      const Shape p010_vp = make_shape(FMT_P010, 320, 240, 2,
                                       VP_VIDEO_PROCESS);
      CHECK_EQ(vfmtHasCompact(DXGIF_P010, 1), 1);
      CHECK_EQ(vfmtHasCompact(DXGIF_P010, 0), 0);
      CHECK_EQ(vfmtHasCompact(DXGIF_NV12, 1), 0);

      struct VfmtLayout ld, lv;
      ComputeLayout(p010_dec, &ld);
      CHECK(ld.compact_pitch != 0u);
      CHECK_EQ(ld.compact_pitch, 512u);
      CHECK_EQ(ld.compact_offset[0], 294912u);
      CHECK_EQ(ld.compact_offset[1], 294912u + 512u * 256u);
      struct B10DecodeTarget t;
      b10DecodeTarget(&ld, 1u, &t);
      CHECK_EQ(t.compact, 1);
      CHECK_EQ(t.stride, ld.compact_pitch);
      CHECK_EQ(t.luma_offset, ld.array_stride + ld.compact_offset[0]);
      CHECK_EQ(t.chroma_offset, ld.array_stride + ld.compact_offset[1]);
      CHECK_EQ(t.aligned_height, 256u);
      b10PlaneTarget(&ld, 1u, &t);
      CHECK_EQ(t.compact, 0);
      CHECK_EQ(t.stride, ld.row_pitch);
      CHECK_EQ(t.luma_offset, ld.array_stride + ld.plane_offset[0]);
      CHECK_EQ(t.chroma_offset, ld.array_stride + ld.plane_offset[1]);
      CHECK_EQ(t.aligned_height, 256u);

      ComputeLayout(nv12_dec, &lv);
      CHECK_EQ(lv.compact_pitch, 0u);
      CHECK_EQ(lv.compact_offset[0], 0u);
      CHECK_EQ(lv.compact_offset[1], 0u);
      b10DecodeTarget(&lv, 1u, &t);
      CHECK_EQ(t.compact, 0);
      CHECK_EQ(t.stride, lv.row_pitch);
      CHECK_EQ(t.luma_offset, lv.array_stride + lv.plane_offset[0]);
      CHECK_EQ(t.chroma_offset, lv.array_stride + lv.plane_offset[1]);

      ComputeLayout(p010_off, &lv);
      CHECK_EQ(lv.compact_pitch, 0u);
      ComputeLayout(p010_vp, &lv);
      CHECK_EQ(lv.compact_pitch, 0u);

      /* b10PlanLayer：P010 解码目标（2 层）10 位与 8 位源。 */
      struct B10LayerPlan plan;
      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 2u, 1u, B10_SRC_BITS_10, &plan),
               B10_PLAN_OK);
      CHECK_EQ(plan.layer, 1u);
      CHECK_EQ(plan.src_bits, 10u);
      CHECK_EQ(plan.shift, 6u);
      CHECK_EQ(plan.draw[0].plane, 0u);
      CHECK_EQ(plan.draw[0].dst_width, 320u);
      CHECK_EQ(plan.draw[0].dst_height, 240u);
      CHECK_EQ(plan.draw[0].samples_per_pixel, 1u);
      CHECK_EQ(plan.draw[0].src_row_bytes, 400u);
      CHECK_EQ(plan.draw[1].plane, 1u);
      CHECK_EQ(plan.draw[1].dst_width, 160u);
      CHECK_EQ(plan.draw[1].dst_height, 120u);
      CHECK_EQ(plan.draw[1].samples_per_pixel, 2u);
      CHECK_EQ(plan.draw[1].src_row_bytes, 400u);

      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 2u, 0u, B10_SRC_BITS_8, &plan),
               B10_PLAN_OK);
      CHECK_EQ(plan.src_bits, 8u);
      CHECK_EQ(plan.shift, 8u);
      CHECK_EQ(plan.draw[0].dst_width, 320u);
      CHECK_EQ(plan.draw[0].src_row_bytes, 320u);
      CHECK_EQ(plan.draw[1].dst_width, 160u);
      CHECK_EQ(plan.draw[1].src_row_bytes, 320u);

      /* 层号上界：layer == array_size 或更大拒为 LAYER；17 层的第 16 层照收。 */
      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 2u, 2u, B10_SRC_BITS_10, &plan),
               B10_PLAN_LAYER);
      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 2u, 17u, B10_SRC_BITS_10, &plan),
               B10_PLAN_LAYER);
      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 17u, 16u, B10_SRC_BITS_10,
                            &plan), B10_PLAN_OK);
      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 17u, 17u, B10_SRC_BITS_10,
                            &plan), B10_PLAN_LAYER);
      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 0u, 0u, B10_SRC_BITS_10, &plan),
               B10_PLAN_LAYER);
      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 0xFFFFFFFFu, 0xFFFFFFFEu,
                            B10_SRC_BITS_10, &plan), B10_PLAN_OK);
      CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 0xFFFFFFFFu, 0xFFFFFFFFu,
                            B10_SRC_BITS_10, &plan), B10_PLAN_LAYER);

      /* 源位深与尺寸边界：只收 8/10；宽高为 0 或奇数拒为 SIZE。 */
      static const uint32_t BAD_BITS[] = { 0u, 1u, 7u, 9u, 11u, 16u, 32u };
      for (unsigned i = 0; i < ARRAYSIZE(BAD_BITS); ++i) {
         CHECK_EQ(b10PlanLayer(&ld, 320u, 240u, 2u, 0u, BAD_BITS[i], &plan),
                  B10_PLAN_SRC_BITS);
      }
      CHECK_EQ(b10PlanLayer(&ld, 0u, 240u, 2u, 0u, B10_SRC_BITS_10, &plan),
               B10_PLAN_SIZE);
      CHECK_EQ(b10PlanLayer(&ld, 320u, 0u, 2u, 0u, B10_SRC_BITS_10, &plan),
               B10_PLAN_SIZE);
      CHECK_EQ(b10PlanLayer(&ld, 321u, 240u, 2u, 0u, B10_SRC_BITS_10, &plan),
               B10_PLAN_SIZE);
      CHECK_EQ(b10PlanLayer(&ld, 320u, 241u, 2u, 0u, B10_SRC_BITS_10, &plan),
               B10_PLAN_SIZE);

      /* 没有紧凑区的布局（NV12 解码目标、P010 离屏/视频处理目标、NV12 离屏）
       * 一律先按 NO_COMPACT 拒绝，即使层号/位深也无效。 */
      CHECK_EQ(b10PlanLayer(&lv, 320u, 240u, 2u, 0u, B10_SRC_BITS_10, &plan),
               B10_PLAN_NO_COMPACT);
      ComputeLayout(p010_off, &lv);
      CHECK_EQ(b10PlanLayer(&lv, 320u, 240u, 2u, 0u, B10_SRC_BITS_10, &plan),
               B10_PLAN_NO_COMPACT);
      CHECK_EQ(b10PlanLayer(&lv, 0u, 0u, 2u, 9u, 99u, &plan),
               B10_PLAN_NO_COMPACT);
      ComputeLayout(nv12_dec, &lv);
      CHECK_EQ(b10PlanLayer(&lv, 320u, 240u, 2u, 0u, B10_SRC_BITS_8, &plan),
               B10_PLAN_NO_COMPACT);
      CHECK(strcmp(b10PlanFieldText(B10_PLAN_NO_COMPACT),
                   "layout.compact_pitch") == 0);
      CHECK(strcmp(b10PlanFieldText(B10_PLAN_LAYER), "layer") == 0);
      CHECK(strcmp(b10PlanFieldText(B10_PLAN_SRC_BITS), "srcBits") == 0);
      CHECK(strcmp(b10PlanFieldText(B10_PLAN_SIZE), "size") == 0);
      CHECK(strcmp(b10PlanFieldText(B10_PLAN_OK), "none") == 0);
   }
}

int
main(void)
{
   test_layout_matches_d3d11();
   test_board_320x240();
   test_layers();
   test_shared_layout();
   test_rejects();
   test_collection();
   test_formats_and_shared();
   test_lock_paths();
   test_lock_copyback();
   test_compressed_buffers();
   test_lock_layers();
   test_lock_board_320x240();
   test_notify_pairing();
   test_layer_lock_and_luma();
   test_compressed_lock_span();
   test_decode_entries();
   test_decode_execute();
   test_vector_frame_input();
   test_coded_size();
   test_hevc_vector_frame_input();
   test_vp9_vector_frame_input();
   test_av1_vector_frame_input();
   test_av1_layout_stride();
   test_create_rejects();
   test_decode_nodes();
   test_legacy_wiring();
   test_sync_and_report();
   test_video_process();
   test_dxvahd_states();
   test_dxvahd_blt();
   test_video_blt_and_fill();
   test_dxvahd_interlaced();
   test_device_adapter_by_luid();
   test_deint_pick();
   test_dxvahd_adaptive_deint();
   test_state_boundaries();

   if (g_failures) {
      fprintf(stderr, "d3d9 video state: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("d3d9 video state: all checks passed\n");
   return 0;
}
