/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCore_test.cpp --
 *    视频公共层（VideoCore.h）里纯函数的逐值单测：0xE08 请求的信封头与读回，
 *    一次 VIDEO_STATE 出参换成 VideoCaps.h 门槛判定要的五项读数（与节点映射一起
 *    判），能力汇总行的节点映射一段，"同一原因只写第一次"的限频位，结束帧交回的
 *    错误（VideoCoreEndFrameError 的五种结果与一个未定义取值），以及视频处理的
 *    逐层准备（VideoCoreVp.h 的 VideoCoreVpPrepareLayer：颜色管线与色度取样）与
 *    镜像一路的取样坐标夹取范围（同头的 VideoCoreVpSampleClampOf：两端对调后仍按
 *    区间给界，不足一个纹素的矩形照旧退回中心），
 *    与一路输入的分量视图（VideoCoreVpChannelsCreate：通道与 alpha 的取法，用只建
 *    与放采样视图的假 pipe 核），视频处理硬件的表面与跟踪（VideoCoreVp.h 的两个
 *    纯函数：由布局算 32 位地址与行距，跟踪取同一上下文上更高的栅栏值），由绘制
 *    描述填分流判定的中立描述（VideoCoreVpHwRouteOf 的 J1 与两层带偏移两例，后者
 *    经 vcore_rga3_route 核第 1 层的 dst 相对输出目标矩形），合计行末尾的 RGA3
 *    一段（VideoCoreVpRga3TotalsText）。另核两侧
 *    视频打开共用的分配级私有数据判定
 *    （OpenAllocPriv.h 的 OpenedAllocPriv2Of）与按格式分派的片数上限、片单元大小
 *    （VideoDecoderState.h 的两个纯函数，六个旧格式与四种已上板格式各一次）。
 *
 *    IEP2 去隔行的执行层（VideoCoreDeint.h）用一张替身表把平台调用全部换成记账：
 *    屏只实现 WDDM 分配的导入，pipe 只实现 ROI 的映射与分量视图的建与放。七例各核
 *    一次运行的调用次序与私有数据、第二场的复用、上一个作业结果的反馈（ 写进
 *    第二个作业的 `0x128`）、将来帧没有地址时的退回、提交失败的两路（退回与设备
 *    丢失上报）、尺寸变化时的先等后拆、销毁时的先等后解映射。
 *
 *    真实输入（
 *    输入——正常上电时 Size 104、Version 2、Nodes 3、VideoEnable 1、Running 1
 *    （gpudiag state 的 nodes 3）；VideoEnable = 0 时 Nodes 1、Running 0（开发板
 *    实测，内核日志 "vdec: nodes 1 (video not available): unit not running
 *    (VideoEnable=0 …)"）；版本 1 的内核回填 64 字节、报 Nodes 2。其余输入是
 *    信封与回填长度的边界（63、64、104）、错配（版本 1 却 104 字节）与契约头末尾
 *    追加的版本 3（144 字节，尚未在开发板上读过）、版本 4 与版本 5（开发板实测，
 *    d3d10umd 日志 "e08=read size=168 ver=4" 与 "e08=read size=264 ver=5"）。
 *    颜色矩阵的输入是运行时经 D3D11 视频处理器传下来的取值：NV12 的 BT.601 限
 *    范围、色度水平左（DXGI 色彩空间 6）、BT.709 限范围（8），输出侧的 11.1 版
 *    缺省（全 0）与 RGB 限范围（2）、标称范围的保留值 3。
 *
 *    编译：包含 VideoCore.h、VideoCoreVp.h、VideoCoreVpHw.h 与 OpenAllocPriv.h；逐层准备取 vl 的原色
 *    矩阵，与绘制入口同样链 libd3d10umd 与 libgalliumvl；交 RGA3 的中立描述取
 *    VideoCoreVpHwRouteOf，期望与基准用例（J1）逐项相同。meson test 名
 *    d3d10umd_video_core。
 * 文档：VID-D11V-CORE
 */
#include <windows.h>

#include "VideoCore.h"
#include "VideoCoreVp.h"
#include "VideoCoreVpHw.h"
#include "VideoCoreDeint.h"
#include "VideoCaps.h"
#include "VideoFormatLayout.h"
#include "vcore_iep2_vectors.h"    /* IEP2 编排的共用单测向量 */
/* Video.h 依次要 State.h（DriverIncludes.h → winddk_compat.h 定好 NTSTATUS 与 DDI 头），
 * 顺序与 VideoSubmit.cpp 一致；本文件只取它的 VideoFailureResult 一个纯函数。 */
#include "State.h"
#include "Video.h"
#include "OpenAllocPriv.h"

#include "frontend/winsys_handle.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vidvp;

static int g_fail = 0;
static int g_pass = 0;
#define CHECK(expr) do { if (expr) g_pass++; else { g_fail++; \
   printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); } } while(0)

/* 与各组读数同一台内核的节点映射（下标 = 单元号 - 1）：Nodes 2 时节点 1 是
 * VDPU381；Nodes 3 且 AV1 起来时节点 2 是 VDPU981；VideoEnable = 0 时没有视频
 * 节点。 */
static const d3d10umd_vidcaps::VideoNodeMap MAP_NONE = { { 0, 0, 0, 0, 0 } };
static const d3d10umd_vidcaps::VideoNodeMap MAP_V381 = { { 1, 0, 0, 0, 0 } };
static const d3d10umd_vidcaps::VideoNodeMap MAP_V381_AV1 = { { 1, 2, 0, 0, 0 } };

/* 按开发板的读数填一份 VIDEO_STATE 出参。 */
static void
fill_state(rkgpu_video_state *vs, uint32_t size, uint32_t version,
           uint32_t nodes, uint32_t video_enable, uint32_t running)
{
   memset(vs, 0, sizeof *vs);
   vs->Size = size;
   vs->Version = version;
   vs->Nodes = nodes;
   vs->VideoEnable = video_enable;
   vs->Running = running;
}

/* 一份读回的出参换成五项读数，再交 VideoCaps.h 的门槛判定（两个视频节点与
 * 版本/大小的一致）。 */
static d3d10umd_vidcaps::VideoState
gate(const struct VideoCoreVideoState &st)
{
   return d3d10umd_vidcaps::VideoStateFromE08(
      st.ok, st.state.Size, st.state.Version, st.state.Nodes,
      st.state.VideoEnable, st.state.Running, st.backfill);
}

static void
test_board_video_running(void)
{
   rkgpu_video_state vs;
   struct VideoCoreVideoState st;

   /* 开发板：视频运行，节点 1 与节点 2 都报。 */
   fill_state(&vs, 104u, 2u, 3u, 1u, 1u);
   VideoCoreParseVideoState(&vs, 104u, 0u, 0u, &st);
   /* 读缓冲按契约头当前版本的大小给（sizeof(rkgpu_video_state)，随共享头各版本
    * 在末尾追加而变）；版本 2 的内核只回填前 104 字节，读数照样收下。 */
   CHECK(sizeof vs == sizeof(rkgpu_video_state));
   CHECK(st.ok);
   CHECK(st.nt == 0u && st.status == 0u && st.backfill == 104u);
   CHECK(st.state.Size == 104u && st.state.Version == 2u);
   CHECK(st.state.Nodes == 3u);
   CHECK(st.state.VideoEnable == 1u && st.state.Running == 1u);

   const d3d10umd_vidcaps::VideoState s = gate(st);
   CHECK(d3d10umd_vidcaps::CodecNodeAvailable(s, MAP_V381_AV1, d3d10umd_vidcaps::CODEC_H264));
   CHECK(d3d10umd_vidcaps::CodecNodeAvailable(s, MAP_V381_AV1, d3d10umd_vidcaps::CODEC_AV1_MAIN));
}

static void
test_board_video_disabled(void)
{
   rkgpu_video_state vs;
   struct VideoCoreVideoState st;

   /* 开发板：VideoEnable = 0 时内核不上电，读数 Nodes 1、Running 0。 */
   fill_state(&vs, 104u, 2u, 1u, 0u, 0u);
   VideoCoreParseVideoState(&vs, 104u, 0u, 0u, &st);
   CHECK(st.ok);
   CHECK(st.state.Nodes == 1u && st.state.VideoEnable == 0u &&
         st.state.Running == 0u);

   const d3d10umd_vidcaps::VideoState s = gate(st);
   CHECK(!d3d10umd_vidcaps::CodecNodeAvailable(s, MAP_NONE, d3d10umd_vidcaps::CODEC_H264));
   CHECK(!d3d10umd_vidcaps::CodecNodeAvailable(s, MAP_NONE, d3d10umd_vidcaps::CODEC_AV1_MAIN));
}

static void
test_board_version1_and_nodes2(void)
{
   rkgpu_video_state vs;
   struct VideoCoreVideoState st;

   /* 版本 1 的内核只回填 64 字节、报两个节点：节点 1 可用，AV1 不报。 */
   fill_state(&vs, 64u, 1u, 2u, 1u, 1u);
   VideoCoreParseVideoState(&vs, 64u, 0u, 0u, &st);
   CHECK(st.ok);
   CHECK(st.state.Size == 64u && st.state.Version == 1u &&
         st.state.Nodes == 2u);

   d3d10umd_vidcaps::VideoState s = gate(st);
   CHECK(d3d10umd_vidcaps::CodecNodeAvailable(s, MAP_V381, d3d10umd_vidcaps::CODEC_H264));
   CHECK(!d3d10umd_vidcaps::CodecNodeAvailable(s, MAP_V381, d3d10umd_vidcaps::CODEC_AV1_MAIN));

   /* 版本 2 但 AV1 上电失败：Nodes 2，仍是节点 1 可用、AV1 不报。 */
   fill_state(&vs, 104u, 2u, 2u, 1u, 1u);
   VideoCoreParseVideoState(&vs, 104u, 0u, 0u, &st);
   s = gate(st);
   CHECK(d3d10umd_vidcaps::CodecNodeAvailable(s, MAP_V381, d3d10umd_vidcaps::CODEC_HEVC_MAIN));
   CHECK(!d3d10umd_vidcaps::CodecNodeAvailable(s, MAP_V381, d3d10umd_vidcaps::CODEC_AV1_MAIN));
}

static void
test_envelope_rejected(void)
{
   rkgpu_video_state vs;
   struct VideoCoreVideoState st;

   fill_state(&vs, 104u, 2u, 3u, 1u, 1u);

   /* 通道失败（E_FAIL）、信封拒、回填不足版本 1 的长度：都按读不到，五项全 0。 */
   VideoCoreParseVideoState(&vs, 104u, 0x80004005u, 0u, &st);
   CHECK(!st.ok && st.nt == 0x80004005u);
   CHECK(st.state.Size == 0u && st.state.Version == 0u && st.state.Nodes == 0u);
   CHECK(st.state.VideoEnable == 0u && st.state.Running == 0u);
   CHECK(!d3d10umd_vidcaps::CodecNodeAvailable(gate(st), MAP_V381_AV1,
                                              d3d10umd_vidcaps::CODEC_H264));

   VideoCoreParseVideoState(&vs, 104u, 0u, 0x80000005u, &st);
   CHECK(!st.ok && st.status == 0x80000005u);

   VideoCoreParseVideoState(&vs, 63u, 0u, 0u, &st);
   CHECK(!st.ok && st.backfill == 63u);

   VideoCoreParseVideoState(NULL, 104u, 0u, 0u, &st);
   CHECK(!st.ok);
}

static void
test_backfill_boundary(void)
{
   rkgpu_video_state vs;
   struct VideoCoreVideoState st;

   /* 恰好 64 字节就收下（版本 1 的内核）；多出的 AV1 段不影响前五项。 */
   fill_state(&vs, 64u, 1u, 2u, 1u, 1u);
   VideoCoreParseVideoState(&vs, 64u, 0u, 0u, &st);
   CHECK(st.ok);
   CHECK(st.state.Size == 64u && st.state.Nodes == 2u);

   /* 版本 1 却报 104 字节、版本 2 却报 64 字节：解析收下，门槛判为不认。 */
   fill_state(&vs, 104u, 1u, 3u, 1u, 1u);
   VideoCoreParseVideoState(&vs, 104u, 0u, 0u, &st);
   CHECK(st.ok);
   CHECK(!d3d10umd_vidcaps::VideoStateAbiOk(gate(st)));

   fill_state(&vs, 64u, 2u, 3u, 1u, 1u);
   VideoCoreParseVideoState(&vs, 64u, 0u, 0u, &st);
   CHECK(st.ok);
   CHECK(!d3d10umd_vidcaps::VideoStateAbiOk(gate(st)));

   /* 契约头的版本 3（144 字节，加编码段）、版本 4（168 字节，加三个引擎的节点
    * 序）与版本 5（264 字节，加 VDPU121 段与 rkjpegd 段）只在末尾追加：前五项
    * 照取，门槛认这份读数，两个解码节点照判。 */
   fill_state(&vs, 144u, 3u, 3u, 1u, 1u);
   VideoCoreParseVideoState(&vs, 144u, 0u, 0u, &st);
   CHECK(st.ok && d3d10umd_vidcaps::VideoStateAbiOk(gate(st)));
   CHECK(d3d10umd_vidcaps::CodecNodeAvailable(gate(st), MAP_V381_AV1,
                                              d3d10umd_vidcaps::CODEC_AV1_MAIN));
   /* 开发板实测：版本 4 的内核回填 Size 168、Version 4。 */
   fill_state(&vs, 168u, 4u, 3u, 1u, 1u);
   VideoCoreParseVideoState(&vs, 168u, 0u, 0u, &st);
   CHECK(st.ok && st.state.Size == 168u && st.state.Version == 4u);
   CHECK(d3d10umd_vidcaps::VideoStateAbiOk(gate(st)));
   fill_state(&vs, (uint32_t)sizeof(rkgpu_video_state), RKGPU_VIDEO_STATE_VERSION,
              3u, 1u, 1u);
   VideoCoreParseVideoState(&vs, (uint32_t)sizeof(rkgpu_video_state), 0u, 0u, &st);
   /* 读缓冲按契约头当前版本给：Size 与 Version 是共享头的当前值（内核回填能
    * 放下的最高版本，容量够时就是当前版本）。 */
   CHECK(st.ok && st.state.Size == sizeof(rkgpu_video_state) &&
         st.state.Version == RKGPU_VIDEO_STATE_VERSION);
   CHECK(d3d10umd_vidcaps::VideoStateAbiOk(gate(st)));
   CHECK(d3d10umd_vidcaps::CodecNodeAvailable(gate(st), MAP_V381_AV1,
                                              d3d10umd_vidcaps::CODEC_H264));
   CHECK(d3d10umd_vidcaps::CodecNodeAvailable(gate(st), MAP_V381_AV1,
                                              d3d10umd_vidcaps::CODEC_AV1_MAIN));
}

/* 汇总行：节点部分是 VideoNodeMapText 拼好的一段，三种：VideoAv1=1、VideoEnc=1
 * （节点 1 VDPU381、2 VDPU981、3 VEPU580，映射 1 2 3 0 0 0 0）、VideoAv1=0、
 * VideoEnc=1（节点 1 VDPU381、2 VEPU580，映射 1 0 2 0 0 0 0）与"没有查"；行里
 * 不再有 node1=、node2=；其余字段的次序不变。单元 7（RGA3）与单元 8（IEP2）在
 * 这三组读数里都没有节点，末尾是 RGA3=0 IEP2=0。读数取开发板实测（Size 264、Version 5、Nodes 4 是
 * VideoAv1=1、VideoEnc=1 时的节点数：3D 节点加三个视频节点）。 */
