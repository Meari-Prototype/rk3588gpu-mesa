/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCaps_test.cpp --
 *    VideoCaps.h 纯逻辑的 PC 单测，逐值核对能力与换算：
 *      1. profile 计划：开发板实测的 0xE08 两组读数、专利开关各态（不存在 /
 *         0 / 1 / 2 / 0xFFFFFFFF，类型不对与回调缺失按"值不存在"传进来）、
 *         库就绪与输出就绪两列——H.264、VP9 profile 0 / 2 与 AV1 Main 的库就绪，
 *         HEVC Main / Main10 标库未就绪；VP9 profile 2 另标 10 位输出未就绪，
 *         各态下要报几个 profile、每行原因。
 *      2. 开关缺省判定与按单元的可用性判定：0xE08 版本 1（64 字节）与版本 2
 *         （104 字节）两种读数，各配同一台内核的节点映射；H.264、VP9 要 VDPU381
 *         有节点，AV1 另要 VDPU981 有节点；Nodes 不参与；VideoEnable = 0 时一行
 *         都不报。
 *      3. 解码配置：三个加密 GUID 取 DXVA_NoEncrypt、ConfigBitstreamRaw 按格式
 *         （H.264 为 2、VP9 为 1），与配置项计数（按 profile 是否在计划里报出）。
 *      4. 解码缓冲信息：H.264 四类，宏块数、片控制上限 min(宏块数,4096)、码流块
 *         max(ceil(宽×align16(高)×152/100),2MiB) 按 64 KiB 向上取整；VP9 三类
 *         （图像参数、1 项片控制、码流，码流算式与 H.264 相同）；176×144 与
 *         1920×1080 两例逐字节手算核对，并锁住 DXVA 结构的字节大小（pack=1）。
 *      5. 尺寸核对：H.264 的 62 / 64 / 176×144 / 1920×1080 / 4096×2304 / 16384 /
 *         16386 与奇数宽高；VP9 的 64×64 / 65×64 / 320×240 / 8192×4352 与两向
 *         超上限一档。
 *      6. QUERY_DECODER_CAPS：H.264 像素率恰为 7680×4320×30 与多一个像素、尺寸
 *         超范围；VP9 像素率恰为 7680×4320×60 与多一个像素、8192×4352 的 30 与
 *         60 帧每秒；下采样三种与直方图查询答不支持。加密类型先判（第 16 段）：
 *         空指针与 DXVA_NoEncrypt 放行、GUID_NULL 与两种加密类型拒绝，放行时的
 *         答复与改前逐值相同。
 *      7. 接线级判定（映射本身是纯函数，读键与转义在 VideoCaps.cpp）：
 *         ParseAdapterRegistrySwitch 的读数 → SwitchOn 入参的映射（开 / 值不为
 *         1 / 键里没值 / 类型不对 / 回调缺失 / 打开途中"时机未到"按关）、
 *         0xE08 一次转义的结果 → VideoState 的映射（失败与回填太短全 0）、
 *         汇总行的每行原因短词。
 *      8. CheckFormatSupport 的四种视频格式：开发板实测的版本 2 读数（视频关掉时
 *         nodes=1 video-enable=0 running=0，打开时 nodes=3 video-enable=1
 *         running=1）经能力计划与 VideoFormat.h 的 vfmtCheckFormatSupportForDevice
 *         得出的驱动回答：关掉时四种都没有 DECODER_OUTPUT，打开时 NV12、P010 与
 *         YUY2 有。
 *      9. 节点映射：内核节点表的九种布局（各单元起与不起）→ 映射 → 每行报不报；
 *         七种畸形的节点元数据（类型不符、重复、不认识的名字、节点 0 自称视频
 *         单元）；读数版本 3、4、5；汇总行的节点部分逐字比对。
 *     10. VDPU121 的六行：表 18 行、前六行与起点逐字段相同；六个新 GUID 的十六个
 *         分量与 SDK 宏逐一相同；映射 1 2 3 0 0（VDPU381、VDPU981、VEPU580 起来）
 *         下报出的 GUID 与次序与起点相同、新行 node-unavailable（按 GUID 的入口
 *         对没报出的行报 0 项配置）；映射 1 2 3 4 5（五个单元都起来）下十二行都
 *         报出，前六行次序不变、六个旧格式按表序在后、每行配置 1 项；按格式的
 *         函数已能回答，逐值核对在第 11 段。
 *     11. VDPU121 六行的按格式事实：主上下文单元 CodecHomeUnit（前六行 VDPU381、
 *         六个旧格式 VDPU121 本单元，表外回 0）；可用性按单元分两支——VDPU121 的
 *         行只看读数被认与本单元有节点（vdec0 关、VideoEnable = 0 也可用，映射
 *         0 0 0 1 0），其余行与起点相同（VDPU381 有节点、VideoEnable = 1、
 *         Running = 1），读数不认（版本 1、Size 100）一行都不可用；
 *         ConfigBitstreamRaw 六行都是 1、前六行与起点相同；缓冲类型 MPEG 系四类、
 *         VP8 三类，大小逐类核对并与 LegacyBufferSetRule 逐项相等（片控制
 *         22 × 544 与 10 × 1，码流按 1920 × 1088 的上界）；尺寸 48 × 48～
 *         1920 × 1088 与像素率 1920 × 1088 × 60；QUERY_DECODER_CAPS 的尺寸超界
 *         答 UNSUPPORTED、像素率超界答 NON_REAL_TIME。
 *     12. rkjpegd 的六行：表 18 行、前 12 行与起点逐字段相同（d3d9 为真）；六个
 *         GUID 的十六个分量与 SDK 宏逐一相同、MJPEG_VLD_4444 找不到行；映射
 *         1 2 3 4 5 下 D3D11 报出 18 行（次序为表序，前 12 行与起点相同）、
 *         D3D9 的解码组仍是 12 行；主上下文单元
 *         RKJPEGD、ConfigBitstreamRaw 为 1、四类缓冲（图像参数 64、量化矩阵 512、
 *         码流按 4096 × 4096 的上界、霍夫曼表 2,176，没有片控制）；尺寸 16 × 16～
 *         4096 × 4096、界内一律答 0（不答 NON_REAL_TIME）、超界答 UNSUPPORTED；
 *         D3D9 的计划按 d3d9 列过滤（手工构造一个六行都报出的计划，滤后解码组
 *         仍为 12 个 GUID、六行原因是 d3d9-unsupported）；汇总行 18 行全部
 *         node-unavailable 时列表长 521、不截断、整行含末项。
 *     13. 单元表与视频处理开关：单元表 8 项（单元 6 空名、单元 7 是 RGA3、单元 8
 *         是 IEP2，后两者引擎类型"视频处理"）、"RGA3" 与 "IEP2" 节点按类型 4 收
 *         （类型 0、2、3 拒收）、任何名字都不落到单元 6；VideoVpHw 的判定只有"读到
 *         DWORD 且值为 0"为关，汇总行末尾的 vp-hw 一段。第 14 段是 IEP2 可用判定
 *         （0xE08 读数、节点、VideoVpHw 三条）。
 *
 *    真实输入（
 *    版本 6 读数（392 字节，版本 7 及以后的内核在出参容量只够版本 6 时回这一档）按
 *    契约头各版本的大小与内核的节点编号规则推出
 *    （节点序 0 "Mali-G610 CSF"、视频节点按 VDPU381、VDPU981、VEPU580、VDPU121、
 *    RKJPEGD 的次序续编）；节点表用
 *    开发板实测的一组（节点 0 "Mali-G610 CSF"、节点 1 "VDPU381"，Nodes 2）；其余按
 *    SDK 枚举的边界逐值（EngineType 取 DXGK_ENGINE_TYPE_OTHER 与 _MAX）。运行时还没调过这些视频入口，没有开发板的参数原文。
 *
 *    构建：src/rockchip/vcore/meson.build 的 d3d10umd_video_caps（只 x64
 *    host，另加 d3d10umd 头目录取 UmdPolicy.h）。dxva.h 需要
 *    <windows.h> 的基本类型，故先包含 <windows.h>。接线段用的
 *    ParseAdapterRegistrySwitch 在 UmdPolicy.h（只含标准头，不访问 WDK）。
 * 文档：VID-D11V-CAPS
 */

#include <windows.h>

#include "VideoCaps.h"
#include "VideoFormat.h"
/* LegacyBufferSetRule（解码器状态头的缓冲规则）：第 11 段核能力表的旧格式缓冲
 * 类型与大小与它逐项相等。它只由头里的内联函数与 sizeof 组成，不需要链寄存器
 * 库的实体。 */
#include "VideoLegacyState.h"
/* VCODEC_JPEG_MIN_DIM、VCODEC_JPEG_MAX_DIM：第 12 段核能力表的 JPEG 尺寸界与
 * 寄存器库的布局常量同值。只取宏，不调库的函数。 */
#include "vcodec_jpeg.h"
/* 汇总行的拼法（VideoCoreCapsLists、VideoCoreCapsSummaryLine）：第 12 段核 18 行
 * 全部 node-unavailable 时的列表长度与整行不截断。 */
#include "vcore_state.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vidcaps;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 开发板实测的两组 0xE08 读数：版本 1 的内核。 */
static const VideoState STATE_DEFAULT = { 64, 1, 1, 0, 0 }; /* 缺省：Nodes1、VideoEnable0、Running0 */
static const VideoState STATE_ON      = { 64, 1, 2, 1, 1 }; /* VideoEnable1、HwSch0 并重启后：Nodes2、VideoEnable1、Running1 */
/* 版本 2 的内核（104 字节，AV1 段追加在末尾）。前三组的 Nodes、VideoEnable 与
 * Running 取值与版本 1 的两组开发板实测读数相同；第三组是开关 VideoAv1 = 1 且
 * AV1 上电链完成后的读数（内核 RkgVidNodeCount 回 3）[推断：节点 2 还没有
 * 开发板读数，按内核的节点数判定写]。开发板上看到的缺陷读数是 VideoEnable = 0
 * （"vdec: nodes 1 (video not available): unit not running (VideoEnable=0"）。 */
static const VideoState STATE_V2_OFF  = { 104, 2, 1, 0, 0 }; /* VideoEnable0：不上电 */
static const VideoState STATE_V2_ON   = { 104, 2, 2, 1, 1 }; /* VideoAv1 = 0：只有节点 1 */
static const VideoState STATE_V2_AV1  = { 104, 2, 3, 1, 1 }; /* VideoAv1 = 1：节点 1 与节点 2 */

/* 与上面各组读数同一台内核的节点映射（打开适配器时按节点元数据的名字记下）：
 * Nodes 1 没有视频节点；Nodes 2 时节点 1 是 VDPU381（编码关、AV1 关）；Nodes 3 且
 * AV1 起来时节点 2 是 VDPU981。下标 = 单元号 - 1。 */
static const VideoNodeMap MAP_NONE     = { { 0, 0, 0, 0, 0 } };
static const VideoNodeMap MAP_V381     = { { 1, 0, 0, 0, 0 } };
static const VideoNodeMap MAP_V381_AV1 = { { 1, 2, 0, 0, 0 } };

static bool
RowOf(const ProfilePlan &p, Codec c, RowDecision *out)
{
   for (int i = 0; i < CODEC_COUNT; ++i)
      if (p.rows[i].codec == c) {
         if (out) *out = p.rows[i];
         return true;
      }
   return false;
}

/* ---- 1. profile 计划：开发板实测读数 × 开关各态 × 库就绪 ---- */
static void
test_profile_plan(void)
{
   /* 开发板实测：节点可用（Nodes2/Running1）+ H.264 开关开、HEVC 开关缺省（关）
    * = 报 3 个（H.264、VP9 profile 0 与 2；VP9 没有专利开关）。 */
   ProfilePlan p = BuildProfilePlan(true, 1, false, 0, STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 3);
   CHECK(GuidEqual(p.reportedGuids[0], GUID_NO_ENCRYPT) == false); /* 报的是 profile GUID，不是加密 GUID */
   CHECK(GuidEqual(p.reportedGuids[0], PROFILE_TABLE[CODEC_H264].guid));
   CHECK(GuidEqual(p.reportedGuids[1], PROFILE_TABLE[CODEC_VP9_PROFILE0].guid));
   CHECK(GuidEqual(p.reportedGuids[2], PROFILE_TABLE[CODEC_VP9_PROFILE2].guid));
   RowDecision r;
   RowOf(p, CODEC_H264, &r);        CHECK(r.reported && r.status == ROW_REPORTED);
   /* HEVC 两行库与输出都就绪，开关缺省关：原因"开关关"。 */
   RowOf(p, CODEC_HEVC_MAIN, &r);   CHECK(!r.reported && r.status == ROW_SWITCH_OFF);
   RowOf(p, CODEC_HEVC_MAIN10, &r); CHECK(!r.reported && r.status == ROW_SWITCH_OFF);
   RowOf(p, CODEC_VP9_PROFILE0, &r);CHECK(r.reported && r.status == ROW_REPORTED);
   /* profile 2 的 P010 输出就绪：报。 */
   RowOf(p, CODEC_VP9_PROFILE2, &r);CHECK(r.reported && r.status == ROW_REPORTED);
   /* AV1 的库就绪，但版本 1 的读数里没有节点 2：原因"视频节点不可用"。 */
   RowOf(p, CODEC_AV1_MAIN, &r);    CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);

   /* HEVC 开关开：两行都报，排在 H.264 之后、VP9 之前（表的次序）。 */
   p = BuildProfilePlan(true, 1, true, 1, STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 5);
   CHECK(GuidEqual(p.reportedGuids[1], PROFILE_TABLE[CODEC_HEVC_MAIN].guid));
   CHECK(GuidEqual(p.reportedGuids[2], PROFILE_TABLE[CODEC_HEVC_MAIN10].guid));
   RowOf(p, CODEC_HEVC_MAIN, &r);   CHECK(r.reported && r.status == ROW_REPORTED);
   RowOf(p, CODEC_HEVC_MAIN10, &r); CHECK(r.reported && r.status == ROW_REPORTED);
   /* HEVC 开、H.264 关：H.264 不报，HEVC 照报（两个开关互不影响）。 */
   p = BuildProfilePlan(true, 0, true, 1, STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 4);
   RowOf(p, CODEC_H264, &r);        CHECK(!r.reported && r.status == ROW_SWITCH_OFF);
   RowOf(p, CODEC_HEVC_MAIN, &r);   CHECK(r.reported);
   /* HEVC 开关的值不是 1（0、2、0xFFFFFFFF）或不存在：按关。 */
   p = BuildProfilePlan(true, 1, true, 0, STATE_ON, MAP_V381);
   RowOf(p, CODEC_HEVC_MAIN10, &r); CHECK(!r.reported && r.status == ROW_SWITCH_OFF);
   p = BuildProfilePlan(true, 1, true, 2, STATE_ON, MAP_V381);
   RowOf(p, CODEC_HEVC_MAIN, &r);   CHECK(!r.reported && r.status == ROW_SWITCH_OFF);
   p = BuildProfilePlan(true, 1, true, 0xFFFFFFFFu, STATE_ON, MAP_V381);
   RowOf(p, CODEC_HEVC_MAIN, &r);   CHECK(!r.reported && r.status == ROW_SWITCH_OFF);
   p = BuildProfilePlan(true, 1, false, 1, STATE_ON, MAP_V381);
   RowOf(p, CODEC_HEVC_MAIN, &r);   CHECK(!r.reported && r.status == ROW_SWITCH_OFF);
   CHECK(p.reportedCount == 3);

   /* 开发板实测：节点可用 + H.264 开关关（值 0）= H.264 不报（原因"开关关"），
    * VP9 两个 profile 无开关仍报。 */
   p = BuildProfilePlan(true, 0, false, 0, STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 2);
   RowOf(p, CODEC_H264, &r); CHECK(!r.reported && r.status == ROW_SWITCH_OFF);
   RowOf(p, CODEC_VP9_PROFILE0, &r); CHECK(r.reported && r.status == ROW_REPORTED);

   /* 开关值不存在（不存在 / 类型不对 / 回调缺失，解析在 VideoCaps.cpp，都传 present=false）。 */
   p = BuildProfilePlan(false, 0, false, 0, STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 2);
   RowOf(p, CODEC_H264, &r); CHECK(r.status == ROW_SWITCH_OFF);
   /* 其它值 2、0xFFFFFFFF 按关。 */
   p = BuildProfilePlan(true, 2, false, 0, STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 2);
   RowOf(p, CODEC_H264, &r); CHECK(r.status == ROW_SWITCH_OFF);
   p = BuildProfilePlan(true, 0xFFFFFFFFu, false, 0, STATE_ON, MAP_V381);
   RowOf(p, CODEC_H264, &r); CHECK(r.status == ROW_SWITCH_OFF);

   /* 开发板实测：节点不可用（缺省 Nodes1/Running0）时一行都不报，原因"视频节点
    * 不可用"（HEVC 开关开也一样）。 */
   p = BuildProfilePlan(true, 1, true, 1, STATE_DEFAULT, MAP_NONE);
   CHECK(p.reportedCount == 0);
   RowOf(p, CODEC_H264, &r); CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   RowOf(p, CODEC_HEVC_MAIN, &r); CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   RowOf(p, CODEC_VP9_PROFILE0, &r); CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   RowOf(p, CODEC_VP9_PROFILE2, &r); CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);

   /* ProfileCount / ProfileAt。 */
   p = BuildProfilePlan(true, 1, false, 0, STATE_ON, MAP_V381);
   CHECK(ProfileCount(p) == 3);
   CHECK(ProfileAt(p, 0) != 0 && GuidEqual(*ProfileAt(p, 0), PROFILE_TABLE[CODEC_H264].guid));
   CHECK(ProfileAt(p, 1) != 0 && GuidEqual(*ProfileAt(p, 1), PROFILE_TABLE[CODEC_VP9_PROFILE0].guid));
   CHECK(ProfileAt(p, 2) != 0 && GuidEqual(*ProfileAt(p, 2), PROFILE_TABLE[CODEC_VP9_PROFILE2].guid));
   CHECK(ProfileAt(p, 3) == 0);

   /* 版本 2 的读数：VideoEnable = 0（开发板上看到浏览器仍报 H.264 的那一档）时
    * 一行都不报；只有节点 1 时报 H.264 与 VP9 两个 profile，AV1 写节点不可用；节点 1
    * 与节点 2 都在时四行都报，AV1 排在 VP9 之后（按表序）。 */
   p = BuildProfilePlan(true, 1, true, 1, STATE_V2_OFF, MAP_NONE);
   CHECK(p.reportedCount == 0);
   RowOf(p, CODEC_H264, &r);      CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   RowOf(p, CODEC_HEVC_MAIN, &r); CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   RowOf(p, CODEC_VP9_PROFILE0, &r); CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   RowOf(p, CODEC_VP9_PROFILE2, &r); CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   RowOf(p, CODEC_AV1_MAIN, &r);  CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   p = BuildProfilePlan(true, 1, false, 0, STATE_V2_ON, MAP_V381);
   CHECK(p.reportedCount == 3);
   RowOf(p, CODEC_AV1_MAIN, &r);  CHECK(!r.reported && r.status == ROW_NODE_UNAVAILABLE);
   /* 版本 2、只有节点 1、HEVC 开关开：HEVC 两行照报（开发板一个都不报的那一档）。 */
   p = BuildProfilePlan(true, 1, true, 1, STATE_V2_ON, MAP_V381);
   CHECK(p.reportedCount == 5);
   RowOf(p, CODEC_HEVC_MAIN, &r);   CHECK(r.reported);
   RowOf(p, CODEC_HEVC_MAIN10, &r); CHECK(r.reported);
   p = BuildProfilePlan(true, 1, false, 0, STATE_V2_AV1, MAP_V381_AV1);
   CHECK(p.reportedCount == 4);
   CHECK(GuidEqual(p.reportedGuids[3], PROFILE_TABLE[CODEC_AV1_MAIN].guid));
   RowOf(p, CODEC_AV1_MAIN, &r);  CHECK(r.reported && r.status == ROW_REPORTED);
   /* AV1 没有专利开关：H.264 开关关时 AV1 照报。 */
   p = BuildProfilePlan(false, 0, false, 0, STATE_V2_AV1, MAP_V381_AV1);
   CHECK(p.reportedCount == 3);
   RowOf(p, CODEC_H264, &r);      CHECK(r.status == ROW_SWITCH_OFF);
   RowOf(p, CODEC_AV1_MAIN, &r);  CHECK(r.reported);
   /* AV1 与 H.264 两行收两种输出：NV12（8 位码流）与 P010（10 位码流）；其余各行
    * 只收一种。 */
   CHECK(PROFILE_TABLE[CODEC_AV1_MAIN].outputFormat == OUTPUT_FORMAT_NV12);
   CHECK(PROFILE_TABLE[CODEC_AV1_MAIN].outputFormatAlt == OUTPUT_FORMAT_P010);
   CHECK(ProfileAcceptsOutput(PROFILE_TABLE[CODEC_AV1_MAIN], OUTPUT_FORMAT_NV12));
   CHECK(ProfileAcceptsOutput(PROFILE_TABLE[CODEC_AV1_MAIN], OUTPUT_FORMAT_P010));
   CHECK(!ProfileAcceptsOutput(PROFILE_TABLE[CODEC_AV1_MAIN], 107u));
   /* H.264 没有 High10 的 GUID，10 位经同一行报 P010 输出（见 PROFILE_TABLE 的注释）。 */
   CHECK(PROFILE_TABLE[CODEC_H264].outputFormat == OUTPUT_FORMAT_NV12);
   CHECK(PROFILE_TABLE[CODEC_H264].outputFormatAlt == OUTPUT_FORMAT_P010);
   CHECK(ProfileAcceptsOutput(PROFILE_TABLE[CODEC_H264], OUTPUT_FORMAT_NV12));
   CHECK(ProfileAcceptsOutput(PROFILE_TABLE[CODEC_H264], OUTPUT_FORMAT_P010));
   CHECK(!ProfileAcceptsOutput(PROFILE_TABLE[CODEC_H264], 107u));
   CHECK(!ProfileAcceptsOutput(PROFILE_TABLE[CODEC_HEVC_MAIN10], OUTPUT_FORMAT_NV12));
   CHECK(ProfileAcceptsOutput(PROFILE_TABLE[CODEC_VP9_PROFILE2], OUTPUT_FORMAT_P010));
   /* 表里第二种输出格式只有四处：AV1 与 H.264（P010）与两个 422 行（YUY2，相机管线
    * 与 FrameServer 的源端解码要 NV12 或 YUY2）；其余各行只收一种。 */
   for (int i = 0; i < CODEC_COUNT; ++i) {
      const Codec c = PROFILE_TABLE[i].codec;
      const uint32_t want = (c == CODEC_AV1_MAIN || c == CODEC_H264)
                               ? OUTPUT_FORMAT_P010
                         : (c == CODEC_MJPEG_422 || c == CODEC_JPEG_422)
                              ? OUTPUT_FORMAT_YUY2
                              : 0u;

      CHECK(PROFILE_TABLE[i].outputFormatAlt == want);
   }
}

