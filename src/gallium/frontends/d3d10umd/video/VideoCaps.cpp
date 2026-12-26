/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCaps.cpp --
 *    D3D11 视频能力入口：profile 枚举、解码配置、缓冲信息、格式核对与
 *    QueryVideoCapabilities。
 *
 *    内容：
 *      · 开关读取：每个设备第一次查 profile 时经 pfnQueryAdapterInfoCb2 +
 *        D3DDDI_QUERYREGISTRY_ADAPTERKEY 读适配器键的 REG_DWORD
 *        VideoDecodeH264 / VideoDecodeHevc / VideoVpHw 各一次，解析用 UmdPolicy.h 的
 *        ParseAdapterRegistrySwitch。CreateDevice 在 OpenAdapter 返回之后才
 *        被调，所以这里读就是"打开之后"（after_open = true）：仍回
 *        INVALIDHANDLE 按键里没值。类型不对、回调缺失、读不到都按关处理并写
 *        原因。
 *      · 可用性：经 pfnEscapeCb 读 0xE08 VIDEO_STATE（信封在 VideoCore.h 的
 *        VideoCoreVideoStateRequest）；读数与适配器上的节点映射（打开适配器时
 *        按节点元数据的名字记下各视频单元的节点序，Adapter.cpp）一起交
 *        VideoCaps.h 按格式所在的单元判可用（H.264、HEVC、VP9 在 VDPU381，AV1
 *        在 VDPU981）。
 *      · 每个设备第一次查询写一行汇总：开关读数、0xE08 读数、节点映射、报了
 *        哪些 profile、没报的行与原因（PROFILE_TABLE 每一行的不报原因：节点
 *        不可用、开关关等）。
 *      · profile 枚举、解码配置、缓冲信息、尺寸核对与 QueryVideoCapabilities
 *        的判定全在 VideoCaps.h，本文件只做读数、映射与填写，不重复算。
 *
 *    能力计划（ProfilePlan）不跨调用缓存：入口每次从 VideoDevice 上记着的
 *    读数现算（BuildProfilePlan 只过一遍定长 profile 表，成本远低于一次转义或
 *    一次注册表查询）。每设备一次的开关 / 0xE08 读数由 caps_init_done 保证、
 *    每设备一次的汇总行由 caps_summary_flag 保证，都不依赖计划缓存，因此设备
 *    地址被新设备复用（calloc 复用同一块）也不会跳过重读、漏写新设备的汇总行。
 * 文档：VID-D11V-CAPS
 */

#include "State.h"
#include "Debug.h"
#include "Video.h"
#include "VideoCaps.h"
#include "VideoCapsWire.h"
#include "VideoCore.h"

#include "rk3588gpu_wddm.h"

#include <stdlib.h>
#include <string.h>

using namespace d3d10umd_vidcaps;

/* ---- 与 SDK / 契约头的编译期核对（VideoCaps.h 不引 WDK 头，在这里对齐） ---- */

/* DXVA_NoEncrypt / DXVA_ModeH264_E 是 dxva.h 里的外部常量：DLL 不链 dxva2 /
 * uuid 的导入库（驱动侧不引运行时依赖），本文件不取它们的符号——取一次
 * 地址就会被 clang 展开成对符号的加载，链接断在这里（arm64 实测）。GUID 的
 * 对照由两头作为最后的处理：VideoCaps.h 的表写的是与 dxva.h 同组的十六进制字面量
 * （PC 单测逐分量核对），这里核表值与本文件用的 SDK 枚举、布局逐位一致；
 * 开发板第一次查询的汇总行给出实际报出的 profile，运行时认不认它是最后一道
 * 判据。 */
static_assert(sizeof(GUID) == sizeof(CapsGuid), "CapsGuid mirrors GUID layout");
static_assert(DXGI_FORMAT_NV12 == (DXGI_FORMAT)OUTPUT_FORMAT_NV12,
              "profile table NV12 matches DXGI");
static_assert(DXGI_FORMAT_P010 == (DXGI_FORMAT)OUTPUT_FORMAT_P010,
              "profile table P010 matches DXGI");
static_assert((unsigned)D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS == (unsigned)BUFFER_PICTURE_PARAMETERS &&
              (unsigned)D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX == (unsigned)BUFFER_INVERSE_QUANTIZATION_MATRIX &&
              (unsigned)D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL == (unsigned)BUFFER_SLICE_CONTROL &&
              (unsigned)D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM == (unsigned)BUFFER_BITSTREAM,
              "buffer type constants match DDI");
static_assert((unsigned)D3D10_DDI_USAGE_STAGING == (unsigned)USAGE_STAGING,
              "usage constant matches DDI");
static_assert((unsigned)D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLING == (unsigned)QUERY_DECODER_DOWNSAMPLING &&
              (unsigned)D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_RECOMMEND_DECODER_DOWNSAMPLING == (unsigned)QUERY_RECOMMEND_DECODER_DOWNSAMPLING &&
              (unsigned)D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS == (unsigned)QUERY_DECODER_CAPS &&
              (unsigned)D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT == (unsigned)QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT &&
              (unsigned)D3DWDDM2_4DDI_VIDEO_CAPABILITY_QUERY_DECODER_HISTOGRAM == (unsigned)QUERY_DECODER_HISTOGRAM,
              "capability query constants match DDI");