static void
test_caps_summary_node_map(void)
{
   using namespace d3d10umd_vidcaps;
   static const struct {
      bool        read;
      VideoNodeMap map;
      unsigned    queried;
      const char *why;
      const char *want;
   } rows[] = {
      { true, { { 1, 2, 3, 0, 0, 0, 0 } }, 3u, "",
        "running=1 node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=0 RKJPEGD=0 RGA3=0 "
        "IEP2=0 queried=3 stop-nt=0xc000000d reported=[" },
      { true, { { 1, 0, 2, 0, 0, 0, 0 } }, 2u, "",
        "running=1 node-map VDPU381=1 VDPU981=0 VEPU580=2 VDPU121=0 RKJPEGD=0 RGA3=0 "
        "IEP2=0 queried=2 stop-nt=0xc000000d reported=[" },
      { false, { { 0, 0, 0, 0, 0, 0, 0 } }, 0u, "D3DKMTEnumAdapters2 nt=0xc0000001 adapters=0",
        "running=1 node-map not-read (D3DKMTEnumAdapters2 nt=0xc0000001 adapters=0) "
        "reported=[" },
   };

   for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
      char nm[256], line[1280];
      VideoCoreCapsSummary s;

      VideoNodeMapText(nm, sizeof nm, rows[i].read, rows[i].map, rows[i].queried,
                       0xC000000Du, rows[i].why);
      memset(&s, 0, sizeof s);
      s.h264_switch = "on";
      s.h264_value = 1u;
      s.hevc_switch = "on";
      s.hevc_value = 1u;
      s.e08_ok = true;
      s.size = 264u;
      s.version = 5u;
      s.nodes = 4u;
      s.video_enable = 1u;
      s.running = 1u;
      s.node_map = nm;
      s.reported = "";
      s.not_reported = "";
      VideoCoreCapsSummaryLine(s, line, sizeof line);
      CHECK(strstr(line, "video: caps summary h264-switch=on(1) hevc-switch=on(1) e08=read "
                         "size=264 ver=5 nodes=4 video-enable=1 ") == line);
      CHECK(strstr(line, rows[i].want) != NULL);
      CHECK(strstr(line, "node1=") == NULL && strstr(line, "node2=") == NULL);
   }
}

/* 结束帧交回的错误：一帧解不了（库拒绝、收尾失败、内存不足）时不交回运行时——视频
 * 解码的结束帧入口没有可经 pfnSetErrorCb 交回的错误，交回即被判为致命并移除设备；
 * 设备丢失也不在这里交（由上报口在发现的那一步交 D3DDDIERR_DEVICEREMOVED）。未定义
 * 的结果按同一口径处理。 */
static void
test_end_frame_error(void)
{
   CHECK(VideoCoreEndFrameError(VIDEO_DEC_OK) == 0u);
   CHECK(VideoCoreEndFrameError(VIDEO_DEC_REJECTED) == 0u);
   CHECK(VideoCoreEndFrameError(VIDEO_DEC_FAILED) == 0u);
   CHECK(VideoCoreEndFrameError(VIDEO_DEC_OUT_OF_MEMORY) == 0u);
   CHECK(VideoCoreEndFrameError(VIDEO_DEC_DEVICE_LOST) == 0u);
   CHECK(VideoCoreEndFrameError((enum VideoCoreDecResult)99) == 0u);
}

static void
test_log_once(void)
{
   uint32_t mask = 0;

   CHECK(VideoLogOnce(&mask, 1u << 0));
   CHECK(!VideoLogOnce(&mask, 1u << 0));
   CHECK(VideoLogOnce(&mask, 1u << 1));
   CHECK(!VideoLogOnce(&mask, 1u << 1));
   CHECK(mask == ((1u << 0) | (1u << 1)));
}

/* 浮点逐值比较的容差：vl 的矩阵按单精度算，系数取 6 位小数。 */
static bool
f32_near(float a, float b, float tol)
{
   return fabsf(a - b) <= tol;
}

/* 一路输入的逐层准备（VideoCoreVpPrepareLayer）：分量视图只给取样纹理的宽高，
 * 不建 pipe 对象。整幅源画满 64×64 的输出。 */
static enum VideoCoreVpLayerVerdict
prepare(const OutputState &out, const StreamState &ss, uint32_t in_format,
        uint32_t out_format, struct VideoCoreVpLayer *layer,
        struct VideoCoreVpCounters *counters)
{
   static struct VideoCoreVpChannels ch;
   static struct VideoCoreVpInput in;
   memset(&ch, 0, sizeof ch);
   ch.tex_width = 64;
   ch.tex_height = 64;
   in.format = in_format;
   in.width = 64;
   in.height = 64;
   in.channels = &ch;
   static StreamState s;
   s = ss;
   s.dest_rect_enable = true;
   s.dest_rect = MakeRect(0, 0, 64, 64);
   struct VideoCoreVpLayerArgs a;
   a.in = &in;
   a.ss = &s;
   a.index = 0;
   a.output = &out;
   a.out_format = out_format;
   a.out_width = 64;
   a.out_height = 64;
   a.output_index = 0;
   a.extra_frames = 0;
   a.opaque = false;
   uint32_t status = 0;
   return VideoCoreVpPrepareLayer(&a, layer, &status, counters);
}

/* NV12（BT.601、限范围、色度水平左，DXGI 色彩空间 6）画到 B8G8R8A8（11.1 版的
 * 缺省：RGB、全范围）。一侧是 11.1 版，不换算原色与传输特性，整条换算是一个
 * 矩阵：BT.601 限范围转全范围；色度按水平左偏移 0.5 / 纹理宽。 */
static void
test_color_matrix_yuv_to_rgb(void)
{
   OutputState out;
   StreamState ss;
   InitOutputState(&out);
   InitStreamState(&ss);
   ss.color_space1 = kDxgiColorSpaceYcbcrStudioG22LeftP601;
   ss.color_space_version = kColorSpaceVersion1;

   struct VideoCoreVpLayer layer;
   struct VideoCoreVpCounters counters;
   memset(&counters, 0, sizeof counters);
   CHECK(prepare(out, ss, DxgiNv12, DxgiB8G8R8A8Unorm, &layer, &counters) ==
         VIDEO_VP_LAYER_DRAW);
   CHECK(!layer.color.convert);
   const ColorMatrix &m = layer.color.pre;
   /* Y 的系数是 255/219；Cb、Cr 取 BT.601 的 0.299 与 0.114。第四列是偏移，
    * R 一行是 −16/255×255/219 与 −128/255×(2−2×0.299) 之和。 */
   CHECK(f32_near(m.m[0][0], 255.0f / 219.0f, 1e-3f));
   CHECK(f32_near(m.m[0][2], 1.5960f, 1e-3f));
   CHECK(f32_near(m.m[0][3], -0.8742f, 1e-3f));
   CHECK(f32_near(m.m[2][1], 2.0172f, 1e-3f));
   CHECK(layer.chroma.du == 0.5f / 64.0f && layer.chroma.dv == 0.0f);
   CHECK(layer.chroma.rows_scale == 0.5f);
}

/* YUV 输入画到 NV12 输出：各层先画到与输出同原色、同传输特性的全范围 RGB
 * 中间表面。输入 BT.601（原色 SMPTE170M）、输出 BT.709，两侧都是 2.0 版：
 * 原色按有效原色取（SMPTE170M 按 BT.709 画），两侧的有效原色同为 BT.709、
 * 传输特性同为 G22，原色与传输特性都不换算（BT.601 与 BT.709 之间只换矩阵
 * 系数），整条换算是 pre 一个矩阵（BT.601 限范围解码后到全范围 RGB 直通），
 * post 与原色矩阵都是单位阵。 */
static void
test_color_matrix_yuv_to_yuv(void)
{
   OutputState out;
   StreamState ss;
   InitOutputState(&out);
   InitStreamState(&ss);
   out.color_space1 = kDxgiColorSpaceYcbcrStudioG22LeftP709;
   out.color_space_version = kColorSpaceVersion1;
   ss.color_space1 = kDxgiColorSpaceYcbcrStudioG22LeftP601;
   ss.color_space_version = kColorSpaceVersion1;

   struct VideoCoreVpLayer layer;
   struct VideoCoreVpCounters counters;
   memset(&counters, 0, sizeof counters);
   CHECK(prepare(out, ss, DxgiNv12, DxgiNv12, &layer, &counters) ==
         VIDEO_VP_LAYER_DRAW);
   /* 有效原色：SMPTE170M 按 BT.709 取，与输出的有效原色、传输特性都相同，
    * 不换算；YCbCr 矩阵系数照旧取 BT.601。 */
   CHECK(!layer.color.convert);
   CHECK(layer.color.in_primaries == kVlPrimariesBt709);
   CHECK(layer.color.out_primaries == kVlPrimariesBt709);
   CHECK(layer.color.in_transfer == kVlTransferGamma22 &&
         layer.color.out_transfer == kVlTransferGamma22);
   CHECK(f32_near(layer.color.pre.m[0][0], 255.0f / 219.0f, 1e-3f));
   CHECK(layer.color.post.m[0][0] == 1.0f && layer.color.post.m[1][1] == 1.0f &&
         layer.color.post.m[0][3] == 0.0f);
   CHECK(layer.primaries.m[0][0] == 1.0f);
   CHECK(layer.primaries.m[2][2] == 1.0f);
}

/* 输出的颜色空间是 RGB 类型却画到 NV12 输出（2.0 版类型与格式不符）：不再拒绝，
 * 输出侧按 11.1 版缺省（BT.601 限范围）画并置 type_fallback，正常出 DRAW，不计
 * reject_colorspace；回落侧不参与原色与传输特性的换算。仍拒绝的两类：11.1 版的
 * 标称范围取保留值 3（不论格式都拒绝）与 HLG 输入画到 G22 输出（HLG 不换算），
 * 各计一次 reject_colorspace。 */
static void
test_color_matrix_rejected(void)
{
   OutputState out;
   StreamState ss;
   InitOutputState(&out);
   InitStreamState(&ss);
   ss.color_space1 = kDxgiColorSpaceYcbcrStudioG22LeftP601;
   ss.color_space_version = kColorSpaceVersion1;
   out.color_space1 = kDxgiColorSpaceRgbStudioG22NoneP709;
   out.color_space_version = kColorSpaceVersion1;

   struct VideoCoreVpLayer layer;
   struct VideoCoreVpCounters counters;
   memset(&counters, 0, sizeof counters);
   /* 类型与格式不符的输出侧按 11.1 版缺省画，正常出 DRAW；11.1 的缺省不参与
    * 原色与传输特性的换算，整条换算是 pre 一个矩阵。 */
   CHECK(prepare(out, ss, DxgiNv12, DxgiNv12, &layer, &counters) ==
         VIDEO_VP_LAYER_DRAW);
   CHECK(!layer.color.convert);
   CHECK(counters.reject_colorspace == 0u);

   ss.color_space = 3u << kColorSpace11NominalShift;
   ss.color_space_version = kColorSpaceVersion11;
   CHECK(prepare(out, ss, DxgiNv12, DxgiB8G8R8A8Unorm, &layer, &counters) ==
         VIDEO_VP_LAYER_COLORSPACE);
   CHECK(counters.reject_colorspace == 1u);

   /* HLG 输入画到 G22 输出：传输特性要换算而 HLG 不换算，拒绝。 */
   InitOutputState(&out);
   out.color_space1 = kDxgiColorSpaceRgbFullG22NoneP709;
   out.color_space_version = kColorSpaceVersion1;
   InitStreamState(&ss);
   ss.color_space1 = kDxgiColorSpaceYcbcrStudioGhlgTopLeftP2020;
   ss.color_space_version = kColorSpaceVersion1;
   CHECK(prepare(out, ss, DxgiP010, DxgiB8G8R8A8Unorm, &layer, &counters) ==
         VIDEO_VP_LAYER_COLORSPACE);
   CHECK(counters.reject_colorspace == 2u);
}

/* 每像素 alpha：带 alpha 的输入（B8G8R8A8、AYUV）在启用流 alpha 时参与混合，
 * 平面 alpha 正常；没有启用流 alpha、按不透明画的一路与没有 alpha 的 NV12 不参与。
 * 两侧都是缺省颜色空间（11.1 版全 0）。 */
static void
test_layer_pixel_alpha(void)
{
   OutputState out;
   StreamState ss;
   InitOutputState(&out);
   InitStreamState(&ss);

   struct VideoCoreVpLayer layer;
   struct VideoCoreVpCounters counters;
   memset(&counters, 0, sizeof counters);
   CHECK(prepare(out, ss, DxgiB8G8R8A8Unorm, DxgiB8G8R8A8Unorm, &layer,
                 &counters) == VIDEO_VP_LAYER_DRAW);
   CHECK(!layer.pixel_alpha && layer.alpha == 1.0f);

   ss.alpha_enable = true;
   ss.alpha = 0.5f;
   CHECK(prepare(out, ss, DxgiB8G8R8A8Unorm, DxgiB8G8R8A8Unorm, &layer,
                 &counters) == VIDEO_VP_LAYER_DRAW);
   CHECK(layer.pixel_alpha && layer.alpha == 0.5f);
   CHECK(prepare(out, ss, DxgiAyuv, DxgiB8G8R8A8Unorm, &layer, &counters) ==
         VIDEO_VP_LAYER_DRAW);
   CHECK(layer.pixel_alpha);
   CHECK(prepare(out, ss, DxgiNv12, DxgiB8G8R8A8Unorm, &layer, &counters) ==
         VIDEO_VP_LAYER_DRAW);
   CHECK(!layer.pixel_alpha && layer.alpha == 0.5f);
   CHECK(counters.reject_colorspace == 0u);
}

/* 输出 alpha 的写法（VideoCoreVpAlphaDrawOf）：四种填充模式与越界的模式各一组；
 * SOURCE_STREAM 再分"指定的一路画了且带 alpha（AYUV、B8G8R8A8）"、"画了不带
 * alpha（NV12）"、"没有画（流号不在本次的层里）"三种。层由逐层准备从真实的格式
 * 建出，source_alpha 取自格式；平面 alpha 设成 0.5 以核它不参与。 */
static void
test_alpha_draw(void)
{
   OutputState out;
   StreamState ss;
   InitOutputState(&out);
   InitStreamState(&ss);
   ss.alpha_enable = true;
   ss.alpha = 0.5f;

   struct VideoCoreVpLayer layers[3];
   struct VideoCoreVpCounters counters;
   memset(&counters, 0, sizeof counters);
   CHECK(prepare(out, ss, DxgiNv12, DxgiB8G8R8A8Unorm, &layers[0], &counters) ==
         VIDEO_VP_LAYER_DRAW);
   CHECK(prepare(out, ss, DxgiAyuv, DxgiB8G8R8A8Unorm, &layers[1], &counters) ==
         VIDEO_VP_LAYER_DRAW);
   CHECK(prepare(out, ss, DxgiB8G8R8A8Unorm, DxgiB8G8R8A8Unorm, &layers[2],
                 &counters) == VIDEO_VP_LAYER_DRAW);
   CHECK(!layers[0].source_alpha && layers[1].source_alpha && layers[2].source_alpha);
   layers[0].index = 0;
   layers[1].index = 2;
   layers[2].index = 5;

   State st;
   InitState(&st);
   /* OPAQUE、BACKGROUND：背景写 alpha，没有 alpha 一遍。 */
   AlphaPlan plan = ResolveAlphaFill(st.output, st.streams);
   struct VideoCoreVpAlphaDraw d = VideoCoreVpAlphaDrawOf(plan, layers, 3);
   CHECK(d.bg_alpha && d.fill_layer == NULL);
   st.output.alpha_fill_mode = kAlphaFillBackground;
   plan = ResolveAlphaFill(st.output, st.streams);
   d = VideoCoreVpAlphaDrawOf(plan, layers, 3);
   CHECK(d.bg_alpha && d.fill_layer == NULL);
   /* DESTINATION：都不写 alpha。 */
   st.output.alpha_fill_mode = kAlphaFillDestination;
   plan = ResolveAlphaFill(st.output, st.streams);
   d = VideoCoreVpAlphaDrawOf(plan, layers, 3);
   CHECK(!d.bg_alpha && d.fill_layer == NULL);

   /* SOURCE_STREAM 指流 2（AYUV）、流 5（B8G8R8A8）：背景只写颜色，叠完再画这一
    * 层的 alpha。 */
   st.output.alpha_fill_mode = kAlphaFillSourceStream;
   st.output.alpha_fill_stream = 2;
   plan = ResolveAlphaFill(st.output, st.streams);
   d = VideoCoreVpAlphaDrawOf(plan, layers, 3);
   CHECK(!d.bg_alpha && d.fill_layer == &layers[1]);
   st.output.alpha_fill_stream = 5;
   plan = ResolveAlphaFill(st.output, st.streams);
   d = VideoCoreVpAlphaDrawOf(plan, layers, 3);
   CHECK(!d.bg_alpha && d.fill_layer == &layers[2]);
   /* 指流 0（NV12，没有 alpha 数据）：背景连同 alpha 1.0 写满。 */
   st.output.alpha_fill_stream = 0;
   plan = ResolveAlphaFill(st.output, st.streams);
   d = VideoCoreVpAlphaDrawOf(plan, layers, 3);
   CHECK(d.bg_alpha && plan.alpha == 1.0f && d.fill_layer == NULL);
   /* 指流 1（本次没有画）、没有一层：目标的 alpha 不改。 */
   st.output.alpha_fill_stream = 1;
   plan = ResolveAlphaFill(st.output, st.streams);
   d = VideoCoreVpAlphaDrawOf(plan, layers, 3);
   CHECK(!d.bg_alpha && d.fill_layer == NULL);
   st.output.alpha_fill_stream = 2;
   plan = ResolveAlphaFill(st.output, st.streams);
   d = VideoCoreVpAlphaDrawOf(plan, layers, 0);
   CHECK(!d.bg_alpha && d.fill_layer == NULL);

   /* 越界的模式：计划无效（调用方先拒绝），这里照计划的 write_alpha（假）。 */
   st.output.alpha_fill_mode = 4u;
   plan = ResolveAlphaFill(st.output, st.streams);
   d = VideoCoreVpAlphaDrawOf(plan, layers, 3);
   CHECK(!plan.valid && !d.bg_alpha && d.fill_layer == NULL);
}