/* ---- 2. 开关缺省判定与节点可用性 ---- */
static void
test_switch_and_state(void)
{
   CHECK(SwitchOn(false, 0) == false);          /* 不存在 = 关 */
   CHECK(SwitchOn(false, 1) == false);          /* 类型不对 / 回调缺失按不存在，值不参与 */
   CHECK(SwitchOn(true, 0) == false);           /* 0 = 关 */
   CHECK(SwitchOn(true, 1) == true);            /* 1 = 开 */
   CHECK(SwitchOn(true, 2) == false);           /* 其它值 = 关 */
   CHECK(SwitchOn(true, 0xFFFFFFFFu) == false); /* 全 1 = 关 */

   CHECK(DecoderAvailable(STATE_ON, MAP_V381) == true);
   CHECK(DecoderAvailable(STATE_DEFAULT, MAP_NONE) == false);
   /* Size / Version / Running / VideoEnable 任一不满足、或 VDPU381 没有节点都判
    * 不可用。 */
   VideoState s = STATE_ON;
   s.Size = 60;     CHECK(DecoderAvailable(s, MAP_V381) == false);
   s = STATE_ON; s.Version = 2; CHECK(DecoderAvailable(s, MAP_V381) == false); /* 版本 2 却只有 64 字节 */
   s = STATE_ON; s.Version = 0; CHECK(DecoderAvailable(s, MAP_V381) == false);
   s = STATE_ON; s.Nodes = 1;   CHECK(DecoderAvailable(s, MAP_NONE) == false);
   s = STATE_ON; s.Running = 0; CHECK(DecoderAvailable(s, MAP_V381) == false);
   /* VideoEnable = 0 时内核不为视频上电，即使读数的其余项看似可用也不报。 */
   s = STATE_ON; s.VideoEnable = 0; CHECK(DecoderAvailable(s, MAP_V381) == false);
   s = STATE_ON; s.VideoEnable = 2; CHECK(DecoderAvailable(s, MAP_V381) == false);
   /* Nodes 不再参与判定：节点数与映射不一致时按映射判。 */
   s = STATE_ON; s.Nodes = 1;   CHECK(DecoderAvailable(s, MAP_V381) == true);
   s = STATE_ON; s.Nodes = 5;   CHECK(DecoderAvailable(s, MAP_NONE) == false);

   /* 版本与大小：版本 1 恰 64 字节；版本 2 不少于 104 字节；版本 3 只在末尾追加。 */
   s = STATE_V2_ON;
   CHECK(VideoStateAbiOk(s));
   s.Size = 103; CHECK(!VideoStateAbiOk(s));
   s.Size = 64;  CHECK(!VideoStateAbiOk(s));
   s = STATE_V2_ON; s.Version = 3; s.Size = 128; CHECK(VideoStateAbiOk(s));
   s = STATE_ON; s.Size = 104; CHECK(!VideoStateAbiOk(s));          /* 版本 1 却是 104 字节 */
   s = STATE_V2_ON; s.Version = 0xFFFFFFFFu; CHECK(VideoStateAbiOk(s)); /* 未来版本只在末尾追加 */

   /* 按单元：VDPU381（H.264、VP9）与 VDPU981（AV1）。 */
   CHECK(CodecNodeAvailable(STATE_V2_OFF, MAP_NONE, CODEC_H264) == false);
   CHECK(CodecNodeAvailable(STATE_V2_OFF, MAP_NONE, CODEC_AV1_MAIN) == false);
   CHECK(CodecNodeAvailable(STATE_V2_ON, MAP_V381, CODEC_H264) == true);
   CHECK(CodecNodeAvailable(STATE_V2_ON, MAP_V381, CODEC_VP9_PROFILE0) == true);
   CHECK(CodecNodeAvailable(STATE_V2_ON, MAP_V381, CODEC_AV1_MAIN) == false);
   CHECK(CodecNodeAvailable(STATE_V2_AV1, MAP_V381_AV1, CODEC_H264) == true);
   CHECK(CodecNodeAvailable(STATE_V2_AV1, MAP_V381_AV1, CODEC_AV1_MAIN) == true);
   /* 版本 1 的内核不报 VDPU981 的节点：Nodes 即使读到 3 也不报 AV1。 */
   s = STATE_ON; s.Nodes = 3;
   CHECK(CodecNodeAvailable(s, MAP_V381, CODEC_AV1_MAIN) == false);
   CHECK(CodecNodeAvailable(s, MAP_V381, CODEC_H264) == true);
   /* AV1 也要 VideoEnable 与 Running。 */
   s = STATE_V2_AV1; s.Running = 0;     CHECK(CodecNodeAvailable(s, MAP_V381_AV1, CODEC_AV1_MAIN) == false);
   s = STATE_V2_AV1; s.VideoEnable = 0; CHECK(CodecNodeAvailable(s, MAP_V381_AV1, CODEC_AV1_MAIN) == false);
   /* 读失败（全 0）映射齐全也都不可用。 */
   s = VideoStateFromE08(false, 0, 0, 0, 0, 0, 0);
   CHECK(CodecNodeAvailable(s, MAP_V381_AV1, CODEC_H264) == false);
   CHECK(CodecNodeAvailable(s, MAP_V381_AV1, CODEC_AV1_MAIN) == false);
   /* 版本 1 的内核只回填 64 字节，仍收下；版本 2 回填 104 字节。 */
   s = VideoStateFromE08(true, 104, 2, 3, 1, 1, 104);
   CHECK(CodecNodeAvailable(s, MAP_V381_AV1, CODEC_AV1_MAIN) == true);
   s = VideoStateFromE08(true, 64, 1, 2, 1, 1, 64);
   CHECK(CodecNodeAvailable(s, MAP_V381, CODEC_H264) == true);
}

/* ---- 3. 解码配置 ---- */
static void
test_decoder_config(void)
{
   CapsGuid h264 = PROFILE_TABLE[CODEC_H264].guid;
   CapsGuid hevc = PROFILE_TABLE[CODEC_HEVC_MAIN].guid;
   CapsGuid vp9p0 = PROFILE_TABLE[CODEC_VP9_PROFILE0].guid;
   CapsGuid vp9p2 = PROFILE_TABLE[CODEC_VP9_PROFILE2].guid;

   ProfilePlan on = BuildProfilePlan(true, 1, false, 0, STATE_ON, MAP_V381);
   DecoderConfigSpec spec = DecoderConfigSpecForProfile(h264, on);
   CHECK(GuidEqual(spec.guidConfigBitstreamEncryption, GUID_NO_ENCRYPT));
   CHECK(GuidEqual(spec.guidConfigMBcontrolEncryption, GUID_NO_ENCRYPT));
   CHECK(GuidEqual(spec.guidConfigResidDiffEncryption, GUID_NO_ENCRYPT));
   CHECK(spec.configBitstreamRaw == CONFIG_BITSTREAM_RAW_H264);

   /* VP9 的配置：三个加密 GUID 同样为 DXVA_NoEncrypt，ConfigBitstreamRaw = 1
    * （Chromium 选 VP9 解码配置的要求）。 */
   spec = DecoderConfigSpecForProfile(vp9p0, on);
   CHECK(GuidEqual(spec.guidConfigBitstreamEncryption, GUID_NO_ENCRYPT));
   CHECK(GuidEqual(spec.guidConfigMBcontrolEncryption, GUID_NO_ENCRYPT));
   CHECK(GuidEqual(spec.guidConfigResidDiffEncryption, GUID_NO_ENCRYPT));
   CHECK(spec.configBitstreamRaw == CONFIG_BITSTREAM_RAW_VP9);
   CHECK(CONFIG_BITSTREAM_RAW_H264 == 2 && CONFIG_BITSTREAM_RAW_VP9 == 1);

   /* 被报出的 profile 一项配置；未报出的零项。 */
   CHECK(DecoderConfigCount(h264, on) == 1);
   CHECK(DecoderConfigCount(vp9p0, on) == 1);
   CHECK(DecoderConfigCount(hevc, on) == 0);  /* HEVC 开关关 */
   CHECK(DecoderConfigCount(vp9p2, on) == 1); /* P010 输出就绪 */

   /* HEVC 的配置：开关开时两行各一项，三个加密 GUID 为 DXVA_NoEncrypt，
    * ConfigBitstreamRaw = 1（短片格式 DXVA_Slice_HEVC_Short）。 */
   CapsGuid hevc10 = PROFILE_TABLE[CODEC_HEVC_MAIN10].guid;
   ProfilePlan hon = BuildProfilePlan(true, 1, true, 1, STATE_ON, MAP_V381);
   CHECK(DecoderConfigCount(hevc, hon) == 1);
   CHECK(DecoderConfigCount(hevc10, hon) == 1);
   for (int k = 0; k < 2; ++k) {
      spec = DecoderConfigSpecForProfile(k == 0 ? hevc : hevc10, hon);
      CHECK(GuidEqual(spec.guidConfigBitstreamEncryption, GUID_NO_ENCRYPT));
      CHECK(GuidEqual(spec.guidConfigMBcontrolEncryption, GUID_NO_ENCRYPT));
      CHECK(GuidEqual(spec.guidConfigResidDiffEncryption, GUID_NO_ENCRYPT));
      CHECK(spec.configBitstreamRaw == 1u);
   }
   CHECK(CONFIG_BITSTREAM_RAW_HEVC == 1);
   CHECK(ConfigBitstreamRawForCodec(CODEC_HEVC_MAIN) == 1u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_HEVC_MAIN10) == 1u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_VP9_PROFILE2) == 1u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_H264) == 2u);
   ProfilePlan off = BuildProfilePlan(false, 0, false, 0, STATE_ON, MAP_V381);
   CHECK(DecoderConfigCount(h264, off) == 0);
   CHECK(DecoderConfigCount(vp9p0, off) == 1); /* 无开关，H.264 关也报 */

   /* AV1：ConfigBitstreamRaw = 1；只在节点 2 可用时一项配置。 */
   CapsGuid av1 = PROFILE_TABLE[CODEC_AV1_MAIN].guid;
   spec = DecoderConfigSpecForProfile(av1, on);
   CHECK(spec.configBitstreamRaw == 1u);
   CHECK(GuidEqual(spec.guidConfigBitstreamEncryption, GUID_NO_ENCRYPT));
   CHECK(DecoderConfigCount(av1, on) == 0);
   CHECK(DecoderConfigCount(av1, BuildProfilePlan(false, 0, false, 0, STATE_V2_AV1, MAP_V381_AV1)) == 1);

   /* GUID_NO_ENCRYPT 与 DXVA_NoEncrypt 的十六进制分量核对（SDK 符号在链接时核对）。 */
   CHECK(GUID_NO_ENCRYPT.a == 0x1b81bed0u);
   CHECK(GUID_NO_ENCRYPT.d[0] == 0xb9 && GUID_NO_ENCRYPT.d[7] == 0xc5);
}

