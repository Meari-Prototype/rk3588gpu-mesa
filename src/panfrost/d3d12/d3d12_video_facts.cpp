/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 视频事实的读取（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 适配器第一次被要视频能力（或扩展特性）时经 gdi32 读一次（d3d12_video_facts.h
 * 的 struct d3d12_video_facts），此后只读不改（只读一次的状态在 d3d12_adapter.c，
 * 本文件只提供"读一次"）。四件只读的事与 D3D9 的适配器层读数同一组做法
 * （d3d10umd 的 D3D9VideoCaps.cpp）：
 *   1. 按 QKGR 枚举出本 GPU 的 KMT 适配器（认法与 D3D11 一侧同一处：
 *      UmdPolicy.h 的 ClassifyPvAdapterEntry）。D3D12 的适配器私有信息应答
 *      （d3d12_adapter.c 的 VERSION 载荷 168 字节）不带 LUID（载荷 176 才带），
 *      这里没有可对的 LUID：按枚举次序取第一台本驱动的渲染侧，与 D3D9 运行时
 *      没带 LUID 时的取法相同。
 *   2. 在它上面查节点元数据建节点映射（AdapterPvQuery.h 的 AdapterPvQueryNodes，
 *      与 D3D11、D3D9 同一份）。
 *   3. 在它上面读四个专利开关（适配器键的 REG_DWORD；KMTQAITYPE_QUERYREGISTRY，
 *      解析走 UmdPolicy.h 的 ParseAdapterRegistrySwitch，D3DKMT 的 NTSTATUS 到
 *      读数的换算照 D3D9VideoCaps.h 的 RegSwitchReadFromKmt 同一次序——那份头
 *      带 D3D9 的格式表，本层不包含它）。
 *   4. 在它上面读一次 0xE08 VIDEO_STATE：请求的填写与读数的解析经 C 外壳
 *      vcore_c.h（信封与门槛在公共层 vcore_state.h，三侧同一份）；D3DKMTEscape
 *      不传设备句柄、不置 HardwareAccess。
 *
 * 实验开关 RK_D3D12_VIDEO_CAPS 在读事实时取值（判定的纯函数在
 * d3d12_video_rules.h），记在事实里。读不到的项按"没有"处理（节点序 0、开关
 * 关、ok 假），不另设回退；每一步失败的原因记在 fail_step / fail_why。读完
 * 写一行汇总（节点映射、四个开关、0xE08 读数与实验开关）。
 *
 * gdi32 的四个导出按名字取（与 D3D9 的 D3D9VideoKmt 同一个做法：静态引用没法
 * 被单测注入）；单测经 d3d12_video_facts.h 的两个钩子注入假的函数表与环境变
 * 量。本文件要 d3dkmthk.h 与公共层的头，不链接 gallium 的任何库（与
 * d3d12_policy.cpp 同一口径）。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_facts.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

/* meson 全档定义 WIN32_LEAN_AND_MEAN，windows.h 不给 NTSTATUS，而 d3dkmthk.h
 * 要它：照 d3d12_adapter.h（与 d3d12probe）的同一处理先补上。 */
#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif

#include <d3dkmthk.h>

/* 0xE08 的转义码（读不到时写进原因行）。 */
#include "rk3588gpu_wddm.h"

#include "d3d12_log.h"

/* d3d10umd 的纯逻辑头（只包含、不修改）：开关读数的解析与适配器识别。 */
#include "gallium/frontends/d3d10umd/UmdPolicy.h"
/* 公共层的判定：开关读数的种类与短词、节点映射的文本、0xE08 的门槛。 */
#include "rockchip/vcore/VideoCaps.h"
/* 一次适配器读数（D3D11 与 D3D9 共用同一份）：按 'QKGR' 认本 GPU 的渲染适配器
 * 与节点元数据的查询。它按同目录取 UmdPolicy.h（meson.build 给了那份包含目录），
 * 并要 DebugPrintf 先声明——本文件给一份定义接到 d3d12_log（本 DLL 不链 gallium
 * 的日志模块）。 */
