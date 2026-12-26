/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9VideoCaps.cpp --
 *    D3D9 视频类能力的适配器层读数：D3D9Video.h 的 D3D9VideoCapsAcquire、
 *    D3D9VideoCapsRelease 与 D3D9VideoProfilePlanOf 三个入口，以及它们独用的
 *    D3DKMT 导出、适配器枚举、专利开关、0xE08 读数与按适配器的槽位。
 *
 *    本文件只依赖视频一侧与公共层，不依赖建设备的代码：解码一侧
 *    （D3D9VideoDecode.cpp 的 D3D9CreateDecodeDevice）调用这里的入口时，链接不会
 *    因此带进 D3D9Adapter.cpp 与它引用的屏幕创建函数。视频类能力查询的回答
 *    （pfnGetCaps 的视频类型）与关适配器（pfnCloseAdapter）仍在 D3D9Adapter.cpp，
 *    经 D3D9Video.h 的声明调用本文件的入口。
 *
 *    纯逻辑在 D3D9VideoCaps.h（开关回执的归类）与公共层 VideoCaps.h（能力门槛、
 *    节点映射）、VideoCore.h（0xE08 的信封与汇总行的拼法）；本文件只做系统调用、
 *    记数与写日志。
 * 文档：VID-D9V-DEC
 */

#include "D3D9Private.h"

/* d3dkmthk.h 的 D3DKMT 枚举、查询与转义；主仓库共享头 rk3588gpu_wddm.h 的转义码
 * （driver/ 在 meson 的 include 路径里）。 */
#include <d3dkmthk.h>

#include "rk3588gpu_wddm.h"

#include "D3D9Video.h"
#include "D3D9VideoCaps.h"
#include "Debug.h"
#include "UmdPolicy.h"
#include "VideoCore.h"
#include "VideoCapsWire.h"   /* 开关读数 → 种类（SwitchKindFromRead） */
/* 一次适配器读数（与 Adapter.cpp 同一份）。它不自带依赖，要排在 UmdPolicy.h 与
 * VideoCore.h（经它取到 VideoCaps.h）之后。 */
#include "AdapterPvQuery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ------------------------------------------------------------------ */
/* 视频类能力的适配器层读数（D3D9Video.h 的两个入口）                   */
/*                                                                    */
/*   视频类能力经适配器的 pfnGetCaps 查询，入参没有设备，查询也早于建设   */
/*   备（运行时先问能力再建 HAL 设备）。适配器的回调表只有适配器信息与    */
/*   多重采样两个成员，没有转义；因此本层自己做四件只读的事：            */
/*     · 按 QKGR 枚举出本 GPU 的 D3DKMT 适配器句柄（认法与 Adapter.cpp   */
/*       的半虚拟化识别同一处：UmdPolicy.h 的 ClassifyPvAdapterEntry）； */
/*     · 在它上面查节点元数据，按名字记下各视频单元的节点序（节点映射，   */
/*       AdapterPvQuery.h 的 AdapterPvQueryNodes，与 D3D11 一侧同一份）；  */
/*     · 在它上面读三个开关（两个专利开关与视频处理的 VideoVpHw；适配器键   */
/*       的 REG_DWORD，与 D3D11 一侧同一个键、同一个值名、同一个解析）；     */
/*     · 在它上面读一次 0xE08 VIDEO_STATE（公开级、只读、不传设备句柄）。*/
/*   读到的数按适配器记一份，第一次查询视频类型时读一次、写一行汇总；     */
/*   报不报某个解码 profile 由公共层 VideoCaps.h 的门槛判，本层不另判。   */
/* ------------------------------------------------------------------ */

/* gdi32 的四个导出按名字取：本库的 D3DKMT.cpp 把同名导出做成桩、无条件编译并
 * link_whole，静态引用会落到桩上（与 Adapter.cpp 取那三个导出同一个做法）。
 * 只取一次，缺哪个都把名字写进 *missing。 */
struct D3D9VideoKmt
{
   PFND3DKMT_ENUMADAPTERS2 enum_adapters2;
   PFND3DKMT_QUERYADAPTERINFO query_adapter_info;
   PFND3DKMT_ESCAPE escape;
   PFND3DKMT_CLOSEADAPTER close_adapter;
};