/* ---- 4. H.264 四类缓冲信息：逐字节手算 + 结构大小 ---- */
static void
test_buffer_info(void)
{
   /* 锁定 pack=1 下的 DXVA 结构字节大小。 */
   CHECK((uint32_t)sizeof(DXVA_Slice_H264_Short) == 10u);   /* 4+4+2 */
   CHECK((uint32_t)sizeof(DXVA_Qmatrix_H264) == 224u);      /* 6*16 + 2*64 */

   /* 宏块数与片控制上限。 */
   CHECK(MacroblockCount(176, 144) == 99u);     /* ceil(176/16)=11 × ceil(144/16)=9 */
   CHECK(SliceControlCap(176, 144) == 99u);     /* min(99,4096) */
   CHECK(MacroblockCount(1920, 1080) == 8160u); /* 120 × 68 */
   CHECK(SliceControlCap(1920, 1080) == 4096u); /* min(8160,4096) */

   /* 码流块：max(ceil(宽×align16(高)×152/100), 2MiB) 按 64KiB 向上取整。 */
   CHECK(BitstreamBufferSize(176, 144) == 2097152u);   /* 38523 → 取 2MiB，整除 64KiB */
   CHECK(BitstreamBufferSize(1920, 1080) == 3211264u); /* 3175220 → 49×64KiB */
   CHECK(BitstreamBufferSize(1920, 1088) == 3211264u); /* 高度已对齐：与 1080 相同 */

   /* 176×144 四类逐字节核对。 */
   BufferInfo b;
   b = H264BufferInfo(0, 176, 144); CHECK(b.type == BUFFER_PICTURE_PARAMETERS && b.size == (uint32_t)sizeof(DXVA_PicParams_H264) && b.usage == 3);
   b = H264BufferInfo(1, 176, 144); CHECK(b.type == BUFFER_INVERSE_QUANTIZATION_MATRIX && b.size == 224u && b.usage == 3);
   b = H264BufferInfo(2, 176, 144); CHECK(b.type == BUFFER_SLICE_CONTROL && b.size == 10u * 99u && b.usage == 3); /* 990 */
   b = H264BufferInfo(3, 176, 144); CHECK(b.type == BUFFER_BITSTREAM && b.size == 2097152u && b.usage == 3);
   CHECK(H264BufferInfo(4, 176, 144).type == 0); /* 越界索引 */
   CHECK(H264_BUFFER_TYPE_COUNT == 4);

   /* 1920×1080 四类逐字节核对。 */
   b = H264BufferInfo(0, 1920, 1080); CHECK(b.type == BUFFER_PICTURE_PARAMETERS && b.size == (uint32_t)sizeof(DXVA_PicParams_H264) && b.usage == 3);
   b = H264BufferInfo(1, 1920, 1080); CHECK(b.type == BUFFER_INVERSE_QUANTIZATION_MATRIX && b.size == 224u && b.usage == 3);
   b = H264BufferInfo(2, 1920, 1080); CHECK(b.type == BUFFER_SLICE_CONTROL && b.size == 10u * 4096u && b.usage == 3); /* 40960 */
   b = H264BufferInfo(3, 1920, 1080); CHECK(b.type == BUFFER_BITSTREAM && b.size == 3211264u && b.usage == 3);

   /* VP9 三类缓冲：图像参数按 1 字节对齐的 DXVA_PicParams_VP9（208 字节），
    * 片控制是单个 DXVA_Slice_VPx_Short（10 字节，VP9 一帧只交 1 项），码流与
    * H.264 同一算式。 */
   CHECK((uint32_t)sizeof(DXVA_PicParams_VP9) == 208u);
   CHECK((uint32_t)sizeof(DXVA_Slice_VPx_Short) == 10u);   /* 4+4+2 */
   CHECK(VP9_BUFFER_TYPE_COUNT == 3);
   b = Vp9BufferInfo(0, 176, 144); CHECK(b.type == BUFFER_PICTURE_PARAMETERS && b.size == 208u && b.usage == 3);
   b = Vp9BufferInfo(1, 176, 144); CHECK(b.type == BUFFER_SLICE_CONTROL && b.size == 10u && b.usage == 3);
   b = Vp9BufferInfo(2, 176, 144); CHECK(b.type == BUFFER_BITSTREAM && b.size == 2097152u && b.usage == 3);
   CHECK(Vp9BufferInfo(3, 176, 144).type == 0); /* 越界索引 */
   b = Vp9BufferInfo(2, 1920, 1080); CHECK(b.type == BUFFER_BITSTREAM && b.size == BitstreamBufferSize(1920, 1080));
   b = Vp9BufferInfo(2, 8192, 4352); CHECK(b.size == BitstreamBufferSize(8192, 4352)); /* 8K 段 */
   /* VP9 profile 2 与 profile 0 同三类。 */
   CHECK(DecoderBufferTypeCountForCodec(CODEC_VP9_PROFILE2) == 3u);
   b = DecoderBufferInfo(CODEC_VP9_PROFILE2, 0, 1280, 720); CHECK(b.type == BUFFER_PICTURE_PARAMETERS && b.size == 208u);
   b = DecoderBufferInfo(CODEC_VP9_PROFILE2, 1, 1280, 720); CHECK(b.type == BUFFER_SLICE_CONTROL && b.size == 10u);

   /* AV1 三类缓冲：图像参数按 1 字节对齐的 DXVA_PicParams_AV1（912 字节），
    * tile 控制 128 项 DXVA_Tile_AV1（每项 16 字节，共 2048），码流与 H.264 同一
    * 算式。图像参数放得进提交路径按 H.264 图像参数（1040 字节）开的落点。 */
   CHECK((uint32_t)sizeof(DXVA_PicParams_AV1) == 912u);
   CHECK((uint32_t)sizeof(DXVA_Tile_AV1) == 16u);   /* 4+4+2+2+2+1+1 */
   CHECK(sizeof(DXVA_PicParams_AV1) <= sizeof(DXVA_PicParams_H264));
   CHECK(AV1_BUFFER_TYPE_COUNT == 3 && AV1_TILE_MAX == 128);
   CHECK(DecoderBufferTypeCountForCodec(CODEC_AV1_MAIN) == 3u);
   b = Av1BufferInfo(0, 352, 288); CHECK(b.type == BUFFER_PICTURE_PARAMETERS && b.size == 912u && b.usage == 3);
   b = Av1BufferInfo(1, 352, 288); CHECK(b.type == BUFFER_SLICE_CONTROL && b.size == 2048u && b.usage == 3);
   b = Av1BufferInfo(2, 352, 288); CHECK(b.type == BUFFER_BITSTREAM && b.size == 2097152u && b.usage == 3);
   CHECK(Av1BufferInfo(3, 352, 288).type == 0); /* 越界索引 */
   b = Av1BufferInfo(2, 4096, 2304); CHECK(b.size == BitstreamBufferSize(4096, 2304));

   /* HEVC 四类：图像参数 DXVA_PicParams_HEVC（232 字节）、量化矩阵
    * DXVA_Qmatrix_HEVC（6×16 + 6×64 + 6×64 + 2×64 + 6 + 2 = 1000 字节）、片控制
    * DXVA_Slice_HEVC_Short（10 字节）× min(600, 16×16 的 CTB 数)、码流同一算式。 */
   CHECK((uint32_t)sizeof(DXVA_PicParams_HEVC) == 232u);
   CHECK((uint32_t)sizeof(DXVA_Qmatrix_HEVC) == 1000u);
   CHECK((uint32_t)sizeof(DXVA_Slice_HEVC_Short) == 10u);
   CHECK(DecoderBufferTypeCountForCodec(CODEC_HEVC_MAIN) == 4u);
   CHECK(DecoderBufferTypeCountForCodec(CODEC_HEVC_MAIN10) == 4u);
   CHECK(HevcSliceControlCap(64, 64) == 16u);      /* 4 × 4 */
   CHECK(HevcSliceControlCap(320, 240) == 300u);   /* 20 × 15 */
   CHECK(HevcSliceControlCap(352, 288) == 396u);   /* 22 × 18 */
   CHECK(HevcSliceControlCap(1280, 720) == 600u);  /* 3600 取 600 */
   CHECK(HevcSliceControlCap(8192, 4352) == 600u);
   for (int k = 0; k < 2; ++k) {
      const Codec c = k == 0 ? CODEC_HEVC_MAIN : CODEC_HEVC_MAIN10;
      b = DecoderBufferInfo(c, 0, 320, 240); CHECK(b.type == BUFFER_PICTURE_PARAMETERS && b.size == 232u && b.usage == 3);
      b = DecoderBufferInfo(c, 1, 320, 240); CHECK(b.type == BUFFER_INVERSE_QUANTIZATION_MATRIX && b.size == 1000u && b.usage == 3);
      b = DecoderBufferInfo(c, 2, 320, 240); CHECK(b.type == BUFFER_SLICE_CONTROL && b.size == 10u * 300u && b.usage == 3);
      b = DecoderBufferInfo(c, 3, 320, 240); CHECK(b.type == BUFFER_BITSTREAM && b.size == 2097152u && b.usage == 3);
      b = DecoderBufferInfo(c, 2, 1920, 1080); CHECK(b.size == 6000u);
      b = DecoderBufferInfo(c, 3, 1920, 1080); CHECK(b.size == 3211264u);
      CHECK(DecoderBufferInfo(c, 4, 320, 240).type == 0); /* 越界索引 */
   }
}

/* ---- 5. 尺寸核对 ---- */
static void
test_size_check(void)
{
   CHECK(DecoderSizeSupported(62, 64) == false);      /* 宽低于下限 */
   CHECK(DecoderSizeSupported(64, 62) == false);      /* 高低于下限 */
   CHECK(DecoderSizeSupported(64, 64) == true);       /* 下限端点 */
   CHECK(DecoderSizeSupported(176, 144) == true);
   CHECK(DecoderSizeSupported(1920, 1080) == true);
   CHECK(DecoderSizeSupported(4096, 2304) == true);
   CHECK(DecoderSizeSupported(16384, 64) == true);    /* 上限端点 */
   CHECK(DecoderSizeSupported(16384, 16384) == true);
   CHECK(DecoderSizeSupported(16386, 64) == false);   /* 宽超上限 */
   CHECK(DecoderSizeSupported(64, 16386) == false);   /* 高超上限 */
   CHECK(DecoderSizeSupported(177, 144) == false);    /* 奇数宽 */
   CHECK(DecoderSizeSupported(176, 145) == false);    /* 奇数高 */

   /* VP9 的尺寸：宽 64～8192、高 64～4352，允许奇数（VP9 的编码尺寸在超块
    * 边缘可以不是偶数）。 */
   CHECK(Vp9DecoderSizeSupported(64, 64) == true);
   CHECK(Vp9DecoderSizeSupported(63, 64) == false);       /* 宽低于下限 */
   CHECK(Vp9DecoderSizeSupported(64, 63) == false);       /* 高低于下限 */
   CHECK(Vp9DecoderSizeSupported(65, 64) == true);        /* 奇数宽 */
   CHECK(Vp9DecoderSizeSupported(64, 65) == true);        /* 奇数高 */
   CHECK(Vp9DecoderSizeSupported(320, 240) == true);
   CHECK(Vp9DecoderSizeSupported(1280, 720) == true);
   CHECK(Vp9DecoderSizeSupported(8192, 4352) == true);    /* 两向上限端点 */
   CHECK(Vp9DecoderSizeSupported(8193, 4352) == false);   /* 宽超上限 */
   CHECK(Vp9DecoderSizeSupported(8192, 4353) == false);   /* 高超上限 */

   /* AV1 的尺寸：宽 64～4096、高 64～2304，允许奇数（向量 66×66、196×196 之外，
    * 编码尺寸可以是奇数）。建 AV1 解码器按同一组界核。 */
   CHECK(Av1DecoderSizeSupported(64, 64) == true);
   CHECK(Av1DecoderSizeSupported(66, 66) == true);
   CHECK(Av1DecoderSizeSupported(65, 67) == true);
   CHECK(Av1DecoderSizeSupported(63, 64) == false);
   CHECK(Av1DecoderSizeSupported(64, 63) == false);
   CHECK(Av1DecoderSizeSupported(1920, 1080) == true);
   CHECK(Av1DecoderSizeSupported(4096, 2304) == true);
   CHECK(Av1DecoderSizeSupported(4097, 2304) == false);
   CHECK(Av1DecoderSizeSupported(4096, 2305) == false);
   CHECK(DecoderSizeSupportedFor(CODEC_AV1_MAIN, 65, 67) == true);
   CHECK(DecoderSizeSupportedFor(CODEC_AV1_MAIN, 7680, 4320) == false);
   CHECK(DecoderSizeSupportedFor(CODEC_H264, 65, 67) == false);

   /* HEVC 与 VP9 同档：宽 64～8192、高 64～4352，允许奇数。 */
   for (int k = 0; k < 2; ++k) {
      const Codec c = k == 0 ? CODEC_HEVC_MAIN : CODEC_HEVC_MAIN10;
      CHECK(DecoderSizeSupportedFor(c, 64, 64) == true);
      CHECK(DecoderSizeSupportedFor(c, 72, 64) == true);      /* 宽不是 16 的倍数 */
      CHECK(DecoderSizeSupportedFor(c, 63, 64) == false);
      CHECK(DecoderSizeSupportedFor(c, 64, 63) == false);
      CHECK(DecoderSizeSupportedFor(c, 65, 65) == true);
      CHECK(DecoderSizeSupportedFor(c, 3840, 2160) == true);
      CHECK(DecoderSizeSupportedFor(c, 8192, 4352) == true);
      CHECK(DecoderSizeSupportedFor(c, 8193, 4352) == false);
      CHECK(DecoderSizeSupportedFor(c, 8192, 4353) == false);
   }
}

/* ---- 6. QUERY_DECODER_CAPS 与下采样 / 直方图 ---- */
static void
test_query_caps(void)
{
   const uint32_t W = 7680, H = 4320;
   Rational r30     = { 30, 1 };
   Rational rExact  = { 995328000u, 33177600u }; /* 恰为 7680×4320×30 */
   Rational rPlus1  = { 995328001u, 33177600u }; /* 多一个像素 / 秒 */

   /* 像素率恰为 7680×4320×30 → 0。 */
   CHECK(DecoderCapsForSizeAndRate(W, H, r30) == 0u);
   /* 恰为界但用大分母表示（等值）→ 0。 */
   CHECK(DecoderCapsForSizeAndRate(W, H, rExact) == 0u);
   /* 多一个像素 / 秒 → NON_REAL_TIME。 */
   CHECK(DecoderCapsForSizeAndRate(W, H, rPlus1) == CAPS_NON_REAL_TIME);
   /* 1080p30 远低于界 → 0（开发板判据第 3 步 caps_decoder_caps）。 */
   CHECK(DecoderCapsForSizeAndRate(1920, 1080, r30) == 0u);
   /* 尺寸超范围 → UNSUPPORTED（不看像素率）。 */
   CHECK(DecoderCapsForSizeAndRate(16386, 64, r30) == CAPS_UNSUPPORTED);
   CHECK(DecoderCapsForSizeAndRate(62, 64, r30) == CAPS_UNSUPPORTED);
   CHECK(DecoderCapsForSizeAndRate(177, 144, r30) == CAPS_UNSUPPORTED);

   /* VP9 的界是 7680×4320×60：恰为界 → 0，多一个像素 / 秒 → NON_REAL_TIME。 */
   Rational r60    = { 60, 1 };
   Rational r60p1  = { 1990656001u, 33177600u }; /* 60 + 1/33177600 */
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, W, H, r60) == 0u);
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, W, H, r60p1) == CAPS_NON_REAL_TIME);
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE2, W, H, r60) == 0u);
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, 1920, 1080, r60) == 0u);
   /* 8192×4352：60 帧每秒超过 8K60 的界，30 帧每秒在界内。 */
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, 8192, 4352, r60) == CAPS_NON_REAL_TIME);
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, 8192, 4352, r30) == 0u);
   /* VP9 的尺寸超范围 → UNSUPPORTED。 */
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, 8193, 4352, r60) == CAPS_UNSUPPORTED);
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, 8192, 4353, r60) == CAPS_UNSUPPORTED);
   CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, 63, 64, r60) == CAPS_UNSUPPORTED);
   /* H.264 仍按 8K30：同一个 8K60 查询答 NON_REAL_TIME；未被报出的格式答
    * UNSUPPORTED。 */
   CHECK(DecoderCapsForProfile(CODEC_H264, W, H, r60) == CAPS_NON_REAL_TIME);
   CHECK(DecoderCapsForProfile(CODEC_H264, W, H, r30) == 0u);
   /* AV1 的界是 4096×2304×60：恰为界 → 0，多一个像素 / 秒 → NON_REAL_TIME；
    * 超出 4096×2304 → UNSUPPORTED。 */
   Rational a60p1 = { 566231041u, 9437184u };  /* 60 + 1/9437184 */
   CHECK(DecoderCapsForProfile(CODEC_AV1_MAIN, 4096, 2304, r60) == 0u);
   CHECK(DecoderCapsForProfile(CODEC_AV1_MAIN, 4096, 2304, a60p1) == CAPS_NON_REAL_TIME);
   CHECK(DecoderCapsForProfile(CODEC_AV1_MAIN, 1920, 1080, r60) == 0u);
   CHECK(DecoderCapsForProfile(CODEC_AV1_MAIN, 4097, 2304, r30) == CAPS_UNSUPPORTED);
   CHECK(DecoderCapsForProfile(CODEC_AV1_MAIN, W, H, r30) == CAPS_UNSUPPORTED);
   /* HEVC 的界是 7680×4320×60（与 VP9 同）；尺寸超范围答 UNSUPPORTED。 */
   CHECK(DecoderCapsForProfile(CODEC_HEVC_MAIN, W, H, r60) == 0u);
   CHECK(DecoderCapsForProfile(CODEC_HEVC_MAIN10, W, H, r60) == 0u);
   CHECK(DecoderCapsForProfile(CODEC_HEVC_MAIN, W, H, r60p1) == CAPS_NON_REAL_TIME);
   CHECK(DecoderCapsForProfile(CODEC_HEVC_MAIN10, 1920, 1080, r30) == 0u);
   CHECK(DecoderCapsForProfile(CODEC_HEVC_MAIN, 8192, 4352, r60) == CAPS_NON_REAL_TIME);
   CHECK(DecoderCapsForProfile(CODEC_HEVC_MAIN, 8193, 4352, r30) == CAPS_UNSUPPORTED);

   /* 下采样三种与直方图答不支持；解码能力按上面的答复。 */
   CHECK(QuerySupported((CapabilityQuery)QUERY_DECODER_DOWNSAMPLING) == false);
   CHECK(QuerySupported((CapabilityQuery)QUERY_RECOMMEND_DECODER_DOWNSAMPLING) == false);
   CHECK(QuerySupported((CapabilityQuery)QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT) == false);
   CHECK(QuerySupported((CapabilityQuery)QUERY_DECODER_HISTOGRAM) == false);
   CHECK(QuerySupported((CapabilityQuery)QUERY_DECODER_CAPS) == true);

   /* 按类型逐值分派：DDI 枚举的 2～6 各有答复，表外的 0、1、7 与大数一律
    * UNKNOWN（不再当作 DECODER_CAPS 写 Caps）。 */
   CHECK(QueryAnswerOf(QUERY_DECODER_CAPS) == QUERY_ANSWER_DECODER_CAPS);
   CHECK(QueryAnswerOf(QUERY_DECODER_DOWNSAMPLING) == QUERY_ANSWER_NOT_SUPPORTED);
   CHECK(QueryAnswerOf(QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT) ==
         QUERY_ANSWER_NOT_SUPPORTED);
   CHECK(QueryAnswerOf(QUERY_RECOMMEND_DECODER_DOWNSAMPLING) ==
         QUERY_ANSWER_NO_DOWNSAMPLE);
   CHECK(QueryAnswerOf(QUERY_DECODER_HISTOGRAM) == QUERY_ANSWER_NO_HISTOGRAM);
   CHECK(QueryAnswerOf(0u) == QUERY_ANSWER_UNKNOWN);
   CHECK(QueryAnswerOf(1u) == QUERY_ANSWER_UNKNOWN);
   CHECK(QueryAnswerOf(7u) == QUERY_ANSWER_UNKNOWN);
   CHECK(QueryAnswerOf(0xFFFFFFFFu) == QUERY_ANSWER_UNKNOWN);
   CHECK(QuerySupported((CapabilityQuery)0) == false);
   CHECK(QuerySupported((CapabilityQuery)7) == false);
}

/* ---- 16. 解码能力按加密类型判定（DecoderCapsCryptoAllowed）----
 * 输入是 GUID 在内存里的 16 字节（小端）。DXVA_NoEncrypt、AES128_CTR 与
 * KEY_EXCHANGE_HW_PROTECTION 的字节取自期望值脚本的输出；GUID_NULL 全 0。放行
 * 时（空指针与 DXVA_NoEncrypt）解码答复与改前逐值相同：QUERY_DECODER_CAPS 只在
 * 加密类型不允许时改变回答。 */