extern "C" void
DebugPrintf(const char *format, ...);
#include "gallium/frontends/d3d10umd/AdapterPvQuery.h"

/* C 外壳：0xE08 的请求填写与读数解析（信封与门槛在公共层 vcore_state.h）。 */
#include "rockchip/vcore/vcore_c.h"

/* ---- 与公共层对齐的编译期核对 --------------------------------------------- */

static_assert(D3D12_VIDEO_UNIT_COUNT == (int)d3d10umd_vidcaps::VIDEO_UNIT_COUNT,
              "unit count matches VideoCaps.h");
#define D3D12_VIDEO_CHECK_KIND(c) \
   static_assert((int)D3D12_VIDEO_SWITCH_##c == (int)d3d10umd_vidcaps::SWITCH_KIND_##c, \
                 "D3D12_VIDEO_SWITCH_" #c " matches VideoCaps.h SwitchKind")
D3D12_VIDEO_CHECK_KIND(ON);
D3D12_VIDEO_CHECK_KIND(OFF_VALUE);
D3D12_VIDEO_CHECK_KIND(MISSING);
D3D12_VIDEO_CHECK_KIND(WRONG_TYPE);
D3D12_VIDEO_CHECK_KIND(NO_CALLBACK);
D3D12_VIDEO_CHECK_KIND(CALL_FAILED);
D3D12_VIDEO_CHECK_KIND(NOT_READY);
D3D12_VIDEO_CHECK_KIND(BAD_STATUS);
#undef D3D12_VIDEO_CHECK_KIND

/* ---- 只供单测的注入钩子 ---------------------------------------------------- */

static const struct d3d12_video_facts_kmt *d3d12_video_test_kmt;
static const char *d3d12_video_test_video_caps_env;

void
d3d12_video_facts_set_test_kmt(const struct d3d12_video_facts_kmt *fns)
{
   d3d12_video_test_kmt = fns;
}

void
d3d12_video_facts_set_test_video_caps_env(const char *text)
{
   d3d12_video_test_video_caps_env = text;
}

/* ---- gdi32 的四个导出 ------------------------------------------------------ */

struct VideoKmt
{
   PFND3DKMT_ENUMADAPTERS2 enum_adapters2;
   PFND3DKMT_QUERYADAPTERINFO query_adapter_info;
   PFND3DKMT_ESCAPE escape;
   PFND3DKMT_CLOSEADAPTER close_adapter;
};

/* 按名字取四个导出；单测注入时用注入的函数表。缺哪个都把名字写进 *missing。 */
static bool
VideoKmtResolve(VideoKmt *out, const char **missing)
{
   VideoKmt fns;

   memset(&fns, 0, sizeof fns);
   if (d3d12_video_test_kmt != NULL) {
      fns.enum_adapters2 = (PFND3DKMT_ENUMADAPTERS2)(void *)
         d3d12_video_test_kmt->enum_adapters2;
      fns.query_adapter_info = (PFND3DKMT_QUERYADAPTERINFO)(void *)
         d3d12_video_test_kmt->query_adapter_info;
      fns.escape = (PFND3DKMT_ESCAPE)(void *)d3d12_video_test_kmt->escape;
      fns.close_adapter = (PFND3DKMT_CLOSEADAPTER)(void *)
         d3d12_video_test_kmt->close_adapter;
   } else {
      HMODULE gdi = GetModuleHandleA("gdi32.dll");

      if (!gdi)
         gdi = LoadLibraryA("gdi32.dll");
      if (gdi) {
         fns.enum_adapters2 = (PFND3DKMT_ENUMADAPTERS2)(void *)
            GetProcAddress(gdi, "D3DKMTEnumAdapters2");
         fns.query_adapter_info = (PFND3DKMT_QUERYADAPTERINFO)(void *)
            GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
         fns.escape = (PFND3DKMT_ESCAPE)(void *)GetProcAddress(gdi, "D3DKMTEscape");
         fns.close_adapter = (PFND3DKMT_CLOSEADAPTER)(void *)
            GetProcAddress(gdi, "D3DKMTCloseAdapter");
      }
   }
   if (!fns.enum_adapters2)
      *missing = "D3DKMTEnumAdapters2";
   else if (!fns.query_adapter_info)
      *missing = "D3DKMTQueryAdapterInfo";
   else if (!fns.escape)
      *missing = "D3DKMTEscape";
   else if (!fns.close_adapter)
      *missing = "D3DKMTCloseAdapter";
   *out = fns;
   return *missing == NULL;
}

/* 枚举所有适配器，取第一台本驱动的渲染侧（显示侧与间接显示设备跳过），回它已经
 * 打开的句柄（调用方用完关）。没有时返回 0，原因写进 why。写法照 D3D9VideoCaps.cpp
 * 的 D3D9VideoFindAdapter：第一次给 0 项时内核返回 BUFFER_TOO_SMALL
 * （0xC0000023 / 0x80000005），第二次才给清单。 */
static D3DKMT_HANDLE
VideoFindAdapter(const VideoKmt &fns, char *why, size_t why_size)
{
   D3DKMT_ENUMADAPTERS2 e;
   D3DKMT_ADAPTERINFO *list;
   NTSTATUS nt;
   D3DKMT_HANDLE found = 0;
   unsigned i;

   memset(&e, 0, sizeof e);
   nt = fns.enum_adapters2(&e);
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

   for (i = 0; i < e.NumAdapters; i++) {
      d3d10umd_policy::PvAdapterEntry entry;
      AdapterPvLuid want;

      AdapterPvQueryEntry(fns.query_adapter_info, list[i].hAdapter,
                          (unsigned)list[i].AdapterLuid.HighPart,
                          (unsigned)list[i].AdapterLuid.LowPart,
                          (unsigned)list[i].NumOfSources, &entry);
      /* D3D12 的适配器私有信息不带 LUID（d3d12_video_facts.cpp 文件头），没有
       * 可对的 LUID：want 无效时任何一台本驱动的渲染侧都可取，这里按枚举次序
       * 取第一台。 */
      want.valid = false;
      want.high = 0;
      want.low = 0;
      if (found == 0 && AdapterPvPick(entry, want)) {
         found = list[i].hAdapter;
         continue;   /* 找到之后不关这一只，其余照关 */
      }
      {
         D3DKMT_CLOSEADAPTER c;

         memset(&c, 0, sizeof c);
         c.hAdapter = list[i].hAdapter;
         fns.close_adapter(&c);
      }
   }
   free(list);
   if (found == 0)
      snprintf(why, why_size, "no adapter answers QKGR with a render side "
               "(adapters=%lu)", (unsigned long)e.NumAdapters);
   return found;
}

/* ---- 四个专利开关 ---------------------------------------------------------- */

/* D3DKMTQueryAdapterInfo 的 NTSTATUS 与回执换成 RegSwitchRead：nt 为 0 时交
 * UmdPolicy.h 的 ParseAdapterRegistrySwitch（与 D3D11 一侧同一份解析）；键里
 * 没有值（0xC0000034）与类型不符（0xC000000D）两个 NTSTATUS 解析判不出，按
 * D3D9VideoCaps.h 的 RegSwitchReadFromKmt 同一次序直接归类，其余非 0 按
 * CALL_FAILED。 */
static d3d10umd_policy::RegSwitchRead
RegSwitchReadFromKmt(long nt, unsigned status, unsigned size, unsigned dword)
{
   if (nt == 0) {
      d3d10umd_policy::RegSwitchQuery q = {};

      q.query_type = d3d10umd_policy::QUERY_REG_TYPE_ADAPTERKEY;
      q.adapter_query_type = d3d10umd_policy::QUERY_ADAPTER_TYPE_REGISTRY;
      q.cb_present = true;   /* 查询已发出，成败看 nt 与回执 */
      q.after_open = true;   /* 这条读发生在打开适配器返回之后 */
      q.cb_hr = 0;
      q.status = status;
      q.size = size;
      q.dword = dword;
      return d3d10umd_policy::ParseAdapterRegistrySwitch(q);
   }

   d3d10umd_policy::RegSwitchRead r = {};

   r.size = size;
   r.dword = dword;
   r.status = status;
   r.hr = (unsigned)nt;
   if (nt == (long)0xC0000034L)
      r.why = d3d10umd_policy::REG_SWITCH_WHY_NOT_FOUND;
   else if (nt == (long)0xC000000DL)
      r.why = d3d10umd_policy::REG_SWITCH_WHY_NOT_DWORD;
   else
      r.why = d3d10umd_policy::REG_SWITCH_WHY_CALL_FAILED;
   return r;
}

/* 一次适配器键的 REG_DWORD 查询（写法照 D3D9VideoCaps.cpp 的 D3D9VideoRegSwitch）：
 * 回执接在 D3DDDI_QUERYREGISTRY_INFO 之后多给 8 字节，比 4 字节长的值也能读到
 * 实际长度。 */
static d3d10umd_policy::RegSwitchRead
ReadRegSwitch(const VideoKmt &fns, D3DKMT_HANDLE hAdapter, const WCHAR *value_name)
{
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

   return RegSwitchReadFromKmt((long)nt, (unsigned)q.info.Status,
                               (unsigned)q.info.OutputValueSize,
                               (unsigned)q.info.OutputDword);
}

/* ---- 一次 0xE08 读数 -------------------------------------------------------- */

static void
ReadVideoState(const VideoKmt &fns, D3DKMT_HANDLE hAdapter,
               struct d3d12_video_facts *out, char *why, size_t why_size)
{
   uint64_t buf[VCORE_C_E08_BUF_WORDS];
   D3DKMT_ESCAPE esc;
   struct VcoreCVideoState st;
   NTSTATUS nt;

   vcore_c_e08_request(buf);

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
      out->e08_nt = (uint32_t)nt;
      out->e08_ok = 0;
      snprintf(why, why_size, "D3DKMTEscape code=0x%04x nt=0x%08x",
               (unsigned)RKGPU_ESC_VIDEO_STATE, (unsigned)(uint32_t)nt);
      return;
   }

   vcore_c_e08_reply(buf, 0u, &st);
   out->e08_ok = st.ok ? 1 : 0;
   out->e08_nt = st.nt;
   out->e08_status = st.status;
   out->e08_backfill = st.backfill;
   out->e08_size = st.size;
   out->e08_version = st.version;
   out->e08_nodes = st.nodes;
   out->e08_video_enable = st.video_enable;
   out->e08_running = st.running;
   if (!st.ok)
      snprintf(why, why_size, "envelope status=0x%08x backfill=%u expected-at-"
               "least=%u", (unsigned)st.status, (unsigned)st.backfill,
               (unsigned)d3d10umd_vidcaps::VIDEO_STATE_V1_SIZE);
}