/* 0xE08 的请求与读回在同一块缓冲上：请求的信封头逐字段等于契约头的常量（D3D11 的
 * pfnEscapeCb 与 D3D9 的 D3DKMTEscape 交的是同一块字节），读回按内核回填的
 * args_size、status 与偏移 RKGPU_ESC_ARGS_OFFSET 处的出参取读数。输入是开发板正常
 * 上电时的读数（Size 104、Version 2、Nodes 3、VideoEnable 1、Running 1，回填 104）
 * 与信封 status 非 0 的一次。 */
static void
test_e08_request_reply(void)
{
   uint64_t buf[VIDEO_CORE_E08_BUF_WORDS];
   struct VideoCoreVideoState st;

   memset(buf, 0xA5, sizeof buf);
   VideoCoreVideoStateRequest(buf);
   const rkgpu_esc_hdr *h = (const rkgpu_esc_hdr *)buf;
   CHECK(sizeof buf >= RKGPU_ESC_ARGS_OFFSET + sizeof(rkgpu_video_state));
   CHECK(h->magic == RKGPU_ESC_MAGIC);
   CHECK(h->abi == RKGPU_WDDM_ABI_VERSION);
   CHECK(h->total_size == (uint32_t)sizeof buf);
   CHECK(h->args_size == 0u && h->status == 0u && h->user_tag == 0u);
   CHECK(h->code == RKGPU_ESC_VIDEO_STATE);
   /* 出参区在请求里清零。 */
   const uint8_t *args = (const uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET;
   bool zero = true;
   for (size_t i = 0; i < sizeof(rkgpu_video_state); ++i)
      zero = zero && args[i] == 0u;
   CHECK(zero);

   /* 开发板：内核回填 104 字节、status 0。 */
   rkgpu_video_state vs;
   fill_state(&vs, 104u, 2u, 3u, 1u, 1u);
   memcpy((uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET, &vs, sizeof vs);
   ((rkgpu_esc_hdr *)buf)->args_size = 104u;
   VideoCoreVideoStateReply(buf, 0u, &st);
   CHECK(st.ok);
   CHECK(st.backfill == 104u && st.state.Nodes == 3u && st.state.Running == 1u);

   /* 信封 status 非 0：读数全 0，原值带出。 */
   ((rkgpu_esc_hdr *)buf)->status = 0x80000005u;
   VideoCoreVideoStateReply(buf, 0u, &st);
   CHECK(!st.ok);
   CHECK(st.status == 0x80000005u && st.state.Nodes == 0u);

   /* 通道失败（D3D11 的 pfnEscapeCb 回 E_FAIL）：nt 原值带出。 */
   ((rkgpu_esc_hdr *)buf)->status = 0u;
   VideoCoreVideoStateReply(buf, 0x80004005u, &st);
   CHECK(!st.ok && st.nt == 0x80004005u);
}

/* 假 pipe：只实现建与放采样视图两个回调，记下每次建视图的模板与放视图的次数；
 * fail_at 是第几次建视图（0 起）回 NULL，-1 表示都成功。 */
struct FakeViewPipe {
   struct pipe_context      ctx;
   struct pipe_sampler_view views[3];
   struct pipe_sampler_view tmpl[3];
   int                      created;
   int                      released;
   int                      fail_at;
};

static struct pipe_sampler_view *
fake_create_sampler_view(struct pipe_context *ctx, struct pipe_resource *tex,
                         const struct pipe_sampler_view *tmpl)
{
   FakeViewPipe *f = (FakeViewPipe *)ctx;
   const int i = f->created++;
   if (i == f->fail_at || i >= 3)
      return NULL;
   f->tmpl[i] = *tmpl;
   f->views[i] = *tmpl;
   f->views[i].texture = tex;
   return &f->views[i];
}

static void
fake_sampler_view_release(struct pipe_context *ctx, struct pipe_sampler_view *view)
{
   (void)view;
   ((FakeViewPipe *)ctx)->released++;
}

static void
fake_view_pipe_init(FakeViewPipe *f, int fail_at)
{
   memset(f, 0, sizeof *f);
   f->ctx.create_sampler_view = fake_create_sampler_view;
   f->ctx.sampler_view_release = fake_sampler_view_release;
   f->fail_at = fail_at;
}

/* 一路输入的三张分量视图（VideoCoreVpChannelsCreate）：带 alpha 的单平面格式
 * （B8G8R8A8、AYUV）只有第一张视图的 a 取纹理的 w，另两张取 1；没有 alpha 的
 * B8G8R8X8 与 NV12、YUY2 三张都取 1。r、g、b 三个通道都取该分量所在的通道
 * （AYUV 依次 z、y、x，NV12 的色度在平面 1 的 x、y，YUY2 依次 y、z、x——
 * 取样返回 x=Cr、y=Y、z=Cb，不按内存字节序），视图只含所给的一层一级。
 * 建第二张视图失败时，已建的第一张放掉、*out 清零、*failed 写 1。 */
static void
test_channels_alpha_swizzle(void)
{
   struct pipe_resource luma, chroma;
   memset(&luma, 0, sizeof luma);
   memset(&chroma, 0, sizeof chroma);
   luma.target = PIPE_TEXTURE_2D;
   luma.format = PIPE_FORMAT_B8G8R8A8_UNORM;
   luma.width0 = 320;
   luma.height0 = 240;
   luma.depth0 = 1;
   luma.array_size = 1;
   chroma = luma;
   chroma.width0 = 160;
   chroma.height0 = 120;
   struct pipe_resource *const one[2] = { &luma, NULL };
   struct pipe_resource *const two[2] = { &luma, &chroma };

   struct Case {
      uint32_t format;
      bool     two_planes;
      unsigned swizzle_a[3];
      unsigned channel[3];
      unsigned plane[3];
   };
   static const Case cases[] = {
      { DxgiB8G8R8A8Unorm, false,
        { PIPE_SWIZZLE_W, PIPE_SWIZZLE_1, PIPE_SWIZZLE_1 },
        { PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z }, { 0, 0, 0 } },
      { DxgiAyuv, false,
        { PIPE_SWIZZLE_W, PIPE_SWIZZLE_1, PIPE_SWIZZLE_1 },
        { PIPE_SWIZZLE_Z, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_X }, { 0, 0, 0 } },
      { DxgiB8G8R8X8Unorm, false,
        { PIPE_SWIZZLE_1, PIPE_SWIZZLE_1, PIPE_SWIZZLE_1 },
        { PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z }, { 0, 0, 0 } },
      { DxgiNv12, true,
        { PIPE_SWIZZLE_1, PIPE_SWIZZLE_1, PIPE_SWIZZLE_1 },
        { PIPE_SWIZZLE_X, PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y }, { 0, 1, 1 } },
      { DxgiYuy2, false,
        { PIPE_SWIZZLE_1, PIPE_SWIZZLE_1, PIPE_SWIZZLE_1 },
        { PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_X }, { 0, 0, 0 } },
   };

   for (const Case &c : cases) {
      FakeViewPipe f;
      fake_view_pipe_init(&f, -1);
      struct VideoCoreVpChannels ch;
      uint32_t failed = 99;
      CHECK(VideoCoreVpChannelsCreate(&f.ctx, c.format, c.two_planes ? two : one,
                                      2, 0, &ch, &failed) ==
            VIDEO_VP_CHANNELS_OK);
      CHECK(f.created == 3 && f.released == 0 && failed == 0u);
      for (int i = 0; i < 3; i++) {
         const struct pipe_sampler_view &t = f.tmpl[i];
         CHECK(ch.view[i] == &f.views[i]);
         CHECK(f.views[i].texture == (c.plane[i] ? &chroma : &luma));
         CHECK(t.swizzle_a == c.swizzle_a[i]);
         CHECK(t.swizzle_r == c.channel[i] && t.swizzle_g == c.channel[i] &&
               t.swizzle_b == c.channel[i]);
         CHECK(t.target == PIPE_TEXTURE_2D_ARRAY);
         CHECK(t.u.tex.first_layer == 2u && t.u.tex.last_layer == 2u);
         CHECK(t.u.tex.first_level == 0u && t.u.tex.last_level == 0u);
      }
      CHECK(ch.tex_width == 320u && ch.tex_height == 240u);
      VideoCoreVpChannelsRelease(&f.ctx, &ch);
      CHECK(f.released == 3);
      CHECK(ch.view[0] == NULL && ch.view[1] == NULL && ch.view[2] == NULL);
   }

   /* 第二张视图无法创建：第一张放掉，三格清零，failed 写 1。 */
   FakeViewPipe f;
   fake_view_pipe_init(&f, 1);
   struct VideoCoreVpChannels ch;
   uint32_t failed = 99;
   CHECK(VideoCoreVpChannelsCreate(&f.ctx, DxgiAyuv, one, 0, 0, &ch, &failed) ==
         VIDEO_VP_CHANNELS_NO_VIEW);
   CHECK(f.created == 2 && f.released == 1 && failed == 1u);
   CHECK(ch.view[0] == NULL && ch.view[1] == NULL && ch.view[2] == NULL);
   CHECK(ch.tex_width == 0u && ch.tex_height == 0u);

   /* NV12 缺平面 1：第一张建好后在第二个分量处停下，放掉第一张，failed 写 1。 */
   fake_view_pipe_init(&f, -1);
   failed = 99;
   CHECK(VideoCoreVpChannelsCreate(&f.ctx, DxgiNv12, one, 0, 0, &ch, &failed) ==
         VIDEO_VP_CHANNELS_NO_PLANE);
   CHECK(f.created == 1 && f.released == 1 && failed == 1u);
   CHECK(ch.view[0] == NULL);
}

/* 打开的分配随带的分配级私有数据（OpenAllocPriv.h 的 OpenedAllocPriv2Of）：
 * 完整的 RKG_ALLOC_PRIV2（48 字节、魔数 'AKGR'、版本 2）给出指针；空指针、
 * 0 字节、只够 RKG_ALLOC_PRIV 头、差一个字节、版本 1、魔数不对都不给，
 * 头够长时把读到的魔数与版本带出供日志。输入取本驱动建分配时写的一份
 * （Size 196608：320×240 NV12 解码表面的布局总大小，行距 512）。 */
static void
test_opened_alloc_priv2(void)
{
   using d3d10umd_openpriv::OpenedAllocPriv2Of;
   RKG_ALLOC_PRIV2 p;
   memset(&p, 0, sizeof p);
   p.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   p.Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   p.Size = 196608u;

   CHECK(sizeof p == 48u);
   d3d10umd_openpriv::OpenedAllocPriv2 o = OpenedAllocPriv2Of(&p, sizeof p);
   CHECK(o.priv2 == &p && o.priv2->Size == 196608u);
   CHECK(o.magic == 0x414B4752u && o.version == 2u);

   o = OpenedAllocPriv2Of(NULL, 0u);
   CHECK(o.priv2 == NULL && o.magic == 0u && o.version == 0u);
   o = OpenedAllocPriv2Of(&p, 0u);
   CHECK(o.priv2 == NULL && o.magic == 0u && o.version == 0u);
   o = OpenedAllocPriv2Of(&p, (uint32_t)sizeof p.Base);
   CHECK(o.priv2 == NULL && o.magic == 0x414B4752u && o.version == 2u);
   o = OpenedAllocPriv2Of(&p, (uint32_t)sizeof p - 1u);
   CHECK(o.priv2 == NULL && o.version == 2u);

   p.Base.Version = RKG_ALLOC_PRIV_VERSION;      /* 版本 1：内核不收的旧格式 */
   o = OpenedAllocPriv2Of(&p, sizeof p);
   CHECK(o.priv2 == NULL && o.version == 1u);
   p.Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   p.Base.Magic = 0u;
   o = OpenedAllocPriv2Of(&p, sizeof p);
   CHECK(o.priv2 == NULL && o.magic == 0u);
}

/* 按格式的片数上限与片单元大小（VideoDecoderState.h 的两个纯函数）：六个旧
 * 格式与四种已上板格式各一次。旧格式的期望与解码器状态头 LegacyBufferSetRule
 * 的 sliceMax / sliceUnit 同值（VideoCaps.h 的 LEGACY_MPEG_SLICE_MAX = 544、
 * LEGACY_VP8_SLICE_MAX = 1；DXVA_SliceInfo 22 字节、DXVA_Slice_VPx_Short
 * 10 字节）；四种已上板格式的上限沿用起点（HEVC 按 CTB 数与 600 取小，其余按
 * 宏块数与 4096 取小），片单元按各自的 DXVA 结构。片表落点按两者中较大的一份
 * 留：H.264 片控制落点 12 × 4096 = 49,152 字节 ≥ MPEG 系 22 × 544 = 11,968
 * 字节，按格式解释。 */
static void
test_slice_caps_per_codec(void)
{
   const uint32_t w = 1920u, h = 1088u;

   /* 四种已上板格式。 */
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(
            d3d10umd_vidcaps::CODEC_H264, w, h) == 4096u);
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(
            d3d10umd_vidcaps::CODEC_H264, 48u, 48u) == 9u);
   CHECK(d3d10umd_viddec::SliceControlUnitForCodec(d3d10umd_vidcaps::CODEC_H264) ==
         sizeof(DXVA_Slice_H264_Short));
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(
            d3d10umd_vidcaps::CODEC_HEVC_MAIN, w, h) == 600u);
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(
            d3d10umd_vidcaps::CODEC_HEVC_MAIN10, w, h) == 600u);
   CHECK(d3d10umd_viddec::SliceControlUnitForCodec(d3d10umd_vidcaps::CODEC_HEVC_MAIN) ==
         sizeof(DXVA_Slice_HEVC_Short));
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(
            d3d10umd_vidcaps::CODEC_VP9_PROFILE0, w, h) == 4096u);
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(
            d3d10umd_vidcaps::CODEC_VP9_PROFILE2, 48u, 48u) == 9u);
   CHECK(d3d10umd_viddec::SliceControlUnitForCodec(d3d10umd_vidcaps::CODEC_VP9_PROFILE0) ==
         sizeof(DXVA_Slice_VPx_Short));
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(
            d3d10umd_vidcaps::CODEC_AV1_MAIN, w, h) == 4096u);
   CHECK(d3d10umd_viddec::SliceControlUnitForCodec(d3d10umd_vidcaps::CODEC_AV1_MAIN) ==
         sizeof(DXVA_Tile_AV1));

   /* 六种旧格式：上限不随幅面变（48 × 48 与 1920 × 1088 同值）。 */
   const d3d10umd_vidcaps::Codec legacy_mpeg[5] = {
      d3d10umd_vidcaps::CODEC_MPEG2,   d3d10umd_vidcaps::CODEC_MPEG1,
      d3d10umd_vidcaps::CODEC_MPEG2AND1, d3d10umd_vidcaps::CODEC_MPEG4_SP,
      d3d10umd_vidcaps::CODEC_MPEG4_ASP,
   };
   for (unsigned i = 0; i < 5; ++i) {
      CHECK(d3d10umd_viddec::SliceControlCapForCodec(legacy_mpeg[i], 48u, 48u) ==
            d3d10umd_vidcaps::LEGACY_MPEG_SLICE_MAX);
      CHECK(d3d10umd_viddec::SliceControlCapForCodec(legacy_mpeg[i], w, h) ==
            d3d10umd_vidcaps::LEGACY_MPEG_SLICE_MAX);
      CHECK(d3d10umd_viddec::SliceControlUnitForCodec(legacy_mpeg[i]) ==
            sizeof(DXVA_SliceInfo));
   }
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(
            d3d10umd_vidcaps::CODEC_VP8, 48u, 48u) ==
         d3d10umd_vidcaps::LEGACY_VP8_SLICE_MAX);
   CHECK(d3d10umd_viddec::SliceControlCapForCodec(d3d10umd_vidcaps::CODEC_VP8, w, h) ==
         d3d10umd_vidcaps::LEGACY_VP8_SLICE_MAX);
   CHECK(d3d10umd_viddec::SliceControlUnitForCodec(d3d10umd_vidcaps::CODEC_VP8) ==
         sizeof(DXVA_Slice_VPx_Short));

   /* 片表落点：一块按最大单元大小留的存储（H.264 的 49,152 字节），MPEG 系
 与 VP8 的片表按格式解释，都放得下。 */
   CHECK(sizeof(DXVA_SliceInfo) * (size_t)d3d10umd_vidcaps::LEGACY_MPEG_SLICE_MAX ==
         11968u);
   CHECK(sizeof(DXVA_SliceInfo) * (size_t)d3d10umd_vidcaps::LEGACY_MPEG_SLICE_MAX <=
         sizeof(DXVA_Slice_H264_Short) * (size_t)d3d10umd_viddec::SLICE_CONTROL_MAX);
}