static bool
D3D9VideoKmtResolve(D3D9VideoKmt *out, const char **missing)
{
   static int state = -1;   /* -1 = 未取；0 = 缺导出；1 = 齐了 */
   static D3D9VideoKmt fns;
   static const char *missing_name = NULL;

   if (state < 0) {
      HMODULE gdi = GetModuleHandleA("gdi32.dll");

      if (!gdi)
         gdi = LoadLibraryA("gdi32.dll");
      memset(&fns, 0, sizeof fns);
      if (gdi) {
         fns.enum_adapters2 = (PFND3DKMT_ENUMADAPTERS2)(void *)
            GetProcAddress(gdi, "D3DKMTEnumAdapters2");
         fns.query_adapter_info = (PFND3DKMT_QUERYADAPTERINFO)(void *)
            GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
         fns.escape = (PFND3DKMT_ESCAPE)(void *)
            GetProcAddress(gdi, "D3DKMTEscape");
         fns.close_adapter = (PFND3DKMT_CLOSEADAPTER)(void *)
            GetProcAddress(gdi, "D3DKMTCloseAdapter");
      }
      if (!fns.enum_adapters2)
         missing_name = "D3DKMTEnumAdapters2";
      else if (!fns.query_adapter_info)
         missing_name = "D3DKMTQueryAdapterInfo";
      else if (!fns.escape)
         missing_name = "D3DKMTEscape";
      else if (!fns.close_adapter)
         missing_name = "D3DKMTCloseAdapter";
      state = missing_name ? 0 : 1;
   }
   if (out)
      *out = fns;
   if (missing)
      *missing = missing_name;
   return state == 1;
}

/* 枚举所有适配器，取本驱动的渲染侧，回它已经打开的句柄（调用方用完关）。没有时
 * 返回 0，原因写进 why。want 是运行时打开的那台适配器的 LUID：读到时只取 LUID 相同
 * 的一台；没读到时按枚举次序取第一条本驱动的渲染侧（显示侧与间接显示设备跳过），
 * 多台本驱动的适配器时可能不是运行时打开的那一台（见 AdapterPvQuery.h 的
 * AdapterPvLuid 与 AdapterPvPickIndex）。 */
static D3DKMT_HANDLE
D3D9VideoFindAdapter(const D3D9VideoKmt &fns, const AdapterPvLuid &want,
                     unsigned *luid_high, unsigned *luid_low, char *why,
                     size_t why_size)
{
   D3DKMT_ENUMADAPTERS2 e;
   D3DKMT_ADAPTERINFO *list;
   NTSTATUS nt;
   d3d10umd_policy::PvAdapterEntry *entries;
   D3DKMT_HANDLE found = 0;
   unsigned i, pick = ~0u;

   *luid_high = 0;
   *luid_low = 0;
   memset(&e, 0, sizeof e);
   nt = fns.enum_adapters2(&e);
   /* 第一次给 0 项时内核返回 BUFFER_TOO_SMALL（0xC0000023 / 0x80000005） */
   if ((nt != 0 && nt != (NTSTATUS)0xC0000023L && nt != (NTSTATUS)0x80000005L) ||
       e.NumAdapters == 0) {
      snprintf(why, why_size, "D3DKMTEnumAdapters2 nt=0x%08lx adapters=%lu",
               (unsigned long)nt, (unsigned long)e.NumAdapters);
      return 0;
   }
   list = (D3DKMT_ADAPTERINFO *)calloc(e.NumAdapters, sizeof *list);
   if (!list) {
      snprintf(why, why_size, "no memory for a list of %lu adapters",
               (unsigned long)e.NumAdapters);
      return 0;
   }
   e.pAdapters = list;
   nt = fns.enum_adapters2(&e);
   if (nt != 0 || e.NumAdapters == 0) {
      snprintf(why, why_size, "D3DKMTEnumAdapters2 (second call) nt=0x%08lx "
               "adapters=%lu", (unsigned long)nt, (unsigned long)e.NumAdapters);
      free(list);
      return 0;
   }

   entries = (d3d10umd_policy::PvAdapterEntry *)calloc(e.NumAdapters, sizeof *entries);
   if (entries) {
      /* 先读全部项，再按纯函数 AdapterPvPickIndex 取一台（判定只在那一处）。 */
      for (i = 0; i < e.NumAdapters; i++) {
         AdapterPvQueryEntry(fns.query_adapter_info, list[i].hAdapter,
                             (unsigned)list[i].AdapterLuid.HighPart,
                             (unsigned)list[i].AdapterLuid.LowPart,
                             (unsigned)list[i].NumOfSources, &entries[i]);
      }
      pick = AdapterPvPickIndex(entries, e.NumAdapters, want);
      if (pick < e.NumAdapters) {
         found = list[pick].hAdapter;
         *luid_high = entries[pick].luid_high;
         *luid_low = entries[pick].luid_low;
      }
      free(entries);
   }
   /* 取中的一只留给调用方用完再关，其余照关。 */
   for (i = 0; i < e.NumAdapters; i++) {
      D3DKMT_CLOSEADAPTER c;

      if (i == pick)
         continue;
      memset(&c, 0, sizeof c);
      c.hAdapter = list[i].hAdapter;
      fns.close_adapter(&c);
   }
   free(list);
   if (!entries) {
      snprintf(why, why_size, "no memory for %lu adapter entries",
               (unsigned long)e.NumAdapters);
      return 0;
   }
   if (found == 0 && want.valid)
      snprintf(why, why_size, "no adapter answers QKGR with a render side and "
               "luid=%08x:%08x (adapters=%lu)", want.high, want.low,
               (unsigned long)e.NumAdapters);
   else if (found == 0)
      snprintf(why, why_size, "no adapter answers QKGR with a render side "
               "(adapters=%lu)", (unsigned long)e.NumAdapters);
   return found;
}

