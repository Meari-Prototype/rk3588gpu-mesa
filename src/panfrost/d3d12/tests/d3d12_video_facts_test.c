/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频事实的单测（meson test，套件 d3d12，名称 VID-D12V-DDI (facts)；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_video_facts.cpp（静态库 d3d12umd_fe，DLL 与本测试都链接它）、
 * d3d12_video_rules.h 的纯函数与 d3d12_adapter.c 的只读一次。gdi32 的四个导出
 * 经 d3d12_video_facts.h 的注入钩子换成假的实现（枚举、适配器私有应答、节点元
 * 数据、注册表查询与 0xE08 转义都按假表回答），实验开关的原文经另一个钩子给
 * （空串按未设），不读这台电脑的真实 gdi32 与环境变量。适配器上的只读一次
 * （连续取用三次只读一轮）经模拟的运行时（d3d12_fake_rt）打开的适配器核对。
 *
 * 真实输入：
 *   - 节点表取内核 driver/ddi.c 的 FriendlyName 与引擎类型（节点 0 "Mali-G610
 *     CSF" 报 DXGK_ENGINE_TYPE_3D；解码节点报 VIDEO_DECODE，编码节点报
 *     VIDEO_ENCODE）；序号超出报出的节点数时内核经 RkgVidNodeRefuse 回
 *     STATUS_INVALID_PARAMETER（0xC000000D），假的节点元数据按同一码停下；
 *   - 0xE08 用开发板实测的读数（前一包单测 VideoCaps_test.cpp / vcore_c_test.c
 *     的两组：版本 1 的 64/1/…与版本 2 的 104/2/…；这里用版本 2 的视频开
 *     （nodes3、VideoEnable1、Running1，回填 104）与视频关（nodes1、
 *     VideoEnable0、Running0）两组，回填 60 的不足与 STATUS_UNSUCCESSFUL
 *     （0xC0000001）各一次）；
 *   - 注册表查询的回法照 D3D9VideoCaps.h的开发板证据：键里没有值回
 *     STATUS_OBJECT_NAME_NOT_FOUND（0xC0000034，回执 Status 仍是 0），类型不
 *     是 REG_DWORD 回 STATUS_INVALID_PARAMETER（0xC000000D）；
 *   - 枚举第一次回 BUFFER_TOO_SMALL（0xC0000023），第二次才给清单（D3D9 一侧
 *     同一写法接受的两种码之一）；
 *   - 0xE08 请求的字节数取 VCORE_C_E08_BUF_WORDS（159）个 64 位字，假的转义按
 *     这个数核对（别的字节数回 STATUS_INVALID_PARAMETER）。
 *
 * 汇总行的期望串先按格式写出（节点映射一段与 D3D11 的 node-map … 同一拼法，
 * 经公共层 VideoNodeMapText；其后四个开关的短词与取值、0xE08 的读数与实验开
 * 关），用 sink 的子串核对。
 * 文档：VID-D12V
 */

#include "d3d12_adapter.h"
#include "d3d12_caps.h"
#include "d3d12_fake_rt.h"
#include "d3d12_video_facts.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* d3dkmthk.h 的 D3DKMT 枚举、查询与转义（假的 gdi32 按同一组原型）。 */
#include <d3dkmthk.h>

/* 0xE08 的信封与出参（rkgpu_esc_hdr、rkgpu_video_state）：假的转义按契约头的
 * 布局回填（与 D3D11、D3D9 一侧同一份契约头）。 */
#include "rk3588gpu_wddm.h"

/* C 外壳：0xE08 请求缓冲的字数、编码开关"存在且为 1 才开"的同一判定。 */
#include "rockchip/vcore/vcore_c.h"