/* 视频处理硬件的表面与跟踪（VideoCoreVp.h）：由布局算两个 32 位地址、行距与
 * 对齐高度（期望按 vfmtComputeLayout 的结果写），跟踪取同一上下文上更高的栅栏
 * 值，等待只在上下文非空且记过栅栏值时成立。
 *
 * 尺寸取开发板上解码表面的常用值（1280×720、带 BIND_DECODER 时对齐高度 768），
 * 层号 2 与 32 位映射基址 0x10000000 是探针里解码表面的典型值。 */
static void
test_vp_hw_surface_and_use(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   CHECK(info != NULL);

   struct VfmtLayout layout;

   /* 解码布局（is_decoder = 1）：行距 align(1280 × 1, 256) = 1280；对齐高度
    * align(720, 64) = 768；色度偏移 1280 × 768 = 983,040；层大小
    * 983,040 + 1280 × 384 = 1,474,560（4096 的 360 倍）；层距同层大小。 */
   vfmtComputeLayout(info, 1280, 720, 4, 1, &layout);
   CHECK(layout.row_pitch == 1280u);
   CHECK(layout.aligned_height == 768u);
   CHECK(layout.plane_offset[1] == 1280ull * 768u);
   CHECK(layout.slice_size == 1474560ull);
   CHECK(layout.array_stride == layout.slice_size);

   struct VideoCoreVpHwSurface s;
   memset(&s, 0, sizeof s);
   CHECK(VideoVpHwSurfaceFromLayout(&layout, 0x10000000ull, 2, &s));
   CHECK(s.valid && s.linear);
   CHECK(s.layer == 2u);
   CHECK(s.va_y == 0x10000000u + 2u * 1474560u);
   CHECK(s.va_c == s.va_y + 1280u * 768u);
   CHECK(s.stride == 1280u && s.aligned_height == 768u);

   /* 不带解码绑定：对齐高度 720，色度偏移 = 1280 × 720。 */
   vfmtComputeLayout(info, 1280, 720, 4, 0, &layout);
   CHECK(layout.aligned_height == 720u);
   memset(&s, 0, sizeof s);
   CHECK(VideoVpHwSurfaceFromLayout(&layout, 0x10000000ull, 2, &s));
   CHECK(s.va_c == s.va_y + 1280u * 720u);

   /* 两个地址超出 32 位时不填。 */
   memset(&s, 0, sizeof s);
   CHECK(!VideoVpHwSurfaceFromLayout(&layout, 0x1FFFFFFFFull, 0, &s));
   CHECK(!s.valid);

   /* 跟踪：同一上下文上只升不降，换上下文记新的。 */
   struct VideoNodeCtx a, b;
   memset(&a, 0, sizeof a);
   memset(&b, 0, sizeof b);
   struct VideoVpHwUse use;
   memset(&use, 0, sizeof use);
   VideoVpHwTrackUse(&use, &a, 5u);
   CHECK(use.ctx == &a && use.fence == 5u);
   VideoVpHwTrackUse(&use, &a, 7u);
   CHECK(use.ctx == &a && use.fence == 7u);
   VideoVpHwTrackUse(&use, &a, 6u);
   CHECK(use.fence == 7u);
   VideoVpHwTrackUse(&use, &b, 9u);
   CHECK(use.ctx == &b && use.fence == 9u);

   /* 等待的判定：上下文为空不等、栅栏为 0 不等、栅栏非 0 等。 */
   struct VideoVpHwUse none, zero, some;
   memset(&none, 0, sizeof none);
   memset(&zero, 0, sizeof zero);
   zero.ctx = &a;
   some.ctx = &a;
   some.fence = 3u;
   CHECK(!VideoVpHwWaitNeeded(&none));
   CHECK(!VideoVpHwWaitNeeded(&zero));
   CHECK(VideoVpHwWaitNeeded(&some));
}

/* 由一份绘制描述填分流判定的中立描述（VideoCoreVpHwRouteOf）。期望取
 * vcore_rga3_route_test.c 的基准用例（J1）的入参：一层 NV12 1920×1080、BT.709
 * 有限 → B8G8R8A8 1280×720、整幅、不透明。 */
static struct vcore_rga3_route_in
expected_j1(void)
{
   struct vcore_rga3_route_in in;
   struct vcore_rga3_route_layer *l = &in.layer[0];

   memset(&in, 0, sizeof in);
   in.allowed = 1u;
   in.node = 1u;
   in.disabled = 0u;
   in.layer_count = 1u;

   l->index = 0u;
   l->dxgi_format = 103u; /* DXGI_FORMAT_NV12 */
   l->has_alpha = 0u;
   l->surf.valid = 1u;
   l->surf.linear = 1u;
   l->surf.y_addr = 0x10000000u;
   l->surf.c_addr = 0x101FE000u;
   l->surf.pitch = 1920u;
   l->surf.width = 1920u;
   l->surf.height = 1080u;
   l->src[0] = 0; l->src[1] = 0; l->src[2] = 1920; l->src[3] = 1080;
   l->dst[0] = 0; l->dst[1] = 0; l->dst[2] = 1280; l->dst[3] = 720;
   l->rotation = 0u;
   l->hflip = 0u;
   l->vflip = 0u;
   l->progressive = 1u;
   l->filters = 0u;
   l->transfer = 0u;
   l->primaries_differ = 0u;
   l->cs = RGA3_CS_709_LIMITED;
   l->plane_alpha = 1.0f;
   l->pixel_alpha = 0u;

   in.out_dxgi_format = 87u; /* DXGI_FORMAT_B8G8R8A8_UNORM */
   in.out_has_alpha = 1u;
   in.out_cs = RGA3_CS_RGB_FULL;
   in.out_surf.valid = 1u;
   in.out_surf.linear = 1u;
   in.out_surf.y_addr = 0x20000000u;
   in.out_surf.c_addr = 0u;
   in.out_surf.pitch = 5120u;
   in.out_surf.width = 1280u;
   in.out_surf.height = 720u;
   in.target[0] = 0; in.target[1] = 0; in.target[2] = 1280; in.target[3] = 720;
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_OPAQUE;
   in.alpha_stream = 0u;
   in.background_alpha_one = 1u;
   return in;
}

/* 一份 J1 的绘制描述。输入取探针里解码表面的典型值（BT.709 有限的 11.1 版
 * 颜色空间是 YCbCr_Matrix 位为 1，标称范围未定按 16～235），输出取 B8G8R8A8
 * 的 11.1 版缺省（RGB_FULL_G22_NONE_P709 的全 0 读数按全范围 RGB）。 */
static void
test_vp_hw_route_j1(void)
{
   OutputState out;
   memset(&out, 0, sizeof out);

   AlphaPlan alpha;
   memset(&alpha, 0, sizeof alpha);
   alpha.valid = true;
   alpha.mode = kAlphaFillOpaque;
   alpha.alpha = 1.0f;

   StreamState ss;
   InitStreamState(&ss);
   ss.color_space = MakeColorSpace11(0u, 0u, 1u, 0u, 0u).bits;

   VideoCoreVpInput vin;
   memset(&vin, 0, sizeof vin);
   vin.format = 103u;
   vin.width = 1920u;
   vin.height = 1080u;
   vin.hw.valid = true;
   vin.hw.linear = true;
   vin.hw.va_y = 0x10000000u;
   vin.hw.va_c = 0x101FE000u;
   vin.hw.stride = 1920u;
   vin.hw.aligned_height = 1080u;

   Rect src_off, dst_full;
   memset(&src_off, 0, sizeof src_off);
   dst_full.left = 0;
   dst_full.top = 0;
   dst_full.right = 1280;
   dst_full.bottom = 720;

   VideoCoreVpLayer layer;
   memset(&layer, 0, sizeof layer);
   layer.in = &vin;
   layer.ss = &ss;
   layer.index = 0u;
   layer.geom = PlanLayer(false, src_off, 1920u, 1080u, true, dst_full, 1280u,
                          720u, false, kRotationIdentity, false, false, false);
   layer.deint = ResolveDeinterlace(kFrameFormatProgressive, 0u, 0u);
   layer.alpha = 1.0f;
   layer.pixel_alpha = false;

   VideoCoreVpBltDesc desc;
   memset(&desc, 0, sizeof desc);
   desc.output = &out;
   desc.alpha_fill = &alpha;
   desc.out_format = 87u;
   desc.out_width = 1280u;
   desc.out_height = 720u;
   desc.target.left = 0;
   desc.target.top = 0;
   desc.target.right = 1280;
   desc.target.bottom = 720;
   desc.layers = &layer;
   desc.layer_count = 1u;
   desc.out_hw.valid = true;
   desc.out_hw.linear = true;
   desc.out_hw.va_y = 0x20000000u;
   desc.out_hw.va_c = 0x20000000u;
   desc.out_hw.stride = 5120u;
   desc.out_hw.aligned_height = 720u;

   VideoCoreVpHwBind bind;
   memset(&bind, 0, sizeof bind);
   bind.allowed = true;
   bind.node = true;

   struct vcore_rga3_route_in got;
   CHECK(VideoCoreVpHwRouteOf(&bind, &desc, &got));
   const struct vcore_rga3_route_in want = expected_j1();
   CHECK(memcmp(&got, &want, sizeof want) == 0);
   CHECK(got.layer[0].surf.c_addr == 0x101FE000u);
   CHECK(got.layer[0].cs == RGA3_CS_709_LIMITED);
   CHECK(got.out_surf.c_addr == 0u);

   struct vcore_rga3_route_out route;
   CHECK(vcore_rga3_route(&got, &route) == VCORE_RGA3_ROUTE_OK);
}

/* 两层：底层 NV12 1920×1080、BT.709 有限 → B8G8R8X8 整幅；顶层 B8G8R8A8
 * 256×128 放大到 (100,900) 512×128、平面 alpha 0.5、像素 alpha。
 *
 * 目标矩形在第二份里不从原点开始（(16,8)）：中立描述的 dst 是输出坐标，换算成
 * 库的请求之后第 1 层的 dst 减去输出目标矩形的左上角，期望是 (100,900)。 */
static void
test_vp_hw_route_two_layer_offset(void)
{
   OutputState out;
   memset(&out, 0, sizeof out);

   AlphaPlan alpha;
   memset(&alpha, 0, sizeof alpha);
   alpha.valid = true;
   alpha.mode = kAlphaFillOpaque;
   alpha.alpha = 1.0f;

   StreamState ss0, ss1;
   InitStreamState(&ss0);
   ss0.color_space = MakeColorSpace11(0u, 0u, 1u, 0u, 0u).bits;
   InitStreamState(&ss1);
   ss1.alpha_enable = true;
   ss1.alpha = 0.5f;

   VideoCoreVpInput in0, in1;
   memset(&in0, 0, sizeof in0);
   in0.format = 103u;
   in0.width = 1920u;
   in0.height = 1080u;
   in0.hw.valid = true;
   in0.hw.linear = true;
   in0.hw.va_y = 0x10000000u;
   in0.hw.va_c = 0x101FE000u;
   in0.hw.stride = 1920u;
   in0.hw.aligned_height = 1080u;

   memset(&in1, 0, sizeof in1);
   in1.format = 87u;
   in1.width = 256u;
   in1.height = 128u;
   in1.hw.valid = true;
   in1.hw.linear = true;
   in1.hw.va_y = 0x11400000u;
   in1.hw.stride = 1024u;
   in1.hw.aligned_height = 128u;

   Rect off;
   memset(&off, 0, sizeof off);
   Rect dst0;
   memset(&dst0, 0, sizeof dst0);
   dst0.right = 1920;
   dst0.bottom = 1080;
   Rect dst1;
   memset(&dst1, 0, sizeof dst1);
   dst1.left = 100;
   dst1.top = 900;
   dst1.right = 612;
   dst1.bottom = 1028;

   VideoCoreVpLayer layers[2];
   memset(layers, 0, sizeof layers);
   layers[0].in = &in0;
   layers[0].ss = &ss0;
   layers[0].index = 0u;
   layers[0].geom = PlanLayer(false, off, 1920u, 1080u, true, dst0, 1920u,
                              1080u, false, kRotationIdentity, false, false,
                              false);
   layers[0].deint = ResolveDeinterlace(kFrameFormatProgressive, 0u, 0u);
   layers[0].alpha = 1.0f;
   layers[1].in = &in1;
   layers[1].ss = &ss1;
   layers[1].index = 1u;
   layers[1].geom = PlanLayer(false, off, 256u, 128u, true, dst1, 1920u, 1080u,
                              false, kRotationIdentity, false, false, false);
   layers[1].deint = ResolveDeinterlace(kFrameFormatProgressive, 0u, 0u);
   layers[1].alpha = 0.5f;
   layers[1].pixel_alpha = true;

   VideoCoreVpBltDesc desc;
   memset(&desc, 0, sizeof desc);
   desc.output = &out;
   desc.alpha_fill = &alpha;
   desc.out_format = 88u; /* DXGI_FORMAT_B8G8R8X8_UNORM */
   desc.out_width = 1920u;
   desc.out_height = 1080u;
   desc.target.left = 0;
   desc.target.top = 0;
   desc.target.right = 1920;
   desc.target.bottom = 1080;
   desc.layers = layers;
   desc.layer_count = 2u;
   desc.out_hw.valid = true;
   desc.out_hw.linear = true;
   desc.out_hw.va_y = 0x20000000u;
   desc.out_hw.va_c = 0x20000000u;
   desc.out_hw.stride = 7680u;
   desc.out_hw.aligned_height = 1080u;

   VideoCoreVpHwBind bind;
   memset(&bind, 0, sizeof bind);
   bind.allowed = true;
   bind.node = true;

   struct vcore_rga3_route_in got;
   CHECK(VideoCoreVpHwRouteOf(&bind, &desc, &got));
   CHECK(got.layer_count == 2u);
   CHECK(got.layer[1].dst[0] == 100 && got.layer[1].dst[1] == 900);
   CHECK(got.layer[1].dst[2] == 612 && got.layer[1].dst[3] == 1028);
   CHECK(got.layer[1].hflip == 0u && got.layer[1].vflip == 0u);
   CHECK(got.layer[1].cs == RGA3_CS_RGB_FULL);
   CHECK(got.layer[1].plane_alpha == 0.5f && got.layer[1].pixel_alpha == 1u);

   struct vcore_rga3_route_out route;
   CHECK(vcore_rga3_route(&got, &route) == VCORE_RGA3_ROUTE_OK);
   CHECK(route.job.layer[1].dst.x == 100u && route.job.layer[1].dst.y == 900u);
   CHECK(route.job.layer[1].dst.w == 512u && route.job.layer[1].dst.h == 128u);
   CHECK(route.job.layer[1].global_alpha == 128u);
   CHECK(route.job.layer[1].pixel_alpha == 1u);

   /* 输出目标矩形从 (16,8) 起：第 0 层的目标矩形等于它，第 1 层在 (116,908)
    * 512×128；库的请求里第 1 层的 dst 是相对输出目标矩形的 (100,900)。 */
   desc.target.left = 16;
   desc.target.top = 8;
   desc.target.right = 1936;
   desc.target.bottom = 1088;
   desc.out_width = 1936u;
   desc.out_height = 1088u;
   desc.out_hw.stride = 7744u;
   desc.out_hw.aligned_height = 1088u;
   layers[0].geom = PlanLayer(false, off, 1920u, 1080u, true,
                              desc.target, 1936u, 1088u, false,
                              kRotationIdentity, false, false, false);
   dst1.left = 116;
   dst1.top = 908;
   dst1.right = 628;
   dst1.bottom = 1036;
   layers[1].geom = PlanLayer(false, off, 256u, 128u, true, dst1, 1936u, 1088u,
                              false, kRotationIdentity, false, false, false);

   CHECK(VideoCoreVpHwRouteOf(&bind, &desc, &got));
   CHECK(got.target[0] == 16 && got.target[1] == 8);
   CHECK(got.target[2] == 1936 && got.target[3] == 1088);
   CHECK(got.layer[0].dst[0] == 16 && got.layer[0].dst[1] == 8);
   CHECK(vcore_rga3_route(&got, &route) == VCORE_RGA3_ROUTE_OK);
   CHECK(route.job.out_rect.x == 16u && route.job.out_rect.y == 8u);
   CHECK(route.job.layer[1].dst.x == 100u && route.job.layer[1].dst.y == 900u);
}