/* 一次适配器键的 REG_DWORD 查询。键与值名、解析都与 D3D11 一侧相同
 * （UmdPolicy.h 的 ParseAdapterRegistrySwitch）：D3D9 在 WDDM1_3 档编，
 * D3DDDI_ADAPTERCALLBACKS 里没有 pfnQueryAdapterInfoCb2（那个成员随 WDDM2_4
 * 档编进来），同一件事走内核的适配器键查询（KMTQAITYPE_QUERYREGISTRY），句柄
 * 就是上一节枚举到的那一个。返回值 NTSTATUS 与回执的换算在
 * win32_umd_common/UmdAdapterRules.h 的 RegSwitchReadFromKmt（回执状态、键里没有值 0xC0000034
 * 与类型不符 0xC000000D 的归类都在那一处，本函数只送查询）。 */
static d3d10umd_policy::RegSwitchRead
D3D9VideoRegSwitch(const D3D9VideoKmt &fns, D3DKMT_HANDLE hAdapter,
                   const WCHAR *value_name)
{
   /* 回执接在 D3DDDI_QUERYREGISTRY_INFO 之后：联合体自带 8 字节，再多给 8 字节，
    * 比 4 字节长的值也能读到实际长度（写法同 Adapter.cpp 的注册表查询）。 */
   struct
   {
      D3DDDI_QUERYREGISTRY_INFO info;
      BYTE extra[8];
   } q;
   D3DKMT_QUERYADAPTERINFO query;
   NTSTATUS nt;

   memset(&q, 0, sizeof q);
   q.info.QueryType =
      (D3DDDI_QUERYREGISTRY_TYPE)d3d10umd_policy::QUERY_REG_TYPE_ADAPTERKEY;
   q.info.QueryFlags.Value = 0;
   q.info.ValueType = REG_DWORD;
   q.info.PhysicalAdapterIndex = 0;
   memcpy(q.info.ValueName, value_name,
          (wcslen(value_name) + 1) * sizeof(WCHAR));

   memset(&query, 0, sizeof query);
   query.hAdapter = hAdapter;
   query.Type = KMTQAITYPE_QUERYREGISTRY;
   query.pPrivateDriverData = &q;
   query.PrivateDriverDataSize = sizeof q;
   nt = fns.query_adapter_info(&query);

   return d3d10umd_d9vcaps::RegSwitchReadFromKmt((long)nt,
                                                 (unsigned)q.info.Status,
                                                 q.info.OutputValueSize,
                                                 q.info.OutputDword);
}

/* 一次 0xE08 读数。信封头的填写、出参的位置与"通道、信封、回填长度"的门槛在
 * 公共层（VideoCore.h 的 VideoCoreVideoStateRequest、VideoCoreVideoStateReply，
 * D3D11 同一份）；本侧只走 D3DKMTEscape，不传设备句柄（不带 DEVICE 与 ADMIN
 * 属性的码）。 */