static void
test_decoder_caps_crypto(void)
{
   /* DXVA_NoEncrypt = {1B81BED0-A0C7-11D3-B984-00C04F2E73C5} */
   static const uint8_t no_encrypt[16] = {
      0xd0, 0xbe, 0x81, 0x1b, 0xc7, 0xa0, 0xd3, 0x11,
      0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5,
   };
   /* D3D11_CRYPTO_TYPE_AES128_CTR = {9B6BD711-4F74-41C9-9E7B-0BE2D7D93B4F}。
    * 与 D3D9 的 D3DCRYPTOTYPE_AES128_CTR 同值。 */
   static const uint8_t aes128_ctr[16] = {
      0x11, 0xd7, 0x6b, 0x9b, 0x74, 0x4f, 0xc9, 0x41,
      0x9e, 0x7b, 0x0b, 0xe2, 0xd7, 0xd9, 0x3b, 0x4f,
   };
   /* D3D11_KEY_EXCHANGE_HW_PROTECTION = {B1170D8A-628D-4DA3-AD3B-82DDB08B4970} */
   static const uint8_t key_exchange_hw[16] = {
      0x8a, 0x0d, 0x17, 0xb1, 0x8d, 0x62, 0xa3, 0x4d,
      0xad, 0x3b, 0x82, 0xdd, 0xb0, 0x8b, 0x49, 0x70,
   };
   /* DXVA_NoEncrypt 只改末字节（…73c5 → …73c4） */
   static const uint8_t no_encrypt_last_byte[16] = {
      0xd0, 0xbe, 0x81, 0x1b, 0xc7, 0xa0, 0xd3, 0x11,
      0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc4,
   };
   static const uint8_t guid_null[16] = { 0, 0, 0, 0, 0, 0, 0, 0,
                                          0, 0, 0, 0, 0, 0, 0, 0 };

   /* 字节本身与 Profile 表的常量同值（防止抄错）。 */
   {
      CapsGuid g;

      memcpy(&g, no_encrypt, sizeof g);
      CHECK(GuidEqual(g, GUID_NO_ENCRYPT));
   }

   /* 放行：没有加密类型（空指针），或恰为 DXVA_NoEncrypt。 */
   CHECK(DecoderCapsCryptoAllowed(false, NULL) == true);
   CHECK(DecoderCapsCryptoAllowed(false, no_encrypt) == true);
   CHECK(DecoderCapsCryptoAllowed(true, no_encrypt) == true);

   /* 拒绝：GUID_NULL 与两种加密类型，以及改了一个字节的 DXVA_NoEncrypt。 */
   CHECK(DecoderCapsCryptoAllowed(true, guid_null) == false);
   CHECK(DecoderCapsCryptoAllowed(true, aes128_ctr) == false);
   CHECK(DecoderCapsCryptoAllowed(true, key_exchange_hw) == false);
   CHECK(DecoderCapsCryptoAllowed(true, no_encrypt_last_byte) == false);

   /* 放行时的答复与改前相同：取第 6 段已经锁定的一组输入原样再运行一次。 */
   {
      Rational r30 = { 30, 1 };
      Rational r60 = { 60, 1 };

      CHECK(DecoderCapsForProfile(CODEC_H264, 7680, 4320, r30) == 0u);
      CHECK(DecoderCapsForProfile(CODEC_H264, 1920, 1080, r30) == 0u);
      CHECK(DecoderCapsForProfile(CODEC_H264, 7680, 4320, r60) ==
            CAPS_NON_REAL_TIME);
      CHECK(DecoderCapsForProfile(CODEC_VP9_PROFILE0, 8193, 4352, r60) ==
            CAPS_UNSUPPORTED);
      CHECK(DecoderCapsForProfile(CODEC_HEVC_MAIN, 1920, 1080, r30) == 0u);
      CHECK(DecoderCapsForProfile(CODEC_AV1_MAIN, 4096, 2304, r60) == 0u);
      CHECK(DecoderCapsForProfile(CODEC_AV1_MAIN, 4097, 2304, r30) ==
            CAPS_UNSUPPORTED);
   }
}

/* ---- profile GUID 分量核对（与 dxva.h 的 DXVA_Mode* 十六进制一致）---- */
static void
test_guid_values(void)
{
   const ProfileRow &h = PROFILE_TABLE[CODEC_H264];
   CHECK(h.guid.a == 0x1b81be68u);                    /* DXVA_ModeH264_E / D3D11 H264_VLD_NOFGT */
   CHECK(PROFILE_TABLE[CODEC_HEVC_MAIN].guid.a  == 0x5b11d51bu);
   CHECK(PROFILE_TABLE[CODEC_HEVC_MAIN10].guid.a == 0x107af0e0u);
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE0].guid.a == 0x463707f8u);
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE2].guid.a == 0xa4c749efu);
   CHECK(PROFILE_TABLE[CODEC_AV1_MAIN].guid.a     == 0xb8be4ccbu);
   CHECK(h.outputFormat == 103);                      /* DXGI_FORMAT_NV12 */
   CHECK(PROFILE_TABLE[CODEC_HEVC_MAIN10].outputFormat == 104); /* DXGI_FORMAT_P010 */
   CHECK(h.switchName == SwitchName(SWITCH_NAME_H264_IDX));
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE0].switchName == 0);
   /* VP9 与 HEVC 的输出格式、库就绪与输出就绪：都就绪；HEVC 两行受
    * VideoDecodeHevc 管。 */
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE0].outputFormat == 103);
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE2].outputFormat == 104);
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE0].libReady == true);
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE0].outputReady == true);
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE2].libReady == true);
   CHECK(PROFILE_TABLE[CODEC_VP9_PROFILE2].outputReady == true);
   CHECK(PROFILE_TABLE[CODEC_HEVC_MAIN].outputFormat == 103);
   CHECK(PROFILE_TABLE[CODEC_HEVC_MAIN].libReady && PROFILE_TABLE[CODEC_HEVC_MAIN].outputReady);
   CHECK(PROFILE_TABLE[CODEC_HEVC_MAIN10].libReady && PROFILE_TABLE[CODEC_HEVC_MAIN10].outputReady);
   CHECK(PROFILE_TABLE[CODEC_HEVC_MAIN].switchName == SwitchName(SWITCH_NAME_HEVC_IDX));
   CHECK(PROFILE_TABLE[CODEC_HEVC_MAIN10].switchName == SwitchName(SWITCH_NAME_HEVC_IDX));
   CHECK(PROFILE_TABLE[CODEC_AV1_MAIN].libReady && PROFILE_TABLE[CODEC_AV1_MAIN].outputReady);
   CHECK(PROFILE_TABLE[CODEC_AV1_MAIN].switchName == 0);
}

/* ---- 7. 接线级映射：开关读数 / 0xE08 读数 → VideoCaps 入参 ---- */

/* 与 VideoCaps.cpp 的 ReadAdapterSwitch 同一条请求构造（适配器键 +
 * REG_DWORD）。after_open：VideoCaps.cpp 恒传 true（CreateDevice 在
 * OpenAdapter 返回之后）；false 那段是"打开途中"的对照。 */
static ::d3d10umd_policy::RegSwitchRead
switch_read(bool after_open, unsigned cb_hr, unsigned status, unsigned size,
            unsigned dword)
{
   ::d3d10umd_policy::RegSwitchQuery q;
   memset(&q, 0, sizeof q);
   q.query_type = 1;         /* D3DDDI_QUERYREGISTRY_ADAPTERKEY */
   q.adapter_query_type = 1; /* D3DDDI_QUERYADAPTERTYPE_QUERYREGISTRY */
   q.cb_present = true;
   q.after_open = after_open;
   q.cb_hr = (long)cb_hr;
   q.status = status;
   q.size = size;
   q.dword = dword;
   return ::d3d10umd_policy::ParseAdapterRegistrySwitch(q);
}

static ::d3d10umd_policy::RegSwitchRead
switch_read_nocb(void)
{
   ::d3d10umd_policy::RegSwitchQuery q;
   memset(&q, 0, sizeof q);
   q.cb_present = false;
   q.after_open = true;
   return ::d3d10umd_policy::ParseAdapterRegistrySwitch(q);
}

static void
test_wire_switch_map(void)
{
   const ::d3d10umd_policy::RegSwitchRead on     = switch_read(true, 0, 0, 4, 1);
   const ::d3d10umd_policy::RegSwitchRead other  = switch_read(true, 0, 0, 4, 2);
   const ::d3d10umd_policy::RegSwitchRead miss   = switch_read(true, 0, 2, 0, 0);
   const ::d3d10umd_policy::RegSwitchRead badtyp = switch_read(true, 0, 0, 8, 0);
   const ::d3d10umd_policy::RegSwitchRead nocb   = switch_read_nocb();
   /* 打开途中回 INVALIDHANDLE = 时机未到；接线读数发生在打开之后，同一个码
    * 按"键里没这个值"记（开发板证据，Adapter.cpp 同口径）——两种都按关。 */
   const ::d3d10umd_policy::RegSwitchRead notready = switch_read(false, 0x88760873u, 0, 0, 0);
   const ::d3d10umd_policy::RegSwitchRead noval_after = switch_read(true, 0x88760873u, 0, 0, 0);

   CHECK(SwitchKindFromRead(on)     == SWITCH_KIND_ON);
   CHECK(SwitchKindFromRead(other)  == SWITCH_KIND_OFF_VALUE);
   CHECK(SwitchKindFromRead(miss)   == SWITCH_KIND_MISSING);
   CHECK(SwitchKindFromRead(badtyp) == SWITCH_KIND_WRONG_TYPE);
   CHECK(SwitchKindFromRead(nocb)   == SWITCH_KIND_NO_CALLBACK);
   CHECK(SwitchKindFromRead(notready) == SWITCH_KIND_NOT_READY); /* 时机未到 */
   CHECK(SwitchKindFromRead(noval_after) == SWITCH_KIND_MISSING);

   /* 读数 → SwitchOn 入参：只有读到 DWORD 才算"存在"。 */
   CHECK(SwitchPresentFromKind(SWITCH_KIND_ON) == true);
   CHECK(SwitchPresentFromKind(SWITCH_KIND_OFF_VALUE) == true);
   CHECK(SwitchPresentFromKind(SWITCH_KIND_MISSING) == false);
   CHECK(SwitchPresentFromKind(SWITCH_KIND_WRONG_TYPE) == false);
   CHECK(SwitchPresentFromKind(SWITCH_KIND_NO_CALLBACK) == false);
   CHECK(SwitchPresentFromKind(SWITCH_KIND_NOT_READY) == false);
   CHECK(SwitchValueFromKind(SWITCH_KIND_MISSING, 1u) == 0u);

   /* 端到端：开 + 节点可用 → 报 H.264；时机未到 / 回调缺失 / 类型不对 →
    * 按关，H.264 不报且原因是开关关；值为 2 → 同样关。 */
   ProfilePlan p = BuildProfilePlan(SwitchPresentFromKind(SwitchKindFromRead(on)), 1u,
                                    SwitchPresentFromKind(SwitchKindFromRead(miss)), 0u,
                                    STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 3);
   CHECK(p.rows[CODEC_H264].status == ROW_REPORTED);
   CHECK(p.rows[CODEC_VP9_PROFILE0].status == ROW_REPORTED);
   CHECK(p.rows[CODEC_HEVC_MAIN].status == ROW_SWITCH_OFF); /* 读到 missing 按关 */
   p = BuildProfilePlan(SwitchPresentFromKind(SwitchKindFromRead(notready)),
                        SwitchValueFromKind(SwitchKindFromRead(notready), 1u),
                        false, 0u, STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 2); /* 只剩 VP9 两个 profile */
   CHECK(p.rows[CODEC_H264].status == ROW_SWITCH_OFF);
   CHECK(p.rows[CODEC_VP9_PROFILE0].status == ROW_REPORTED);
   p = BuildProfilePlan(SwitchPresentFromKind(SwitchKindFromRead(other)),
                        SwitchValueFromKind(SwitchKindFromRead(other), 2u),
                        false, 0u, STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 2);
   CHECK(p.rows[CODEC_H264].status == ROW_SWITCH_OFF);
   p = BuildProfilePlan(SwitchPresentFromKind(SwitchKindFromRead(nocb)), 0u,
                        SwitchPresentFromKind(SwitchKindFromRead(badtyp)), 0u,
                        STATE_ON, MAP_V381);
   CHECK(p.reportedCount == 2);
   CHECK(p.rows[CODEC_H264].status == ROW_SWITCH_OFF);
   CHECK(p.rows[CODEC_HEVC_MAIN10].status == ROW_SWITCH_OFF); /* 类型不对按关 */

   /* 汇总行短词。 */
   CHECK(strcmp(ProfileReasonText(ROW_LIB_NOT_READY), "lib-not-ready") == 0);
   CHECK(strcmp(ProfileReasonText(ROW_OUTPUT_NOT_READY), "10bit-output-not-ready") == 0);
   CHECK(strcmp(ProfileReasonText(ROW_NODE_UNAVAILABLE), "node-unavailable") == 0);
   CHECK(strcmp(ProfileReasonText(ROW_SWITCH_OFF), "switch-off") == 0);
   CHECK(strcmp(SwitchKindText(SWITCH_KIND_NOT_READY), "not-ready") == 0);
}

/* 视频处理开关 VideoVpHw：只有"读到 DWORD 且值为 0"为关，其余都开（VpHwAllowed）。
 * 汇总行末尾追加的一段（VpHwSummaryAppend）。读数取与 VideoCaps.cpp 的
 * ReadAdapterSwitch 同一条构造（switch_read）。 */
static void
test_vphw(void)
{
   /* 读数每种 kind 的判定：读到 DWORD 且为 0 才关。 */
   CHECK(VpHwAllowed(SWITCH_KIND_ON, 1u) == true);
   CHECK(VpHwAllowed(SWITCH_KIND_OFF_VALUE, 0u) == false);
   CHECK(VpHwAllowed(SWITCH_KIND_OFF_VALUE, 2u) == true);
   CHECK(VpHwAllowed(SWITCH_KIND_MISSING, 0u) == true);
   CHECK(VpHwAllowed(SWITCH_KIND_WRONG_TYPE, 0u) == true);
   CHECK(VpHwAllowed(SWITCH_KIND_NOT_READY, 0u) == true);
   CHECK(VpHwAllowed(SWITCH_KIND_NO_CALLBACK, 0u) == true);
   CHECK(VpHwAllowed(SWITCH_KIND_CALL_FAILED, 0u) == true);
   CHECK(VpHwAllowed(SWITCH_KIND_BAD_STATUS, 0u) == true);

   /* 端到端：一次读数的结果换成 kind 与值再判（读到 0 关、读到 1 开、没有这个值
    * 开）。 */
   CHECK(VpHwAllowed(SwitchKindFromRead(switch_read(true, 0, 0, 4, 0)), 0u) ==
         false); /* 读到 0：关 */
   CHECK(VpHwAllowed(SwitchKindFromRead(switch_read(true, 0, 0, 4, 1)), 1u) ==
         true);  /* 读到 1：开 */
   CHECK(VpHwAllowed(SwitchKindFromRead(switch_read(true, 0, 2, 0, 0)), 0u) ==
         true);  /* 键里没这个值：开 */
   CHECK(VpHwAllowed(SwitchKindFromRead(switch_read_nocb()), 0u) == true);

   /* 汇总行末尾追加：读到 DWORD 时带取值，没读到只写短词；原有内容不变，容量够
    * 时整行放得下。 */
   {
      char line[1600];
      const char base[] = "video: caps summary h264-switch=on(1) "
                          "hevc-switch=on(1) e08=read size=104 ver=2 nodes=3 "
                          "video-enable=1 running=1 node-map VDPU381=1 VDPU981=2 "
                          "VEPU580=3 VDPU121=0 RKJPEGD=0 RGA3=0 IEP2=0 queried=3 "
                          "stop-nt=0xc000000d reported=[H.264] not-reported=[]";

      snprintf(line, sizeof line, "%s", base);
      VpHwSummaryAppend(line, sizeof line, SWITCH_KIND_OFF_VALUE, 0u);
      CHECK(strcmp(line, "video: caps summary h264-switch=on(1) "
                         "hevc-switch=on(1) e08=read size=104 ver=2 nodes=3 "
                         "video-enable=1 running=1 node-map VDPU381=1 VDPU981=2 "
                         "VEPU580=3 VDPU121=0 RKJPEGD=0 RGA3=0 IEP2=0 queried=3 "
                         "stop-nt=0xc000000d reported=[H.264] not-reported=[] "
                         "vp-hw=off-value:0") == 0);
      snprintf(line, sizeof line, "%s", base);
      VpHwSummaryAppend(line, sizeof line, SWITCH_KIND_ON, 1u);
      CHECK(strcmp(line + sizeof base - 1, " vp-hw=on:1") == 0);
      snprintf(line, sizeof line, "%s", base);
      VpHwSummaryAppend(line, sizeof line, SWITCH_KIND_MISSING, 0u);
      CHECK(strcmp(line + sizeof base - 1, " vp-hw=missing") == 0);
      CHECK(strncmp(line, base, sizeof base - 1) == 0);
   }
}

static void
test_wire_e08_map(void)
{
   /* 开发板缺省读数：通道与信封成功、回填 64 → 原样带出；节点不满足门槛。 */
   VideoState s = VideoStateFromE08(true, 64, 1, 1, 0, 0, 64);
   CHECK(s.Size == 64 && s.Nodes == 1 && DecoderAvailable(s, MAP_NONE) == false);
   s = VideoStateFromE08(true, 64, 1, 2, 1, 1, 64);
   CHECK(DecoderAvailable(s, MAP_V381) == true);

   /* 通道 / 信封失败与回填太短：全 0 进来，按不可用（汇总行写 read-failed）。 */
   s = VideoStateFromE08(false, 64, 1, 2, 1, 1, 0);
   CHECK(s.Size == 0 && s.Nodes == 0 && DecoderAvailable(s, MAP_V381) == false);
   s = VideoStateFromE08(true, 64, 1, 2, 1, 1, 32);
   CHECK(s.Running == 0 && DecoderAvailable(s, MAP_V381) == false);

   /* 开关开着但 0xE08 读失败：一行都不报，H.264 的原因是视频节点不可用。 */
   ProfilePlan p = BuildProfilePlan(true, 1, true, 1,
                                    VideoStateFromE08(false, 0, 0, 0, 0, 0, 0), MAP_V381);
   CHECK(p.reportedCount == 0);
   CHECK(p.rows[CODEC_H264].status == ROW_NODE_UNAVAILABLE);
   CHECK(p.rows[CODEC_VP9_PROFILE0].status == ROW_NODE_UNAVAILABLE);
}

/* 第 8 段：驱动对四种视频格式的 CheckFormatSupport 回答，与 Device.cpp 的
 * CheckFormatSupportCaps 同一条路径（能力计划报没报 profile →
 * vfmtCheckFormatSupportForDeviceWithYuy2；YUY2 的位另看报没报收 YUY2 的
 * profile）。读数取开发板实测的汇总行：
 *   视频关掉（VideoEnable = 0 并重启 GPU 设备，两个专利开关为 1）：
 *     e08=read size=104 ver=2 nodes=1 video-enable=0 running=0；
 *   视频打开（VideoEnable = 1、VideoAv1 = 1）：size=104 ver=2 nodes=3
 *     video-enable=1 running=1，专利开关为 1 与不设两档；
 *   视频打开、VideoJpeg 不设（ 的探针包，size=1048 ver=7）：
 *     nodes=5 video-enable=1 running=1，node-map VDPU381=1 VDPU981=2 VEPU580=3
 *     VDPU121=4 RKJPEGD=0，报 12 个 profile（H.264、HEVC 两行、VP9 两行、AV1、
 *     VDPU121 六行），其中没有收 YUY2 的。
 * 驱动回答的是 DDI 位（0x20 DECODER_OUTPUT、0x40 VIDEO_PROCESSOR_OUTPUT、0x80
 * VIDEO_PROCESSOR_INPUT）；应用经运行时读到的 NV12 恒带 DECODER_OUTPUT，见
 * vfmtCheckFormatSupportForDevice 的注释。 */