/* ---- 汇总行 ----------------------------------------------------------------- */

/* 开关读数的短词：公共层 SwitchKindText 的同值镜像（本头按 C 的枚举存，行文取
 * 公共层的同一条）。 */
static const char *
SwitchKindShort(uint32_t kind)
{
   return d3d10umd_vidcaps::SwitchKindText((int)kind);
}

/* 一行汇总：节点映射（与 D3D11 一侧同一格式，公共层 VideoNodeMapText 拼法）、
 * 四个开关的短词与取值、0xE08 的读数（读不到带 nt 与 status 原值；backfill
 * 两种情况都写）、实验开关与视频处理硬件开关。 */
static void
WriteSummary(const struct d3d12_video_facts *f)
{
   d3d10umd_vidcaps::VideoNodeMap m;
   char node_map[256];
   char e08_fail[96];
   char line[768];
   int i;

   for (i = 0; i < D3D12_VIDEO_UNIT_COUNT; ++i)
      m.ordinal[i] = f->node_ordinal[i];
   d3d10umd_vidcaps::VideoNodeMapText(node_map, sizeof node_map,
                                      f->nodes_read != 0, m,
                                      (unsigned)f->nodes_queried,
                                      (unsigned)f->nodes_stop_nt,
                                      f->fail_why);

   e08_fail[0] = '\0';
   if (!f->e08_ok)
      snprintf(e08_fail, sizeof e08_fail, " e08-nt=0x%08x e08-status=0x%08x",
               (unsigned)f->e08_nt, (unsigned)f->e08_status);

   snprintf(line, sizeof line,
            "video: caps summary %s "
            "h264-switch=%s(%u) hevc-switch=%s(%u) "
            "enc-h264-switch=%s(%u) enc-hevc-switch=%s(%u) "
            "e08=%s%s backfill=%u size=%u ver=%u nodes=%u "
            "video-enable=%u running=%u video-caps-switch=%s "
            "vp-hw-switch=%s(%u) enc-h264-ltr-switch=%s(%u)",
            node_map,
            SwitchKindShort(f->sw[0].kind), (unsigned)f->sw[0].value,
            SwitchKindShort(f->sw[1].kind), (unsigned)f->sw[1].value,
            SwitchKindShort(f->sw[2].kind), (unsigned)f->sw[2].value,
            SwitchKindShort(f->sw[3].kind), (unsigned)f->sw[3].value,
            f->e08_ok ? "read" : "read-failed", e08_fail,
            (unsigned)f->e08_backfill, (unsigned)f->e08_size,
            (unsigned)f->e08_version, (unsigned)f->e08_nodes,
            (unsigned)f->e08_video_enable, (unsigned)f->e08_running,
            f->video_caps_on ? "on" : "off",
            SwitchKindShort(f->vp_hw.kind), (unsigned)f->vp_hw.value,
            SwitchKindShort(f->sw[4].kind), (unsigned)f->sw[4].value);
   d3d12_log("%s", line);
}