#include <stdint.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_adapter_test.c）。 */
static char sink_buf[256 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 子串出现的次数，断言"只读一次只写一行汇总"用。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* ---- 假的 gdi32 ------------------------------------------------------------ */

/* 五个开关在适配器键里的配置，次序为 VideoDecodeH264、VideoDecodeHevc、
 * VideoEncodeH264、VideoEncodeHevc、VideoEncodeH264Ltr（与 d3d12_video_facts
 * 的 sw 数组同序）。 */
struct fake_switch {
   int present;        /* 键里有这个值 */
   int is_dword;       /* 类型是 REG_DWORD（0 = REG_SZ） */
   unsigned long dword;
};

/* 一个节点的配置：内核 driver/ddi.c 的 FriendlyName 与引擎类型（节点序 0 是
 * 3D 节点）。 */
struct fake_node {
   const wchar_t *name;
   unsigned engine_type;   /* DXGK_ENGINE_TYPE 的取值 */
};

struct fake_adapter {
   int ours;               /* 'QKGR' 应答头加渲染位；0 = 别家的适配器 */
   unsigned luid_high, luid_low;
   unsigned sources;
   unsigned node_count;    /* 节点表的个数（节点序 0 起，含 3D 节点） */
   struct fake_node nodes[8];
   struct fake_switch sw[D3D12_VIDEO_SWITCH_COUNT];
   int escape_fail;        /* 0xE08 的转义回 STATUS_UNSUCCESSFUL */
   int e08_present;        /* 回填 0xE08 应答（否则转义也回失败码） */
   uint32_t e08_size, e08_version, e08_nodes, e08_video_enable, e08_running;
   uint32_t e08_backfill;
};

static struct fake_adapter g_adapters[4];
static unsigned g_adapter_count;
static int g_enum_calls;
static int g_escape_calls;
static int g_close_calls;

/* 假内核按句柄找配置：枚举清单里的句柄 = 下标 + 1。 */
static const struct fake_adapter *
fake_adapter_of(D3DKMT_HANDLE hAdapter)
{
   if (hAdapter == 0 || (unsigned)hAdapter > g_adapter_count)
      return NULL;
   return &g_adapters[hAdapter - 1];
}

/* FriendlyName 是 WCHAR[DXGK_MAX_METADATA_NAME_LENGTH]，可能没有结尾 0：按名
 * 字表的写法截到 32 个字符再补结尾 0。 */
static void
fake_node_name(WCHAR *dst, const wchar_t *src)
{
   size_t i;

   for (i = 0; src[i] != 0 && i + 1 < DXGK_MAX_METADATA_NAME_LENGTH; ++i)
      dst[i] = src[i];
   dst[i] = 0;
}

/* 五个开关在适配器键里的值名：解码两个照公共层 VideoCaps.h 的 SwitchName，编
 * 码三个取 d3d12_video_rules.h 的宏（宽的一份只有那一处）。 */
static const WCHAR *const kmt_switch_names[D3D12_VIDEO_SWITCH_COUNT] = {
   L"VideoDecodeH264", L"VideoDecodeHevc",
   D3D12_VIDEO_ENC_SWITCH_H264, D3D12_VIDEO_ENC_SWITCH_HEVC,
   D3D12_VIDEO_ENC_SWITCH_H264_LTR,
};

static NTSTATUS APIENTRY
fake_enum_adapters2(CONST D3DKMT_ENUMADAPTERS2 *e)
{
   D3DKMT_ENUMADAPTERS2 *m = (D3DKMT_ENUMADAPTERS2 *)e;
   unsigned i;

   ++g_enum_calls;
   if (m->pAdapters == NULL) {
      /* 第一次给 0 项时内核回 BUFFER_TOO_SMALL 并带个数（真实内核的回法）。 */
      m->NumAdapters = (ULONG)g_adapter_count;
      return (NTSTATUS)0xC0000023L;
   }
   if (m->NumAdapters < (ULONG)g_adapter_count)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   for (i = 0; i < g_adapter_count; ++i) {
      m->pAdapters[i].hAdapter = (D3DKMT_HANDLE)(i + 1);
      m->pAdapters[i].AdapterLuid.HighPart = (LONG)g_adapters[i].luid_high;
      m->pAdapters[i].AdapterLuid.LowPart = (LONG)g_adapters[i].luid_low;
      m->pAdapters[i].NumOfSources = (ULONG)g_adapters[i].sources;
      m->pAdapters[i].bPrecisePresentRegionsPreferred = FALSE;
   }
   return 0;
}

static NTSTATUS APIENTRY
fake_query_adapter_info(CONST D3DKMT_QUERYADAPTERINFO *q)
{
   const struct fake_adapter *ad = fake_adapter_of(q->hAdapter);
   unsigned i;

   if (!ad)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   switch (q->Type) {
   case KMTQAITYPE_ADAPTERTYPE: {
      D3DKMT_ADAPTERTYPE *t = (D3DKMT_ADAPTERTYPE *)q->pPrivateDriverData;

      memset(t, 0, sizeof *t);
      if (ad->ours) {
         t->Paravirtualized = 1;
         t->RenderSupported = 1;
      } else {
         t->DisplaySupported = 1;
      }
      return 0;
   }
   case KMTQAITYPE_UMDRIVERPRIVATE: {
      unsigned char *buf = (unsigned char *)q->pPrivateDriverData;
      RKG_QAI_PRIV_HDR h;

      memset(&h, 0, sizeof h);
      if (ad->ours) {
         h.Magic = RKG_QAI_PRIV_MAGIC;
         h.Version = (uint16_t)RKG_QAI_PRIV_VERSION;
         h.Type = (uint16_t)RKG_QAI_VERSION;
         h.PayloadSize = 152;
      } else {
         h.Magic = 0x41424344u;   /* 别家的应答头不是 'QKGR' */
      }
      memcpy(buf, &h, sizeof h);
      return 0;
   }
   case KMTQAITYPE_NODEMETADATA: {
      D3DKMT_NODEMETADATA *md = (D3DKMT_NODEMETADATA *)q->pPrivateDriverData;
      unsigned ordinal = md->NodeOrdinalAndAdapterIndex & 0xFFFFu;

      if (!ad->ours)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      /* 序号超出报出的节点数：内核经 RkgVidNodeRefuse 回
       * STATUS_INVALID_PARAMETER，查询在这里停下。 */
      if (ordinal >= ad->node_count)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      md->NodeData.EngineType =
         (DXGK_ENGINE_TYPE)ad->nodes[ordinal].engine_type;
      fake_node_name(md->NodeData.FriendlyName, ad->nodes[ordinal].name);
      return 0;
   }
   case KMTQAITYPE_QUERYREGISTRY: {
      D3DDDI_QUERYREGISTRY_INFO *info =
         (D3DDDI_QUERYREGISTRY_INFO *)q->pPrivateDriverData;

      if (!ad->ours)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      /* 驱动送出的请求是"适配器键 + REG_DWORD"（与 D3D9 一侧同一写法），别的
       * 请求是程序写错。 */
      if (info->QueryType != (D3DDDI_QUERYREGISTRY_TYPE)1u /* ADAPTERKEY */ ||
          info->ValueType != REG_DWORD)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      for (i = 0; i < D3D12_VIDEO_SWITCH_COUNT; ++i)
         if (wcscmp(info->ValueName, kmt_switch_names[i]) == 0)
            break;
      if (i == D3D12_VIDEO_SWITCH_COUNT)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      if (!ad->sw[i].present)
         /* 键里没有这个值（开发板实测 nt=0xC0000034、回执 Status 仍是 0）。 */
         return (NTSTATUS)0xC0000034L;
      if (!ad->sw[i].is_dword)
         /* 值的类型与 REG_DWORD 不符（实测 nt=0xC000000D）。 */
         return (NTSTATUS)0xC000000DL;
      info->Status = 0;   /* D3DDDI_QUERYREGISTRY_STATUS 的 SUCCESS */
      info->OutputValueSize = 4;
      info->OutputDword = (UINT)ad->sw[i].dword;
      return 0;
   }
   default:
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   }
}

static NTSTATUS APIENTRY
fake_escape(CONST D3DKMT_ESCAPE *esc)
{
   const struct fake_adapter *ad = fake_adapter_of(esc->hAdapter);

   ++g_escape_calls;
   /* 0xE08 的请求：DRIVERPRIVATE、不传设备与上下文、字节数是 0xE08 请求缓冲
    * 的 VCORE_C_E08_BUF_WORDS（159）个 64 位字（与驱动真正送出的相同）。 */
   if (!ad || !ad->ours || esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE ||
       esc->hDevice != 0 || esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   if (ad->escape_fail || !ad->e08_present)
      return (NTSTATUS)0xC0000001L;   /* STATUS_UNSUCCESSFUL */
   {
      rkgpu_esc_hdr *h = (rkgpu_esc_hdr *)esc->pPrivateDriverData;
      rkgpu_video_state *vs = (rkgpu_video_state *)
         ((unsigned char *)esc->pPrivateDriverData + RKGPU_ESC_ARGS_OFFSET);

      vs->Size = ad->e08_size;
      vs->Version = ad->e08_version;
      vs->Nodes = ad->e08_nodes;
      vs->VideoEnable = ad->e08_video_enable;
      vs->Running = ad->e08_running;
      h->args_size = ad->e08_backfill;
      h->status = 0;
      return 0;
   }
}

static NTSTATUS APIENTRY
fake_close_adapter(CONST D3DKMT_CLOSEADAPTER *c)
{
   (void)c;
   ++g_close_calls;
   return 0;
}

static void
fake_reset(void)
{
   memset(g_adapters, 0, sizeof g_adapters);
   g_adapter_count = 0;
   g_enum_calls = 0;
   g_escape_calls = 0;
   g_close_calls = 0;
}

/* ---- 配置的取值 ------------------------------------------------------------ */

/* 开发板默认那一台（用例 #1 与 #3 的"同 1"）：节点 0 Mali（3D）、1 VDPU381、
 * 2 VDPU981、3 VEPU580（内核 driver/ddi.c 的名字与引擎类型），四个开关键里都
 * 没有，0xE08 用开发板实测的版本 2 读数（视频开：nodes3、VideoEnable1、
 * Running1，回填 104）。 */
static struct fake_adapter *
add_default_board_adapter(void)
{
   struct fake_adapter *a = &g_adapters[g_adapter_count++];

   a->ours = 1;
   a->luid_high = 0;
   a->luid_low = 1;
   a->sources = 1;
   a->node_count = 4;
   a->nodes[0].name = L"Mali-G610 CSF";
   a->nodes[0].engine_type = DXGK_ENGINE_TYPE_3D;
   a->nodes[1].name = L"VDPU381";
   a->nodes[1].engine_type = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   a->nodes[2].name = L"VDPU981";
   a->nodes[2].engine_type = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   a->nodes[3].name = L"VEPU580";
   a->nodes[3].engine_type = DXGK_ENGINE_TYPE_VIDEO_ENCODE;
   a->e08_present = 1;
   a->e08_size = 104;
   a->e08_version = 2;
   a->e08_nodes = 3;
   a->e08_video_enable = 1;
   a->e08_running = 1;
   a->e08_backfill = 104;
   return a;
}

/* 别家的一台：应答头不是 'QKGR'。 */
static void
add_other_adapter(void)
{
   struct fake_adapter *a = &g_adapters[g_adapter_count++];

   a->ours = 0;
   a->luid_high = 0;
   a->luid_low = 2;
   a->sources = 2;
}

/* 一次读（假表注入不变时的公共步）。 */
static void
read_facts(struct d3d12_video_facts *f)
{
   d3d12_video_facts_read(f);
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 值名与纯判定（d3d12_video_rules.h）：编码两个开关的宽值名、窄名单，实验开
 * 关的四种原文。 */
static void
case_rules(void)
{
   int known;

   CHECK(wcscmp(D3D12_VIDEO_ENC_SWITCH_H264, L"VideoEncodeH264") == 0);
   CHECK(wcscmp(D3D12_VIDEO_ENC_SWITCH_HEVC, L"VideoEncodeHevc") == 0);
   CHECK(wcscmp(D3D12_VIDEO_ENC_SWITCH_H264_LTR, L"VideoEncodeH264Ltr") == 0);
   CHECK(strcmp(d3d12_video_switch_names[0], "VideoDecodeH264") == 0);
   CHECK(strcmp(d3d12_video_switch_names[1], "VideoDecodeHevc") == 0);
   CHECK(strcmp(d3d12_video_switch_names[2], "VideoEncodeH264") == 0);
   CHECK(strcmp(d3d12_video_switch_names[3], "VideoEncodeHevc") == 0);
   CHECK(strcmp(d3d12_video_switch_names[4], "VideoEncodeH264Ltr") == 0);

   /* 实验开关 RK_D3D12_VIDEO_CAPS：不存在或 "0" 为关，"1" 为开，其它值按关并
    * 给原因（known 置 0）。 */
   CHECK(d3d12_video_caps_switch_from_text(NULL, &known) == 0 && known == 1);
   CHECK(d3d12_video_caps_switch_from_text("", &known) == 0 && known == 0);
   CHECK(d3d12_video_caps_switch_from_text("0", &known) == 0 && known == 1);
   CHECK(d3d12_video_caps_switch_from_text("1", &known) == 1 && known == 1);
   CHECK(d3d12_video_caps_switch_from_text("2", &known) == 0 && known == 0);
   CHECK(d3d12_video_caps_switch_from_text("yes", &known) == 0 && known == 0);

   /* 编码开关的开与关经 C 外壳的同一个判定（存在且为 1 才开）。 */
   CHECK(vcore_c_switch_on(1, 1u) == 1);
   CHECK(vcore_c_switch_on(1, 2u) == 0);
   CHECK(vcore_c_switch_on(0, 1u) == 0);
}

/* 用例 #1：开发板默认（VideoAv1 = 1、VideoEnc = 1 的那一组节点），四个开关
 * 都不存在，0xE08 用视频开那一组实测读数。 */
static void
case_board_default(void)
{
   struct d3d12_video_facts f;

   fake_reset();
   add_default_board_adapter();
   add_other_adapter();

   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);

   /* 节点映射 1、2、3、0、0，queried 3；序号 4 停下（内核的拒绝码）。 */
   CHECK(f.nodes_read == 1);
   CHECK(f.node_ordinal[0] == 1);
   CHECK(f.node_ordinal[1] == 2);
   CHECK(f.node_ordinal[2] == 3);
   CHECK(f.node_ordinal[3] == 0);
   CHECK(f.node_ordinal[4] == 0);
   CHECK(f.nodes_queried == 3);
   CHECK(f.nodes_stop_nt == 0xC000000Du);

   /* 五个开关都关，原因"不存在"（missing）。 */
   for (unsigned i = 0; i < D3D12_VIDEO_SWITCH_COUNT; ++i) {
      CHECK(f.sw[i].kind == D3D12_VIDEO_SWITCH_MISSING);
      CHECK(f.sw[i].value == 0);
   }

   /* 0xE08 的实测读数与两个原值。 */
   CHECK(f.e08_ok == 1);
   CHECK(f.e08_nt == 0);
   CHECK(f.e08_status == 0);
   CHECK(f.e08_backfill == 104);
   CHECK(f.e08_size == 104);
   CHECK(f.e08_version == 2);
   CHECK(f.e08_nodes == 3);
   CHECK(f.e08_video_enable == 1);
   CHECK(f.e08_running == 1);

   /* 没有失败的一步；实验开关未设按关。 */
   CHECK(f.fail_step[0] == '\0');
   CHECK(f.fail_why[0] == '\0');
   CHECK(f.video_caps_on == 0 && f.video_caps_known == 1);

   /* 汇总行逐字（期望串先按格式写出）。 */
   CHECK(sink_contains(
      "video: caps summary node-map VDPU381=1 VDPU981=2 VEPU580=3 VDPU121=0 "
      "RKJPEGD=0 RGA3=0 IEP2=0 queried=3 stop-nt=0xc000000d "
      "h264-switch=missing(0) hevc-switch=missing(0) "
      "enc-h264-switch=missing(0) enc-hevc-switch=missing(0) "
      "e08=read backfill=104 size=104 ver=2 nodes=3 video-enable=1 running=1 "
      "video-caps-switch=off"));
   CHECK(sink_contains("enc-h264-ltr-switch=missing(0)"));
}

/* 用例 #2：AV1 关、编码开（节点 0 Mali、1 VDPU381、2 VEPU580），
 * VideoEncodeH264 = 1。 */
static void
case_av1_off_enc_on(void)
{
   struct fake_adapter *a;
   struct d3d12_video_facts f;

   fake_reset();
   a = add_default_board_adapter();
   /* 覆盖成 #2 的节点表：只有 VDPU381 与 VEPU580 两个视频节点。 */
   a->node_count = 3;
   a->nodes[2].name = L"VEPU580";
   a->nodes[2].engine_type = DXGK_ENGINE_TYPE_VIDEO_ENCODE;
   a->sw[2].present = 1;
   a->sw[2].is_dword = 1;
   a->sw[2].dword = 1;

   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);

   /* 映射 1、0、2、0、0。 */
   CHECK(f.nodes_read == 1);
   CHECK(f.node_ordinal[0] == 1);
   CHECK(f.node_ordinal[1] == 0);
   CHECK(f.node_ordinal[2] == 2);
   CHECK(f.node_ordinal[3] == 0);
   CHECK(f.node_ordinal[4] == 0);
   CHECK(f.nodes_queried == 2);
   CHECK(f.nodes_stop_nt == 0xC000000Du);

   /* 编码 H.264 开（读到 REG_DWORD = 1）；解码两个仍不存在。 */
   CHECK(f.sw[2].kind == D3D12_VIDEO_SWITCH_ON);
   CHECK(f.sw[2].value == 1);
   CHECK(f.sw[0].kind == D3D12_VIDEO_SWITCH_MISSING);
   CHECK(f.sw[1].kind == D3D12_VIDEO_SWITCH_MISSING);
   /* 开关的判定经 C 外壳的同一个判定：编码 H.264 开、解码两个关。 */
   CHECK(vcore_c_switch_on(f.sw[2].kind == D3D12_VIDEO_SWITCH_ON,
                           f.sw[2].value) == 1);
   CHECK(vcore_c_switch_on(f.sw[0].kind == D3D12_VIDEO_SWITCH_ON,
                           f.sw[0].value) == 0);

   /* 汇总行：enc-h264-switch=on(1)。 */
   CHECK(sink_contains(
      "video: caps summary node-map VDPU381=1 VDPU981=0 VEPU580=2 VDPU121=0 "
      "RKJPEGD=0 RGA3=0 IEP2=0 queried=2 stop-nt=0xc000000d "
      "h264-switch=missing(0) hevc-switch=missing(0) "
      "enc-h264-switch=on(1) enc-hevc-switch=missing(0) "
      "e08=read backfill=104 size=104 ver=2 nodes=3 video-enable=1 running=1 "
      "video-caps-switch=off"));
}

/* 用例 #3：开关值 0、2、0xFFFFFFFF 与类型不是 REG_DWORD 各一次（四个开关各
 * 占一种）。0、2 与 0xFFFFFFFF 都是"读到 REG_DWORD 但值不是 1"（关，取值原样
 * 带出），第四个是类型不符（wrong-type）；四个条目互不相同。 */
static void
case_switch_values(void)
{
   struct fake_adapter *a;
   struct d3d12_video_facts f;

   fake_reset();
   a = add_default_board_adapter();
   a->sw[0].present = 1;
   a->sw[0].is_dword = 1;
   a->sw[0].dword = 0;
   a->sw[1].present = 1;
   a->sw[1].is_dword = 1;
   a->sw[1].dword = 2;
   a->sw[2].present = 1;
   a->sw[2].is_dword = 1;
   a->sw[2].dword = 0xFFFFFFFFul;
   a->sw[3].present = 1;
   a->sw[3].is_dword = 0;

   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);

   CHECK(f.sw[0].kind == D3D12_VIDEO_SWITCH_OFF_VALUE);
   CHECK(f.sw[0].value == 0);
   CHECK(f.sw[1].kind == D3D12_VIDEO_SWITCH_OFF_VALUE);
   CHECK(f.sw[1].value == 2);
   CHECK(f.sw[2].kind == D3D12_VIDEO_SWITCH_OFF_VALUE);
   CHECK(f.sw[2].value == 0xFFFFFFFFu);
   CHECK(f.sw[3].kind == D3D12_VIDEO_SWITCH_WRONG_TYPE);
   CHECK(f.sw[3].value == 0);

   /* 四个条目的短词与取值各不相同（前三个同短词、取值不同）。 */
   CHECK(sink_contains(
      "h264-switch=off-value(0) hevc-switch=off-value(2) "
      "enc-h264-switch=off-value(4294967295) enc-hevc-switch=wrong-type(0)"));
}