static void
test_format_support_from_readings(void)
{
   static const uint32_t fmts[4] = { DXGIF_NV12, DXGIF_P010, DXGIF_YUY2, DXGIF_AYUV };
   static const uint32_t want_off[4] = { 0xC0u, 0x80u, 0xC0u, 0x80u };
   /* YUY2 的 DECODER_OUTPUT 与 VP_OUTPUT 均在表内：报告接受 YUY2 的 profile 时为
    * 0xE0；未报告时由 vfmtCheckFormatSupportForDeviceWithYuy2 清除 DECODER_OUTPUT，
    * 返回 0xC0（与 NV12 未报告解码 profile 时同一口径）。 */
   static const uint32_t want_on[4] = { 0xE0u, 0xA0u, 0xE0u, 0x80u };
   /* 同一份计划传入 WithYuy2：未报告接受 YUY2 的 profile 时清除 YUY2 的
    * DECODER_OUTPUT（0xC0），其余三项与 want_on 相同。 */
   static const uint32_t want_on_with_yuy2_off[4] = { 0xE0u, 0xA0u, 0xC0u, 0x80u };

   const VideoState off = VideoStateFromE08(true, 104, 2, 1, 0, 0, 104);
   const VideoState on = VideoStateFromE08(true, 104, 2, 3, 1, 1, 104);
   const ProfilePlan p_off = BuildProfilePlan(true, 1, true, 1, off, MAP_NONE);
   const ProfilePlan p_on = BuildProfilePlan(true, 1, true, 1, on, MAP_V381_AV1);
   const ProfilePlan p_on_no_switch = BuildProfilePlan(false, 0, false, 0, on, MAP_V381_AV1);

   CHECK(ProfileCount(p_off) == 0u);
   CHECK(ProfileCount(p_on) == 6u);
   CHECK(ProfileCount(p_on_no_switch) == 3u); /* VP9 profile 0、2 与 AV1 Main */
   CHECK(Yuy2ProfileReported(p_off) == false);
   CHECK(Yuy2ProfileReported(p_on) == false);
   CHECK(Yuy2ProfileReported(p_on_no_switch) == false);
   for (int i = 0; i < 4; ++i) {
      CHECK(vfmtCheckFormatSupportForDevice(fmts[i], ProfileCount(p_off) != 0u) ==
            want_off[i]);
      CHECK(vfmtCheckFormatSupportForDevice(fmts[i], ProfileCount(p_on) != 0u) ==
            want_on[i]);
      CHECK(vfmtCheckFormatSupportForDevice(fmts[i],
                                            ProfileCount(p_on_no_switch) != 0u) ==
            want_on[i]);
      /* 接线后的回答与按计划逐格回答一致；收 YUY2 的 profile 没报时 YUY2 清位，
       * 其余格式不看 YUY2 一项。 */
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(
               fmts[i], ProfileCount(p_off) != 0u, Yuy2ProfileReported(p_off)) ==
            want_off[i]);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(
               fmts[i], ProfileCount(p_on) != 0u, Yuy2ProfileReported(p_on)) ==
            want_on_with_yuy2_off[i]);
   }
   /* 不是视频格式的回 0，与报没报 profile 无关。 */
   CHECK(vfmtCheckFormatSupportForDevice(DXGIF_R8_UNORM, 1) == 0u);
   CHECK(vfmtCheckFormatSupportForDevice(0u, 0) == 0u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_R8_UNORM, 1, 1) == 0u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(0u, 0, 0) == 0u);
}

/* 开发板实测（总包 30.0.1121.58，VideoJpeg 不设，探针包 ）：
 *   e08=read size=1048 ver=7 nodes=5 video-enable=1 running=1
 *   node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=4 RKJPEGD=0。
 * rkjpegd 没有节点：JPEG 六行 node-unavailable，报出的 12 个 profile 里没有收
 * YUY2 的（Yuy2ProfileReported 为假），按本单测锁定的回答，YUY2 不带
 * DECODER_OUTPUT。开发板总包 30.0.1121.58 的驱动还没有这一项清理（caps_formats
 * 一项的 YUY2 行带着这一位、期望 0，是那一项失败的原因）。
 * VideoJpeg = 1 时同一台内核多出 rkjpegd 的节点 [推断：按节点序枚举次序
 * VDPU381、VDPU981、VEPU580、VDPU121、RKJPEGD 接序 5]，JPEG 六行报出、422 两行
 * 收 YUY2，YUY2 的回答带这一位。 */
static void
test_yuy2_bit_from_board_readings(void)
{
   /* 节点映射的数组次序是 VDPU381、VDPU981、VEPU580、VDPU121、RKJPEGD。 */
   static const VideoNodeMap MAP_NOJPEG = { { 1, 2, 3, 4, 0 } };
   static const VideoNodeMap MAP_JPEG   = { { 1, 2, 3, 4, 5 } };

   const VideoState on = VideoStateFromE08(true, 1048, 7, 5, 1, 1, 1048);       /* 开发板实测 */
   const VideoState on_jpeg = VideoStateFromE08(true, 1048, 7, 6, 1, 1, 1048);  /* rkjpegd 起来 [推断] */
   const ProfilePlan p = BuildProfilePlan(true, 1, true, 1, on, MAP_NOJPEG);
   CHECK(ProfileCount(p) == 12u);
   CHECK(Yuy2ProfileReported(p) == false);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_YUY2, ProfileCount(p) != 0u,
                                                 Yuy2ProfileReported(p)) == 0xC0u);
   /* NV12、P010 不随 YUY2 一项变化，保持包含 DECODER_OUTPUT。 */
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_NV12, ProfileCount(p) != 0u,
                                                 Yuy2ProfileReported(p)) == 0xE0u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_P010, ProfileCount(p) != 0u,
                                                 Yuy2ProfileReported(p)) == 0xA0u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_AYUV, ProfileCount(p) != 0u,
                                                 Yuy2ProfileReported(p)) == 0x80u);

   const ProfilePlan pj = BuildProfilePlan(true, 1, true, 1, on_jpeg, MAP_JPEG);
   CHECK(ProfileCount(pj) == 18u); /* 12 个加 JPEG 六行 */
   CHECK(Yuy2ProfileReported(pj) == true);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_YUY2, ProfileCount(pj) != 0u,
                                                 Yuy2ProfileReported(pj)) == 0xE0u);

   /* 开发板实测（YUV 合成交换链运行：e08=read size=1240 ver=8 nodes=2
    * video-enable=1 running=1 node-map VDPU381=1 VDPU981=0 VEPU580=0 VDPU121=0
    * RKJPEGD=0，两个专利开关缺省关）：报告 VP9 Profile 0 与 Profile 2 共 2 行，
    * 无接受 YUY2 的解码 profile；NV12 返回 0xE0，YUY2 返回 0xC0。 */
   static const VideoNodeMap MAP_V381_ONLY = { { 1, 0, 0, 0, 0 } };
   const VideoState on_v8 = VideoStateFromE08(true, 1240, 8, 2, 1, 1, 1240);
   const ProfilePlan pv8 = BuildProfilePlan(false, 0, false, 0, on_v8, MAP_V381_ONLY);
   CHECK(ProfileCount(pv8) == 2u);
   CHECK(Yuy2ProfileReported(pv8) == false);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_NV12, ProfileCount(pv8) != 0u,
                                                 Yuy2ProfileReported(pv8)) == 0xE0u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_YUY2, ProfileCount(pv8) != 0u,
                                                 Yuy2ProfileReported(pv8)) == 0xC0u);
}

/* ---- 9. 节点映射：内核节点表 → 映射 → 每行报不报 ----
 * 节点表按内核的编号规则生成：起来了的单元按 VDPU381、VDPU981、VEPU580、VDPU121、
 * RKJPEGD 的次序从节点序 1 起连续编号；VideoEnable = 0 或开了硬件调度时内核不报
 * 视频节点；VDPU981、VDPU121、RKJPEGD 只在 VDPU381（vdec0）的上电链完成之后上电。
 * 期望按这条规则与 CodecNodeAvailable 的五条判定推出。节点名取自内核 GetNodeMetadata 的 FriendlyName，3D 节点是
 * "Mali-G610 CSF"。节点 0 也按原样交给 VideoNodeMapAdd（驱动只从节点序 1 起查）。 */
struct KNode {
   uint32_t    ordinal;
   const char *name;
   uint32_t    type;
};

enum { T3D = NODE_ENGINE_TYPE_3D, DEC = NODE_ENGINE_TYPE_VIDEO_DECODE,
       ENC = NODE_ENGINE_TYPE_VIDEO_ENCODE };

static VideoNodeMap
MapOf(const KNode *nodes, int count, VideoNodeAddResult *results)
{
   VideoNodeMap m = VideoNodeMapEmpty();
   for (int i = 0; i < count; ++i) {
      const VideoNodeAddResult r = VideoNodeMapAdd(&m, nodes[i].name, nodes[i].type,
                                                   nodes[i].ordinal);
      if (results)
         results[i] = r;
   }
   return m;
}

static bool
MapIs(const VideoNodeMap &m, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e)
{
   return m.ordinal[0] == a && m.ordinal[1] == b && m.ordinal[2] == c &&
          m.ordinal[3] == d && m.ordinal[4] == e;
}

/* 六个解码行报出时开关全开；要报的行按表序写成位（第 i 位 = PROFILE_TABLE[i]）。 */
static unsigned
ReportedBits(const VideoState &st, const VideoNodeMap &m)
{
   const ProfilePlan p = BuildProfilePlan(true, 1, true, 1, st, m);
   unsigned bits = 0;
   for (int i = 0; i < CODEC_COUNT; ++i)
      if (p.rows[i].reported)
         bits |= 1u << i;
   return bits;
}

static void
test_node_map(void)
{
   /* 位按表序：第 i 位 = PROFILE_TABLE[i]。ALL6 是起点的六行（前六个 profile），
    * NO_AV1 是 AV1 之外的前五行，ALL12 是前十二行全报，ALL18 是十八行全报，
    * NO_AV1_LEGACY 是 AV1 之外的十一行（五个已上板行加六个旧格式行）。 */
   const unsigned ALL6 = 0x3Fu, NO_AV1 = 0x1Fu;
   const unsigned ALL18 = 0x3FFFFu, NO_AV1_LEGACY = 0xFDFu;
   /* 版本 4 的内核（开发板实测 Size 168、Version 4），视频在运行。 */
   const VideoState up = { 168, 4, 0, 1, 1 };

   /* 名字表与单元号：次序固定，单元号即下标 + 1，VEPU580 是编码、其余是解码。 */
   CHECK(VIDEO_NODE_NAMES[0].unit == 1u && strcmp(VIDEO_NODE_NAMES[0].name, "VDPU381") == 0);
   CHECK(VIDEO_NODE_NAMES[1].unit == 2u && strcmp(VIDEO_NODE_NAMES[1].name, "VDPU981") == 0);
   CHECK(VIDEO_NODE_NAMES[2].unit == 3u && strcmp(VIDEO_NODE_NAMES[2].name, "VEPU580") == 0);
   CHECK(VIDEO_NODE_NAMES[3].unit == 4u && strcmp(VIDEO_NODE_NAMES[3].name, "VDPU121") == 0);
   CHECK(VIDEO_NODE_NAMES[4].unit == 5u && strcmp(VIDEO_NODE_NAMES[4].name, "RKJPEGD") == 0);
   CHECK(VIDEO_NODE_NAMES[2].engineType == 3u);
   CHECK(VIDEO_NODE_NAMES[0].engineType == 2u && VIDEO_NODE_NAMES[4].engineType == 2u);
   /* 单元表八项（单元号 = 下标 + 1）：单元 6 是编码单元、名字为空、永不匹配；
    * 第 7 项是 RGA3、第 8 项是 IEP2，引擎类型都是"视频处理"（4）。 */
   CHECK((int)VIDEO_UNIT_COUNT == 8);
   CHECK(VIDEO_NODE_NAMES[5].unit == (uint32_t)VIDEO_UNIT_VEPU121 &&
         VIDEO_NODE_NAMES[5].name == 0 &&
         VIDEO_NODE_NAMES[5].engineType == (uint32_t)NODE_ENGINE_TYPE_VIDEO_ENCODE);
   CHECK(VIDEO_NODE_NAMES[6].unit == (uint32_t)VIDEO_UNIT_RGA3 &&
         strcmp(VIDEO_NODE_NAMES[6].name, "RGA3") == 0 &&
         VIDEO_NODE_NAMES[6].engineType == (uint32_t)NODE_ENGINE_TYPE_VIDEO_PROCESSING);
   CHECK(VIDEO_NODE_NAMES[7].unit == (uint32_t)VIDEO_UNIT_IEP2 &&
         strcmp(VIDEO_NODE_NAMES[7].name, "IEP2") == 0 &&
         VIDEO_NODE_NAMES[7].engineType == (uint32_t)NODE_ENGINE_TYPE_VIDEO_PROCESSING);
   CHECK((uint32_t)VIDEO_UNIT_RGA3 == 7u && (uint32_t)VIDEO_UNIT_VEPU121 == 6u);
   CHECK((uint32_t)VIDEO_UNIT_IEP2 == 8u);
   /* profile 表的单元列：前六行里五行在 VDPU381、AV1 在 VDPU981，接着六行在
    * VDPU121，表尾六行在 RKJPEGD。 */
   for (int i = 0; i < CODEC_COUNT; ++i) {
      const uint32_t want = CodecIsJpeg((Codec)i) ? 5u
                         : i == CODEC_AV1_MAIN ? 2u
                         : i > CODEC_AV1_MAIN ? 4u : 1u;

      CHECK(CodecUnit((Codec)i) == want);
   }
   CHECK(CodecUnit(CODEC_COUNT) == 0u);
   CHECK(VideoNodeOrdinal(MAP_V381, 0u) == 0u && VideoNodeOrdinal(MAP_V381, 8u) == 0u);

   /* 开发板实测（VideoAv1=0、VideoEnc=0）：节点 0 "Mali-G610 CSF" 类型 1、节点 1
    * "VDPU381" 类型 2；读数
    * Nodes 2、VideoEnable 1、Running 1（g-state0 的 video_jobs nodes 2、vdec0 node
    * 1、av1 no node、enc no node）。映射 1 0 0 0 0：H.264、HEVC 两行、VP9 两行报，
    * AV1 node-unavailable。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC } };
      VideoNodeAddResult r[2];
      const VideoNodeMap m = MapOf(n, 2, r);
      VideoState st = up;
      st.Nodes = 2;
      CHECK(r[0] == VIDEO_NODE_ADD_ORDINAL_ZERO && r[1] == VIDEO_NODE_ADD_TAKEN);
      CHECK(MapIs(m, 1, 0, 0, 0, 0));
      CHECK(ReportedBits(st, m) == NO_AV1);
      const ProfilePlan p = BuildProfilePlan(true, 1, true, 1, st, m);
      CHECK(p.rows[CODEC_AV1_MAIN].status == ROW_NODE_UNAVAILABLE);
      CHECK(CodecNodeOrdinal(m, CODEC_H264) == 1u && CodecNodeOrdinal(m, CODEC_AV1_MAIN) == 0u);
   }
   /* VideoAv1=1、VideoEnc=1（开发板现行设置）：节点 1 VDPU381、2 VDPU981、3 VEPU580，
    * 映射 1 2 3 0 0，六行全报，次序与改动前相同（表序）。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC },
                          { 2, "VDPU981", DEC }, { 3, "VEPU580", ENC } };
      const VideoNodeMap m = MapOf(n, 4, 0);
      VideoState st = up;
      st.Nodes = 4;
      CHECK(MapIs(m, 1, 2, 3, 0, 0));
      CHECK(ReportedBits(st, m) == ALL6);
      const ProfilePlan p = BuildProfilePlan(true, 1, true, 1, st, m);
      for (uint32_t i = 0; i < p.reportedCount; ++i)
         CHECK(GuidEqual(p.reportedGuids[i], PROFILE_TABLE[i].guid));
      CHECK(CodecNodeOrdinal(m, CODEC_AV1_MAIN) == 2u);
   }
   /* VideoAv1=0、VideoEnc=1：节点 1 VDPU381、2 VEPU580（编码节点前移到 2），映射
    * 1 0 2 0 0；AV1 node-unavailable，其余五行报。同一读数（Nodes 3）下改动前的判定（AV1 要 Nodes ≥ 3）会报 AV1，那是
    * 误报：节点 2 是编码节点。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC },
                          { 2, "VEPU580", ENC } };
      const VideoNodeMap m = MapOf(n, 3, 0);
      VideoState st = up;
      st.Nodes = 3;
      CHECK(MapIs(m, 1, 0, 2, 0, 0));
      CHECK(ReportedBits(st, m) == NO_AV1);
      CHECK(!CodecNodeAvailable(st, m, CODEC_AV1_MAIN));
   }
   /* VideoAv1=1、VideoEnc=0：节点 1 VDPU381、2 VDPU981，映射 1 2 0 0 0，六行全报
    * （VDPU121 没有节点，六个旧格式行不报）。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC },
                          { 2, "VDPU981", DEC } };
      const VideoNodeMap m = MapOf(n, 3, 0);
      CHECK(MapIs(m, 1, 2, 0, 0, 0));
      CHECK(ReportedBits(up, m) == ALL6);
   }
   /* 五个单元都起来：节点 1 VDPU381、2 VDPU981、3 VEPU580、4 VDPU121、5 RKJPEGD，
    * 映射 1 2 3 4 5，十八行全报（前六行按表序、六个旧格式与六个 JPEG 行在后）。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC },
                          { 2, "VDPU981", DEC }, { 3, "VEPU580", ENC },
                          { 4, "VDPU121", DEC }, { 5, "RKJPEGD", DEC } };
      const VideoNodeMap m = MapOf(n, 6, 0);
      CHECK(MapIs(m, 1, 2, 3, 4, 5));
      CHECK(ReportedBits(up, m) == ALL18);
   }
   /* VideoAv1=0、VideoEnc=1、VDPU121 起来：节点 1 VDPU381、2 VEPU580、3 VDPU121，
    * 映射 1 0 2 3 0，AV1 不报；六个旧格式的单元有节点，随库就绪报出（十一种报）。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC },
                          { 2, "VEPU580", ENC }, { 3, "VDPU121", DEC } };
      const VideoNodeMap m = MapOf(n, 4, 0);
      CHECK(MapIs(m, 1, 0, 2, 3, 0));
      CHECK(ReportedBits(up, m) == NO_AV1_LEGACY);
   }
   /* VideoAv1=1、VideoEnc=1，但 VDPU381（vdec0）的上电链失败：VDPU981 随之不上电，
    * 只剩节点 1 VEPU580，映射 0 0 1 0 0，一个解码行都不报（改动前的判定会把编码节点
    * 当成 VDPU381）。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VEPU580", ENC } };
      const VideoNodeMap m = MapOf(n, 2, 0);
      VideoState st = up;
      st.Nodes = 2;
      CHECK(MapIs(m, 0, 0, 1, 0, 0));
      CHECK(ReportedBits(st, m) == 0u);
   }
   /* VideoEnable = 0，或 VideoEnable = 1 但开了硬件调度：内核只报节点 0（3D），
    * 映射全 0，不报。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D } };
      const VideoNodeMap m = MapOf(n, 1, 0);
      const VideoState off = { 168, 4, 1, 0, 0 };
      CHECK(MapIs(m, 0, 0, 0, 0, 0));
      CHECK(ReportedBits(off, m) == 0u);
      CHECK(ReportedBits(up, m) == 0u);
   }

   /* 节点 2 "VDPU981" 报成编码类型（3）：拒收，返回类型不符，映射 1 0 0 0 0。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC },
                          { 2, "VDPU981", ENC } };
      VideoNodeAddResult r[3];
      const VideoNodeMap m = MapOf(n, 3, r);
      CHECK(r[2] == VIDEO_NODE_ADD_TYPE_MISMATCH);
      CHECK(MapIs(m, 1, 0, 0, 0, 0));
   }
   /* 节点 1、2 都叫 "VDPU381"：保留 1，返回重复。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC },
                          { 2, "VDPU381", DEC } };
      VideoNodeAddResult r[3];
      const VideoNodeMap m = MapOf(n, 3, r);
      CHECK(r[2] == VIDEO_NODE_ADD_DUPLICATE);
      CHECK(MapIs(m, 1, 0, 0, 0, 0));
   }
   /* 名字不在名字表："FOO"、空串、多一个字符的 "VDPU3811"、小写的 "vdpu381"、
    * 少一个字符的 "VDPU38"：都不收，返回不认识；空指针同样不认识。 */
   {
      const KNode n[] = { { 0, "Mali-G610 CSF", T3D }, { 1, "VDPU381", DEC },
                          { 2, "FOO", DEC } };
      VideoNodeAddResult r[3];
      const VideoNodeMap m = MapOf(n, 3, r);
      CHECK(r[2] == VIDEO_NODE_ADD_UNKNOWN);
      CHECK(MapIs(m, 1, 0, 0, 0, 0));
      static const char *const bad[] = { "", "VDPU3811", "vdpu381", "VDPU38", 0 };
      for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
         VideoNodeMap e = VideoNodeMapEmpty();
         CHECK(VideoNodeMapAdd(&e, bad[i], DEC, 1u) == VIDEO_NODE_ADD_UNKNOWN);
         CHECK(MapIs(e, 0, 0, 0, 0, 0));
      }
   }
   /* 节点 0 自称 "VDPU381"：不收，映射全 0。 */
   {
      const KNode n[] = { { 0, "VDPU381", DEC } };
      VideoNodeAddResult r[1];
      const VideoNodeMap m = MapOf(n, 1, r);
      CHECK(r[0] == VIDEO_NODE_ADD_ORDINAL_ZERO);
      CHECK(MapIs(m, 0, 0, 0, 0, 0));
   }
   /* SDK 枚举边界：EngineType 取 DXGK_ENGINE_TYPE_OTHER（0）与 DXGK_ENGINE_TYPE_MAX
    * （10）[SDK: shared/d3dkmdt.h]，名字是 VDPU381：不收，返回类型不符。 */
   {
      VideoNodeMap e = VideoNodeMapEmpty();
      CHECK(VideoNodeMapAdd(&e, "VDPU381", 0u, 1u) == VIDEO_NODE_ADD_TYPE_MISMATCH);
      CHECK(VideoNodeMapAdd(&e, "VDPU381", 10u, 1u) == VIDEO_NODE_ADD_TYPE_MISMATCH);
      CHECK(VideoNodeMapAdd(&e, "VEPU580", DEC, 2u) == VIDEO_NODE_ADD_TYPE_MISMATCH);
      CHECK(MapIs(e, 0, 0, 0, 0, 0));
      CHECK(strcmp(VideoNodeAddResultText(VIDEO_NODE_ADD_TYPE_MISMATCH),
                   "engine-type-mismatch") == 0);
   }

   /* RGA3 的节点：名字 "RGA3"、引擎类型"视频处理"（4）、节点序 3 → 记在单元 7
    * （ordinal[6]）；类型 0（OTHER）与 3（视频编码）都拒收；重复的 "RGA3" 保留
    * 第一个。单元 6 没有名字：任何名字都落不到它，ordinal[5] 始终为 0。 */
   {
      VideoNodeMap e = VideoNodeMapEmpty();

      CHECK(VideoNodeMapAdd(&e, "RGA3", (uint32_t)NODE_ENGINE_TYPE_VIDEO_PROCESSING,
                            3u) == VIDEO_NODE_ADD_TAKEN);
      CHECK(MapIs(e, 0, 0, 0, 0, 0));
      CHECK(e.ordinal[6] == 3u && e.ordinal[5] == 0u);
      CHECK(VideoNodeOrdinal(e, (uint32_t)VIDEO_UNIT_RGA3) == 3u);
      CHECK(VideoNodeMapAdd(&e, "RGA3", (uint32_t)NODE_ENGINE_TYPE_VIDEO_PROCESSING,
                            4u) == VIDEO_NODE_ADD_DUPLICATE);
      CHECK(VideoNodeOrdinal(e, (uint32_t)VIDEO_UNIT_RGA3) == 3u);
      VideoNodeMap f = VideoNodeMapEmpty();
      CHECK(VideoNodeMapAdd(&f, "RGA3", (uint32_t)NODE_ENGINE_TYPE_OTHER, 3u) ==
            VIDEO_NODE_ADD_TYPE_MISMATCH);
      CHECK(VideoNodeMapAdd(&f, "RGA3", (uint32_t)NODE_ENGINE_TYPE_VIDEO_ENCODE, 3u) ==
            VIDEO_NODE_ADD_TYPE_MISMATCH);
      CHECK(f.ordinal[5] == 0u && f.ordinal[6] == 0u);
      /* 单元 6 的期望类型写在名字表里（编码），但名字为空：拿任何名字加都不动它。 */
      for (uint32_t u = 1u; u < 6u; ++u)
         CHECK(f.ordinal[u - 1u] == 0u);
   }

   /* 读数版本：映射为 1 2 3 0 0（VideoAv1=1、VideoEnc=1），版本 3（144 字节）、4（168）、
    * 5（264）、6（392）、7（1048）、8（1240）都照收；VideoEnable 为 0 或 Running 为 0 时
    * 一行都不报。 */
   {
      const VideoNodeMap c1 = { { 1, 2, 3, 0, 0 } };
      const uint32_t sizes[6] = { 144u, 168u, 264u, 392u, 1048u, 1240u };
      for (uint32_t v = 3u; v <= 8u; ++v) {
         VideoState st = { sizes[v - 3u], v, 4u, 1u, 1u };
         CHECK(VideoStateAbiOk(st));
         CHECK(ReportedBits(st, c1) == ALL6);
         st.VideoEnable = 0u;
         CHECK(ReportedBits(st, c1) == 0u);
         st.VideoEnable = 1u;
         st.Running = 0u;
         CHECK(ReportedBits(st, c1) == 0u);
      }
   }

   /* 汇总行的节点部分：映射 1 2 3 0 0（VideoAv1=1、VideoEnc=1，下面的 c1）、
    * 1 0 2 0 0（VideoAv1=0、VideoEnc=1，下面的 c2）与"没有查"三种，逐字比对。 */
   {
      char t[256];
      const VideoNodeMap c1 = { { 1, 2, 3, 0, 0 } };
      const VideoNodeMap c2 = { { 1, 0, 2, 0, 0 } };
      /* 五个单元都起来、RGA3 与 IEP2 在节点序 4、6。 */
      const VideoNodeMap c3 = { { 1, 2, 3, 4, 5, 0, 4, 6 } };
      VideoNodeMapText(t, sizeof t, true, c1, 3u, 0xC000000Du, "");
      CHECK(strcmp(t, "node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=0 RKJPEGD=0 "
                      "RGA3=0 IEP2=0 queried=3 stop-nt=0xc000000d") == 0);
      VideoNodeMapText(t, sizeof t, true, c2, 2u, 0xC000000Du, "");
      CHECK(strcmp(t, "node-map VDPU381=1 VDPU981=0 VEPU580=2 VDPU121=0 RKJPEGD=0 "
                      "RGA3=0 IEP2=0 queried=2 stop-nt=0xc000000d") == 0);
      /* RGA3、IEP2 有节点时写各自的节点序；单元 6 没有名字，任何一行都不写它。 */
      VideoNodeMapText(t, sizeof t, true, c3, 6u, 0u, "");
      CHECK(strcmp(t, "node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=4 RKJPEGD=5 "
                      "RGA3=4 IEP2=6 queried=6 stop-nt=0x00000000") == 0);
      VideoNodeMapText(t, sizeof t, false, VideoNodeMapEmpty(), 0u, 0u,
                       "no adapter answers QKGR with a render side (adapters=2)");
      CHECK(strcmp(t, "node-map not-read (no adapter answers QKGR with a render side "
                      "(adapters=2))") == 0);
      VideoNodeMapText(t, sizeof t, false, VideoNodeMapEmpty(), 0u, 0u, 0);
      CHECK(strcmp(t, "node-map not-read (unknown)") == 0);
   }
}