/* 合计行末尾的 RGA3 一段：作业数在前，每个非 0 原因按原因码的次序，提交失败非 0
 * 时最后一项。起点各项在合计行里逐字不变（本项只拼末尾这一段）。 */
static void
test_vp_rga3_totals(void)
{
   struct VideoCoreVpCounters c;
   char text[256];

   memset(&c, 0, sizeof c);
   c.rga3_jobs = 3u;
   c.rga3_route[VCORE_RGA3_ROUTE_BACKGROUND] = 2u;
   VideoCoreVpRga3TotalsText(&c, text, sizeof text);
   CHECK(strcmp(text, " rga3-jobs=3 rga3-background=2") == 0);

   memset(&c, 0, sizeof c);
   c.rga3_jobs = 1u;
   VideoCoreVpRga3TotalsText(&c, text, sizeof text);
   CHECK(strcmp(text, " rga3-jobs=1") == 0);

   memset(&c, 0, sizeof c);
   c.rga3_route[VCORE_RGA3_ROUTE_SWITCH] = 4u;
   c.rga3_route[VCORE_RGA3_ROUTE_LIB] = 1u;
   c.rga3_submit_failed = 1u;
   VideoCoreVpRga3TotalsText(&c, text, sizeof text);
   CHECK(strcmp(text, " rga3-jobs=0 rga3-switch=4 rga3-lib=1 "
                       "rga3-submit-failed=1") == 0);
}

/* 开发板实测两层逐层准备（枚举器与输出 256×256 B8G8R8A8，第 0 路 256×256 NV12
 * BT.709 限范围整幅，第 1 路 64×64 B8G8R8A8 显式源矩形 (0,0)-(64,64) 放大到
 * (36,36)-(164,164)，平面 alpha 0.5 且带逐像素 alpha）：两路各自按本路视图与取样
 * 纹理的尺寸准备，第 0 路水平色度偏移 0.5/256，第 1 路不偏移且保留 64×64 源矩形。 */
static void
test_vp_prepare_two_layer_smaller_second(void)
{
   OutputState out;
   InitOutputState(&out);

   StreamState ss0, ss1;
   InitStreamState(&ss0);
   ss0.color_space = MakeColorSpace11(0u, 0u, 1u, 0u, 1u).bits;
   ss0.source_rect_enable = true;
   ss0.source_rect = MakeRect(0, 0, 256, 256);
   ss0.dest_rect_enable = true;
   ss0.dest_rect = MakeRect(0, 0, 256, 256);

   InitStreamState(&ss1);
   ss1.source_rect_enable = true;
   ss1.source_rect = MakeRect(0, 0, 64, 64);
   ss1.dest_rect_enable = true;
   ss1.dest_rect = MakeRect(36, 36, 164, 164);
   ss1.alpha_enable = true;
   ss1.alpha = 0.5f;

   struct VideoCoreVpChannels ch0 = {}, ch1 = {};
   ch0.tex_width = 256u;
   ch0.tex_height = 256u;
   ch1.tex_width = 64u;
   ch1.tex_height = 64u;

   struct VideoCoreVpInput in0 = {}, in1 = {};
   in0.format = DxgiNv12;
   in0.width = 256u;
   in0.height = 256u;
   in0.channels = &ch0;
   in1.format = DxgiB8G8R8A8Unorm;
   in1.width = 64u;
   in1.height = 64u;
   in1.channels = &ch1;

   struct VideoCoreVpCounters counters = {};
   struct VideoCoreVpLayer l0 = {}, l1 = {};
   uint32_t status = 0u;

   struct VideoCoreVpLayerArgs a0 = { &in0, &ss0, 0u, &out, DxgiB8G8R8A8Unorm,
                                      256u, 256u, 0u, 0u, false };
   CHECK(VideoCoreVpPrepareLayer(&a0, &l0, &status, &counters) == VIDEO_VP_LAYER_DRAW);
   CHECK(l0.geom.src.left == 0 && l0.geom.src.right == 256);
   CHECK(l0.chroma.du == 0.5f / 256.0f && l0.chroma.dv == 0.0f);
   CHECK(l0.alpha == 1.0f && !l0.pixel_alpha);

   struct VideoCoreVpLayerArgs a1 = { &in1, &ss1, 1u, &out, DxgiB8G8R8A8Unorm,
                                      256u, 256u, 0u, 0u, false };
   CHECK(VideoCoreVpPrepareLayer(&a1, &l1, &status, &counters) == VIDEO_VP_LAYER_DRAW);
   CHECK(l1.geom.src.left == 0 && l1.geom.src.top == 0);
   CHECK(l1.geom.src.right == 64 && l1.geom.src.bottom == 64);
   CHECK(l1.geom.dst.left == 36 && l1.geom.dst.right == 164);
   CHECK(l1.chroma.du == 0.0f && l1.chroma.dv == 0.0f);
   CHECK(l1.alpha == 0.5f && l1.pixel_alpha && l1.source_alpha);
   const SampleRect sr1 = NormalizeSourceRect(l1.geom.src, l1.in->channels->tex_width,
                                              l1.in->channels->tex_height);
   CHECK(sr1.valid && sr1.right == 1.0f && sr1.bottom == 1.0f);
}

/* 镜像一路的取样坐标夹取范围（VideoCoreVp.h 的 VideoCoreVpSampleClampOf）：开发板
 * 实测 vp_mirror 的水平与垂直两个方向都输出整幅一个颜色，原因是夹取范围按交叉的两
 * 端算成了矩形中心的一点，每个像素取同一个纹素。这里按探针那一项的几何逐值核对：
 * 64×64 整幅输入、同尺寸的目标、旋转为 0，镜像打开时 PlanLayer 把源矩形的一端对
 * 调，夹取范围仍须是一段区间（0.5/64 到 63.5/64），并把 1:1 拷贝最后一行（列）的取
 * 样坐标留在界内。旋转非 0 时镜像换轴，范围同样按两端的值给出。 */
static void
test_vp_mirror_sample_clamp(void)
{
   const uint32_t tex = 64u;
   const float hu = 0.5f / (float)tex;
   const Rect full = MakeRect(0, 0, 64, 64);
   const Rect dst = MakeRect(0, 0, 64, 64);

   /* 不镜像：两端本来就从小到大，范围与 vfmtSampleClampOf 的同一口径。 */
   const LayerPlan none = PlanLayer(true, full, tex, tex, true, dst, tex, tex,
                                    true, kRotationIdentity, true, false, false);
   CHECK(none.valid);
   const SampleRect sn = NormalizeSourceRect(none.src, tex, tex);
   const struct VfmtSampleClamp cn = VideoCoreVpSampleClampOf(sn, tex, tex);
   CHECK(cn.u_lo == hu && cn.u_hi == 1.0f - hu);
   CHECK(cn.v_lo == hu && cn.v_hi == 1.0f - hu);

   /* 水平镜像：u 由 1 走到 0，v 不动。 */
   const LayerPlan mh = PlanLayer(true, full, tex, tex, true, dst, tex, tex,
                                  true, kRotationIdentity, true, true, false);
   CHECK(mh.valid);
   CHECK(mh.src.left == 64 && mh.src.right == 0);
   CHECK(mh.src.top == 0 && mh.src.bottom == 64);
   const SampleRect sh = NormalizeSourceRect(mh.src, tex, tex);
   CHECK(sh.left == 1.0f && sh.right == 0.0f);
   const struct VfmtSampleClamp ch = VideoCoreVpSampleClampOf(sh, tex, tex);
   CHECK(ch.u_lo == hu && ch.u_hi == 1.0f - hu);
   CHECK(ch.v_lo == hu && ch.v_hi == 1.0f - hu);
   /* 1:1 拷贝：输出首末像素中心的取样坐标正好是首末纹素的中心，两者都在界内。 */
   CHECK(ch.u_hi == 1.0f - hu && ch.u_lo == hu);

   /* 垂直镜像：v 由 1 走到 0，u 不动。 */
   const LayerPlan mv = PlanLayer(true, full, tex, tex, true, dst, tex, tex,
                                  true, kRotationIdentity, true, false, true);
   CHECK(mv.valid);
   CHECK(mv.src.top == 64 && mv.src.bottom == 0);
   const SampleRect sv = NormalizeSourceRect(mv.src, tex, tex);
   const struct VfmtSampleClamp cv = VideoCoreVpSampleClampOf(sv, tex, tex);
   CHECK(cv.u_lo == hu && cv.u_hi == 1.0f - hu);
   CHECK(cv.v_lo == hu && cv.v_hi == 1.0f - hu);

   /* 两个方向同时镜像：两条轴都由大到小。 */
   const LayerPlan mhv = PlanLayer(true, full, tex, tex, true, dst, tex, tex,
                                   true, kRotationIdentity, true, true, true);
   CHECK(mhv.valid);
   const SampleRect shv = NormalizeSourceRect(mhv.src, tex, tex);
   const struct VfmtSampleClamp chv = VideoCoreVpSampleClampOf(shv, tex, tex);
   CHECK(chv.u_lo == hu && chv.u_hi == 1.0f - hu);
   CHECK(chv.v_lo == hu && chv.v_hi == 1.0f - hu);

   /* 旋转 90°：镜像换轴（水平翻转对调的是源矩形的 y 两端），范围仍按两端给出。 */
   const LayerPlan r90 = PlanLayer(true, full, tex, tex, true, dst, tex, tex,
                                   true, kRotation90, true, true, false);
   CHECK(r90.valid);
   CHECK(r90.swap_axes && r90.src.top == 64 && r90.src.bottom == 0);
   CHECK(r90.src.left == 0 && r90.src.right == 64);
   const SampleRect s90 = NormalizeSourceRect(r90.src, tex, tex);
   const struct VfmtSampleClamp c90 = VideoCoreVpSampleClampOf(s90, tex, tex);
   CHECK(c90.u_lo == hu && c90.u_hi == 1.0f - hu);
   CHECK(c90.v_lo == hu && c90.v_hi == 1.0f - hu);

   /* 不足一个纹素的源矩形（两端之差小于一个纹素）仍退回中心一点：这是夹取的规则
    * 本身，与镜像无关，别把它改掉。 */
   SampleRect tiny;
   memset(&tiny, 0, sizeof tiny);
   tiny.valid = true;
   tiny.left = 4.5f / (float)tex;
   tiny.top = 4.5f / (float)tex;
   tiny.right = 4.7f / (float)tex;
   tiny.bottom = 4.7f / (float)tex;
   const struct VfmtSampleClamp ctiny = VideoCoreVpSampleClampOf(tiny, tex, tex);
   CHECK(ctiny.u_lo == ctiny.u_hi);
   CHECK(ctiny.v_lo == ctiny.v_hi);
   CHECK(fabsf(ctiny.u_lo - 4.6f / (float)tex) < 1e-6f);
   CHECK(fabsf(ctiny.v_lo - 4.6f / (float)tex) < 1e-6f);
}

/* ------------------------------------------------------------------ */
/* IEP2 执行层（VideoCoreDeint.h）：假屏、假 pipe、假 kmod 与七例 */
/* ------------------------------------------------------------------ */

/* 一张 ops 表把执行层用到的平台调用全部换成记账：屏只实现 WDDM 分配的导入
 * （两帧输出的平面别名），pipe 只实现 ROI 的映射与分量视图的建与放。上下文与
 * 设备的指针只被存进表里，解引用的是这里给的结构。 */
enum { FAKE_DEINT_RES = 24 };

struct FakeDeint
{
   /* pipe 与屏按字节缓冲另放（pipe_screen 的 caps 是 const 成员，不能整体当成员
    * 对象定义），这里只存指向它们的指针。 */
   struct pipe_context      *pipe;
   struct pipe_screen       *screen;
   struct pipe_resource     res[FAKE_DEINT_RES];
   unsigned                 nres;
   struct pipe_sampler_view views[12];
   unsigned                 nviews;
   unsigned                 views_released;

   /* 调用次序：alloc_map 'a'、ROI 映射 'z'、导入 'h'、release 'r'、written 'w'、
    * sync_before 'B'、submit 'S'、sync_after 'A'、cpu_wait 'C'。 */
   char     seq[96];
   unsigned nseq;

   unsigned allocs;
   uint64_t alloc_bytes[8];
   unsigned releases;
   uint64_t release_bytes[8];
   /* 退化注入：各入口的调用次数与第几次失败（0 起，-1 为不失败）。 */
   unsigned alloc_calls;
   int      alloc_fail_at;
   unsigned import_calls;
   int      import_fail_at;
   unsigned view_calls;
   int      view_fail_at;
   int      map_fail_block;      /* 0=MD、1=MV、2=ROI，-1 不失败 */
   unsigned sync_before_calls;
   VideoSubmitOutcome sync_before_ret;
   unsigned sync_after_calls;
   bool     sync_after_ret;
   unsigned cpu_wait_calls;
   int      cpu_wait_ret;

   unsigned    nwaits;
   const char *waits[8];
   uint64_t    wait_points[8];

   unsigned submits;
   uint32_t priv_unit;
   uint32_t priv_fmt;
   uint32_t priv_count;
   uint64_t priv_seq;
   uint32_t mv_tru0;          /* 写表里 0x128 的取值 */
   uint64_t submit_base;
   int      submit_ret;
   int32_t  submit_nt;

   unsigned written;

   bool               have_result;
   struct iep2_result result;
   uint64_t           result_seq;

   /* 视频栅栏的当前值：上下文与导入的别名都指向这里。 */
   uint64_t fence_value;