/* 用例 #4：转义回 STATUS_UNSUCCESSFUL；回填 60 字节；视频关那一组实测读数。
 * 前两种 ok 假、五项 0、汇总行写 nt 与回填；第三种 ok 真、VideoEnable 0。 */
static void
case_escape_failures(void)
{
   struct fake_adapter *a;
   struct d3d12_video_facts f;

   /* a：转义回 STATUS_UNSUCCESSFUL（0xC0000001）。 */
   fake_reset();
   a = add_default_board_adapter();
   a->escape_fail = 1;
   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);
   CHECK(f.e08_ok == 0);
   CHECK(f.e08_nt == 0xC0000001u);
   CHECK(f.e08_status == 0);
   CHECK(f.e08_backfill == 0);
   CHECK(f.e08_size == 0 && f.e08_version == 0 && f.e08_nodes == 0);
   CHECK(f.e08_video_enable == 0 && f.e08_running == 0);
   CHECK(strcmp(f.fail_step, "e08") == 0);
   CHECK(strstr(f.fail_why, "D3DKMTEscape code=0x0e08 nt=0xc0000001") != NULL);
   /* 汇总行写 nt 与回填。 */
   CHECK(sink_contains(
      "e08=read-failed e08-nt=0xc0000001 e08-status=0x00000000 backfill=0 "
      "size=0 ver=0 nodes=0 video-enable=0 running=0"));
   /* 节点映射与开关的读数不受 0xE08 的影响。 */
   CHECK(f.node_ordinal[0] == 1 && f.nodes_queried == 3);
   CHECK(f.sw[0].kind == D3D12_VIDEO_SWITCH_MISSING);

   /* b：回填 60 字节（不足版本 1 的 64）。 */
   fake_reset();
   a = add_default_board_adapter();
   a->e08_backfill = 60;
   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);
   CHECK(f.e08_ok == 0);
   CHECK(f.e08_nt == 0);
   CHECK(f.e08_status == 0);
   CHECK(f.e08_backfill == 60);
   CHECK(f.e08_size == 0 && f.e08_version == 0 && f.e08_nodes == 0);
   CHECK(f.e08_video_enable == 0 && f.e08_running == 0);
   CHECK(strcmp(f.fail_step, "e08") == 0);
   CHECK(strstr(f.fail_why, "backfill=60 expected-at-least=64") != NULL);
   CHECK(sink_contains(
      "e08=read-failed e08-nt=0x00000000 e08-status=0x00000000 backfill=60 "
      "size=0 ver=0 nodes=0 video-enable=0 running=0"));

   /* c：视频关那一组实测读数（版本 2：nodes1、VideoEnable0、Running0）。 */
   fake_reset();
   a = add_default_board_adapter();
   a->e08_nodes = 1;
   a->e08_video_enable = 0;
   a->e08_running = 0;
   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);
   CHECK(f.e08_ok == 1);
   CHECK(f.e08_backfill == 104);
   CHECK(f.e08_size == 104 && f.e08_version == 2 && f.e08_nodes == 1);
   CHECK(f.e08_video_enable == 0 && f.e08_running == 0);
   CHECK(f.fail_step[0] == '\0');
   CHECK(sink_contains(
      "e08=read backfill=104 size=104 ver=2 nodes=1 video-enable=0 running=0"));
}