/* ---- 10. VDPU121 的六行：库与接线已就绪，报出与否按节点 ----
 * 新六行的 libReady 已为真：VDPU121 的单元有节点时报出（排在已报出的六行之后、
 * 按表序），没有节点时报 node-unavailable（c1 的开发板现行设置）。按格式的函数
 * 逐值在第 11 段。GUID 的分量在这里按 SDK 宏另写
 * 一份（D3D11_DECODER_PROFILE_MPEG2_VLD、_MPEG1_VLD、_MPEG2and1_VLD
 * [SDK: um/d3d11.h]、_MPEG4PT2_VLD_SIMPLE、
 * _MPEG4PT2_VLD_ADVSIMPLE_NOGMC [SDK: um/d3d11.h]、_VP8_VLD
 * [SDK: um/d3d11.h]），与表逐分量比对。 */
static void
test_vdpu121_rows(void)
{
   static const struct {
      Codec       codec;
      CapsGuid    guid;
      const char *enc;
   } want[6] = {
      { CODEC_MPEG2, { 0xee27417f, 0x5e28, 0x4e65, { 0xbe, 0xea, 0x1d, 0x26, 0xb5, 0x08, 0xad, 0xc9 } }, "MPEG-2" },
      { CODEC_MPEG1, { 0x6f3ec719, 0x3735, 0x42cc, { 0x80, 0x63, 0x65, 0xcc, 0x3c, 0xb3, 0x66, 0x16 } }, "MPEG-1" },
      { CODEC_MPEG2AND1, { 0x86695f12, 0x340e, 0x4f04, { 0x9f, 0xd3, 0x92, 0x53, 0xdd, 0x32, 0x74, 0x60 } }, "MPEG-2 and 1" },
      { CODEC_MPEG4_SP, { 0xefd64d74, 0xc9e8, 0x41d7, { 0xa5, 0xe9, 0xe9, 0xb0, 0xe3, 0x9f, 0xa3, 0x19 } }, "MPEG-4 Part 2 Simple" },
      { CODEC_MPEG4_ASP, { 0xed418a9f, 0x010d, 0x4eda, { 0x9a, 0xe3, 0x9a, 0x65, 0x35, 0x8d, 0x8d, 0x2e } }, "MPEG-4 Part 2 Advanced Simple" },
      { CODEC_VP8, { 0x90b899ea, 0x3a62, 0x4705, { 0x88, 0xb3, 0x8d, 0xf0, 0x4b, 0x27, 0x44, 0xe7 } }, "VP8" },
   };
   /* 起点的六行逐字段（单元列之外）：新行排在它们之后，它们不变。 */
   static const struct {
      Codec       codec;
      uint32_t    unit;
      uint32_t    guidA;
      const char *enc;
      uint32_t    out, alt;
      bool        sw, defaultReport;
   } old6[6] = {
      { CODEC_H264,         1u, 0x1b81be68u, "H.264",         OUTPUT_FORMAT_NV12, OUTPUT_FORMAT_P010, true,  false },
      { CODEC_HEVC_MAIN,    1u, 0x5b11d51bu, "HEVC Main",     OUTPUT_FORMAT_NV12, 0u, true,  false },
      { CODEC_HEVC_MAIN10,  1u, 0x107af0e0u, "HEVC Main10",   OUTPUT_FORMAT_P010, 0u, true,  false },
      { CODEC_VP9_PROFILE0, 1u, 0x463707f8u, "VP9 Profile 0", OUTPUT_FORMAT_NV12, 0u, false, true },
      { CODEC_VP9_PROFILE2, 1u, 0xa4c749efu, "VP9 Profile 2", OUTPUT_FORMAT_P010, 0u, false, true },
      { CODEC_AV1_MAIN,     2u, 0xb8be4ccbu, "AV1 Main",      OUTPUT_FORMAT_NV12, OUTPUT_FORMAT_P010, false, true },
   };
   const VideoState up = { 168, 4, 0, 1, 1 };
   const VideoNodeMap c1 = { { 1, 2, 3, 0, 0 } };   /* 开发板现行设置 */
   const VideoNodeMap c5 = { { 1, 2, 3, 4, 5 } };   /* VDPU121 也有节点 */

   /* 表：18 行，下标即 Codec；前六行的单元序、GUID、名字、开关与缺省都不变，只有
    * H.264 行多一种输出格式（P010，10 位码流）。 */
   CHECK(CODEC_COUNT == 18);
   CHECK(sizeof PROFILE_TABLE / sizeof PROFILE_TABLE[0] == 18u);
   for (int i = 0; i < CODEC_COUNT; ++i)
      CHECK(PROFILE_TABLE[i].codec == (Codec)i);
   for (int i = 0; i < 6; ++i) {
      const ProfileRow &r = PROFILE_TABLE[old6[i].codec];
      CHECK((int)old6[i].codec == i);
      CHECK(r.unit == old6[i].unit && r.guid.a == old6[i].guidA);
      CHECK(strcmp(r.enc, old6[i].enc) == 0);
      CHECK(r.outputFormat == old6[i].out && r.outputFormatAlt == old6[i].alt);
      CHECK((r.switchName != 0) == old6[i].sw && r.defaultReport == old6[i].defaultReport);
      CHECK(r.libReady && r.outputReady);
      CHECK(!CodecIsVdpu121(r.codec));
   }

   const ProfilePlan p1 = BuildProfilePlan(true, 1, true, 1, up, c1);
   const ProfilePlan p5 = BuildProfilePlan(true, 1, true, 1, up, c5);
   /* c1 是 VideoAv1=1、VideoEnc=1 的映射 1 2 3 0 0（VDPU121 没有节点）：报出的
    * GUID 与次序与起点相同；c5 是五个单元都起来的映射 1 2 3 4 5：十八行都报出，
    * 前六行的次序与起点相同，六个旧格式按表序排在后，六个 JPEG 行在表尾。 */
   CHECK(p1.reportedCount == 6u);
   CHECK(p5.reportedCount == 18u);
   for (uint32_t i = 0; i < 6u; ++i) {
      CHECK(GuidEqual(p1.reportedGuids[i], PROFILE_TABLE[i].guid));
      CHECK(GuidEqual(p5.reportedGuids[i], PROFILE_TABLE[i].guid));
   }
   for (int k = 0; k < 6; ++k)
      CHECK(GuidEqual(p5.reportedGuids[6u + (uint32_t)k],
                      PROFILE_TABLE[want[k].codec].guid));

   for (int k = 0; k < 6; ++k) {
      const Codec c = want[k].codec;
      const ProfileRow &r = PROFILE_TABLE[c];
      CHECK((int)c == 6 + k);
      CHECK(CodecIsVdpu121(c));
      /* 字段：单元号 4、NV12、无开关、缺省报、库已就绪、输出就绪、没有第二种输出。 */
      CHECK(r.unit == 4u && CodecUnit(c) == (uint32_t)VIDEO_UNIT_VDPU121);
      CHECK(strcmp(r.enc, want[k].enc) == 0);
      CHECK(r.outputFormat == OUTPUT_FORMAT_NV12 && r.outputFormatAlt == 0u);
      CHECK(r.switchName == 0 && r.defaultReport && r.libReady && r.outputReady);
      /* FindProfile 找到对应行，GUID 的十六个分量与 SDK 宏逐一相同。 */
      const ProfileRow *f = FindProfile(want[k].guid);
      CHECK(f == &PROFILE_TABLE[c]);
      CHECK(r.guid.a == want[k].guid.a && r.guid.b == want[k].guid.b &&
            r.guid.c == want[k].guid.c);
      for (int b = 0; b < 8; ++b)
         CHECK(r.guid.d[b] == want[k].guid.d[b]);
      /* 报出与否按 CodecNodeAvailable（c5 的 VDPU121 节点序 4）：c1 没有该单元
       * 的节点，状态 node-unavailable；c5 报出。 */
      CHECK(!p1.rows[c].reported && p1.rows[c].status == ROW_NODE_UNAVAILABLE);
      CHECK(p5.rows[c].reported && p5.rows[c].status == ROW_REPORTED);
      CHECK(CodecNodeOrdinal(c5, c) == 4u && CodecNodeAvailable(up, c5, c));
      CHECK(strcmp(ProfileReasonText(p1.rows[c].status), "node-unavailable") == 0);
      /* 按 GUID 的入口的纯函数部分：c1 的行没报出，配置 0 个；c5 的行报出、
       * 配置 1 个（ConfigBitstreamRaw 取按格式的值）。 */
      CHECK(DecoderConfigCount(want[k].guid, p1) == 0u);
      CHECK(DecoderConfigCount(want[k].guid, p5) == 1u);
      /* 按格式的函数已能回答（逐值核对在第 11 段）。 */
      CHECK(ConfigBitstreamRawForCodec(c) == CONFIG_BITSTREAM_RAW_LEGACY);
      CHECK(DecoderBufferTypeCountForCodec(c) != 0u);
      CHECK(LimitsForCodec(c).valid);
   }
}

/* ---- 11. VDPU121 六行的按格式事实：主上下文单元、可用性、配置、缓冲信息、
 * 尺寸与像素率 ----
 * 读数基础：VIDEO_STATE 版本 6、392 字节（契约头 rk3588gpu_wddm.h 的
 * RKGPU_VIDEO_STATE_SIZE_V6；版本 7、8 只在末尾追加，前五项相同）；节点表按内核的编号
 * 规则（3D 节点 0，视频节点按单元号次序续编）。映射 1 2 3 0 0 是开发板现行设置
 * （VideoAv1=1、VideoEnc=1，VDPU121 未上电，开发板实测的 C1）；映射 1 2 3 4 0 与
 * 0 0 0 1 0 按"VDPU121 装进驱动包、vdec0 关掉"的设置推出（VID-PLAT 的内核随启动
 * 设备为 VDPU121 上电，不要求 vdec0 在运行）。 */