static void
D3D9VideoReadState(const D3D9VideoKmt &fns, D3DKMT_HANDLE hAdapter,
                   D3D9VideoCaps *caps, char *why, size_t why_size)
{
   uint64_t buf[VIDEO_CORE_E08_BUF_WORDS];
   D3DKMT_ESCAPE esc;
   struct VideoCoreVideoState st;
   NTSTATUS nt;

   caps->e08_ok = false;
   caps->e08_nt = 0;
   caps->e08_status = 0;
   caps->e08_backfill = 0;
   caps->e08_size = 0;
   caps->e08_version = 0;
   caps->e08_nodes = 0;
   caps->e08_video_enable = 0;
   caps->e08_running = 0;

   VideoCoreVideoStateRequest(buf);

   memset(&esc, 0, sizeof esc);
   esc.hAdapter = hAdapter;
   esc.hDevice = 0;
   esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   esc.Flags.Value = 0;
   esc.pPrivateDriverData = buf;
   esc.PrivateDriverDataSize = (UINT)sizeof buf;
   esc.hContext = 0;

   nt = fns.escape(&esc);
   if ((uint32_t)nt != 0) {
      caps->e08_nt = (uint32_t)nt;
      snprintf(why, why_size, "D3DKMTEscape code=0x%04x nt=0x%08x",
               (unsigned)RKGPU_ESC_VIDEO_STATE, (unsigned)(uint32_t)nt);
      return;
   }

   VideoCoreVideoStateReply(buf, 0u, &st);
   caps->e08_ok = st.ok;
   caps->e08_nt = st.nt;
   caps->e08_status = st.status;
   caps->e08_backfill = st.backfill;
   caps->e08_size = st.state.Size;
   caps->e08_version = st.state.Version;
   caps->e08_nodes = st.state.Nodes;
   caps->e08_video_enable = st.state.VideoEnable;
   caps->e08_running = st.state.Running;
   if (!st.ok)
      snprintf(why, why_size, "envelope status=0x%08x backfill=%u expected-at-"
               "least=%u", (unsigned)st.status, (unsigned)st.backfill,
               (unsigned)d3d10umd_vidcaps::VIDEO_STATE_V1_SIZE);
}

/* 每个进程最多记住 D3D9_VIDEO_CAPS_SLOTS 台适配器的读数（见 D3D9Video.h）。
 * 槽位按运行时的适配器句柄认：一台适配器一个槽位，关适配器时释放。 */
static D3D9VideoCaps g_d3d9_video_caps[D3D9_VIDEO_CAPS_SLOTS];
static SRWLOCK g_d3d9_video_caps_lock = SRWLOCK_INIT;

/* 读数各步的原因（D3D9VideoLogOncef 的 reason），各写第一次：槽位满、读不到与
 * 三个开关的第一次读是五件不同的事，共用一位时后到的那条一行也不写。开关几位
 * 成功也写一行：nt 与回执原值只在行里，开发板看它核对归类。 */
enum VideoStateLogReason {
   STATE_LOG_NO_SLOT = 0,     /* 四个槽位都被别的适配器占着 */
   STATE_LOG_READ,            /* 枚举、开关或 0xE08 读不到 */
   STATE_LOG_REG_H264,        /* VideoDecodeH264 第一次读（读到也写一行） */
   STATE_LOG_REG_HEVC,        /* VideoDecodeHevc 第一次读（读到也写一行） */
   STATE_LOG_REG_VPHW,        /* VideoVpHw 第一次读（读到也写一行） */
   STATE_LOG_COUNT
};
static volatile LONG
   g_d3d9_video_state_refused[D3D9_VIDEO_LOG_WORDS(STATE_LOG_COUNT)];

/* 一次开关读数的一行（每个值第一次读时写，读到值也写）：值名、适配器 LUID、
 * 调用的接口与 D3DKMT 的 nt、回执的 status/size/dword 原值、汇总行的种类短词。
 * nt 与回执原值只在行里，开发板看它核对归类（键里没有值 0xC0000034 → missing、
 * 类型不符 0xC000000D → wrong-type）。没读到值（missing、wrong-type、
 * call-failed、bad-status）按拒绝写（带 WARNING 前缀），读到（on、off-value）
 * 按回答写。 */