/* 用例 #5：枚举里没有本驱动的适配器——映射全 0、ok 假，汇总行写没有认出
 * 本 GPU 的原因。 */
static void
case_no_our_adapter(void)
{
   struct d3d12_video_facts f;

   fake_reset();
   add_other_adapter();
   add_other_adapter();

   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);

   CHECK(f.nodes_read == 0);
   for (unsigned i = 0; i < 5; ++i)
      CHECK(f.node_ordinal[i] == 0);
   CHECK(f.nodes_queried == 0);
   CHECK(f.e08_ok == 0);
   CHECK(f.e08_nt == 0 && f.e08_status == 0 && f.e08_backfill == 0);
   CHECK(f.sw[0].kind == D3D12_VIDEO_SWITCH_MISSING);
   CHECK(strcmp(f.fail_step, "find-adapter") == 0);
   CHECK(strstr(f.fail_why, "no adapter answers QKGR with a render side "
                           "(adapters=2)") != NULL);
   /* 两台别家的适配器都被关掉。 */
   CHECK(g_close_calls == 2);
   CHECK(sink_contains(
      "video: caps summary node-map not-read (no adapter answers QKGR with a "
      "render side (adapters=2)) "
      "h264-switch=missing(0) hevc-switch=missing(0) "
      "enc-h264-switch=missing(0) enc-hevc-switch=missing(0) "
      "e08=read-failed e08-nt=0x00000000 e08-status=0x00000000 backfill=0 "
      "size=0 ver=0 nodes=0 video-enable=0 running=0 "
      "video-caps-switch=off"));
}