static void
test_legacy_format_facts(void)
{
   static const Codec LEGACY[6] = {
      CODEC_MPEG2, CODEC_MPEG1, CODEC_MPEG2AND1,
      CODEC_MPEG4_SP, CODEC_MPEG4_ASP, CODEC_VP8,
   };
   const Rational r60   = { 60u, 1u };
   const Rational r60p1 = { 1920u * 1088u * 60u + 1u, 1u }; /* 每秒多一个像素 */

   /* 常量与寄存器库的布局层常量同值（VideoCaps.h 不包含库的头，等值在这里锁）；
    * 片数上限与解码器状态头的 LEGACY_SLICE_MAX_MPEG 同值。 */
   static_assert((uint32_t)LEGACY_SIZE_MIN_DIM == VCODEC_VDPU121_MIN_DIM &&
                 (uint32_t)LEGACY_SIZE_MAX_WIDTH == VCODEC_VDPU121_MAX_WIDTH &&
                 (uint32_t)LEGACY_SIZE_MAX_HEIGHT == VCODEC_VDPU121_MAX_HEIGHT,
                 "caps 的旧格式尺寸界与 vcodec_vdpu121.h 的布局常量同值");
   static_assert(LEGACY_MPEG_SLICE_MAX == d3d10umd_vidlegacy::LEGACY_SLICE_MAX_MPEG,
                 "caps 的片数上限与解码器状态头的规则同值");

   /* 主上下文单元：前六行（五种已上板格式与 AV1）的主上下文都在 VDPU381，六个
    * 旧格式在 VDPU121 本单元，rkjpegd 的六行在 RKJPEGD 本单元；表外的取值回 0。 */
   for (int i = 0; i < CODEC_COUNT; ++i) {
      const uint32_t want = i <= CODEC_AV1_MAIN ? VIDEO_UNIT_VDPU381
                           : CodecIsJpeg((Codec)i) ? VIDEO_UNIT_RKJPEGD
                                                   : VIDEO_UNIT_VDPU121;
      CHECK(CodecHomeUnit((Codec)i) == want);
   }
   CHECK(CodecHomeUnit(CODEC_COUNT) == 0u);
   CHECK(CodecHomeUnit((Codec)-1) == 0u);

   /* 可用性：版本 6 的读数、节点映射 1 2 3 0 0（开发板现行设置，VDPU121 无节点）
    * 与 1 2 3 4 0（VDPU121 上电，节点序 4）。前六行两种映射都可用的判定与起点
    * 相同；六个旧格式只看读数被认与本单元有节点。 */
   {
      const VideoState up = { 392u, 6u, 4u, 1u, 1u };
      const VideoNodeMap c1 = { { 1, 2, 3, 0, 0 } };
      const VideoNodeMap c4 = { { 1, 2, 3, 4, 0 } };
      for (int i = 0; i < 6; ++i) {
         CHECK(CodecNodeAvailable(up, c1, LEGACY[i]) == false);
         CHECK(CodecNodeAvailable(up, c4, LEGACY[i]) == true);
         CHECK(CodecNodeOrdinal(c4, LEGACY[i]) == 4u);
      }
      for (int i = 0; i <= CODEC_AV1_MAIN; ++i) {
         CHECK(CodecNodeAvailable(up, c1, (Codec)i) == true);
         CHECK(CodecNodeAvailable(up, c4, (Codec)i) == true);
      }
      /* VDPU121 的行不看 VideoEnable 与 Running（它们描述 vdec0）：vdec0 关掉
       * （两个读数为 0）而 VDPU121 有节点时六个旧格式可用，前六行不可用。 */
      const VideoState off = { 392u, 6u, 2u, 0u, 0u };
      const VideoNodeMap legacy_only = { { 0, 0, 0, 1, 0 } };
      for (int i = 0; i < 6; ++i)
         CHECK(CodecNodeAvailable(off, legacy_only, LEGACY[i]) == true);
      for (int i = 0; i <= CODEC_AV1_MAIN; ++i)
         CHECK(CodecNodeAvailable(off, legacy_only, (Codec)i) == false);
      /* Running = 0 同理不影响旧格式。 */
      const VideoState stalled = { 392u, 6u, 2u, 1u, 0u };
      for (int i = 0; i < 6; ++i)
         CHECK(CodecNodeAvailable(stalled, legacy_only, LEGACY[i]) == true);
      /* 读数不认（版本 1 却不是 64 字节；Size 100 小于版本 2 的 104）：一行都
       * 不可用。 */
      const VideoState bad_v1 = { 104u, 1u, 4u, 1u, 1u };
      const VideoState bad_sz = { 100u, 6u, 4u, 1u, 1u };
      for (int i = 0; i < CODEC_COUNT; ++i) {
         CHECK(CodecNodeAvailable(bad_v1, c4, (Codec)i) == false);
         CHECK(CodecNodeAvailable(bad_sz, c4, (Codec)i) == false);
      }
   }

   /* ConfigBitstreamRaw：六个旧格式都是 1（原始码流的 VLD 配置）；前六行与起点
    * 相同（H.264 2、其余 1）。 */
   CHECK(CONFIG_BITSTREAM_RAW_LEGACY == 1u);
   for (int i = 0; i < 6; ++i)
      CHECK(ConfigBitstreamRawForCodec(LEGACY[i]) == 1u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_H264) == 2u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_HEVC_MAIN) == 1u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_HEVC_MAIN10) == 1u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_VP9_PROFILE0) == 1u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_VP9_PROFILE2) == 1u);
   CHECK(ConfigBitstreamRawForCodec(CODEC_AV1_MAIN) == 1u);

   /* 缓冲信息：MPEG 系四类（1、5、6、7）、VP8 三类（1、6、7）。大小：图像参数
    * 与量化矩阵取 DXVA 结构的 sizeof（参考实现第 4 节与 dxva_sizes.out.txt 的
    * 44、516、22、62、1168、10），片控制取单元大小 × 每帧片数上限（MPEG 系
    * 22 × 544 = 11,968，VP8 10 × 1），码流按 1920 × 1088 的上界（3,211,264，
    * 与 test_buffer_info 锁的值相同）。大小不随查询给的宽高变（按上界给固定
    * 值）。 */
   {
      const uint32_t STREAM_CAP = BitstreamBufferSize(LEGACY_SIZE_MAX_WIDTH,
                                                      LEGACY_SIZE_MAX_HEIGHT);
      CHECK(STREAM_CAP == 3211264u);
      for (int k = 0; k < 6; ++k) {
         const Codec c = LEGACY[k];
         const bool is_vp8 = c == CODEC_VP8;
         const uint32_t n = DecoderBufferTypeCountForCodec(c);
         CHECK(n == (is_vp8 ? LEGACY_VP8_BUFFER_TYPE_COUNT
                            : LEGACY_MPEG_BUFFER_TYPE_COUNT));
         for (uint32_t i = 0; i < n; ++i) {
            const BufferInfo b = DecoderBufferInfo(c, i, 1920u, 1088u);
            CHECK(b.usage == USAGE_STAGING);
            CHECK(b.size != 0u);
            /* 类型次序：图像参数打头，有量化矩阵的格式第 1 项是量化矩阵，末项
             * 是码流；类型与大小不随查询给的宽高变。 */
            const BufferInfo b2 = DecoderBufferInfo(c, i, 176u, 144u);
            CHECK(b2.type == b.type && b2.size == b.size && b2.usage == b.usage);
            if (is_vp8) {
               /* VP8 的三类：0 图像参数（DXVA_PicParams_VP8，1168）、1 片控制
                * （DXVA_Slice_VPx_Short × 1，10）、2 码流。 */
               switch (i) {
               case 0:
                  CHECK(b.type == BUFFER_PICTURE_PARAMETERS);
                  CHECK(b.size == 1168u);
                  break;
               case 1:
                  CHECK(b.type == BUFFER_SLICE_CONTROL);
                  CHECK(b.size == 10u * LEGACY_VP8_SLICE_MAX);
                  break;
               case 2:
                  CHECK(b.type == BUFFER_BITSTREAM);
                  CHECK(b.size == STREAM_CAP);
                  break;
               }
            } else {
               /* MPEG 系的四类：0 图像参数（MPEG-2、MPEG-1 与 MPEG-2 and 1 用
                * DXVA_PictureParameters（44），MPEG-4 两种用
                * DXVA_PicParams_MPEG4_PART2（62）、1 量化矩阵
                * （DXVA_QmatrixData，516）、2 片控制（DXVA_SliceInfo × 544，
                * 11,968，脚本第 4 节）、3 码流。 */
               switch (i) {
               case 0:
                  CHECK(b.type == BUFFER_PICTURE_PARAMETERS);
                  CHECK(b.size == ((c == CODEC_MPEG4_SP || c == CODEC_MPEG4_ASP)
                                      ? 62u : 44u));
                  break;
               case 1:
                  CHECK(b.type == BUFFER_INVERSE_QUANTIZATION_MATRIX);
                  CHECK(b.size == 516u);
                  break;
               case 2:
                  CHECK(b.type == BUFFER_SLICE_CONTROL);
                  CHECK(b.size == 22u * LEGACY_MPEG_SLICE_MAX);
                  CHECK(b.size == 11968u);
                  break;
               case 3:
                  CHECK(b.type == BUFFER_BITSTREAM);
                  CHECK(b.size == STREAM_CAP);
                  break;
               }
            }
         }
         /* 越界的索引：三项都为 0。 */
         const BufferInfo tail = DecoderBufferInfo(c, n, 1920u, 1088u);
         CHECK(tail.type == 0u && tail.size == 0u && tail.usage == 0u);
         /* VP8 交量化矩阵：缓冲表不报这一类，大小也不给（提交路径按 QUANT_MATRIX
          * 拒）。 */
         if (is_vp8)
            CHECK(DecoderBufferSize(c, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                                    1920u, 1088u) == 0u);
      }
   }

   /* 与解码器状态头的规则逐项相等（LegacyBufferSetRule）：类型个数、每类的类型
    * 与大小。 */
   for (int k = 0; k < 6; ++k) {
      const Codec c = LEGACY[k];
      const d3d10umd_viddec::BufferSetRule rule =
         d3d10umd_vidlegacy::LegacyBufferSetRule(c);
      const uint32_t n = DecoderBufferTypeCountForCodec(c);
      CHECK(n == (rule.qmSize != 0u ? 4u : 3u));
      for (uint32_t i = 0; i < n; ++i) {
         const uint32_t t = DecoderBufferTypeAt(c, i);
         const uint32_t size = DecoderBufferSize(c, t, 1920u, 1088u);
         uint32_t want = 0u;
         switch (t) {
         case BUFFER_PICTURE_PARAMETERS:
            want = rule.picSize;
            break;
         case BUFFER_INVERSE_QUANTIZATION_MATRIX:
            want = rule.qmSize;
            break;
         case BUFFER_SLICE_CONTROL:
            want = rule.sliceUnit * rule.sliceMax;
            break;
         case BUFFER_BITSTREAM:
            want = BitstreamBufferSize(LEGACY_SIZE_MAX_WIDTH,
                                       LEGACY_SIZE_MAX_HEIGHT);
            break;
         default:
            want = 0u;
            break;
         }
         CHECK(want != 0u);
         CHECK(size == want);
      }
   }

   /* 尺寸：48 × 48 与 1920 × 1088 支持；47 × 48、1921 × 1088 与 1920 × 1089
    * 不支持（寄存器库布局层的界）。六种格式同一组界。 */
   for (int k = 0; k < 6; ++k) {
      const Codec c = LEGACY[k];
      const CodecLimits l = LimitsForCodec(c);
      CHECK(l.valid);
      CHECK(l.minWidth == 48u && l.minHeight == 48u);
      CHECK(l.maxWidth == 1920u && l.maxHeight == 1088u);
      CHECK(!l.evenOnly);
      CHECK(l.rateWidth == 1920u && l.rateHeight == 1088u && l.maxFrameRate == 60u);
      CHECK(DecoderSizeSupportedFor(c, 48u, 48u));
      CHECK(DecoderSizeSupportedFor(c, 176u, 144u));
      CHECK(DecoderSizeSupportedFor(c, 720u, 576u));
      CHECK(DecoderSizeSupportedFor(c, 1920u, 1080u));
      CHECK(DecoderSizeSupportedFor(c, 1920u, 1088u));
      CHECK(!DecoderSizeSupportedFor(c, 47u, 48u));
      CHECK(!DecoderSizeSupportedFor(c, 48u, 47u));
      CHECK(!DecoderSizeSupportedFor(c, 1921u, 1088u));
      CHECK(!DecoderSizeSupportedFor(c, 1920u, 1089u));
      /* QUERY_DECODER_CAPS：1088p60 恰为界答 0，多一个像素答 NON_REAL_TIME；
       * 尺寸超界答 UNSUPPORTED。 */
      CHECK(DecoderCapsForProfile(c, 1920u, 1088u, r60) == 0u);
      CHECK(DecoderCapsForProfile(c, 1920u, 1080u, r60) == 0u);
      CHECK(DecoderCapsForProfile(c, 1920u, 1088u, r60p1) == CAPS_NON_REAL_TIME);
      CHECK(DecoderCapsForProfile(c, 47u, 48u, r60) == CAPS_UNSUPPORTED);
      CHECK(DecoderCapsForProfile(c, 1920u, 1089u, r60) == CAPS_UNSUPPORTED);
   }
}

/* ---- 12. rkjpegd 的六行：表、GUID、计划、缓冲信息、尺寸与像素率、D3D9 的过滤、
 * 汇总行的长度 ----
 * 读数与映射：映射 1 2 3 4 5（五个单元都起来，开发板判据第 2 步的设置），读数按
 * 版本 6、392 字节（版本 7、8 只在末尾追加，前五项相同）。六行的 libReady 在表里
 * 为真，真实计划里它们按 CodecNodeAvailable 报出；"六行报出但节点不可用"与"D3D9 的计划"两种组合在真实
 * 读数下，前者用 VideoNodeMapEmpty 构造、后者用 d3d9 列过滤。 */
static ProfilePlan
PlanWithRows(bool reported, RowStatus status)
{
   ProfilePlan p;

   p.reportedCount = 0;
   for (int i = 0; i < CODEC_COUNT; ++i) {
      p.rows[i].codec = PROFILE_TABLE[i].codec;
      p.rows[i].guid = PROFILE_TABLE[i].guid;
      p.rows[i].reported = reported;
      p.rows[i].status = status;
      if (reported)
         p.reportedGuids[p.reportedCount++] = PROFILE_TABLE[i].guid;
   }
   return p;
}