static void
D3D9VideoRegLog(volatile LONG *logged, unsigned reason, const WCHAR *value_name,
                unsigned luid_high, unsigned luid_low,
                const d3d10umd_policy::RegSwitchRead &r, int kind)
{
   D3D9VideoLogOncef(logged, reason,
                     kind != d3d10umd_vidcaps::SWITCH_KIND_ON &&
                        kind != d3d10umd_vidcaps::SWITCH_KIND_OFF_VALUE,
                     "video: reg switch %ls object=adapter luid=%08x:%08x "
                     "call=D3DKMTQueryAdapterInfo(QUERYREGISTRY) nt=0x%08x "
                     "status=%u size=%u dword=%u -> %s\n",
                     value_name, luid_high, luid_low, r.hr, r.status, r.size,
                     r.dword, d3d10umd_vidcaps::SwitchKindText(kind));
}

/* 取槽位的锁。运行时的能力查询在它自己的线程上进来，适配器的打开与关闭在另一个
 * 线程；读写槽位都在这把锁里。锁用静态初始化的 SRWLOCK（SRWLOCK_INIT）：不用
 * 建、不用释放，同一把锁的各次取用之间没有"谁先建"的竞争。本文件持这把锁的路径
 * 不再取它，这样不依赖 SRWLOCK 可重入。 */
static void
D3D9VideoCapsLock(void)
{
   AcquireSRWLockExclusive(&g_d3d9_video_caps_lock);
}

static void
D3D9VideoCapsUnlock(void)
{
   ReleaseSRWLockExclusive(&g_d3d9_video_caps_lock);
}

/* 该适配器的槽位；create 为真时没有就占一个空槽，没有空槽返回 0。 */
static D3D9VideoCaps *
D3D9VideoCapsSlot(HANDLE hRTAdapter, bool create)
{
   for (unsigned i = 0; i < D3D9_VIDEO_CAPS_SLOTS; ++i) {
      D3D9VideoCaps *slot = &g_d3d9_video_caps[i];

      if (slot->owner == hRTAdapter)
         return slot;
   }
   if (!create)
      return 0;
   for (unsigned i = 0; i < D3D9_VIDEO_CAPS_SLOTS; ++i) {
      D3D9VideoCaps *slot = &g_d3d9_video_caps[i];

      if (slot->owner == 0) {
         memset(slot, 0, sizeof *slot);
         slot->owner = hRTAdapter;
         return slot;
      }
   }
   return 0;
}

/* 槽位里按原值存的节点映射换成公共层的 VideoNodeMap；没有查过（或没有槽位）时
 * 全 0，一个解码 profile 都不报。 */
static d3d10umd_vidcaps::VideoNodeMap
D3D9VideoNodeMapOf(const D3D9VideoCaps *caps)
{
   d3d10umd_vidcaps::VideoNodeMap m = d3d10umd_vidcaps::VideoNodeMapEmpty();

   if (caps && caps->nodes_read)
      for (int u = 0; u < d3d10umd_vidcaps::VIDEO_UNIT_COUNT; ++u)
         m.ordinal[u] = caps->node_ordinal[u];
   return m;
}

d3d10umd_vidcaps::ProfilePlan
D3D9VideoProfilePlanOf(const D3D9VideoCaps *caps)
{
   using namespace d3d10umd_vidcaps;

   VideoState state = { 0u, 0u, 0u, 0u, 0u };
   bool h264_present = false, hevc_present = false;
   uint32_t h264_value = 0u, hevc_value = 0u;
   if (caps) {
      state = VideoStateFromE08(caps->e08_ok, caps->e08_size, caps->e08_version,
                                caps->e08_nodes, caps->e08_video_enable,
                                caps->e08_running, caps->e08_backfill);
      h264_present = SwitchPresentFromKind(caps->sw_h264_kind);
      h264_value = SwitchValueFromKind(caps->sw_h264_kind, caps->sw_h264_value);
      hevc_present = SwitchPresentFromKind(caps->sw_hevc_kind);
      hevc_value = SwitchValueFromKind(caps->sw_hevc_kind, caps->sw_hevc_value);
   }
   return ProfilePlanForD3d9(
      BuildProfilePlan(h264_present, h264_value, hevc_present, hevc_value, state,
                       D3D9VideoNodeMapOf(caps)));
}