/* ---- 读一次 ----------------------------------------------------------------- */

void
d3d12_video_facts_read(struct d3d12_video_facts *out)
{
   VideoKmt fns;
   const char *missing = NULL;
   char why[192];
   char caps_text[32];
   const char *caps_env;
   int i;

   memset(out, 0, sizeof *out);
   /* 开关没读到（读到哪一步失败、后面的开关没有读）按"不存在"处理：kind 取
    * MISSING、值为 0，与关同一结论。 */
   for (i = 0; i < (int)D3D12_VIDEO_SWITCH_COUNT; ++i) {
      out->sw[i].kind = (uint32_t)D3D12_VIDEO_SWITCH_MISSING;
      out->sw[i].value = 0;
   }
   out->vp_hw.kind = (uint32_t)D3D12_VIDEO_SWITCH_MISSING;
   out->vp_hw.value = 0;

   /* 实验开关：读事实这一次取值（照 RK_D3D12_LEVEL 在打开适配器之后读一次的
    * 做法），记在事实里。取值不被认出时写一行原因再按关处理。单测的注入空串
    * 按"未设"处理（这台电脑恰好设了它时单测也能隔离）。 */
   if (d3d12_video_test_video_caps_env != NULL)
      caps_env = d3d12_video_test_video_caps_env[0] != '\0'
                    ? d3d12_video_test_video_caps_env : NULL;
   else {
      DWORD n = GetEnvironmentVariableA("RK_D3D12_VIDEO_CAPS", caps_text,
                                        (DWORD)sizeof caps_text);

      caps_env = (n > 0 && n < sizeof caps_text) ? caps_text : NULL;
   }
   out->video_caps_on =
      d3d12_video_caps_switch_from_text(caps_env, &out->video_caps_known);
   if (!out->video_caps_known) {
      char key[80];

      snprintf(key, sizeof key, "video caps value %s", caps_env ? caps_env : "");
      D3D12_LOG_ONCE(key,
                     "video caps switch: RK_D3D12_VIDEO_CAPS=\"%s\": unknown "
                     "value, use 0 (accepted: 0, 1)",
                     caps_env ? caps_env : "");
   }

   if (!VideoKmtResolve(&fns, &missing)) {
      snprintf(out->fail_step, sizeof out->fail_step, "%s", "kmt-resolve");
      snprintf(out->fail_why, sizeof out->fail_why, "gdi32 export %s is missing",
               missing ? missing : "(unknown)");
      WriteSummary(out);
      return;
   }

   {
      D3DKMT_HANDLE h = VideoFindAdapter(fns, why, sizeof why);

      if (!h) {
         snprintf(out->fail_step, sizeof out->fail_step, "%s", "find-adapter");
         snprintf(out->fail_why, sizeof out->fail_why, "%s", why);
         WriteSummary(out);
         return;
      }

      /* 节点映射：关这只句柄之前查（AdapterPvQuery.h），按原值存进事实。 */
      {
         AdapterPvNodes nodes;

         static_assert(sizeof out->node_ordinal / sizeof out->node_ordinal[0] ==
                          (size_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT,
                       "one ordinal per video unit");
         AdapterPvQueryNodes(fns.query_adapter_info, h, "video facts", &nodes);
         out->nodes_read = nodes.read ? 1u : 0u;
         for (i = 0; i < D3D12_VIDEO_UNIT_COUNT; ++i)
            out->node_ordinal[i] = nodes.map.ordinal[i];
         out->nodes_queried = nodes.queried;
         out->nodes_stop_nt = nodes.stop_nt;
      }

      ReadVideoState(fns, h, out, why, sizeof why);
      if (!out->e08_ok) {
         snprintf(out->fail_step, sizeof out->fail_step, "%s", "e08");
         snprintf(out->fail_why, sizeof out->fail_why, "%s", why);
      }

      /* 五个开关：读数与原因（kind）按原值记；开与关的判定经 C 外壳的
      * vcore_c_switch_on（存在且为 1 才开），三类判定与长期参考开关取用。 */
      {
         static const WCHAR *const names[D3D12_VIDEO_SWITCH_COUNT] = {
            L"VideoDecodeH264", L"VideoDecodeHevc",
            D3D12_VIDEO_ENC_SWITCH_H264, D3D12_VIDEO_ENC_SWITCH_HEVC,
            D3D12_VIDEO_ENC_SWITCH_H264_LTR,
         };

         for (i = 0; i < (int)D3D12_VIDEO_SWITCH_COUNT; ++i) {
            d3d10umd_policy::RegSwitchRead r =
               ReadRegSwitch(fns, h, names[i]);
            const int kind = d3d10umd_vidcaps::SwitchKindFromRead(r);

            out->sw[i].kind = (uint32_t)kind;
            out->sw[i].value =
               (uint32_t)d3d10umd_vidcaps::SwitchValueFromKind(kind, r.dword);
         }

         /* 视频处理硬件总开关：缺失或非 1 时的放行/禁用规则交由公共层决定。 */
         {
            d3d10umd_policy::RegSwitchRead r =
               ReadRegSwitch(fns, h, L"VideoVpHw");
            const int kind = d3d10umd_vidcaps::SwitchKindFromRead(r);

            out->vp_hw.kind = (uint32_t)kind;
            out->vp_hw.value =
               (uint32_t)d3d10umd_vidcaps::SwitchValueFromKind(kind, r.dword);
         }
      }

      {
         D3DKMT_CLOSEADAPTER c;

         memset(&c, 0, sizeof c);
         c.hAdapter = h;
         fns.close_adapter(&c);
      }
   }

   WriteSummary(out);
}

/* ---- AdapterPvQuery.h 的拒绝行 ----------------------------------------------
 * 节点元数据里引擎类型不符与重复的拒绝行经 DebugPrintf 写（AdapterPvQuery.h 的
 * 共用代码）。本 DLL 不链接 gallium 的日志模块，这里给一份定义接到 d3d12_log；
 * 同一原因只写第一次由 AdapterPvQuery.h 自己的互锁位保证。 */
extern "C" void
DebugPrintf(const char *format, ...)
{
   char line[1024];
   va_list ap;

   va_start(ap, format);
   vsnprintf(line, sizeof(line), format, ap);
   va_end(ap);
   d3d12_log("%s", line);
}