static_assert((unsigned)D3DWDDM2_0DDI_VIDEO_DECODER_CAP_NON_REAL_TIME == (unsigned)CAPS_NON_REAL_TIME &&
              (unsigned)D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED == (unsigned)CAPS_UNSUPPORTED,
              "decoder caps bits match DDI");
static_assert(sizeof(D3D11_1DDI_VIDEO_DECODER_CONFIG) >=
              3 * sizeof(GUID) + sizeof(UINT), "config spec fits DDI struct");
/* 节点映射的名字表、单元号与引擎类型：VideoCaps.h 按值写出，这里与契约头和 SDK
 * 逐项核对（名字逐字节比较）。 */
static_assert(VIDEO_UNIT_VDPU381 == RKG_VID_SUB_UNIT_VDPU381 &&
              VIDEO_UNIT_VDPU981 == RKG_VID_SUB_UNIT_VDPU981 &&
              VIDEO_UNIT_VEPU580 == RKG_VID_SUB_UNIT_VEPU580 &&
              VIDEO_UNIT_VDPU121 == RKG_VID_SUB_UNIT_VDPU121 &&
              VIDEO_UNIT_RKJPEGD == RKG_VID_SUB_UNIT_RKJPEGD &&
              VIDEO_UNIT_VEPU121 == RKG_VID_SUB_UNIT_VEPU121 &&
              VIDEO_UNIT_RGA3 == RKG_VID_SUB_UNIT_RGA3,
              "video unit numbers match the shared header");
/* profile 表里 VDPU121 的六行登记的单元号就是契约头的 VDPU121。 */
static_assert(PROFILE_TABLE[CODEC_MPEG2].unit == RKG_VID_SUB_UNIT_VDPU121 &&
              PROFILE_TABLE[CODEC_MPEG1].unit == RKG_VID_SUB_UNIT_VDPU121 &&
              PROFILE_TABLE[CODEC_MPEG2AND1].unit == RKG_VID_SUB_UNIT_VDPU121 &&
              PROFILE_TABLE[CODEC_MPEG4_SP].unit == RKG_VID_SUB_UNIT_VDPU121 &&
              PROFILE_TABLE[CODEC_MPEG4_ASP].unit == RKG_VID_SUB_UNIT_VDPU121 &&
              PROFILE_TABLE[CODEC_VP8].unit == RKG_VID_SUB_UNIT_VDPU121,
              "VDPU121 rows use the shared header's unit number");
static_assert(VideoNodeNameEqual(VIDEO_NODE_NAMES[0].name, RKG_VID_NODE_NAME_STR_VDPU381) &&
              VideoNodeNameEqual(VIDEO_NODE_NAMES[1].name, RKG_VID_NODE_NAME_STR_VDPU981) &&
              VideoNodeNameEqual(VIDEO_NODE_NAMES[2].name, RKG_VID_NODE_NAME_STR_VEPU580) &&
              VideoNodeNameEqual(VIDEO_NODE_NAMES[3].name, RKG_VID_NODE_NAME_STR_VDPU121) &&
              VideoNodeNameEqual(VIDEO_NODE_NAMES[4].name, RKG_VID_NODE_NAME_STR_RKJPEGD) &&
              VIDEO_NODE_NAMES[5].name == 0 &&
              VideoNodeNameEqual(VIDEO_NODE_NAMES[6].name, RKG_VID_NODE_NAME_STR_RGA3),
              "video node names match the shared header (unit 6 has no name)");
static_assert(NODE_ENGINE_TYPE_OTHER == (int)DXGK_ENGINE_TYPE_OTHER &&
              NODE_ENGINE_TYPE_3D == (int)DXGK_ENGINE_TYPE_3D &&
              NODE_ENGINE_TYPE_VIDEO_DECODE == (int)DXGK_ENGINE_TYPE_VIDEO_DECODE &&
              NODE_ENGINE_TYPE_VIDEO_ENCODE == (int)DXGK_ENGINE_TYPE_VIDEO_ENCODE &&
              NODE_ENGINE_TYPE_VIDEO_PROCESSING == (int)DXGK_ENGINE_TYPE_VIDEO_PROCESSING,
              "engine types match the SDK");
static_assert(VIDEO_NODE_QUERY_MAX == 64, "node ordinal limit");

/* 0xE08 的读缓冲按契约头的出参给；版本 2 的五项读数在前 64 字节里。 */
static_assert(sizeof(rkgpu_video_state) >= (size_t)VIDEO_STATE_V2_SIZE,
              "0xE08 buffer holds the version 2 output");

/* ---- 读数的一次性初始化 ---- */