   /* 三块自管缓冲各自的映射次数（按框宽认块：三块的字节数互不相同），框宽不是
    * 三者之一的次数。 */
   unsigned md_maps;
   unsigned mv_maps;
   unsigned roi_maps;
   unsigned other_maps;
   /* ROI 映射收到的框：空框的次数与最后一次的 x、宽、高、层数。 */
   unsigned roi_null_box;
   int      roi_box_x;
   int      roi_box_w;
   int      roi_box_h;
   int      roi_box_d;
   unsigned lost_reports;
};

static struct FakeDeint g_fake;
alignas(16) static unsigned char g_fake_pipe_mem[sizeof(struct pipe_context)];
alignas(16) static unsigned char g_fake_screen_mem[sizeof(struct pipe_screen)];
static uint8_t g_md_page[IEP2_MD_BYTES];
static uint8_t g_mv_page[IEP2_MV_BYTES];
static uint8_t g_roi_page[IEP2_ROI_BYTES];
static int g_deint_dev_marker;
static struct VideoVpHwUse g_use[3];
static struct VideoCoreVpInput g_last_io;

static void
FakeDeintSeq(char c)
{
   if (g_fake.nseq < sizeof g_fake.seq - 1)
      g_fake.seq[g_fake.nseq++] = c;
}

static struct pipe_resource *
FakeDeintRes(const struct pipe_resource *tmpl)
{
   if (g_fake.nres >= FAKE_DEINT_RES)
      return NULL;
   g_fake.res[g_fake.nres] = tmpl ? *tmpl : (struct pipe_resource){};
   /* 引用计数从 1 起、屏指向假屏：执行层放别名时经 pipe_resource_reference 递减到
    * 0，再由屏的 resource_destroy 收尾。 */
   g_fake.res[g_fake.nres].reference.count = 1;
   g_fake.res[g_fake.nres].screen = g_fake.screen;
   return &g_fake.res[g_fake.nres++];
}

/* 屏：按快照导入 WDDM 分配（与 resource_from_handle 的入参同形，返回值只用于记
 * 两个平面的别名是否建起来）。 */
static struct pipe_resource *
FakeDeintFromHandle(struct pipe_screen *screen, const struct pipe_resource *tmpl,
                    struct winsys_handle *wh, unsigned usage)
{
   (void)usage;
   CHECK(screen == g_fake.screen);
   CHECK(wh->type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION);
   CHECK(wh->array_stride != 0u);
   FakeDeintSeq('h');
   const unsigned call = g_fake.import_calls++;
   if ((int)call == g_fake.import_fail_at)
      return NULL;
   return FakeDeintRes(tmpl);
}

/* 屏：别名放到引用 0 时的那一次销毁（假资源没有后备 BO，只记账）。 */
static void
FakeDeintResourceDestroy(struct pipe_screen *screen, struct pipe_resource *res)
{
   (void)screen;
   (void)res;
}

/* pipe：建与放采样视图（分量视图三张一帧，两帧共六张）。 */
static struct pipe_sampler_view *
FakeDeintCreateView(struct pipe_context *ctx, struct pipe_resource *tex,
                    const struct pipe_sampler_view *tmpl)
{
   const unsigned i = g_fake.nviews++;
   const unsigned call = g_fake.view_calls++;

   CHECK(ctx == g_fake.pipe);
   if (i >= 12u || (int)call == g_fake.view_fail_at)
      return NULL;
   g_fake.views[i] = *tmpl;
   g_fake.views[i].texture = tex;
   return &g_fake.views[i];
}

static void
FakeDeintReleaseView(struct pipe_context *ctx, struct pipe_sampler_view *view)
{
   (void)ctx;
   (void)view;
   g_fake.views_released++;
}

/* pipe：MD、MV 与 ROI 三块缓冲各一次 CPU 映射（执行层在那里清零），按框宽认块，
 * 回各自的假页。gallium 的 buffer_map 不接受空框，panfrost 的 panfrost_ptr_map 直接
 * 读 box->x 与 box->width，空框在开发板上是访问违例（0xC0000005）。这里记下空框并
 * 回 NULL（映射失败），不让用例在主机上同样崩掉；用例按 roi_null_box 与执行结果判。 */
static void *
FakeDeintBufferMap(struct pipe_context *ctx, struct pipe_resource *res,
                   unsigned level, unsigned usage, const struct pipe_box *box,
                   struct pipe_transfer **out)
{
   (void)ctx;
   (void)res;
   (void)level;
   (void)usage;
   (void)out;
   FakeDeintSeq('z');
   if (box == NULL) {
      g_fake.roi_null_box++;
      return NULL;
   }
   if (box->width == (int)IEP2_MD_BYTES) {
      g_fake.md_maps++;
      return g_fake.map_fail_block == 0 ? NULL : g_md_page;
   }
   if (box->width == (int)IEP2_MV_BYTES) {
      g_fake.mv_maps++;
      return g_fake.map_fail_block == 1 ? NULL : g_mv_page;
   }
   if (box->width != (int)IEP2_ROI_BYTES) {
      g_fake.other_maps++;
      return NULL;
   }
   g_fake.roi_maps++;
   if (g_fake.map_fail_block == 2)
      return NULL;
   g_fake.roi_box_x = box->x;
   g_fake.roi_box_w = box->width;
   g_fake.roi_box_h = box->height;
   g_fake.roi_box_d = box->depth;
   return g_roi_page;
}

static void
FakeDeintBufferUnmap(struct pipe_context *ctx, struct pipe_transfer *t)
{
   (void)ctx;
   (void)t;
}

/* kmod 一侧：建映射、放缓冲、外部写标记、两向等待、栅栏读数、提交与 CPU 等。 */
static int
FakeDeintAllocMap(struct pipe_screen *screen, struct pan_kmod_dev *dev,
                  const struct pan_wddm_kmod_video_cmdbuf *cmdbuf, uint64_t bytes,
                  struct pipe_resource **io_res, uint32_t *io_alloc,
                  uint64_t *io_size, uint64_t *io_va)
{
   (void)dev;
   (void)cmdbuf;
   struct pipe_resource tmpl;

   CHECK(screen == g_fake.screen);
   FakeDeintSeq('a');
   const unsigned call = g_fake.alloc_calls++;
   if ((int)call == g_fake.alloc_fail_at)
      return -1;
   if (io_res == NULL || io_alloc == NULL || io_va == NULL)
      return -1;
   if (g_fake.allocs < 8u)
      g_fake.alloc_bytes[g_fake.allocs] = bytes;
   g_fake.allocs++;

   memset(&tmpl, 0, sizeof tmpl);
   tmpl.target = PIPE_BUFFER;
   tmpl.format = PIPE_FORMAT_R8_UINT;
   tmpl.width0 = (unsigned)bytes;
   tmpl.height0 = 1;
   tmpl.depth0 = 1;
   tmpl.array_size = 1;
   tmpl.nr_samples = 1;
   *io_res = FakeDeintRes(&tmpl);
   if (io_res == NULL)
      return -1;
   *io_alloc = 0x1000u + g_fake.allocs;
   if (io_size != NULL)
      *io_size = bytes;
   *io_va = 0x20000000ull + (uint64_t)g_fake.allocs * 0x100000ull;
   return *io_res != NULL ? 0 : -1;
}

static void
FakeDeintReleaseBuffer(struct pan_kmod_dev *dev, const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
                       int keep_va, struct pipe_resource **io_res,
                       uint64_t *io_va, uint64_t io_size)
{
   (void)dev;
   (void)cmdbuf;
   (void)keep_va;
   FakeDeintSeq('r');
   if (g_fake.releases < 8u)
      g_fake.release_bytes[g_fake.releases] = io_size;
   g_fake.releases++;
   if (io_res != NULL)
      *io_res = NULL;
   if (io_va != NULL)
      *io_va = 0;
}

static void
FakeDeintWritten(struct pipe_resource *res, unsigned level)
{
   (void)res;
   (void)level;
   FakeDeintSeq('w');
   g_fake.written++;
}

static VideoSubmitOutcome
FakeDeintSyncBefore(struct pipe_context *pipe, d3d10umd_viddec::SubmitBindings *b,
                    const VideoCoreLostSink *lost)
{
   (void)pipe;
   (void)b;
   (void)lost;
   FakeDeintSeq('B');
   g_fake.sync_before_calls++;
   return g_fake.sync_before_ret;
}

static uint64_t
FakeDeintFenceRead(const struct pan_wddm_fence *fence)
{
   (void)fence;
   return g_fake.fence_value;
}

static int
FakeDeintSubmit(struct pan_kmod_dev *dev, uint64_t hcontext, uint64_t cmd_buf_va,
                uint32_t cmd_buf_len, const void *sub_priv,
                uint32_t sub_priv_size, const struct pan_wddm_fence *fence,
                uint64_t current_fence_value, uint64_t *out_fence_value,
                int32_t *out_nt)
{
   const RKG_VID_SUB_ENC_PRIV *p = (const RKG_VID_SUB_ENC_PRIV *)sub_priv;

   (void)dev;
   (void)hcontext;
   (void)cmd_buf_va;
   (void)cmd_buf_len;
   (void)fence;
   FakeDeintSeq('S');
   g_fake.submits++;
   g_fake.priv_unit = p->Table.Unit;
   g_fake.priv_fmt = p->Table.Format;
   g_fake.priv_count = p->Table.Count;
   g_fake.priv_seq = p->UserSeq;
   g_fake.submit_base = current_fence_value;
   for (uint32_t i = 0; i < p->Table.Count; i++) {
      if (p->Table.Entry[i].Reg == 0x128u)
         g_fake.mv_tru0 = p->Table.Entry[i].Value;
   }
   CHECK(sub_priv_size == sizeof(RKG_VID_SUB_ENC_PRIV));
   if (g_fake.submit_ret != 0) {
      if (out_nt != NULL)
         *out_nt = g_fake.submit_nt;
      return g_fake.submit_ret;
   }
   if (out_nt != NULL)
      *out_nt = 0;
   if (out_fence_value != NULL)
      *out_fence_value = current_fence_value + 1u;
   g_fake.fence_value = current_fence_value + 1u;
   return 0;
}

static bool
FakeDeintSyncAfter(struct pipe_context *pipe,
                   d3d10umd_viddec::SubmitBindings *b, uint64_t fence_value,
                   const VideoCoreLostSink *lost)
{
   (void)pipe;
   (void)b;
   (void)fence_value;
   (void)lost;
   FakeDeintSeq('A');
   g_fake.sync_after_calls++;
   return g_fake.sync_after_ret;
}

static int
FakeDeintCpuWait(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence,
                 uint64_t point, const VideoCoreLostSink *lost,
                 const char *where)
{
   (void)dev;
   (void)fence;
   (void)lost;
   FakeDeintSeq('C');
   g_fake.cpu_wait_calls++;
   if (g_fake.nwaits < 8u) {
      g_fake.waits[g_fake.nwaits] = where;
      g_fake.wait_points[g_fake.nwaits] = point;
   }
   g_fake.nwaits++;
   return g_fake.cpu_wait_ret;
}

/* 结果读回口（K5）：只有测试置了 have_result 才回一项，序号记下来供核对。 */
static bool
FakeDeintResult(void *ctx, uint64_t user_seq, struct iep2_result *out)
{
   (void)ctx;
   if (!g_fake.have_result)
      return false;
   g_fake.result_seq = user_seq;
   *out = g_fake.result;
   return true;
}

static void
FakeDeintLostReport(void *ctx, uint64_t fence_value, uint32_t nt,
                    const char *reason)
{
   (void)ctx;
   (void)fence_value;
   (void)nt;
   (void)reason;
   g_fake.lost_reports++;
}

static const VideoCoreLostSink g_fake_lost = { FakeDeintLostReport, NULL };

static const struct VideoCoreDeintOps g_fake_ops = {
   FakeDeintAllocMap,
   FakeDeintReleaseBuffer,
   FakeDeintWritten,
   FakeDeintSyncBefore,
   FakeDeintFenceRead,
   FakeDeintSubmit,
   FakeDeintSyncAfter,
   FakeDeintCpuWait,
   FakeDeintResult,
   NULL,
};

static void
FakeDeintReset(void)
{
   memset(&g_fake, 0, sizeof g_fake);
   /* 默认各注入点都不失败；取消路径/等待路径按默认成功走。 */
   g_fake.alloc_fail_at = -1;
   g_fake.import_fail_at = -1;
   g_fake.view_fail_at = -1;
   g_fake.map_fail_block = -1;
   g_fake.sync_before_ret = VIDEO_SUBMIT_OK;
   g_fake.sync_after_ret = true;
   g_fake.cpu_wait_ret = 0;
   memset(g_fake_pipe_mem, 0, sizeof g_fake_pipe_mem);
   memset(g_fake_screen_mem, 0, sizeof g_fake_screen_mem);
   g_fake.pipe = (struct pipe_context *)g_fake_pipe_mem;
   g_fake.screen = (struct pipe_screen *)g_fake_screen_mem;
   g_fake.pipe->screen = g_fake.screen;
   g_fake.pipe->create_sampler_view = FakeDeintCreateView;
   g_fake.pipe->sampler_view_release = FakeDeintReleaseView;
   g_fake.pipe->buffer_map = FakeDeintBufferMap;
   g_fake.pipe->buffer_unmap = FakeDeintBufferUnmap;
   g_fake.screen->resource_from_handle = FakeDeintFromHandle;
   g_fake.screen->resource_destroy = FakeDeintResourceDestroy;
   /* 三块假页先填非 0：分配不保证清零，执行层要自己清。 */
   memset(g_md_page, 0xAA, sizeof g_md_page);
   memset(g_mv_page, 0xAA, sizeof g_mv_page);
   memset(g_roi_page, 0xAA, sizeof g_roi_page);
   memset(g_use, 0, sizeof g_use);
   memset(&g_last_io, 0, sizeof g_last_io);
}

/* 一份上下文：单元 8 的句柄、命令缓冲与栅栏。 */
static void
FakeDeintNodeCtx(struct VideoNodeCtx *ctx)
{
   memset(ctx, 0, sizeof *ctx);
   ctx->dev = (struct pan_kmod_dev *)&g_deint_dev_marker;
   ctx->hcontext = 0x11u;
   ctx->cmdbuf.size = 64u;
   ctx->cmdbuf.gpu_va = 0x1000u;
   ctx->fence.cpu_va = (volatile uint64_t *)&g_fake.fence_value;
}

/* 三帧输入：地址按 base 逐帧错开，后两帧与当前帧同尺寸同行距。约定 in[0] 是当前
 * 帧、in[1] 是将来帧、in[2] 是过去帧。 */
static void
FakeDeintInputs(struct VideoCoreVpInput in[3], uint32_t w, uint32_t h,
                uint32_t stride, uint32_t base)
{
   memset(g_use, 0, sizeof g_use);
   for (uint32_t i = 0; i < 3u; i++) {
      memset(&in[i], 0, sizeof in[i]);
      in[i].format = (uint32_t)DxgiNv12;
      in[i].width = w;
      in[i].height = h;
      in[i].hw.valid = true;
      in[i].hw.linear = true;
      in[i].hw.va_y = base + i * 0x1000u;
      in[i].hw.va_c = in[i].hw.va_y + stride * h;
      in[i].hw.stride = stride;
      in[i].hw.aligned_height = (h + 3u) & ~3u;
      in[i].hw.use = &g_use[i];
   }
}

static enum VideoCoreDeintResult
FakeDeintCall(struct VideoNodeCtx *ctx, struct VideoCoreDeintDev *d,
              struct VideoCoreDeintSession **slot, struct VideoCoreVpInput in[3],
              uint32_t out_index)
{
   DeinterlaceHwPlan plan;
   struct VideoCoreVpInput io = in[0];
   struct VideoCoreDeintArgs a;

   memset(&plan, 0, sizeof plan);
   plan.use_iep2 = true;
   plan.field_order = 0u;

   memset(&a, 0, sizeof a);
   a.pipe = g_fake.pipe;
   a.dev = (struct pan_kmod_dev *)&g_deint_dev_marker;
   a.ctx = ctx;
   a.d = d;
   a.slot = slot;
   a.plan = &plan;
   a.cur = &io;
   a.past = &in[2];
   a.future = &in[1];
   a.output_index = out_index;
   a.stream = 0u;
   a.lost = &g_fake_lost;
   a.ops = &g_fake_ops;
   const enum VideoCoreDeintResult r = VideoCoreDeintRun(&a, &io);
   g_last_io = io;
   return r;
}