/* 用例 #6：同 #1，经适配器对象连续取用三次——假 gdi32 只被调一轮，汇总行
 * 只写一行。 */
static void
case_adapter_read_once(void)
{
   D3D12DDIARG_OPENADAPTER args;
   struct d3d12_fake_rt rt;
   const struct d3d12_video_facts *f1;
   const struct d3d12_video_facts *f2;
   const struct d3d12_video_facts *f3;

   fake_reset();
   add_default_board_adapter();
   add_other_adapter();

   d3d12_log_reset_for_test();
   sink_reset();

   d3d12_fake_rt_init(&rt);
   CHECK(d3d12_fake_rt_open(&rt, &args) == S_OK);
   f1 = d3d12_adapter_video_facts(args.hAdapter.pDrvPrivate);
   CHECK(f1 != NULL);
   CHECK(f1->nodes_read == 1);
   CHECK(f1->node_ordinal[0] == 1);
   CHECK(f1->e08_ok == 1);
   /* 一轮 = 枚举两次（容量一次加清单一次）加转义一次。 */
   CHECK(g_enum_calls == 2);
   CHECK(g_escape_calls == 1);

   f2 = d3d12_adapter_video_facts(args.hAdapter.pDrvPrivate);
   f3 = d3d12_adapter_video_facts(args.hAdapter.pDrvPrivate);
   CHECK(f1 == f2 && f2 == f3);
   CHECK(f1->nodes_queried == f2->nodes_queried);
   CHECK(g_enum_calls == 2);
   CHECK(g_escape_calls == 1);
   CHECK(sink_count("video: caps summary ") == 1);
}