const D3D9VideoCaps *
D3D9VideoCapsAcquire(HANDLE hRTAdapter, bool luid_valid, unsigned luid_high_want,
                     unsigned luid_low_want)
{
   D3D9VideoCaps *caps;
   D3D9VideoKmt fns;
   const char *missing = NULL;
   char why[192];
   unsigned luid_high = 0, luid_low = 0;

   D3D9VideoCapsLock();
   caps = D3D9VideoCapsSlot(hRTAdapter, true);
   if (!caps) {
      D3D9VideoCapsUnlock();
      D3D9VideoLogOncef(g_d3d9_video_state_refused, STATE_LOG_NO_SLOT, true,
                        "GetCaps video state: object=adapter handle=%p field=slot "
                        "value=0 of %u -> decode GUID types (14, 15) report 0 GUIDs, "
                        "the other six decode types (16-21) answer E_INVALIDARG "
                        "reason=not-reported\n",
                        hRTAdapter, (unsigned)D3D9_VIDEO_CAPS_SLOTS);
      return 0;
   }
   if (caps->read) {
      D3D9VideoCapsUnlock();
      return caps;
   }

   /* 读失败也记成读过：同一台适配器不重复读、不重复写汇总行。 */
   caps->read = true;
   why[0] = '\0';
   if (!D3D9VideoKmtResolve(&fns, &missing)) {
      snprintf(why, sizeof why, "gdi32 export %s is missing",
               missing ? missing : "(unknown)");
      snprintf(caps->nodes_why, sizeof caps->nodes_why, "%s", why);
   } else {
      /* 运行时打开的那台适配器的 LUID：OpenAdapter 从 UMDRIVERPRIVATE 的应答读进
       * 适配器对象再交到这里；没读到时按枚举次序取第一台本驱动的渲染侧。 */
      AdapterPvLuid want;
      want.valid = luid_valid;
      want.high = luid_valid ? luid_high_want : 0u;
      want.low = luid_valid ? luid_low_want : 0u;
      D3DKMT_HANDLE h = D3D9VideoFindAdapter(fns, want, &luid_high, &luid_low, why,
                                             sizeof why);

      if (!h)
         snprintf(caps->nodes_why, sizeof caps->nodes_why, "%s", why);
      if (h) {
         d3d10umd_policy::RegSwitchRead h264, hevc, vphw;
         AdapterPvNodes nodes;

         /* 节点映射：关这只句柄之前查（AdapterPvQuery.h），按原值存进槽位。 */
         static_assert(sizeof caps->node_ordinal / sizeof caps->node_ordinal[0] ==
                          (size_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT,
                       "one ordinal per video unit");
         AdapterPvQueryNodes(fns.query_adapter_info, h, "d3d9ddi", DebugPrintf, &nodes);
         caps->nodes_read = nodes.read;
         for (int u = 0; u < d3d10umd_vidcaps::VIDEO_UNIT_COUNT; ++u)
            caps->node_ordinal[u] = nodes.map.ordinal[u];
         caps->nodes_queried = nodes.queried;
         caps->nodes_stop_nt = nodes.stop_nt;

         D3D9VideoReadState(fns, h, caps, why, sizeof why);
         h264 = D3D9VideoRegSwitch(fns, h, L"VideoDecodeH264");
         hevc = D3D9VideoRegSwitch(fns, h, L"VideoDecodeHevc");
         vphw = D3D9VideoRegSwitch(fns, h, L"VideoVpHw");
         caps->sw_h264_kind = d3d10umd_vidcaps::SwitchKindFromRead(h264);
         caps->sw_hevc_kind = d3d10umd_vidcaps::SwitchKindFromRead(hevc);
         caps->vp_hw_kind = d3d10umd_vidcaps::SwitchKindFromRead(vphw);
         /* 每个值第一次读写一行（读到也写）：nt 与回执原值在行里，开发板按它
          * 核对归类。 */
         D3D9VideoRegLog(g_d3d9_video_state_refused, STATE_LOG_REG_H264,
                         L"VideoDecodeH264", luid_high, luid_low, h264,
                         caps->sw_h264_kind);
         D3D9VideoRegLog(g_d3d9_video_state_refused, STATE_LOG_REG_HEVC,
                         L"VideoDecodeHevc", luid_high, luid_low, hevc,
                         caps->sw_hevc_kind);
         D3D9VideoRegLog(g_d3d9_video_state_refused, STATE_LOG_REG_VPHW,
                         L"VideoVpHw", luid_high, luid_low, vphw,
                         caps->vp_hw_kind);
         caps->sw_h264_value =
            d3d10umd_vidcaps::SwitchValueFromKind(caps->sw_h264_kind,
                                                  h264.dword);
         caps->sw_hevc_value =
            d3d10umd_vidcaps::SwitchValueFromKind(caps->sw_hevc_kind,
                                                  hevc.dword);
         caps->vp_hw_value =
            d3d10umd_vidcaps::SwitchValueFromKind(caps->vp_hw_kind,
                                                  vphw.dword);
         {
            D3DKMT_CLOSEADAPTER c;

            memset(&c, 0, sizeof c);
            c.hAdapter = h;
            fns.close_adapter(&c);
         }
      }
   }

   if (!caps->e08_ok) {
      /* 读不到时写原因（对象、字段、取值）：开发板一眼看出是哪一步断的。 */
      D3D9VideoLogOncef(g_d3d9_video_state_refused, STATE_LOG_READ, true,
                        "GetCaps video state: object=video state luid=%08x:%08x "
                        "field=read value=%s nt=0x%08x status=0x%08x backfill=%u -> "
                        "decode GUID types (14, 15) report 0 GUIDs, the other six "
                        "decode types (16-21) answer E_INVALIDARG reason=not-reported\n",
                        luid_high, luid_low, why[0] ? why : "(not read)",
                        (unsigned)caps->e08_nt, (unsigned)caps->e08_status,
                        (unsigned)caps->e08_backfill);
   }

   /* 一行汇总：profile 计划取 D3D9VideoProfilePlanOf（门槛只有一处判定），
    * 行的拼法取公共层 VideoCore.h 的同一份，行首另加 "d3d9ddi: "。 */
   {
      const d3d10umd_vidcaps::VideoNodeMap nodes = D3D9VideoNodeMapOf(caps);
      const d3d10umd_vidcaps::ProfilePlan plan = D3D9VideoProfilePlanOf(caps);
      /* 18 行都写最长的原因短词时列表长 629 字符；整行按两个列表的容量加固定
       * 字段（约 380 字符，含行首前缀）给。 */
      char reported[256], not_reported[1024], line[1600], node_map[256];
      VideoCoreCapsSummary s;

      VideoCoreCapsLists(plan, reported, sizeof reported, not_reported,
                         sizeof not_reported);
      d3d10umd_vidcaps::VideoNodeMapText(node_map, sizeof node_map, caps->nodes_read,
                                         nodes, caps->nodes_queried,
                                         caps->nodes_stop_nt, caps->nodes_why);
      memset(&s, 0, sizeof s);
      s.h264_switch = d3d10umd_vidcaps::SwitchKindText(caps->sw_h264_kind);
      s.h264_value = caps->sw_h264_value;
      s.hevc_switch = d3d10umd_vidcaps::SwitchKindText(caps->sw_hevc_kind);
      s.hevc_value = caps->sw_hevc_value;
      s.e08_ok = caps->e08_ok;
      s.e08_nt = caps->e08_nt;
      s.e08_status = caps->e08_status;
      s.size = caps->e08_size;
      s.version = caps->e08_version;
      s.nodes = caps->e08_nodes;
      s.video_enable = caps->e08_video_enable;
      s.running = caps->e08_running;
      s.node_map = node_map;
      s.reported = reported;
      s.not_reported = not_reported;
      VideoCoreCapsSummaryLine(s, line, sizeof line);
      /* 视频处理开关一项追加在行尾（读到 DWORD 时另带取值）。 */
      d3d10umd_vidcaps::VpHwSummaryAppend(line, sizeof line, caps->vp_hw_kind,
                                          caps->vp_hw_value);
      DebugPrintf("d3d9ddi: %s\n", line);
   }

   D3D9VideoCapsUnlock();
   return caps;
}

void
D3D9VideoCapsRelease(HANDLE hRTAdapter)
{
   D3D9VideoCaps *caps;

   if (!hRTAdapter)
      return;
   D3D9VideoCapsLock();
   caps = D3D9VideoCapsSlot(hRTAdapter, false);
   if (caps)
      memset(caps, 0, sizeof *caps);
   D3D9VideoCapsUnlock();
}