/* 一次运行的调用次序与参数：四块分配 → 别名导入 → 3D → IEP2 的等待 → 提交（私有
 * 数据的单元 8、格式 0x600、60 条、用户序号 1）→ 两帧输出标写 → IEP2 → 3D 的等待；
 * 三帧输入各记一次跟踪；*io_in 是输出帧 0。 */
static void
test_deint_run_order(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);

   struct VideoNodeCtx ctx;
   FakeDeintNodeCtx(&ctx);
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];

   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);

   /* 分配在前、等待与提交在中、标写在后；导入在等待之前。 */
   CHECK(g_fake.seq[0] == 'a');
   const char *bsa = strstr(g_fake.seq, "BSA");
   CHECK(bsa != NULL);
   CHECK(strstr(bsa, "w") != NULL);
   unsigned imports = 0;
   for (const char *p = g_fake.seq; p < bsa; p++) {
      if (*p == 'h')
         imports++;
   }
   CHECK(imports == 4u);
   CHECK(g_fake.allocs == 4u);
   CHECK(g_fake.releases == 0u);
   CHECK(g_fake.submits == 1u);
   CHECK(g_fake.written == 4u);
   CHECK(g_fake.nwaits == 0u);

   /* 私有数据：单元 8、格式 0x600、60 条、用户序号 1。 */
   CHECK(g_fake.priv_unit == 8u && g_fake.priv_fmt == 0x600u);
   CHECK(g_fake.priv_count == 60u && g_fake.priv_seq == 1u);
   CHECK(g_fake.submit_base == 0u);

   /* 三帧输入各记一次跟踪（栅栏值 1），输出的跟踪槽也记在同一上下文上。 */
   CHECK(g_use[0].fence == 1u && g_use[1].fence == 1u && g_use[2].fence == 1u);
   CHECK(g_use[0].ctx == &ctx && g_use[1].ctx == &ctx && g_use[2].ctx == &ctx);
   /* 两帧输出的跟踪槽记本作业：RGA3 拷出之前按它在 RGA3 上下文上等。 */
   CHECK(slot != NULL && slot->use.ctx == &ctx && slot->use.fence == 1u);

   /* *io_in 是输出帧 0：NV12、同尺寸、分量视图是该帧的。 */
   CHECK(g_last_io.format == (uint32_t)DxgiNv12);
   CHECK(g_last_io.width == 720u && g_last_io.height == 480u);
   CHECK(g_last_io.channels == &slot->out_channels[0]);
   CHECK(g_last_io.hw.valid && g_last_io.hw.linear);
   CHECK(g_last_io.hw.va_y == slot->out_hw[0].va_y);
   CHECK(g_last_io.hw.stride == slot->out_layout.row_pitch);
   CHECK(g_last_io.hw.use == &slot->use && g_last_io.hw.res == NULL);

   /* MD、MV 与 ROI 各映射过一次，框是 [0, 字节数) 一行一层（空框在开发板上崩进程），
    * 三块整块清零。MD 与 MV 是第一次作业读入的历史，初值必须是确定的全 0：分配
    * 不保证清零，残留内容会让同一输入序列每次运行的输出不同。 */
   CHECK(g_fake.md_maps == 1u && g_fake.mv_maps == 1u);
   CHECK(g_fake.roi_maps == 1u && g_fake.other_maps == 0u);
   CHECK(g_fake.roi_null_box == 0u);
   CHECK(g_fake.roi_box_x == 0 && g_fake.roi_box_w == (int)IEP2_ROI_BYTES);
   CHECK(g_fake.roi_box_h == 1 && g_fake.roi_box_d == 1);
   unsigned nonzero = 0;
   for (size_t i = 0; i < sizeof g_md_page; i++)
      nonzero += g_md_page[i] != 0;
   for (size_t i = 0; i < sizeof g_mv_page; i++)
      nonzero += g_mv_page[i] != 0;
   for (size_t i = 0; i < sizeof g_roi_page; i++)
      nonzero += g_roi_page[i] != 0;
   CHECK(nonzero == 0u);
   CHECK(d.runs == 1u && d.bob == 0u && d.lost == 0u);

   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
}

/* 第二场复用：三帧地址与场序没变、上一次是运行且输出帧号 0、本次 1 —— 不再提交、
 * 不再等待，*io_in 是输出帧 1。 */
static void
test_deint_reuse(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);
   struct VideoNodeCtx ctx;
   FakeDeintNodeCtx(&ctx);
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];

   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);
   const unsigned submits = g_fake.submits;
   const unsigned waits = g_fake.nwaits;
   const unsigned seq = g_fake.nseq;

   /* 第二场：同样的三帧地址，输出帧号 1。 */
   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 1u) == VIDEO_DEINT_DONE);
   CHECK(g_fake.submits == submits);
   CHECK(g_fake.nwaits == waits);
   CHECK(g_fake.nseq == seq);
   CHECK(g_fake.seq[g_fake.nseq] == '\0');
   CHECK(d.reuse == 1u);
   CHECK(g_last_io.channels == &slot->out_channels[1]);
   CHECK(g_last_io.hw.va_y == slot->out_hw[1].va_y);

   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
}

/* 两帧输出上一次由另一个视频上下文读过（RGA3 拷出，栅栏还没到点）：下一帧的作业
 * 改写它们之前先 CPU 等那个作业，等在 3D → IEP2 的等待之后、提交之前；提交后跟踪槽
 * 换成本作业。各视频单元各占一个节点，节点之间不按提交次序执行：开发板实测，没有
 * 视频上下文之间的等待时，后提交的 RGA3 作业先于 IEP2 作业运行完，第 3 帧输出 0 的
 * 亮块质心是 x=47（上一帧的顶场），期望 64。 */
static void
test_deint_waits_other_video_ctx(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);
   struct VideoNodeCtx ctx;
   FakeDeintNodeCtx(&ctx);
   struct VideoNodeCtx rga;
   FakeDeintNodeCtx(&rga);
   rga.hcontext = 0x22u;
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];

   FakeDeintInputs(in, 128u, 64u, 256u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);
   CHECK(g_fake.nwaits == 0u);
   CHECK(slot != NULL && slot->use.ctx == &ctx && slot->use.fence == 1u);

   /* RGA3 读了输出、它的栅栏值 5 还没到（假栅栏读回 1）。 */
   VideoVpHwTrackUse(&slot->use, &rga, 5u);
   const unsigned seq_before = g_fake.nseq;

   /* 下一帧：三帧地址换了，不复用。 */
   FakeDeintInputs(in, 128u, 64u, 256u, 0x20000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);
   CHECK(g_fake.nwaits == 1u);
   CHECK(strcmp(g_fake.waits[0], "video->iep2") == 0);
   CHECK(g_fake.wait_points[0] == 5u);
   CHECK(strstr(g_fake.seq + seq_before, "BCSA") != NULL);
   CHECK(slot->use.ctx == &ctx && slot->use.fence == 2u);

   /* 跟踪槽在本上下文上：再下一帧不等。 */
   FakeDeintInputs(in, 128u, 64u, 256u, 0x30000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);
   CHECK(g_fake.nwaits == 1u);

   /* 另一个上下文的栅栏已到点（假栅栏读回 3 ≥ 2）：不等。 */
   VideoVpHwTrackUse(&slot->use, &rga, 2u);
   FakeDeintInputs(in, 128u, 64u, 256u, 0x40000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);
   CHECK(g_fake.nwaits == 1u);
   CHECK(d.runs == 4u && d.bob == 0u && d.lost == 0u);

   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
}

/* 反馈：第二个作业之前按上一个作业的用户序号取回 的结果（Status = 1），
 * 真运动矢量表写进第二个作业的 0x128。 */
static void
test_deint_feedback(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);
   struct VideoNodeCtx ctx;
   FakeDeintNodeCtx(&ctx);
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];

   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);

   /* 720 × 480 的五个非零字，前三项达门限（表 3、−2、−5 有效）。 */
   memset(&g_fake.result, 0, sizeof g_fake.result);
   g_fake.result.int_sts = VCORE_IEP2_VEC_HIST_INT_STS;   /* 帧完成 */
   static_assert(VCORE_IEP2_VEC_HIST_WORDS == IEP2_HIST_WORDS,
                 "vector histogram must be IEP2_HIST_WORDS words");
   memcpy(g_fake.result.mv_hist, vcore_iep2_vec_hist,
          sizeof g_fake.result.mv_hist);
   g_fake.have_result = true;

   /* 三帧地址换了，不复用：第二个作业。 */
   FakeDeintInputs(in, 720u, 480u, 768u, 0x10001000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);
   CHECK(g_fake.submits == 2u);
   CHECK(g_fake.result_seq == 1u);        /* 按第一个作业的用户序号取 */
   CHECK(g_fake.priv_seq == 2u);          /* 本次的用户序号 */
   CHECK(g_fake.mv_tru0 == VCORE_IEP2_VEC_HIST_MV_TRU0);
   CHECK(d.runs == 2u);

   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
}

/* 将来帧没有 32 位地址：退回 bob、原因 input-va frame=future、不提交。 */
static void
test_deint_input_without_va(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);
   struct VideoNodeCtx ctx;
   FakeDeintNodeCtx(&ctx);
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];

   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   in[1].hw.valid = false;
   in[1].hw.va_y = 0u;
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
   CHECK(g_fake.submits == 0u);
   CHECK(g_fake.nseq != 0u && strchr(g_fake.seq, 'S') == NULL);
   CHECK(d.bob == 1u);
   CHECK(d.reason[VIDEO_DEINT_INPUT_VA].n == 1u &&
         d.reason[VIDEO_DEINT_INPUT_VA].logged);

   /* 退回之后那一次没有作业：同一批地址的第二场必须重新提交，不能复用上一次。 */
   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 1u) == VIDEO_DEINT_DONE);
   CHECK(g_fake.submits == 1u);
   CHECK(d.reuse == 0u && d.runs == 1u);

   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
}

/* 提交失败：不是设备丢失时退回 bob，设备已移除的 NT 码与栅栏饱和按设备丢失上报
 * 一次。 */
static void
test_deint_submit_failure(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);
   struct VideoNodeCtx ctx;
   FakeDeintNodeCtx(&ctx);
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];

   g_fake.submit_ret = -1;
   g_fake.submit_nt = (int32_t)0xC0000001u;
   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
   CHECK(g_fake.submits == 1u);
   CHECK(d.bob == 1u && d.lost == 0u && d.runs == 0u);
   CHECK(g_fake.lost_reports == 0u);
   CHECK(d.reason[VIDEO_DEINT_SUBMIT].n == 1u);

   /* 设备已移除：按设备丢失报一次。 */
   g_fake.submit_nt = (int32_t)0xC00002B6u;
   FakeDeintInputs(in, 720u, 480u, 768u, 0x10001000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_LOST);
   CHECK(d.lost == 1u);
   CHECK(g_fake.lost_reports == 1u);

   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
}

/* 尺寸变化：先 CPU 等旧会话最后作业的栅栏值、按跟踪槽等最后一个读输出的作业，再
 * 解映射放四块缓冲，然后按新尺寸重建。 */
static void
test_deint_resize(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);
   struct VideoNodeCtx ctx, reader;
   FakeDeintNodeCtx(&ctx);
   FakeDeintNodeCtx(&reader);
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];
   static uint64_t reader_fence = 7u;

   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);
   CHECK(slot != NULL && slot->last_fence == 1u);

   /* 模拟 RGA3 读过两帧输出：跟踪槽记在另一份上下文上。 */
   reader.fence.cpu_va = &reader_fence;
   slot->use.ctx = &reader;
   slot->use.fence = 7u;

   g_fake.nseq = 0;
   g_fake.allocs = 0;
   g_fake.releases = 0;
   g_fake.submits = 0;
   g_fake.nwaits = 0;

   FakeDeintInputs(in, 1280u, 720u, 1280u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);

   /* 次序：会话栅栏的等待、输出的等待，然后解映射四块、再建四块。 */
   CHECK(g_fake.nwaits == 2u);
   CHECK(strcmp(g_fake.waits[0], "iep2-session") == 0 &&
         g_fake.wait_points[0] == 1u);
   CHECK(strcmp(g_fake.waits[1], "iep2-output") == 0 &&
         g_fake.wait_points[1] == 7u);
   CHECK(strncmp(g_fake.seq, "CCrrrr", 6) == 0);
   CHECK(g_fake.releases == 4u);
   CHECK(g_fake.allocs == 4u);
   CHECK(g_fake.submits == 1u);
   CHECK(slot != NULL && slot->width == 1280u && slot->height == 720u);

   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
}

/* 销毁：CPU 等到该作业的栅栏值之后才解映射与释放。 */
static void
test_deint_destroy(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);
   struct VideoNodeCtx ctx;
   FakeDeintNodeCtx(&ctx);
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];

   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);

   g_fake.nseq = 0;
   g_fake.releases = 0;
   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   CHECK(slot == NULL);
   CHECK(g_fake.seq[0] == 'C');
   CHECK(strcmp(g_fake.waits[0], "iep2-session") == 0 &&
         g_fake.wait_points[0] == 1u);
   CHECK(g_fake.releases == 4u);
   CHECK(g_fake.views_released == 6u);
}

/* 去隔行步骤取消（vcore_iep2_runner_cancel）：一次成功的作业之后会话停在"输出帧号 0、
 * 三帧地址已记"的复用状态；第二帧以同一批地址提交但输入核对失败时，走
 * DeintFallback 并调用 vcore_iep2_runner_cancel 作废复用状态。核对取消后的状态位、序号
 * 与计数全部保持原值（没有新作业、没有新分配/提交/标写），且下一帧即使输出帧号
 * 为 1、地址相同也不得复用上一次作业的输出，必须重新提交。 */