/* 用例 #7：实验开关的环境变量不存在、0、1、yes——关、关、开、关，yes 写
 * 一行原因。 */
static void
case_video_caps_switch(void)
{
   struct d3d12_video_facts f;

   fake_reset();
   add_default_board_adapter();

   /* 不存在（注入钩子给空串）。 */
   d3d12_video_facts_set_test_video_caps_env("");
   read_facts(&f);
   CHECK(f.video_caps_on == 0 && f.video_caps_known == 1);

   /* "0"。 */
   d3d12_video_facts_set_test_video_caps_env("0");
   read_facts(&f);
   CHECK(f.video_caps_on == 0 && f.video_caps_known == 1);

   /* "1"。 */
   d3d12_video_facts_set_test_video_caps_env("1");
   read_facts(&f);
   CHECK(f.video_caps_on == 1 && f.video_caps_known == 1);
   CHECK(sink_contains("video-caps-switch=on"));

   /* "yes"：按关并写一行原因。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_video_facts_set_test_video_caps_env("yes");
   read_facts(&f);
   CHECK(f.video_caps_on == 0 && f.video_caps_known == 0);
   CHECK(sink_contains("video-caps-switch=off"));
   CHECK(sink_contains("video caps switch: RK_D3D12_VIDEO_CAPS=\"yes\": "
                       "unknown value, use 0 (accepted: 0, 1)"));

   d3d12_video_facts_set_test_video_caps_env(NULL);
}

/* VideoEncodeH264Ltr 开关（sw[4]）：缺省 missing、1 为 on、0/2 为 off-value、
 * 非 DWORD 为 wrong-type，并核对汇总行里的 enc-h264-ltr-switch=。 */
static void
case_h264_ltr_switch(void)
{
   struct fake_adapter *a;
   struct d3d12_video_facts f;

   fake_reset();
   a = add_default_board_adapter();
   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].present = 1;
   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].is_dword = 1;
   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].dword = 1;
   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);
   CHECK(f.sw[D3D12_VIDEO_SW_ENC_H264_LTR].kind == D3D12_VIDEO_SWITCH_ON);
   CHECK(f.sw[D3D12_VIDEO_SW_ENC_H264_LTR].value == 1u);
   CHECK(sink_contains("enc-h264-ltr-switch=on(1)"));

   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].dword = 0;
   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);
   CHECK(f.sw[D3D12_VIDEO_SW_ENC_H264_LTR].kind == D3D12_VIDEO_SWITCH_OFF_VALUE);
   CHECK(f.sw[D3D12_VIDEO_SW_ENC_H264_LTR].value == 0u);
   CHECK(sink_contains("enc-h264-ltr-switch=off-value(0)"));

   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].dword = 2;
   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);
   CHECK(f.sw[D3D12_VIDEO_SW_ENC_H264_LTR].kind == D3D12_VIDEO_SWITCH_OFF_VALUE);
   CHECK(f.sw[D3D12_VIDEO_SW_ENC_H264_LTR].value == 2u);
   CHECK(sink_contains("enc-h264-ltr-switch=off-value(2)"));

   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].is_dword = 0;
   d3d12_log_reset_for_test();
   sink_reset();
   read_facts(&f);
   CHECK(f.sw[D3D12_VIDEO_SW_ENC_H264_LTR].kind == D3D12_VIDEO_SWITCH_WRONG_TYPE);
   CHECK(sink_contains("enc-h264-ltr-switch=wrong-type(0)"));
}

int
main(void)
{
   static const struct d3d12_policy_input accept_input = {
      "d3d12videofactstest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };
   struct d3d12_video_facts_kmt kmt;

   kmt.enum_adapters2 = (void *)&fake_enum_adapters2;
   kmt.query_adapter_info = (void *)&fake_query_adapter_info;
   kmt.escape = (void *)&fake_escape;
   kmt.close_adapter = (void *)&fake_close_adapter;

   /* 日志全程走输出钩子；放行门与能力开关装测试输入，不读这台电脑的开关。 */
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   /* gdi32 全程用假表；实验开关的原文除 #7 外按未设给空串。 */
   d3d12_video_facts_set_test_kmt(&kmt);
   d3d12_video_facts_set_test_video_caps_env("");

   case_rules();
   case_board_default();
   case_av1_off_enc_on();
   case_switch_values();
   case_escape_failures();
   case_no_our_adapter();
   case_adapter_read_once();
   case_video_caps_switch();
   case_h264_ltr_switch();

   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_video_facts_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