namespace {

CapsGuid
GuidFromDdi(const GUID &g)
{
   CapsGuid out;
   memcpy(&out, &g, sizeof out);
   return out;
}

void
GuidToDdi(const CapsGuid &g, GUID *out)
{
   memcpy(out, &g, sizeof *out);
}

/* GUID 写成完整的 {XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX} 串（38 字符加结尾的
 * 0）；NULL（没有给出加密类型一类的入参）按全 0 的串记，日志里不出现未初始化
 * 字节。 */
void
GuidText(const GUID *g, char *buf, unsigned n)
{
   if (g == NULL) {
      snprintf(buf, n, "%s", "{00000000-0000-0000-0000-000000000000}");
      return;
   }
   snprintf(buf, n, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
            (unsigned)g->Data1, (unsigned)g->Data2, (unsigned)g->Data3,
            g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3],
            g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

const ProfileRow *
RowForGuid(const GUID &guid)
{
   return FindProfile(GuidFromDdi(guid));
}

/* 每行原因只在没报时写一行（汇总行本身一行；被拒的取值再各一行）。
 * 同一原因（入口 + 字段）在同一对象（profile 行）上只写第一次，此后仅计数
 * ：profile 为 NULL、或 GUID 不在表里的入参错按
 * 行号 -1 记；已知 (入口, 字段, 行) 组合有限，用定长表去重，表满后退化为按
 * 调用点采样。 */
void
Reject(const char *entry, const char *field, const CapsGuid *profile, unsigned value)
{
   const ProfileRow *r = profile ? FindProfile(*profile) : NULL;
   const int row = r ? (int)(r - PROFILE_TABLE) : -1;
   struct Slot { const char *entry; const char *field; int row; unsigned count; };
   static Slot slots[48];
   static unsigned general_cnt = 0;
   bool show = false;
   bool placed = false;
   for (unsigned i = 0; i < sizeof slots / sizeof slots[0] && !placed; ++i) {
      if (slots[i].entry == NULL) {
         slots[i].entry = entry;
         slots[i].field = field;
         slots[i].row = row;
         slots[i].count = 1u;
         show = true;
         placed = true;
      } else if (slots[i].row == row &&
                 strcmp(slots[i].entry, entry) == 0 &&
                 strcmp(slots[i].field, field) == 0) {
         show = (++slots[i].count == 1u);
         placed = true;
      }
   }
   if (!placed)
      show = d3d10umd_log_slot(&general_cnt) != 0;
   if (show) {
      DebugPrintf("video: %s REJECT object=video caps field=%s value=%u\n",
                  entry, field, value);
   }
}

/* 带加密类型的解码能力查询答 UNSUPPORTED 的原因行：同一加密类型第一次写全文，
 * 之后仅计数（定长表记已写过的类型；表满后退化为按调用点采样）。profile 与
 * crypto 都写 GUID，便于与探针记录的入参对照。调用方已确认 crypto 不为空。 */
void
LogDecoderCapsCrypto(const GUID &profile, const GUID &crypto)
{
   struct Slot { CapsGuid crypto; unsigned count; bool used; };
   static Slot slots[16];
   static unsigned general_cnt = 0;
   const CapsGuid key = GuidFromDdi(crypto);
   bool show = false;
   bool placed = false;

   for (unsigned i = 0; i < sizeof slots / sizeof slots[0] && !placed; ++i) {
      if (!slots[i].used) {
         slots[i].used = true;
         slots[i].crypto = key;
         slots[i].count = 1u;
         show = true;
         placed = true;
      } else if (GuidEqual(slots[i].crypto, key)) {
         show = (++slots[i].count == 1u);
         placed = true;
      }
   }
   if (!placed)
      show = d3d10umd_log_slot(&general_cnt) != 0;
   if (!show)
      return;

   char profile_text[40];
   char crypto_text[40];

   GuidText(&profile, profile_text, sizeof profile_text);
   GuidText(&crypto, crypto_text, sizeof crypto_text);
   DebugPrintf("video: QueryVideoCapabilities DECODER_CAPS profile=%s crypto=%s "
               "answer=UNSUPPORTED: no hardware content protection\n",
               profile_text, crypto_text);
}

/* 适配器键的一个 REG_DWORD 开关（写法照 Adapter.cpp 的 AdapterQueryFl100Registry：
 * 请求结构接在 D3DDDI_QUERYREGISTRY_INFO 之后多给 8 字节，回执比 4 字节长时
 * 日志能说清"类型不对"）。after_open 恒 true：这条读发生在 CreateDevice 之后。 */
::d3d10umd_policy::RegSwitchRead
ReadAdapterSwitch(Adapter *adapter, const wchar_t *value_name)
{
   struct
   {
      D3DDDI_QUERYREGISTRY_INFO info;
      BYTE extra[8];
   } q;
   D3DDDICB_QUERYADAPTERINFO2 cb;
   ::d3d10umd_policy::RegSwitchQuery in;
   const D3DDDI_ADAPTERCALLBACKS *callbacks =
      adapter ? &adapter->AdapterCallbacks : NULL;

   memset(&q, 0, sizeof q);
   memset(&in, 0, sizeof in);
   in.query_type = (unsigned)D3DDDI_QUERYREGISTRY_ADAPTERKEY;
   in.adapter_query_type = (unsigned)D3DDDI_QUERYADAPTERTYPE_QUERYREGISTRY;
   in.after_open = true;

   if (callbacks == NULL || callbacks->pfnQueryAdapterInfoCb2 == NULL) {
      in.cb_present = false;
      return ::d3d10umd_policy::ParseAdapterRegistrySwitch(in);
   }
   in.cb_present = true;
   q.info.QueryType = D3DDDI_QUERYREGISTRY_ADAPTERKEY;
   q.info.QueryFlags.Value = 0;
   q.info.ValueType = REG_DWORD;
   q.info.PhysicalAdapterIndex = 0;
   memcpy(q.info.ValueName, value_name, (wcslen(value_name) + 1) * sizeof(wchar_t));
   cb.QueryType = D3DDDI_QUERYADAPTERTYPE_QUERYREGISTRY;
   cb.pPrivateDriverData = &q;
   cb.PrivateDriverDataSize = sizeof q;
   in.cb_hr = (long)callbacks->pfnQueryAdapterInfoCb2((HANDLE)adapter->hRTAdapter, &cb);
   in.status = (unsigned)q.info.Status;
   in.size = q.info.OutputValueSize;
   in.dword = q.info.OutputDword;
   return ::d3d10umd_policy::ParseAdapterRegistrySwitch(in);
}

/* 0xE08 VIDEO_STATE：公开级、只读、入参 0 字节、出参版本 1 为 64 字节、版本 2
 * 为 104 字节，非 INPLACE 码（内核把出参写回偏移 32 并回填 args_size）。缓冲按
 * 契约头的版本 2 大小给，回填不少于 64 字节就收下前五项：版本 1 的内核只回填
 * 64 字节，版本与大小是否相符由 VideoCaps.h 的 VideoStateAbiOk 判。读数换成
 * 五项与"通道、信封、回填长度"的门槛、信封头的填写都在公共层（VideoCore.h 的
 * VideoCoreVideoStateRequest、VideoCoreVideoStateReply，D3D9 同一份）；通道用运行时设备回调的 pfnEscapeCb（PresentKit 同一条通道：首参
 * hRTAdapter，D3DDDICB_ESCAPE.hDevice 给建设备时运行时给的句柄），不另写 D3DKMT
 * 调用。读数一律记进 VideoDevice。 */
void
ReadVideoStateEscape(Adapter *adapter, const D3DDDI_DEVICECALLBACKS *callbacks,
                     HANDLE h_rt_device, VideoDevice *vid)
{
   uint64_t buf[VIDEO_CORE_E08_BUF_WORDS];
   D3DDDICB_ESCAPE esc;
   HRESULT hr;

   memset(buf, 0, sizeof buf);
   vid->e08_ok = false;
   vid->e08_nt = 0;
   vid->e08_status = 0;
   vid->e08_backfill = 0;
   if (adapter == NULL || callbacks == NULL || callbacks->pfnEscapeCb == NULL)
      return;

   VideoCoreVideoStateRequest(buf);

   memset(&esc, 0, sizeof esc);
   esc.hDevice = h_rt_device;
   esc.Flags.HardwareAccess = 0;   /* 0xE08 公开级、Level 0 */
   esc.pPrivateDriverData = buf;
   esc.PrivateDriverDataSize = (UINT)sizeof buf;
   esc.hContext = 0;               /* 公开级、只读，不定位到上下文 */

   hr = callbacks->pfnEscapeCb((HANDLE)adapter->hRTAdapter, &esc);

   struct VideoCoreVideoState st;
   VideoCoreVideoStateReply(buf, hr == S_OK ? 0u : (uint32_t)hr, &st);
   vid->e08_ok = st.ok;
   vid->e08_nt = st.nt;
   vid->e08_status = st.status;
   vid->e08_backfill = st.backfill;
   vid->e08_size = st.state.Size;
   vid->e08_version = st.state.Version;
   vid->e08_nodes = st.state.Nodes;
   vid->e08_video_enable = st.state.VideoEnable;
   vid->e08_running = st.state.Running;
}

/* 适配器上记着的节点映射（Adapter.cpp 打开适配器时查好）；没有适配器时全 0。 */
VideoNodeMap
NodeMapOf(const Adapter *adapter)
{
   VideoNodeMap m = VideoNodeMapEmpty();
   static_assert(sizeof adapter->video_node_ordinal / sizeof adapter->video_node_ordinal[0] ==
                    (size_t)VIDEO_UNIT_COUNT,
                 "one ordinal per video unit");
   if (adapter != NULL && adapter->video_nodes_read)
      for (int u = 0; u < VIDEO_UNIT_COUNT; ++u)
         m.ordinal[u] = adapter->video_node_ordinal[u];
   return m;
}

/* 每个设备第一次查询写一行汇总（限频：每设备恒一次，不进 log_slot）。
 * 0xE08 读不到时读数按 0 写，另带 NT 码与信封 status 两个原值。行的拼法在公共层
 * （VideoCore.h 的 VideoCoreCapsLists、VideoCoreCapsSummaryLine），与 D3D9 同一份。 */
void
LogCapsSummary(VideoDevice *vid, const ProfilePlan &plan)
{
   char reported[256];
   /* 18 行都写最长的原因短词时列表长 629 字符（1,024 字节放得下）；整行按两个
    * 列表的容量加固定字段（约 370 字符）给。 */
   char unreported[1024];
   char line[1600];
   char node_map[256];

   VideoCoreCapsLists(plan, reported, sizeof reported, unreported,
                      sizeof unreported);
   /* 节点映射：没报的行写 node-unavailable 时，看映射与 video-enable、running 两个
    * 读数就知道是哪个单元没有节点、或是哪一项不满足。 */
   const Adapter *adapter = vid->adapter;
   VideoNodeMapText(node_map, sizeof node_map,
                    adapter != NULL && adapter->video_nodes_read, NodeMapOf(adapter),
                    adapter ? adapter->video_nodes_queried : 0u,
                    adapter ? adapter->video_nodes_stop_nt : 0u,
                    adapter ? adapter->video_nodes_why : "no adapter");
   VideoCoreCapsSummary s;
   memset(&s, 0, sizeof s);
   s.h264_switch = SwitchKindText(vid->sw_h264_kind);
   s.h264_value = (unsigned)vid->sw_h264_value;
   s.hevc_switch = SwitchKindText(vid->sw_hevc_kind);
   s.hevc_value = (unsigned)vid->sw_hevc_value;
   s.e08_ok = vid->e08_ok;
   s.e08_nt = (unsigned)vid->e08_nt;
   s.e08_status = (unsigned)vid->e08_status;
   s.size = (unsigned)vid->e08_size;
   s.version = (unsigned)vid->e08_version;
   s.nodes = (unsigned)vid->e08_nodes;
   s.video_enable = (unsigned)vid->e08_video_enable;
   s.running = (unsigned)vid->e08_running;
   s.node_map = node_map;
   s.reported = reported;
   s.not_reported = unreported;
   VideoCoreCapsSummaryLine(s, line, sizeof line);
   /* 视频处理开关一项追加在行尾（读到 DWORD 时另带取值）。 */
   VpHwSummaryAppend(line, sizeof line, vid->vp_hw_kind, vid->vp_hw_value);
   DebugPrintf("%s\n", line);
}

VideoDevice *
VideoOf(D3D10DDI_HDEVICE hDevice, const char *entry)
{
   Device *pDevice = CastDevice(hDevice);

   if (pDevice == NULL || pDevice->video == NULL) {
      Reject(entry, "device-video", NULL, 0u);
      return NULL;
   }
   return pDevice->video;
}

/* 入口用：第一次使用时读开关与 0xE08（每设备一次）、现算计划、写一行汇总
 * （每设备一次），之后每次调用从 vid 上记着的读数重新算出同一份计划。设备不对
 * 返回 false（调用方按"不报"处理，VideoOf 已写原因）。计划不进缓存：读数已记在
 * vid，BuildProfilePlan 每次现算得到同一份，地址复用也不会取到旧设备的计划。 */
bool
InitPlanFor(VideoDevice *vid, ProfilePlan *out)
{
   ::d3d10umd_policy::RegSwitchRead h264, hevc;
   VideoState state;

   if (!vid->caps_init_done) {
      h264 = ReadAdapterSwitch(vid->adapter, L"VideoDecodeH264");
      hevc = ReadAdapterSwitch(vid->adapter, L"VideoDecodeHevc");
      vid->sw_h264_kind = SwitchKindFromRead(h264);
      vid->sw_hevc_kind = SwitchKindFromRead(hevc);
      vid->sw_h264_value = SwitchValueFromKind(vid->sw_h264_kind, h264.dword);
      vid->sw_hevc_value = SwitchValueFromKind(vid->sw_hevc_kind, hevc.dword);
      /* 视频处理开关 VideoVpHw 与上面两个同一次读：分流对应用不可见、能力答复
       * 不变，只有读到 0 时才关（VpHwAllowed）。 */
      ::d3d10umd_policy::RegSwitchRead vphw =
         ReadAdapterSwitch(vid->adapter, L"VideoVpHw");
      vid->vp_hw_kind = SwitchKindFromRead(vphw);
      vid->vp_hw_value = SwitchValueFromKind(vid->vp_hw_kind, vphw.dword);
      ReadVideoStateEscape(vid->adapter,
                           vid->device ? &vid->device->KTCallbacks : NULL,
                           vid->device ? (HANDLE)vid->device->hDevice : NULL,
                           vid);
      vid->caps_init_done = true;
   }

   state = VideoStateFromE08(vid->e08_ok, vid->e08_size, vid->e08_version,
                             vid->e08_nodes, vid->e08_video_enable,
                             vid->e08_running, vid->e08_backfill);
   ProfilePlan plan = BuildProfilePlan(SwitchPresentFromKind(vid->sw_h264_kind),
                                       vid->sw_h264_value,
                                       SwitchPresentFromKind(vid->sw_hevc_kind),
                                       vid->sw_hevc_value, state,
                                       NodeMapOf(vid->adapter));

   /* 汇总行每设备恒一次：InterlockedExchange 定一个写的人，之后重算不再进这里。 */
   if (InterlockedExchange(&vid->caps_summary_flag, 1L) == 0L)
      LogCapsSummary(vid, plan);

   *out = plan;
   return true;
}

bool
InitPlan(D3D10DDI_HDEVICE hDevice, const char *entry, ProfilePlan *out)
{
   VideoDevice *vid = VideoOf(hDevice, entry);
   if (vid == NULL)
      return false;
   return InitPlanFor(vid, out);
}

} /* anonymous namespace */

/* 建解码器与建输出视图（VideoDecoder.cpp）用的计划：与九个能力入口同一份读数与
 * 同一条判定（InitPlanFor），不在别处另从读数构造 VideoState。设备没有视频对象时
 * 返回 false。 */
bool
VideoCapsPlanFor(VideoDevice *vid, ProfilePlan *out)
{
   if (vid == NULL)
      return false;
   return InitPlanFor(vid, out);
}

/* CheckFormatSupport 的 DECODER_OUTPUT 位只在本设备至少报一个解码 profile 时报
 * （Device.cpp 调）：视频节点不可用时运行时与应用不应把 NV12 当解码输出格式。
 * 设备没有视频对象（软件屏、接口低于 11.1）时返回 false。读数与汇总行与九个能力
 * 入口同一份（第一次调用时读开关与 0xE08）。 */
bool
VideoCapsDecodeProfileReported(Device *pDevice)
{
   if (pDevice == NULL || pDevice->video == NULL)
      return false;
   ProfilePlan plan;
   if (!InitPlanFor(pDevice->video, &plan))
      return false;
   return ProfileCount(plan) != 0u;
}

/* CheckFormatSupport 的 YUY2 DECODER_OUTPUT 位只在本设备至少报一个收 YUY2 输出的
 * 解码 profile（JPEG 4:2:2 两行）时报（Device.cpp 调）：JPEG 解码不可用（rkjpegd
 * 节点不在）时应用不应把 YUY2 当解码输出格式。设备没有视频对象（软件屏、接口低
 * 于 11.1）时返回 false。读数与汇总行与九个能力入口同一份（第一次调用时读开关与
 * 0xE08）。 */
bool
VideoCapsYuy2ProfileReported(Device *pDevice)
{
   if (pDevice == NULL || pDevice->video == NULL)
      return false;
   ProfilePlan plan;
   if (!InitPlanFor(pDevice->video, &plan))
      return false;
   return Yuy2ProfileReported(plan);
}

/* ---- 11.1 的七个能力入口 + 2.0 的 QueryVideoCapabilities ---- */

VOID APIENTRY
VideoCapsGetProfileCount(D3D10DDI_HDEVICE hDevice, UINT *pCount)
{
   LOG_ENTRYPOINT();
   if (pCount == NULL) {
      Reject("GetVideoDecoderProfileCount", "pCount", NULL, 0u);
      return;
   }
   ProfilePlan plan;
   *pCount = InitPlan(hDevice, "GetVideoDecoderProfileCount", &plan)
                ? ProfileCount(plan)
                : 0u;
}

VOID APIENTRY
VideoCapsGetProfile(D3D10DDI_HDEVICE hDevice, UINT Index, GUID *pGuid)
{
   LOG_ENTRYPOINT();
   if (pGuid == NULL) {
      Reject("GetVideoDecoderProfile", "pGuid", NULL, 0u);
      return;
   }
   ProfilePlan plan;
   const bool ok = InitPlan(hDevice, "GetVideoDecoderProfile", &plan);
   const CapsGuid *g = ok ? ProfileAt(plan, Index) : NULL;
   if (g == NULL) {
      Reject("GetVideoDecoderProfile", "Index", NULL, Index);
      memset(pGuid, 0, sizeof *pGuid); /* 越界不写出半截 GUID */
      return;
   }
   GuidToDdi(*g, pGuid);
}

VOID APIENTRY
VideoCapsCheckDecoderFormat(D3D10DDI_HDEVICE hDevice, CONST GUID *pGuid,
                            DXGI_FORMAT Format, BOOL *pSupported)
{
   LOG_ENTRYPOINT();
   if (pGuid == NULL || pSupported == NULL) {
      Reject("CheckVideoDecoderFormat", pGuid == NULL ? "pGuid" : "pSupported",
             NULL, 0u);
      return;
   }
   *pSupported = FALSE;
   ProfilePlan plan;
   if (!InitPlan(hDevice, "CheckVideoDecoderFormat", &plan))
      return;
   const ProfileRow *row = RowForGuid(*pGuid);
   if (row == NULL) {
      Reject("CheckVideoDecoderFormat", "profile-not-in-table", NULL, 0u);
      return;
   }
   for (uint32_t i = 0; i < plan.reportedCount; ++i) {
      if (GuidEqual(plan.reportedGuids[i], row->guid) &&
          ProfileAcceptsOutput(*row, (uint32_t)Format)) {
         *pSupported = TRUE;
         return;
      }
   }
   /* 没报的行（库未就绪 / 输出未就绪 / 节点不可用 / 开关关）与输出格式不符
    * 都答不支持；原因已经在每设备一次的汇总行里。 */
   Reject("CheckVideoDecoderFormat", "not-reported", &row->guid, (unsigned)Format);
}

VOID APIENTRY
VideoCapsConfigCount(D3D10DDI_HDEVICE hDevice,
                     CONST D3D11_1DDI_VIDEO_DECODER_DESC *pDesc, UINT *pCount)
{
   LOG_ENTRYPOINT();
   if (pDesc == NULL || pCount == NULL) {
      Reject("GetVideoDecoderConfigCount", pDesc == NULL ? "pDesc" : "pCount",
             NULL, 0u);
      return;
   }
   *pCount = 0u;
   ProfilePlan plan;
   if (!InitPlan(hDevice, "GetVideoDecoderConfigCount", &plan))
      return;
   const CapsGuid g = GuidFromDdi(pDesc->Guid);
   *pCount = DecoderConfigCount(g, plan);
   if (*pCount == 0u)
      Reject("GetVideoDecoderConfigCount", "profile-not-reported", &g, 0u);
}

VOID APIENTRY
VideoCapsGetConfig(D3D10DDI_HDEVICE hDevice,
                   CONST D3D11_1DDI_VIDEO_DECODER_DESC *pDesc, UINT Index,
                   D3D11_1DDI_VIDEO_DECODER_CONFIG *pConfig)
{
   LOG_ENTRYPOINT();
   if (pDesc == NULL || pConfig == NULL) {
      Reject("GetVideoDecoderConfig", pDesc == NULL ? "pDesc" : "pConfig", NULL, 0u);
      return;
   }
   memset(pConfig, 0, sizeof *pConfig);
   ProfilePlan plan;
   if (!InitPlan(hDevice, "GetVideoDecoderConfig", &plan))
      return;
   const CapsGuid g = GuidFromDdi(pDesc->Guid);
   if (DecoderConfigCount(g, plan) == 0u || Index != 0u) {
      Reject("GetVideoDecoderConfig", Index != 0u ? "Index" : "profile-not-reported",
             &g, Index);
      return;
   }
   const DecoderConfigSpec spec = DecoderConfigSpecForProfile(g, plan);
   GuidToDdi(spec.guidConfigBitstreamEncryption, &pConfig->guidConfigBitstreamEncryption);
   GuidToDdi(spec.guidConfigMBcontrolEncryption, &pConfig->guidConfigMBcontrolEncryption);
   GuidToDdi(spec.guidConfigResidDiffEncryption, &pConfig->guidConfigResidDiffEncryption);
   pConfig->ConfigBitstreamRaw = spec.configBitstreamRaw;
}

VOID APIENTRY
VideoCapsBufferTypeCount(D3D10DDI_HDEVICE hDevice,
                         CONST D3D11_1DDI_VIDEO_DECODER_DESC *pDesc, UINT *pCount)
{
   LOG_ENTRYPOINT();
   if (pDesc == NULL || pCount == NULL) {
      Reject("GetVideoDecoderBufferTypeCount",
             pDesc == NULL ? "pDesc" : "pCount", NULL, 0u);
      return;
   }
   *pCount = 0u;
   ProfilePlan plan;
   if (!InitPlan(hDevice, "GetVideoDecoderBufferTypeCount", &plan))
      return;
   const ProfileRow *row = RowForGuid(pDesc->Guid);
   if (row != NULL && DecoderConfigCount(row->guid, plan) == 1u) {
      *pCount = DecoderBufferTypeCountForCodec(row->codec);
      if (*pCount == 0u)
         Reject("GetVideoDecoderBufferTypeCount", "codec-no-buffer-info",
                &row->guid, (unsigned)row->codec);
   }
}

VOID APIENTRY
VideoCapsGetBufferInfo(D3D10DDI_HDEVICE hDevice,
                       CONST D3D11_1DDI_VIDEO_DECODER_DESC *pDesc, UINT Index,
                       D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *pBufferInfo)
{
   LOG_ENTRYPOINT();
   if (pDesc == NULL || pBufferInfo == NULL) {
      Reject("GetVideoDecoderBufferInfo",
             pDesc == NULL ? "pDesc" : "pBufferInfo", NULL, 0u);
      return;
   }
   memset(pBufferInfo, 0, sizeof *pBufferInfo);
   ProfilePlan plan;
   if (!InitPlan(hDevice, "GetVideoDecoderBufferInfo", &plan))
      return;
   const ProfileRow *row = RowForGuid(pDesc->Guid);
   if (row == NULL) {
      Reject("GetVideoDecoderBufferInfo", "profile-not-in-table", NULL, Index);
      return;
   }
   if (DecoderConfigCount(row->guid, plan) == 0u) {
      Reject("GetVideoDecoderBufferInfo", "profile-not-reported", &row->guid, Index);
      return;
   }
   if (DecoderBufferTypeCountForCodec(row->codec) == 0u) {
      Reject("GetVideoDecoderBufferInfo", "codec-no-buffer-info", &row->guid, Index);
      return;
   }
   const BufferInfo info =
      DecoderBufferInfo(row->codec, Index, pDesc->SampleWidth, pDesc->SampleHeight);
   if (info.type == 0u) {
      Reject("GetVideoDecoderBufferInfo", "Index", &row->guid, Index);
      return;
   }
   pBufferInfo->Type = (D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE)info.type;
   pBufferInfo->Size = info.size;
   pBufferInfo->Usage = info.usage;
}

VOID APIENTRY
VideoCapsQueryVideoCapabilities(D3D10DDI_HDEVICE hDevice,
                                D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY QueryType,
                                UINT DataSize, VOID *pData)
{
   LOG_ENTRYPOINT();
   if (pData == NULL) {
      Reject("QueryVideoCapabilities", "pData", NULL, 0u);
      return;
   }
   ProfilePlan plan;
   if (!InitPlan(hDevice, "QueryVideoCapabilities", &plan))
      return;

   /* 按查询类型逐值分派（VideoCaps.h 的 QueryAnswerOf）。每种结构先核
    * DataSize 放得下，再写它的输出字段。 */
   switch (QueryAnswerOf((uint32_t)QueryType)) {
   case QUERY_ANSWER_DECODER_CAPS: {
      /* QUERY_DECODER_CAPS：先核 DataSize（现行），再判加密类型（本驱动没有
       * 硬件内容保护，带加密类型答不支持），最后照 VideoCaps.h 答尺寸、像素率
       * 与没报的 profile。 */
      if (DataSize < sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS)) {
         Reject("QueryVideoCapabilities", "DataSize", NULL, DataSize);
         return;
      }
      D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS *caps =
         (D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS *)pData;
      /* 本驱动没有硬件内容保护：pCryptoType 不为空且不是 DXVA_NoEncrypt 时
       * 答不支持，不再看 profile 与尺寸（判定在 VideoCaps.h 的
       * DecoderCapsCryptoAllowed）。 */
      if (!DecoderCapsCryptoAllowed(caps->pCryptoType != NULL,
                                    (const uint8_t *)caps->pCryptoType)) {
         caps->Caps = CAPS_UNSUPPORTED;
         LogDecoderCapsCrypto(caps->DecodeProfile, *caps->pCryptoType);
         return;
      }
      Rational rate;
      rate.numerator = caps->FrameRate.Numerator;
      rate.denominator = caps->FrameRate.Denominator;
      const ProfileRow *row = RowForGuid(caps->DecodeProfile);
      const uint32_t answer =
         row == NULL || DecoderConfigCount(row->guid, plan) == 0u
            ? CAPS_UNSUPPORTED
            : DecoderCapsForProfile(row->codec, caps->SampleWidth,
                                    caps->SampleHeight, rate);
      caps->Caps = answer;
      return;
   }
   case QUERY_ANSWER_NOT_SUPPORTED:
      if (QueryType == D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLING) {
         if (DataSize < sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING)) {
            Reject("QueryVideoCapabilities", "DataSize", NULL, DataSize);
            return;
         }
         D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING *d =
            (D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING *)pData;
         d->Supported = FALSE;
         d->RealTime = FALSE;
         return;
      }
      if (DataSize <
          sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT)) {
         Reject("QueryVideoCapabilities", "DataSize", NULL, DataSize);
         return;
      }
      ((D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT *)pData)
         ->Supported = FALSE;
      return;
   case QUERY_ANSWER_NO_DOWNSAMPLE: {
      if (DataSize <
          sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_RECOMMEND_DECODER_DOWNSAMPLING)) {
         Reject("QueryVideoCapabilities", "DataSize", NULL, DataSize);
         return;
      }
      D3DWDDM2_0DDI_VIDEO_CAPABILITY_RECOMMEND_DECODER_DOWNSAMPLING *r =
         (D3DWDDM2_0DDI_VIDEO_CAPABILITY_RECOMMEND_DECODER_DOWNSAMPLING *)pData;
      if (r->pOutputDesc == NULL || r->pInputDesc == NULL) {
         Reject("QueryVideoCapabilities", "pOutputDesc", NULL,
                r->pOutputDesc == NULL ? 0u : 1u);
         return;
      }
      *r->pOutputDesc = *r->pInputDesc;
      r->OutputColorSpace = r->InputColorSpace;
      return;
   }
   case QUERY_ANSWER_NO_HISTOGRAM: {
      if (DataSize < sizeof(D3DWDDM2_4DDI_VIDEO_CAPABILITY_DECODER_HISTOGRAM)) {
         Reject("QueryVideoCapabilities", "DataSize", NULL, DataSize);
         return;
      }
      D3DWDDM2_4DDI_VIDEO_CAPABILITY_DECODER_HISTOGRAM *h =
         (D3DWDDM2_4DDI_VIDEO_CAPABILITY_DECODER_HISTOGRAM *)pData;
      h->Components = D3DWDDM2_4DDI_VIDEO_DECODER_HISTOGRAM_COMPONENT_FLAG_NONE;
      h->BinCount = 0;
      h->CounterBitDepth = 0;
      return;
   }
   case QUERY_ANSWER_UNKNOWN:
   default:
      Reject("QueryVideoCapabilities", "QueryType", NULL, (unsigned)QueryType);
      return;
   }
}