static void
test_deint_step_cancel(void)
{
   FakeDeintReset();
   struct VideoCoreDeintDev d;
   VideoCoreDeintDevInit(&d);
   struct VideoNodeCtx ctx;
   FakeDeintNodeCtx(&ctx);
   struct VideoCoreDeintSession *slot = NULL;
   struct VideoCoreVpInput in[3];

   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_DONE);
   CHECK(slot != NULL);
   if (slot == NULL)
      return;
   CHECK(d.runs == 1u && d.bob == 0u && d.reuse == 0u && d.lost == 0u);
   CHECK(g_fake.submits == 1u && g_fake.written == 4u);
   CHECK(slot->runner.iep2.last_run);
   CHECK(slot->runner.iep2.last_output_index == 0u);
   CHECK(slot->runner.iep2.last_cur_y == in[0].hw.va_y);
   CHECK(slot->runner.iep2.last_nxt_y == in[1].hw.va_y);
   CHECK(slot->runner.iep2.last_pre_y == in[2].hw.va_y);
   CHECK(slot->runner.iep2.last_field_order == 0u);
   CHECK(slot->runner.iep2.next_seq == 2u && slot->runner.iep2.last_seq == 1u);
   CHECK(slot->runner.iep2.runs == 1u && slot->runner.iep2.reuse == 0u);
   CHECK(slot->last_fence == 1u && slot->runner.last_submitted_seq == 1u);
   CHECK(slot->runner.last_user_seq == 1u);
   CHECK(d.next_user_seq == 2u);

   const unsigned seq_before = g_fake.nseq;
   const unsigned alloc_calls_before = g_fake.alloc_calls;
   const unsigned import_calls_before = g_fake.import_calls;
   const unsigned view_calls_before = g_fake.view_calls;

   /* 第二帧：同尺寸同地址、输出帧号 0（不走复用），将来帧没有有效地址。输入
    * 核对失败 -> INPUT_VA 退回 + vcore_iep2_runner_cancel。 */
   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   in[1].hw.valid = false;
   in[1].hw.va_y = 0u;
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
   CHECK(d.bob == 1u && d.reason[VIDEO_DEINT_INPUT_VA].n == 1u &&
         d.reason[VIDEO_DEINT_INPUT_VA].logged);
   for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
      if (k != VIDEO_DEINT_INPUT_VA)
         CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
   }
   CHECK(d.runs == 1u && d.reuse == 0u && d.lost == 0u);
   CHECK(g_fake.submits == 1u && g_fake.written == 4u);
   CHECK(g_fake.nseq == seq_before);
   CHECK(g_fake.alloc_calls == alloc_calls_before &&
         g_fake.import_calls == import_calls_before &&
         g_fake.view_calls == view_calls_before);
   CHECK(slot->runner.iep2.runs == 1u && slot->runner.iep2.reuse == 0u);
   CHECK(slot->runner.iep2.next_seq == 2u && slot->runner.iep2.last_seq == 1u);
   CHECK(slot->last_fence == 1u && slot->runner.last_submitted_seq == 1u &&
         slot->runner.last_user_seq == 1u);
   CHECK(d.next_user_seq == 2u);
   /* vcore_iep2_runner_cancel 的判定：last_run=1、last_output_index=1、三帧地址与场序为 0；
    * 因此下一帧输出帧号 1、地址相同也不再满足复用条件。 */
   CHECK(slot->runner.iep2.last_run);
   CHECK(slot->runner.iep2.last_output_index == 1u);
   CHECK(slot->runner.iep2.last_cur_y == 0u && slot->runner.iep2.last_nxt_y == 0u &&
         slot->runner.iep2.last_pre_y == 0u);
   CHECK(slot->runner.iep2.last_field_order == 0u);

   /* 第三帧：同地址、输出帧号 1、三帧有效。取消后不得复用第一帧的输出，必须
    * 重新提交一个新作业。 */
   FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
   CHECK(FakeDeintCall(&ctx, &d, &slot, in, 1u) == VIDEO_DEINT_DONE);
   CHECK(g_fake.submits == 2u);
   CHECK(g_fake.written == 8u);
   CHECK(d.runs == 2u && d.reuse == 0u && d.bob == 1u && d.lost == 0u);
   CHECK(slot->runner.iep2.runs == 2u && slot->runner.iep2.reuse == 0u);
   CHECK(slot->runner.iep2.last_output_index == 1u);
   CHECK(slot->runner.iep2.last_cur_y == in[0].hw.va_y);
   CHECK(slot->runner.iep2.next_seq == 3u && slot->runner.iep2.last_seq == 2u);
   CHECK(slot->last_fence == 2u && slot->runner.last_submitted_seq == 2u &&
         slot->runner.last_user_seq == 2u);
   CHECK(d.next_user_seq == 3u);
   CHECK(g_fake.priv_seq == 2u);

   VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
}

/* DeintFallback 在不同退化条件下的一次运行：每条路径只命中自己的原因，计数与
 * 首次写入位置位、bob/lost/runs、分配/导入/视图/提交/标写的记账与出错后的状态
 * 位逐项核对。各原因都从干净的假设备与执行状态起跑。 */
static void
test_deint_fallback_matrix(void)
{
   /* 1. 无上下文：不建会话、不分配、不提交。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(NULL, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(d.bob == 1u && d.runs == 0u && d.reuse == 0u && d.lost == 0u);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         const bool hit = k == VIDEO_DEINT_NO_CONTEXT;
         CHECK(d.reason[k].n == (hit ? 1u : 0u));
         CHECK(d.reason[k].logged == hit);
      }
      CHECK(slot == NULL);
      CHECK(g_fake.allocs == 0u && g_fake.alloc_calls == 0u);
      CHECK(g_fake.submits == 0u && g_fake.written == 0u && g_fake.nseq == 0u);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 2. 将来帧尺寸不同（INPUT_SIZE），同一原因第二次只计数；会话创建一次并
    * 在退回后经 vcore_iep2_runner_cancel 作废复用状态。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      in[1].width = 718u;
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(slot != NULL);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_INPUT_SIZE].n == 1u &&
            d.reason[VIDEO_DEINT_INPUT_SIZE].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_INPUT_SIZE)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.allocs == 4u && g_fake.submits == 0u && g_fake.written == 0u);
      CHECK(slot != NULL && slot->runner.iep2.last_output_index == 1u);
      CHECK(slot->runner.iep2.last_cur_y == 0u && slot->runner.iep2.last_nxt_y == 0u &&
            slot->runner.iep2.last_pre_y == 0u && slot->runner.iep2.last_field_order == 0u);

      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      in[1].width = 718u;
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(d.bob == 2u && d.reason[VIDEO_DEINT_INPUT_SIZE].n == 2u &&
            d.reason[VIDEO_DEINT_INPUT_SIZE].logged);
      CHECK(g_fake.alloc_calls == 4u && g_fake.allocs == 4u);
      CHECK(g_fake.submits == 0u && g_fake.written == 0u);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 3. 将来帧对齐高度不足（INPUT_ALIGN）：480 行按 4 行对齐要 480，给 476。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      in[1].hw.aligned_height = 476u;
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_INPUT_ALIGN].n == 1u &&
            d.reason[VIDEO_DEINT_INPUT_ALIGN].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_INPUT_ALIGN)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.allocs == 4u && g_fake.submits == 0u && g_fake.written == 0u);
      CHECK(slot != NULL && slot->runner.iep2.last_output_index == 1u &&
            slot->runner.iep2.last_cur_y == 0u && slot->runner.iep2.last_nxt_y == 0u &&
            slot->runner.iep2.last_pre_y == 0u);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 4. 分配失败：第一块（MD）分配失败，一次调用即退回、无会话、无释放；输出
    * 分配（第 5 次请求）失败时前三块分配已建、随会话释放收回。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];

      g_fake.alloc_fail_at = 0;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_ALLOC].n == 1u &&
            d.reason[VIDEO_DEINT_ALLOC].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_ALLOC)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.alloc_calls == 1u && g_fake.allocs == 0u &&
            g_fake.releases == 0u);
      CHECK(slot == NULL && g_fake.submits == 0u);

      g_fake.alloc_fail_at = 4;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(d.bob == 2u && d.reason[VIDEO_DEINT_ALLOC].n == 2u &&
            d.reason[VIDEO_DEINT_ALLOC].logged);
      CHECK(g_fake.alloc_calls == 5u && g_fake.allocs == 3u);
      CHECK(g_fake.releases == 3u && g_fake.submits == 0u);
      CHECK(slot == NULL);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 5. 缓冲清零时映射失败（MD）：三块分配已建、释放收回，未建会话。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      g_fake.map_fail_block = 0;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_ALLOC].n == 1u &&
            d.reason[VIDEO_DEINT_ALLOC].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_ALLOC)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.allocs == 3u && g_fake.md_maps == 1u &&
            g_fake.mv_maps == 0u && g_fake.roi_maps == 0u);
      CHECK(g_fake.releases == 3u && g_fake.submits == 0u && g_fake.written == 0u);
      CHECK(slot == NULL);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 6. 平面别名导入失败（IMPORT）：四块分配早已建、随会话释放回收，未建会话。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      g_fake.import_fail_at = 0;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_IMPORT].n == 1u &&
            d.reason[VIDEO_DEINT_IMPORT].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_IMPORT)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.allocs == 4u && g_fake.import_calls == 1u &&
            g_fake.view_calls == 0u);
      CHECK(g_fake.releases == 4u && g_fake.submits == 0u && g_fake.written == 0u);
      CHECK(slot == NULL);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 7. 分量视图创建失败（CHANNELS）：四个别名都导入成功，第一张视图建不起来。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      g_fake.view_fail_at = 0;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_CHANNELS].n == 1u &&
            d.reason[VIDEO_DEINT_CHANNELS].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_CHANNELS)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.allocs == 4u && g_fake.import_calls == 4u &&
            g_fake.view_calls == 1u);
      CHECK(g_fake.releases == 4u && g_fake.submits == 0u && g_fake.written == 0u);
      CHECK(slot == NULL);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 8. 写表核对失败（BUILD）：宽 1921 超过 IEP2 上限 1920；会话已建，退回时
    * 作废复用状态。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      FakeDeintInputs(in, 1921u, 480u, 2048u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(slot != NULL);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_BUILD].n == 1u &&
            d.reason[VIDEO_DEINT_BUILD].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_BUILD)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.allocs == 4u && g_fake.submits == 0u && g_fake.written == 0u);
      CHECK(slot != NULL && slot->runner.iep2.last_output_index == 1u);
      CHECK(slot->runner.iep2.last_cur_y == 0u && slot->runner.iep2.last_nxt_y == 0u &&
            slot->runner.iep2.last_pre_y == 0u);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 9. 3D → IEP2 等待失败（SYNC_BEFORE）：未提交、会话退回并作废复用状态；
    * 用户序号在准备作业时已经分配（本次失败不退号）；设备丢失则走 LOST 不上报
    * 退回原因。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      g_fake.sync_before_ret = VIDEO_SUBMIT_FAILED;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(slot != NULL);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_SYNC_BEFORE].n == 1u &&
            d.reason[VIDEO_DEINT_SYNC_BEFORE].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_SYNC_BEFORE)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.sync_before_calls == 1u && g_fake.submits == 0u &&
            g_fake.written == 0u && g_fake.lost_reports == 0u);
      CHECK(d.next_user_seq == 2u && slot->last_fence == 0u &&
            slot->runner.last_submitted_seq == 0u && slot->runner.last_user_seq == 0u);
      CHECK(slot->runner.iep2.last_output_index == 1u &&
            slot->runner.iep2.last_cur_y == 0u && slot->runner.iep2.last_nxt_y == 0u &&
            slot->runner.iep2.last_pre_y == 0u);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      g_fake.sync_before_ret = VIDEO_SUBMIT_DEVICE_LOST;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_LOST);
      CHECK(d.lost == 1u && d.bob == 0u && d.runs == 0u);
      CHECK(g_fake.lost_reports == 1u && g_fake.submits == 0u);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k)
         CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 10. 提交失败（SUBMIT，非设备丢失）：退回 bob、会话作废复用状态、未记最后
    * 栅栏与序号。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      g_fake.submit_ret = -1;
      g_fake.submit_nt = (int32_t)0xC0000001u;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(slot != NULL);
      CHECK(d.bob == 1u && d.runs == 0u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_SUBMIT].n == 1u &&
            d.reason[VIDEO_DEINT_SUBMIT].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_SUBMIT)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.submits == 1u && g_fake.written == 0u &&
            g_fake.lost_reports == 0u);
      CHECK(slot->last_fence == 0u && slot->runner.last_submitted_seq == 0u &&
            slot->runner.last_user_seq == 0u);
      CHECK(slot->runner.iep2.last_output_index == 1u &&
            slot->runner.iep2.last_cur_y == 0u && slot->runner.iep2.last_nxt_y == 0u &&
            slot->runner.iep2.last_pre_y == 0u);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }

   /* 11. IEP2 → 3D 等待失败且 CPU 等也失败（SYNC_AFTER）：提交与跟踪已发生
    * （runs 加一），输出不标写、会话作废复用状态；CPU 等报 -ENODEV 走 LOST。 */
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      g_fake.sync_after_ret = false;
      g_fake.cpu_wait_ret = -1;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_BOB);
      CHECK(slot != NULL);
      CHECK(d.bob == 1u && d.runs == 1u && d.lost == 0u);
      CHECK(d.reason[VIDEO_DEINT_SYNC_AFTER].n == 1u &&
            d.reason[VIDEO_DEINT_SYNC_AFTER].logged);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k) {
         if (k != VIDEO_DEINT_SYNC_AFTER)
            CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      }
      CHECK(g_fake.submits == 1u && g_fake.sync_after_calls == 1u &&
            g_fake.cpu_wait_calls == 1u && g_fake.written == 0u);
      CHECK(slot->last_fence == 1u && slot->runner.last_submitted_seq == 1u &&
            slot->runner.last_user_seq == 1u);
      CHECK(slot->runner.iep2.last_output_index == 1u &&
            slot->runner.iep2.last_cur_y == 0u && slot->runner.iep2.last_nxt_y == 0u &&
            slot->runner.iep2.last_pre_y == 0u);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }
   {
      FakeDeintReset();
      struct VideoCoreDeintDev d;
      VideoCoreDeintDevInit(&d);
      struct VideoNodeCtx ctx;
      FakeDeintNodeCtx(&ctx);
      struct VideoCoreDeintSession *slot = NULL;
      struct VideoCoreVpInput in[3];
      g_fake.sync_after_ret = false;
      g_fake.cpu_wait_ret = -ENODEV;
      FakeDeintInputs(in, 720u, 480u, 768u, 0x10000000u);
      CHECK(FakeDeintCall(&ctx, &d, &slot, in, 0u) == VIDEO_DEINT_LOST);
      CHECK(d.lost == 1u && d.bob == 0u && d.runs == 1u);
      CHECK(g_fake.lost_reports == 1u && g_fake.written == 0u);
      for (unsigned k = 0; k < VIDEO_DEINT_REASON_COUNT; ++k)
         CHECK(d.reason[k].n == 0u && !d.reason[k].logged);
      VideoCoreDeintSessionDestroy(g_fake.pipe, &g_fake_lost, &g_fake_ops, &slot);
   }
}

/* 设备移除之后的返回码（Video.h 的 VideoFailureResult）：设备已上报移除时视频入口
 * 交 DXGI_ERROR_DEVICE_REMOVED，其余失败照原样交原因码。E_FAIL 在 D3D11 运行时看来
 * 只是这一次入口失败，不会把设备从应用手里摘掉；本设备的粘滞位由解码、资源与视频
 * 处理三处共用的上报口置上（VideoSubmit.cpp 的 submit_lost_report）。用的入口：
 * VideoSubmit.cpp 的三个开始帧与三个交缓冲、VideoProcessorBlt.cpp 的视频处理绘制
 * （入口的粘滞检查与执行途中的设备丢失）。 */
static void
test_device_lost_result(void)
{
   /* 未判移除：原因码原样交回，S_OK 也是 S_OK。 */
   CHECK(VideoFailureResult(FALSE, E_FAIL) == E_FAIL);
   CHECK(VideoFailureResult(FALSE, E_INVALIDARG) == E_INVALIDARG);
   CHECK(VideoFailureResult(FALSE, S_OK) == S_OK);

   /* 已判移除：一律换成 DXGI_ERROR_DEVICE_REMOVED（0x887A0005），原因码不保留。 */
   CHECK(VideoFailureResult(TRUE, E_FAIL) == DXGI_ERROR_DEVICE_REMOVED);
   CHECK(VideoFailureResult(TRUE, E_INVALIDARG) == DXGI_ERROR_DEVICE_REMOVED);
   CHECK((uint32_t)VideoFailureResult(TRUE, E_FAIL) == 0x887A0005u);
}

int main(void)
{
   test_board_video_running();
   test_board_video_disabled();
   test_board_version1_and_nodes2();
   test_envelope_rejected();
   test_backfill_boundary();
   test_caps_summary_node_map();
   test_end_frame_error();
   test_log_once();
   test_e08_request_reply();
   test_color_matrix_yuv_to_rgb();
   test_color_matrix_yuv_to_yuv();
   test_color_matrix_rejected();
   test_layer_pixel_alpha();
   test_alpha_draw();
   test_channels_alpha_swizzle();
   test_opened_alloc_priv2();
   test_slice_caps_per_codec();
   test_device_lost_result();
   test_vp_hw_surface_and_use();
   test_vp_hw_route_j1();
   test_vp_hw_route_two_layer_offset();
   test_vp_rga3_totals();
   test_vp_prepare_two_layer_smaller_second();
   test_vp_mirror_sample_clamp();
   test_deint_run_order();
   test_deint_reuse();
   test_deint_waits_other_video_ctx();
   test_deint_feedback();
   test_deint_input_without_va();
   test_deint_submit_failure();
   test_deint_resize();
   test_deint_destroy();
   test_deint_step_cancel();
   test_deint_fallback_matrix();

   printf("VideoCore: pass=%d fail=%d\n", g_pass, g_fail);
   return g_fail ? 1 : 0;
}