static void
test_jpeg_rows(void)
{
   static const struct {
      Codec       codec;
      CapsGuid    guid;
      const char *enc;
      uint32_t    alt;
   } want[6] = {
      { CODEC_MJPEG_420, { 0x725cb506, 0x0c29, 0x43c4, { 0x94, 0x40, 0x8e, 0x93, 0x97, 0x90, 0x3a, 0x04 } }, "MJPEG 4:2:0", 0u },
      { CODEC_MJPEG_422, { 0x5b77b9cd, 0x1a35, 0x4c30, { 0x9f, 0xd8, 0xef, 0x4b, 0x60, 0xc0, 0x35, 0xdd } }, "MJPEG 4:2:2", OUTPUT_FORMAT_YUY2 },
      { CODEC_MJPEG_444, { 0xd95161f9, 0x0d44, 0x47e6, { 0xbc, 0xf5, 0x1b, 0xfb, 0xfb, 0x26, 0x8f, 0x97 } }, "MJPEG 4:4:4", 0u },
      { CODEC_JPEG_420, { 0xcf782c83, 0xbef5, 0x4a2c, { 0x87, 0xcb, 0x60, 0x19, 0xe7, 0xb1, 0x75, 0xac } }, "JPEG 4:2:0", 0u },
      { CODEC_JPEG_422, { 0xf04df417, 0xeee2, 0x4067, { 0xa7, 0x78, 0xf3, 0x5c, 0x15, 0xab, 0x97, 0x21 } }, "JPEG 4:2:2", OUTPUT_FORMAT_YUY2 },
      { CODEC_JPEG_444, { 0x4cd00e17, 0x89ba, 0x48ef, { 0xb9, 0xf9, 0xed, 0xcb, 0x82, 0x71, 0x3f, 0x65 } }, "JPEG 4:4:4", 0u },
   };
   /* 前 12 行逐字段（第 10、11 段之外再核一遍 d3d9 列）：JPEG 六行排在表尾，
    * 前 12 行不变。 */
   const VideoState up = { 392u, 6u, 5u, 1u, 1u };
   const VideoNodeMap all5 = { { 1, 2, 3, 4, 5 } };

   static_assert((uint32_t)JPEG_SIZE_MIN_DIM == VCODEC_JPEG_MIN_DIM &&
                 (uint32_t)JPEG_SIZE_MAX_DIM == VCODEC_JPEG_MAX_DIM,
                 "caps 的 JPEG 尺寸界与 vcodec_jpeg.h 的布局常量同值");
   CHECK(OUTPUT_FORMAT_YUY2 == 107u);

   for (int i = 0; i < CODEC_COUNT; ++i) {
      const ProfileRow &r = PROFILE_TABLE[i];
      const bool jpeg = i >= CODEC_MJPEG_420;

      CHECK(jpeg == CodecIsJpeg(r.codec));
      CHECK(r.d3d9 == !jpeg);
   }
   for (int i = 0; i < 12; ++i) {
      const ProfileRow &r = PROFILE_TABLE[i];

      CHECK(!CodecIsJpeg(r.codec) && r.d3d9);
      CHECK(r.libReady && r.outputReady);
   }

   for (int k = 0; k < 6; ++k) {
      const Codec c = want[k].codec;
      const ProfileRow &r = PROFILE_TABLE[c];

      CHECK((int)c == CODEC_MJPEG_420 + k);
      CHECK(CodecIsJpeg(c) && !CodecIsVdpu121(c));
      CHECK(r.unit == (uint32_t)VIDEO_UNIT_RKJPEGD && CodecUnit(c) == r.unit);
      CHECK(CodecHomeUnit(c) == (uint32_t)VIDEO_UNIT_RKJPEGD);
      CHECK(strcmp(r.enc, want[k].enc) == 0);
      CHECK(r.outputFormat == OUTPUT_FORMAT_NV12 && r.outputFormatAlt == want[k].alt);
      CHECK(r.switchName == 0 && r.defaultReport && r.outputReady && r.libReady);
      CHECK(!r.d3d9);
      /* 422 两行另收 YUY2，其余四行只收 NV12。 */
      CHECK(ProfileAcceptsOutput(r, OUTPUT_FORMAT_NV12));
      CHECK(ProfileAcceptsOutput(r, OUTPUT_FORMAT_YUY2) == (want[k].alt != 0u));
      CHECK(!ProfileAcceptsOutput(r, OUTPUT_FORMAT_P010));
      /* GUID 的十六个分量与 SDK 宏逐一相同，FindProfile 找到这一行。 */
      CHECK(FindProfile(want[k].guid) == &PROFILE_TABLE[c]);
      CHECK(r.guid.a == want[k].guid.a && r.guid.b == want[k].guid.b &&
            r.guid.c == want[k].guid.c);
      for (int b = 0; b < 8; ++b)
         CHECK(r.guid.d[b] == want[k].guid.d[b]);
   }
   /* MJPEG_VLD_4444 不在表里（硬件没有四分量输出）。 */
   {
      const CapsGuid v4444 = { 0xc91748d5, 0xfd18, 0x4aca,
                               { 0x9d, 0xb3, 0x3a, 0x66, 0x34, 0xab, 0x54, 0x7d } };

      CHECK(FindProfile(v4444) == 0);
   }

   /* 计划：五个单元都起来、两开关都开。前 12 行与起点相同（次序不变），JPEG 六行
    * 在表尾、同一次序；D3D9 的解码组把六行滤掉，仍是 12 行。 */
   {
      const ProfilePlan p = BuildProfilePlan(true, 1, true, 1, up, all5);

      CHECK(p.reportedCount == 18u);
      for (int i = 0; i < CODEC_COUNT; ++i) {
         CHECK(GuidEqual(p.reportedGuids[i], PROFILE_TABLE[i].guid));
         CHECK(p.rows[i].reported && p.rows[i].status == ROW_REPORTED);
         CHECK(DecoderConfigCount(PROFILE_TABLE[i].guid, p) == 1u);
      }
      for (int k = 0; k < 6; ++k) {
         const Codec c = want[k].codec;

         CHECK(GuidEqual(p.reportedGuids[12 + k], PROFILE_TABLE[c].guid));
      }

      const ProfilePlan d9 = ProfilePlanForD3d9(p);

      CHECK(ProfileCount(d9) == 12u);
      for (uint32_t i = 0; i < 12u; ++i)
         CHECK(ProfileAt(d9, i) != 0 &&
               GuidEqual(*ProfileAt(d9, i), PROFILE_TABLE[i].guid));
      for (int k = 0; k < 6; ++k)
         CHECK(!d9.rows[want[k].codec].reported &&
               d9.rows[want[k].codec].status == ROW_D3D9_UNSUPPORTED);
   }

   /* 主上下文与可用性：六行以 RKJPEGD 本单元的上下文作主上下文，只看读数被认与
    * 本单元有节点（vdec0 关掉、VideoEnable = 0 也可用）。 */
   {
      const VideoState off = { 392u, 6u, 2u, 0u, 0u };
      const VideoNodeMap jpeg_only = { { 0, 0, 0, 0, 1 } };

      for (int k = 0; k < 6; ++k) {
         CHECK(CodecNodeAvailable(up, all5, want[k].codec));
         CHECK(CodecNodeAvailable(off, jpeg_only, want[k].codec));
         CHECK(!CodecNodeAvailable(up, VideoNodeMapEmpty(), want[k].codec));
         CHECK(!CodecNodeAvailable(up, all5, (Codec)CODEC_COUNT));
      }
   }

   /* ConfigBitstreamRaw：六行都是 1（原始码流的 VLD 配置）。 */
   for (int k = 0; k < 6; ++k)
      CHECK(ConfigBitstreamRawForCodec(want[k].codec) == CONFIG_BITSTREAM_RAW_JPEG);
   CHECK(CONFIG_BITSTREAM_RAW_JPEG == 1u);

   /* 缓冲信息：四类（1 图像参数、5 量化矩阵、7 码流、10 霍夫曼表，没有片控制），
    * 大小取 DXVA 结构的 sizeof（64、512、2,176）与 4096 × 4096 的码流上界；
    * 大小不随查询给的宽高变。 */
   {
      const uint32_t STREAM_CAP = BitstreamBufferSize(JPEG_SIZE_MAX_DIM,
                                                      JPEG_SIZE_MAX_DIM);
      const uint32_t want_type[4] = {
         BUFFER_PICTURE_PARAMETERS, BUFFER_INVERSE_QUANTIZATION_MATRIX,
         BUFFER_BITSTREAM, BUFFER_HUFFMAN_TABLE,
      };
      const uint32_t want_size[4] = {
         (uint32_t)sizeof(DXVA_PicParams_MJPEG),
         (uint32_t)sizeof(DXVA_QMatrix_MJPEG),
         STREAM_CAP,
         (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG),
      };

      CHECK(BUFFER_HUFFMAN_TABLE == 10u);
      CHECK(sizeof(DXVA_PicParams_MJPEG) == 64u);
      CHECK(sizeof(DXVA_QMatrix_MJPEG) == 512u);
      CHECK(sizeof(DXVA_HuffmanTable_MJPEG) == 2176u);
      CHECK(STREAM_CAP == 25559040u);   /* 4096 × 4096 的 1.52 字节每像素，取整 64 KiB */
      for (int k = 0; k < 6; ++k) {
         const Codec c = want[k].codec;

         CHECK(DecoderBufferTypeCountForCodec(c) == JPEG_BUFFER_TYPE_COUNT);
         for (uint32_t i = 0; i < JPEG_BUFFER_TYPE_COUNT; ++i) {
            const BufferInfo b = DecoderBufferInfo(c, i, 1920u, 1080u);
            const BufferInfo b2 = DecoderBufferInfo(c, i, 16u, 16u);

            CHECK(b.type == want_type[i] && b.size == want_size[i]);
            CHECK(b.usage == USAGE_STAGING);
            CHECK(b2.type == b.type && b2.size == b.size && b2.usage == b.usage);
         }
         /* 片控制不是这一格式的缓冲：大小 0，越界索引三项都为 0。 */
         CHECK(DecoderBufferSize(c, BUFFER_SLICE_CONTROL, 1920u, 1080u) == 0u);
         CHECK(DecoderBufferInfo(c, JPEG_BUFFER_TYPE_COUNT, 1920u, 1080u).type == 0u);
      }
   }

   /* 尺寸与 QUERY_DECODER_CAPS：16 × 16 与 4096 × 4096 支持；15 × 16、4097 × 16 与
    * 4096 × 4097 不支持。界内一律答 0（没有吞吐数据，不答 NON_REAL_TIME）。 */
   {
      const Rational huge = { 0xFFFFFFFFu, 1u };
      const Rational r60 = { 60u, 1u };

      for (int k = 0; k < 6; ++k) {
         const Codec c = want[k].codec;
         const CodecLimits l = LimitsForCodec(c);

         CHECK(l.valid);
         CHECK(l.minWidth == 16u && l.minHeight == 16u);
         CHECK(l.maxWidth == 4096u && l.maxHeight == 4096u);
         CHECK(!l.evenOnly);
         CHECK(DecoderSizeSupportedFor(c, 16u, 16u));
         CHECK(DecoderSizeSupportedFor(c, 4096u, 4096u));
         CHECK(DecoderSizeSupportedFor(c, 17u, 16u));
         CHECK(!DecoderSizeSupportedFor(c, 15u, 16u));
         CHECK(!DecoderSizeSupportedFor(c, 16u, 15u));
         CHECK(!DecoderSizeSupportedFor(c, 4097u, 16u));
         CHECK(!DecoderSizeSupportedFor(c, 16u, 4097u));
         CHECK(DecoderCapsForProfile(c, 4096u, 4096u, r60) == 0u);
         CHECK(DecoderCapsForProfile(c, 4096u, 4096u, huge) == 0u);
         CHECK(DecoderCapsForProfile(c, 15u, 16u, r60) == CAPS_UNSUPPORTED);
         CHECK(DecoderCapsForProfile(c, 4097u, 16u, r60) == CAPS_UNSUPPORTED);
      }
   }

   /* D3D9 的计划按 d3d9 列过滤：手工构造一个 18 行都报出的计划（真实读数下六行
    * 报 lib-not-ready，构造才能覆盖"六行本可报出"的情形），滤后解码组仍是 12 个
    * GUID、前 12 行次序不变，六行不报、原因是 d3d9-unsupported。 */
   {
      const ProfilePlan all = PlanWithRows(true, ROW_REPORTED);
      const ProfilePlan d9 = ProfilePlanForD3d9(all);

      CHECK(all.reportedCount == 18u);
      CHECK(ProfileCount(d9) == 12u);
      for (uint32_t i = 0; i < 12u; ++i)
         CHECK(ProfileAt(d9, i) != 0 &&
               GuidEqual(*ProfileAt(d9, i), PROFILE_TABLE[i].guid));
      for (int k = 0; k < 6; ++k) {
         const Codec c = want[k].codec;

         CHECK(!d9.rows[c].reported && d9.rows[c].status == ROW_D3D9_UNSUPPORTED);
         CHECK(strcmp(ProfileReasonText(d9.rows[c].status), "d3d9-unsupported") == 0);
         CHECK(DecoderConfigCount(PROFILE_TABLE[c].guid, d9) == 0u);
         CHECK(DecoderConfigCount(PROFILE_TABLE[c].guid, all) == 1u);
      }
      /* 前 12 行的报出与状态不变。 */
      for (int i = 0; i < 12; ++i) {
         CHECK(d9.rows[i].reported && d9.rows[i].status == ROW_REPORTED);
         CHECK(DecoderConfigCount(PROFILE_TABLE[i].guid, d9) == 1u);
      }
   }

   /* D3D12 的计划只滤掉 MPEG-1：17 个 GUID、其余次序不变，MPEG-1 一行不报、原因是
    * d3d12-unsupported；D3D11 的原计划与 D3D9 的计划照旧报 MPEG-1。本来就不报的
    * MPEG-1 保留自己的原因。 */
   {
      const ProfilePlan all = PlanWithRows(true, ROW_REPORTED);
      const ProfilePlan d12 = ProfilePlanForD3d12(all);
      uint32_t at = 0;

      CHECK(ProfileCount(d12) == 17u);
      for (int i = 0; i < CODEC_COUNT; ++i) {
         if (i == CODEC_MPEG1) {
            CHECK(!d12.rows[i].reported && d12.rows[i].status == ROW_D3D12_UNSUPPORTED);
            CHECK(strcmp(ProfileReasonText(d12.rows[i].status), "d3d12-unsupported") == 0);
            CHECK(DecoderConfigCount(PROFILE_TABLE[i].guid, d12) == 0u);
            continue;
         }
         CHECK(d12.rows[i].reported && d12.rows[i].status == ROW_REPORTED);
         CHECK(ProfileAt(d12, at) != 0 &&
               GuidEqual(*ProfileAt(d12, at), PROFILE_TABLE[i].guid));
         ++at;
      }
      CHECK(ProfileAt(d12, 17u) == 0);
      CHECK(all.rows[CODEC_MPEG1].reported);
      CHECK(ProfilePlanForD3d9(all).rows[CODEC_MPEG1].reported);

      const ProfilePlan none = ProfilePlanForD3d12(PlanWithRows(false, ROW_NODE_UNAVAILABLE));

      CHECK(ProfileCount(none) == 0u);
      CHECK(none.rows[CODEC_MPEG1].status == ROW_NODE_UNAVAILABLE);
   }

   /* 汇总行：18 行全部 node-unavailable 时列表长 521 字符（参考实现
    * jpeg_ref.py 的 not-reported all 18 with node-unavailable len 521），
    * 1,024 字节的列表放得下、不截断，末项是 JPEG 4:4:4；整行含末项。 */
   {
      char reported[256];
      char not_reported[1024];
      char line[1600];
      static const char LAST[] = "JPEG 4:4:4:node-unavailable";
      const ProfilePlan p = PlanWithRows(false, ROW_NODE_UNAVAILABLE);
      VideoCoreCapsSummary sum;

      VideoCoreCapsLists(p, reported, sizeof reported, not_reported,
                         sizeof not_reported);
      CHECK(reported[0] == '\0');
      CHECK(strlen(not_reported) == 521u);
      CHECK(strlen(not_reported) + 1u < sizeof not_reported);
      CHECK(strcmp(not_reported + strlen(not_reported) - (sizeof LAST - 1u),
                   LAST) == 0);
      CHECK(strstr(not_reported, ";MJPEG 4:2:0:node-unavailable;") != NULL);

      memset(&sum, 0, sizeof sum);
      sum.h264_switch = "on";
      sum.h264_value = 1u;
      sum.hevc_switch = "on";
      sum.hevc_value = 1u;
      sum.e08_ok = true;
      sum.size = 392u;
      sum.version = 6u;
      sum.nodes = 5u;
      sum.video_enable = 1u;
      sum.running = 1u;
      sum.node_map = "node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=4 RKJPEGD=5 "
                     "queried=5 stop-nt=0x00000000";
      sum.reported = reported;
      sum.not_reported = not_reported;
      {
         const int n = VideoCoreCapsSummaryLine(sum, line, sizeof line);

         CHECK(n > 0 && (size_t)n + 1u < sizeof line);
         CHECK(strstr(line, "reported=[] not-reported=[H.264:node-unavailable;") != NULL);
         CHECK(strstr(line, LAST) != NULL);
         CHECK(line[n - 1] == ']');
      }
   }
}

/* ---- 14. IEP2：单元 8 的名字、节点与可用判定 ----
 * "IEP2" 的名字按名字表认成单元 8（引擎类型"视频处理" = 4），类型 2（视频解码）与
 * 3（视频编码）拒收；Iep2Available 的三种前提：0xE08 读数被认、节点映射里单元 8
 * 有节点序、VideoVpHw 不关（VpHwAllowed）。读数取第 1 段已有的开发板实测一组
 * （版本 2、104 字节）。 */
static void
test_iep2_unit_and_available(void)
{
   const VideoState on = STATE_V2_ON; /* 开发板实测：Size 104、Version 2、Nodes 2、VideoEnable 1、Running 1 */
   VideoNodeMap m = VideoNodeMapEmpty();

   CHECK(VideoNodeMapAdd(&m, "IEP2", (uint32_t)NODE_ENGINE_TYPE_VIDEO_PROCESSING, 3u) ==
         VIDEO_NODE_ADD_TAKEN);
   CHECK(m.ordinal[7] == 3u && m.ordinal[6] == 0u && m.ordinal[5] == 0u);
   CHECK(VideoNodeOrdinal(m, (uint32_t)VIDEO_UNIT_IEP2) == 3u);
   CHECK(VideoNodeMapAdd(&m, "IEP2", (uint32_t)NODE_ENGINE_TYPE_VIDEO_PROCESSING, 4u) ==
         VIDEO_NODE_ADD_DUPLICATE);
   CHECK(VideoNodeOrdinal(m, (uint32_t)VIDEO_UNIT_IEP2) == 3u);
   {
      VideoNodeMap f = VideoNodeMapEmpty();

      CHECK(VideoNodeMapAdd(&f, "IEP2", (uint32_t)NODE_ENGINE_TYPE_VIDEO_DECODE, 3u) ==
            VIDEO_NODE_ADD_TYPE_MISMATCH);
      CHECK(VideoNodeMapAdd(&f, "IEP2", (uint32_t)NODE_ENGINE_TYPE_VIDEO_ENCODE, 3u) ==
            VIDEO_NODE_ADD_TYPE_MISMATCH);
      CHECK(f.ordinal[7] == 0u);
   }

   /* 全满足：读数被认、单元 8 有节点、VideoVpHw 不关（没读到、读到 1、读到 2 都
    * 算不关）。 */
   CHECK(Iep2Available(on, m, SWITCH_KIND_MISSING, 0u) == true);
   CHECK(Iep2Available(on, m, SWITCH_KIND_ON, 1u) == true);
   CHECK(Iep2Available(on, m, SWITCH_KIND_OFF_VALUE, 2u) == true);
   /* 1. 0xE08 读数不被认：版本 1 却是 104 字节。 */
   {
      VideoState bad = on;

      bad.Version = 1;
      CHECK(Iep2Available(bad, m, SWITCH_KIND_MISSING, 0u) == false);
   }
   /* 2. 节点映射里没有单元 8 的节点。 */
   CHECK(Iep2Available(on, VideoNodeMapEmpty(), SWITCH_KIND_MISSING, 0u) == false);
   /* 3. VideoVpHw 读到 DWORD 且值为 0：关。 */
   CHECK(Iep2Available(on, m, SWITCH_KIND_OFF_VALUE, 0u) == false);
}

/* ---- 15. 视频处理硬件表面的 32 位映射用哪个单元的上下文（VpHwMapUnit）----
 * 次序：本设备已有 VDPU381 上下文 → RGA3 节点 → IEP2 节点 → 0。开发板实测的节点
 * 映射（node 1 VDPU381、node 2 IEP2，没有 RGA3）且本设备没有解码器时必须选 IEP2：
 * 选不出时去隔行的三帧输入都没有 32 位地址，IEP2 一个作业也交不出去。 */
static void
test_vphw_map_unit(void)
{
   VideoNodeMap board = VideoNodeMapEmpty();

   CHECK(VideoNodeMapAdd(&board, "VDPU381", (uint32_t)NODE_ENGINE_TYPE_VIDEO_DECODE,
                         1u) == VIDEO_NODE_ADD_TAKEN);
   CHECK(VideoNodeMapAdd(&board, "IEP2",
                         (uint32_t)NODE_ENGINE_TYPE_VIDEO_PROCESSING, 2u) ==
         VIDEO_NODE_ADD_TAKEN);
   CHECK(VideoNodeOrdinal(board, (uint32_t)VIDEO_UNIT_RGA3) == 0u);

   /* 开发板这一组：没有解码器 → IEP2；有解码器 → VDPU381。 */
   CHECK(VpHwMapUnit(false, board) == (uint32_t)VIDEO_UNIT_IEP2);
   CHECK(VpHwMapUnit(true, board) == (uint32_t)VIDEO_UNIT_VDPU381);

   /* 有 RGA3 节点时 RGA3 在 IEP2 之前。 */
   {
      VideoNodeMap both = board;

      both.ordinal[VIDEO_UNIT_RGA3 - 1] = 3u;
      CHECK(VpHwMapUnit(false, both) == (uint32_t)VIDEO_UNIT_RGA3);
      CHECK(VpHwMapUnit(true, both) == (uint32_t)VIDEO_UNIT_VDPU381);
   }

   /* 只有 RGA3、两者都没有。 */
   {
      VideoNodeMap rga = VideoNodeMapEmpty();

      rga.ordinal[VIDEO_UNIT_RGA3 - 1] = 3u;
      CHECK(VpHwMapUnit(false, rga) == (uint32_t)VIDEO_UNIT_RGA3);
      CHECK(VpHwMapUnit(false, VideoNodeMapEmpty()) == 0u);
      CHECK(VpHwMapUnit(true, VideoNodeMapEmpty()) ==
            (uint32_t)VIDEO_UNIT_VDPU381);
   }
}

int main(void)
{
   test_node_map();
   test_vdpu121_rows();
   test_legacy_format_facts();
   test_jpeg_rows();
   test_profile_plan();
   test_switch_and_state();
   test_decoder_config();
   test_buffer_info();
   test_size_check();
   test_query_caps();
   test_decoder_caps_crypto();
   test_guid_values();
   test_wire_switch_map();
   test_vphw();
   test_wire_e08_map();
   test_format_support_from_readings();
   test_yuy2_bit_from_board_readings();
   test_iep2_unit_and_available();
   test_vphw_map_unit();

   if (g_failures != 0) {
      fprintf(stderr, "FAILED: %d\n", g_failures);
      return 1;
   }
   printf("d3d10umd_video_caps: all checks passed\n");
   return 0;
}
