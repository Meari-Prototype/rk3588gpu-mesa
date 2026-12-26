/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频能力分派的单测（meson test，套件 d3d12，名称 VID-D12V-DDI (caps)；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_video_caps.c（pfnGetCaps 的分派、56 类的回答）、
 * d3d12_video_enc_layout.h（编码器堆的块大小、不透明元数据与访问对齐）与
 * d3d12_video_rules.h 的三类判定纯函数。设备视频表经
 * d3d12_ddi_stubs_video_device 填桩、d3d12_ddi_area_video 装
 * pfnGetCaps（与填表入口同一写法）后逐类调用。视频事实经 d3d12_video_facts.h
 * 的两个注入钩子传入假的 gdi32 与实验开关原文（节点表、0xE08 与四个开关都按假
 * 表回答），每台适配器的只读一次由适配器对象保证；设备对象自带 adapter 指针，
 * 判定经 d3d12_adapter_video_facts 取事实。三个"已实现"常量经
 * d3d12_video_caps_set_test_implemented 覆盖（解码用例把解码置 1，处理用例把
 * 处理置 1，编码用例开实验开关）。
 *
 * 期望值（下面表里的节点映射与能力按假表的节点、0xE08 的 VideoEnable 与实验
 * 开关逐项推出：
 *   - 七种节点映射（C1、C2、C3、C4、C7、C8、C9）× 编码开关四种（none、enc264、
 *     encHevc、both）的能力三位（dec/proc/enc，proc 恒真）取节点表与编码开关；
 *   - 三种门（常量全 0 且实验关；常量全 0 且实验开；常量全 1 且实验关）的报出
 *     三位 = 有能力且（已实现或实验开），与下表的期望逐行相同；
 *   - 扩展特性登记表的 VIDEO 行报不报 = 节点表与编码开关，报出时 Versions(2) 为
 *     [44, 30]（D3D12DDI_FEATURE_VERSION_VIDEO_0113_0、_0099_0）；
 *   - 解码 11 类（T5）：profile 清单与计数、每行的输出格式、DECODE_SUPPORT 的
 *     支持判定（尺寸界经 C 外壳的 vcore_c_decoder_size_supported）、加密方案
 *     NONE 一项、转换能力（输出 NV12 或 P010、两侧格式与颜色空间经共用的格式对
 *     判定、缩放范围 2×2～解码尺寸、EVEN_DIMENSIONS_ONLY）、直方图能力（分量
 *     0x7、256 箱、计数 32 位；profile 的输出格式与尺寸界）、受保护资源不支持、
 *     DECODER_HEAP_SIZE 的 L0 等于 C 外壳 vcore_c_dec_heap_bytes 对同一输入的
 *     结果（各块的字节数在 vcore_c_test.c 按同一组库函数逐块求和核对）、L1 恒 0；
 *   - 处理与其余 19 类：PROCESS_SUPPORT 的支持判定（格式方向与转换核对
 *     经 C 外壳的 vcore_c_vp_*，特性位只有 ALPHA_FILL、ALPHA_BLENDING、
 *     ROTATION、FLIP，去隔行只有 BOB，滤镜四项的范围与 VideoProcessorState_
 *     test.cpp 对同一滤镜的期望相同，缩放上下界取 d3d12_video_rules.h 的常量）、
 *     最大输入 8 路、REFERENCE_INFO 过去与将来帧 0、PROCESSOR_SIZE 三版同答
 *     常量 0、运动估计 NONE 与全 0、扩展命令 0 条与五类 E_INVALIDARG、加密与
 *     内容保护四类 E_INVALIDARG（各写一行）、架构 IOCoherent TRUE、处理的受
 *     保护资源 NONE。
 *   - 编码 15 类与协商（换算层与编码库的判定与常量经 d3d12_video_enc_map.h / venc_h264.h /
 *     venc_h265.h 的同一份，布局块的期望按库的布局函数逐块求和）：ENCODER_
 *     CODEC 的三个标准按各自的开关分、PROFILE_LEVEL 的档与上下界、分辨率范围
 *     与倍数 2、输入格式只收 NV12、码率模式 CQP/CBR/VBR、帧内刷新与子区域只
 *     收 NONE 与 FULL_FRAME、44 号对 H.264 不支持、CODEC_CONFIGURATION_
 *     SUPPORT 的 H.264 出参（MAIN 0x1、HIGH 0x9、去块 0x7）与 HEVC 入参
 *     （mesa 依次试的六组都不支持、库收的组合支持）、按 mesa 次序的 H.264
 *     CBR 协商（GOP 用 POC 类型 0 与 2 各一次，SuggestedLevel 是库按尺寸取的
 *     档；支持位是 0x343——GENERAL_SUPPORT_OK 与码率控制的四位（重配置、逐块
 *     QP 调整、可调 QP 范围、起始 QP），_0080_2 版是 0x43）、QVBR 与出界分辨率的
 *     验证位、HEVC 的 TU 尺寸与变换层次深度不在库
 *     收的组合里时答不支持、PICTURE_CONTROL 五项、CODEC_CONFIGURATION_
 *     SUPPORT 与 PICTURE_CONTROL 的指针描述（DataSize 与指针）在答复里
 *     原样保留、RESOURCE_REQUIREMENTS 的对齐与元数据大小、ENCODER_HEAP_SIZE
 *     的 L0、SUPPORT1 同协商的结论。
 *   - 综合查询的 MaxReferenceFramesInDPB 不判支持（case_encode_support_dpb）：
 *     输入取开发板上 hmftenc 一次会话的两组查询（上游 d3d12 驱动的探测组与前端
 *     设输出类型时的致因组），DPB 取 0、1、2、16 时同一组输入的答复逐项相同，
 *     41 与 45 同答，大于 MaxDPBCapacity 时写一行说明。
 *   - 视频特性版本 44 新增的十类（47～56）：47、54、55 的前一段字段与旧类 43、
 *     45、39 对同一输入的回答相同；52 的 CUSTOM 输入按查找表的配置回答（三组
 *     支持位、1024 项、两种插值与四个维度，表格式不合时整组不支持），其余输入
 *     与旧类 5 相同；53 与旧类 9 回答相同并核每路的查找表配置；48、49、50、51、
 *     56 回答不支持并各写一行原因。
 *
 *   - 三类判定经 d3d12_video_caps_classes 交出的一份：C1、C3 两种节点表下
 *     报出三位与同一设备的 FEATURE_AREA 三个布尔相同，能力位按节点表（C3 没有
 *     VEPU580 的节点时编码无能力），取两次结果相同；"报出了收 YUY2 的 profile"
 *     一位按节点表（配置 A 的节点映射有 RKJPEGD 时为 1，C1、C3 没有时为 0）；
 *     设备为空时写原因、出参全零。
 *   - 真实输入：节点表取内核 driver/ddi.c 的
 * FriendlyName 与引擎类型（节点 0 "Mali-G610 CSF" 报 DXGK_ENGINE_TYPE_3D，解码
 * 节点报 VIDEO_DECODE，编码节点报 VIDEO_ENCODE；序号超出报出的节点数时内核回
 * STATUS_INVALID_PARAMETER 0xC000000D，查询停下）；0xE08 用开发板实测的版本 2
 * 读数（size 104、version 2、回填 104；C8 视频关 VideoEnable0，C9 硬件调度
 * Running0）；注册表查询的回法照 D3D9VideoCaps.h 的开发板证据；枚举第一次
 * 回 BUFFER_TOO_SMALL。解码转换与直方图的用例取探针 -vdec 实际交的尺寸与格式
 * （H.264 段 320×240 NV12、HEVC Main10 段 320×256 P010），两侧颜色空间取 YCbCr
 * 限范围 BT.709（8）与 YCbCr 限范围 BT.2020 G2084（13）；限制：开发板尚未查过的
 * 枚举输入"未定""未指定"一类的取值：DecodeColorSpace 取 4（RESERVED）、17
 * （RGB 全范围 BT.2020，与 NV12 类型不符）与 0xFFFFFFFF（CUSTOM）。
 * 0xE08 之外的能力查询入参按 WDK 头的结构大小输入，节点
 * 号与表外类型按分派的约定输入。日志走输出钩子（d3d12_log_set_sink），不写日
 * 志文件。
 * 文档：VID-D12V
 */

#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_ext_features.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_video_caps.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_enc_rules.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_rules.h"
#include "d3d12_video_vp.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* d3dkmthk.h 的 D3DKMT 枚举、查询与转义（假的 gdi32 按同一组原型）。 */
#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif
#include <d3dkmthk.h>

/* 0xE08 的信封与出参（rkgpu_esc_hdr、rkgpu_video_state）。 */
#include "rk3588gpu_wddm.h"

/* C 外壳：0xE08 请求缓冲的字数。 */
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

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_video_facts_test.c）。 */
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
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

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

/* ---- 假的 gdi32（写法同 d3d12_video_facts_test.c） ------------------------- */

struct fake_switch {
   int present;
   int is_dword;
   unsigned long dword;
};

struct fake_node {
   const wchar_t *name;
   unsigned engine_type;
};

struct fake_adapter {
   int ours;
   unsigned luid_high, luid_low;
   unsigned sources;
   unsigned node_count;
   struct fake_node nodes[8];
   struct fake_switch sw[D3D12_VIDEO_SWITCH_COUNT];
   int escape_fail;
   int e08_present;
   uint32_t e08_size, e08_version, e08_nodes, e08_video_enable, e08_running;
   uint32_t e08_backfill;
};

static struct fake_adapter g_adapters[4];
static unsigned g_adapter_count;
static int g_enum_calls;
static int g_escape_calls;
static int g_close_calls;

static const struct fake_adapter *
fake_adapter_of(D3DKMT_HANDLE hAdapter)
{
   if (hAdapter == 0 || (unsigned)hAdapter > g_adapter_count)
      return NULL;
   return &g_adapters[hAdapter - 1];
}

static void
fake_node_name(WCHAR *dst, const wchar_t *src)
{
   size_t i;

   for (i = 0; src[i] != 0 && i + 1 < DXGK_MAX_METADATA_NAME_LENGTH; ++i)
      dst[i] = src[i];
   dst[i] = 0;
}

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
         h.Magic = 0x41424344u;
      }
      memcpy(buf, &h, sizeof h);
      return 0;
   }
   case KMTQAITYPE_NODEMETADATA: {
      D3DKMT_NODEMETADATA *md = (D3DKMT_NODEMETADATA *)q->pPrivateDriverData;
      unsigned ordinal = md->NodeOrdinalAndAdapterIndex & 0xFFFFu;

      if (!ad->ours)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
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
      if (info->QueryType != (D3DDDI_QUERYREGISTRY_TYPE)1u ||
          info->ValueType != REG_DWORD)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      for (i = 0; i < D3D12_VIDEO_SWITCH_COUNT; ++i)
         if (wcscmp(info->ValueName, kmt_switch_names[i]) == 0)
            break;
      if (i == D3D12_VIDEO_SWITCH_COUNT)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      if (!ad->sw[i].present)
         return (NTSTATUS)0xC0000034L;
      if (!ad->sw[i].is_dword)
         return (NTSTATUS)0xC000000DL;
      info->Status = 0;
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
   if (!ad || !ad->ours || esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE ||
       esc->hDevice != 0 || esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   if (ad->escape_fail || !ad->e08_present)
      return (NTSTATUS)0xC0000001L;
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

/* ---- 七种节点映射与四种编码开关 --------------------------------------------- */

/* 一次组合的节点映射：单元 1～5 的节点序（0 = 没有），0xE08 的 VideoEnable 与
 * Running。C9 是硬件调度（Running 0，内核不运行视频，一行 profile 都不报）。C10
 * 是补的组：七组节点映射里没有 rkjpegd 的节点，MJPEG、JPEG 的 4:2:2 行另收 YUY2
 * 输出，核这两个 profile 的直方图与转换拒绝时要有它的节点（节点 4）。 */
struct node_case {
   const char *name;
   unsigned unit_ordinal[5];
   unsigned video_enable;
   unsigned running;
};

static const struct node_case node_cases[] = {
   { "C1", { 1, 2, 3, 0, 0 }, 1, 1 },
   { "C2", { 1, 0, 2, 0, 0 }, 1, 1 },
   { "C3", { 1, 2, 0, 0, 0 }, 1, 1 },
   { "C4", { 1, 0, 0, 0, 0 }, 1, 1 },
   { "C7", { 0, 0, 1, 0, 0 }, 1, 1 },
   { "C8", { 1, 2, 3, 0, 0 }, 0, 1 },
   { "C9", { 1, 2, 3, 0, 0 }, 1, 0 },
   { "C10", { 1, 2, 3, 0, 4 }, 1, 1 },
};

/* 编码开关的四种组合（解码两个开关在组合表里都没设，按"键里没有"配置）；解码两
 * 开关另有一种都开的组合，T5 起的解码用例用（T4 的真值表用例不解码开关）。 */
struct sw_combo {
   const char *name;
   int enc264, enchevc;
   int dec264, dechevc;
};

static const struct sw_combo sw_combos[] = {
   { "none", 0, 0, 0, 0 },
   { "enc264", 1, 0, 0, 0 },
   { "encHevc", 0, 1, 0, 0 },
   { "both", 1, 1, 0, 0 },
};

static const struct sw_combo sw_dec_both = { "dec-both", 0, 0, 1, 1 };

/* 能力三位（proc 恒真，不列）：dec 与 enc 由节点表与编码开关决定（能力与门无关，
 * 门只影响报出）。 */
struct caps_expect {
   const char *case_name;
   const char *sw_name;
   int dec_cap, enc_cap;
};

static const struct caps_expect caps_expect_table[] = {
   { "C1", "none", 1, 0 },    { "C1", "enc264", 1, 1 },
   { "C1", "encHevc", 1, 1 }, { "C1", "both", 1, 1 },
   { "C2", "none", 1, 0 },    { "C2", "enc264", 1, 1 },
   { "C2", "encHevc", 1, 1 }, { "C2", "both", 1, 1 },
   { "C3", "none", 1, 0 },    { "C3", "enc264", 1, 0 },
   { "C3", "encHevc", 1, 0 }, { "C3", "both", 1, 0 },
   { "C4", "none", 1, 0 },    { "C4", "enc264", 1, 0 },
   { "C4", "encHevc", 1, 0 }, { "C4", "both", 1, 0 },
   { "C7", "none", 0, 0 },    { "C7", "enc264", 0, 1 },
   { "C7", "encHevc", 0, 1 }, { "C7", "both", 0, 1 },
   { "C8", "none", 0, 0 },    { "C8", "enc264", 0, 0 },
   { "C8", "encHevc", 0, 0 }, { "C8", "both", 0, 0 },
   { "C9", "none", 0, 0 },    { "C9", "enc264", 0, 0 },
   { "C9", "encHevc", 0, 0 }, { "C9", "both", 0, 0 },
   { "C10", "none", 1, 0 },    { "C10", "enc264", 1, 1 },
   { "C10", "encHevc", 1, 1 }, { "C10", "both", 1, 1 },
};

/* 三种门：三个"已实现"常量的覆盖取值与实验开关 RK_D3D12_VIDEO_CAPS 的注入
 * 原文（空串按未设，"1" 按开）。名字取门的三种组合。 */
struct gate_case {
   const char *name;
   int impl[3];
   const char *env;
};

static const struct gate_case gates[] = {
   { "ready=000 exp=0", { 0, 0, 0 }, "" },
   { "ready=000 exp=1", { 0, 0, 0 }, "1" },
   { "ready=111 exp=0", { 1, 1, 1 }, "" },
};

/* 单元号 1～5 的节点名与引擎类型（内核 driver/ddi.c 的取值）。 */
static const wchar_t *const unit_names[5] = {
   L"VDPU381", L"VDPU981", L"VEPU580", L"VDPU121", L"RKJPEGD",
};
static const unsigned unit_engine[5] = {
   DXGK_ENGINE_TYPE_VIDEO_DECODE, DXGK_ENGINE_TYPE_VIDEO_DECODE,
   DXGK_ENGINE_TYPE_VIDEO_ENCODE, DXGK_ENGINE_TYPE_VIDEO_DECODE,
   DXGK_ENGINE_TYPE_VIDEO_DECODE,
};

/* 配一台本驱动的适配器并打开，设备对象指到它。环境变量与门在调用前设好。 */
static struct d3d12_fake_rt rt;
static D3D12DDIARG_OPENADAPTER open_args;
static struct d3d12_device dev;
static D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 video_table;
static D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 ext;

static void
open_case_adapter(const struct node_case *nc, const struct sw_combo *sw)
{
   struct fake_adapter *a;
   unsigned u, max_ordinal = 0;

   fake_reset();
   d3d12_fake_rt_reset_records(&rt);
   a = &g_adapters[g_adapter_count++];
   a->ours = 1;
   a->luid_low = g_adapter_count;
   a->sources = 1;
   a->nodes[0].name = L"Mali-G610 CSF";
   a->nodes[0].engine_type = DXGK_ENGINE_TYPE_3D;
   for (u = 0; u < 5; ++u) {
      unsigned ordinal = nc->unit_ordinal[u];

      if (ordinal == 0)
         continue;
      a->nodes[ordinal].name = unit_names[u];
      a->nodes[ordinal].engine_type = unit_engine[u];
      if (ordinal > max_ordinal)
         max_ordinal = ordinal;
   }
   a->node_count = max_ordinal + 1;
   a->e08_present = 1;
   a->e08_size = 104;
   a->e08_version = 2;
   a->e08_nodes = max_ordinal;
   a->e08_video_enable = nc->video_enable;
   a->e08_running = nc->running;
   a->e08_backfill = 104;
   if (sw->dec264) {
      a->sw[0].present = 1;
      a->sw[0].is_dword = 1;
      a->sw[0].dword = 1;
   }
   if (sw->dechevc) {
      a->sw[1].present = 1;
      a->sw[1].is_dword = 1;
      a->sw[1].dword = 1;
   }
   if (sw->enc264) {
      a->sw[2].present = 1;
      a->sw[2].is_dword = 1;
      a->sw[2].dword = 1;
   }
   if (sw->enchevc) {
      a->sw[3].present = 1;
      a->sw[3].is_dword = 1;
      a->sw[3].dword = 1;
   }

   sink_reset();
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   memset(&dev, 0, sizeof dev);
   dev.adapter = open_args.hAdapter.pDrvPrivate;
}

static D3D12DDI_HDEVICE
hdevice(void)
{
   D3D12DDI_HDEVICE h;

   h.pDrvPrivate = &dev;
   return h;
}

/* 打开一台适配器并显式给 VideoEncodeH264Ltr 一个读数：这个开关缺省开，要考"关"的
 * 那一侧（H.264 报 MaxLongTermReferences=0、MaxDPBCapacity=1）就得在键里写非 1 的
 * REG_DWORD。事实在 OpenAdapter 读一次，所以先写读数再重开一次。 */
static void
open_case_adapter_ltr(const struct node_case *nc, const struct sw_combo *sw,
                      int ltr_present, int ltr_is_dword, unsigned long ltr_val)
{
   struct fake_adapter *a;

   open_case_adapter(nc, sw);
   a = &g_adapters[0];
   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].present = ltr_present;
   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].is_dword = ltr_is_dword;
   a->sw[D3D12_VIDEO_SW_ENC_H264_LTR].dword = ltr_val;
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   memset(&dev, 0, sizeof dev);
   dev.adapter = open_args.hAdapter.pDrvPrivate;
}

/* FEATURE_AREA_SUPPORT 的一次查询（NodeIndex 在结构里）。 */
static HRESULT
query_feature_area(D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053 *data)
{
   D3D12DDIARG_VIDEO_GETCAPS_0020 args;

   memset(&args, 0, sizeof args);
   args.Type = D3D12DDICAPS_TYPE_VIDEO_0053_FEATURE_AREA_SUPPORT;
   args.pData = data;
   args.DataSize = (UINT)sizeof(*data);
   return video_table.pfnGetCaps(hdevice(), &args);
}

/* ---- 1、2. 真值表：FEATURE_AREA 与扩展特性登记表 --------------------------- */

/* 渲染通道开关 RK_D3D12_RPASS 的两种取值（经单测钩子交给 d3d12_caps.c，与读进程
 * 环境变量走同一个判定 d3d12_caps_render_pass_from_text）：缺省（未设）报特性
 * 10，"0" 不报。 */
static const struct d3d12_caps_switches rpass_default = { NULL, NULL };
static const struct d3d12_caps_switches rpass_off = {
   NULL, NULL, NULL, NULL, NULL, "0",
};

/* 真值表的一遍：rp_reported 是这一遍开关下渲染通道（特性 10）应不应报。 */
static void
truth_table_pass(int rp_reported)
{
   D3D12DDI_FEATURE_0020 fbuf[4];
   UINT32 vbuf[4];
   unsigned ci, si, gi;

   for (ci = 0; ci < sizeof(node_cases) / sizeof(node_cases[0]); ++ci) {
      for (si = 0; si < sizeof(sw_combos) / sizeof(sw_combos[0]); ++si) {
         const struct caps_expect *ce = NULL;
         unsigned k;

         for (k = 0; k < sizeof(caps_expect_table) /
                         sizeof(caps_expect_table[0]); ++k) {
            if (strcmp(caps_expect_table[k].case_name,
                       node_cases[ci].name) == 0 &&
                strcmp(caps_expect_table[k].sw_name, sw_combos[si].name) == 0) {
               ce = &caps_expect_table[k];
               break;
            }
         }
         CHECK(ce != NULL);
         if (ce == NULL)
            continue;

         for (gi = 0; gi < sizeof(gates) / sizeof(gates[0]); ++gi) {
            const struct gate_case *g = &gates[gi];
            int exp_on = strcmp(g->env, "1") == 0;
            int exp_dec = ce->dec_cap && (g->impl[0] != 0 || exp_on);
            int exp_proc = g->impl[1] != 0 || exp_on;
            int exp_enc = ce->enc_cap && (g->impl[2] != 0 || exp_on);
            int exp_video = (exp_dec || exp_proc || exp_enc);
            D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053 data;
            UINT32 features, versions;
            int exp_rp;

            d3d12_video_caps_set_test_implemented(g->impl[0], g->impl[1],
                                                  g->impl[2]);
            d3d12_video_facts_set_test_video_caps_env(g->env);
            open_case_adapter(&node_cases[ci], &sw_combos[si]);

            /* 1. FEATURE_AREA 的三个布尔与下表的期望逐行相同。 */
            memset(&data, 0, sizeof data);
            data.NodeIndex = 0;
            CHECK(query_feature_area(&data) == S_OK);
            CHECK((int)data.VideoDecodeSupport == exp_dec);
            CHECK((int)data.VideoProcessSupport == exp_proc);
            CHECK((int)data.VideoEncodeSupport == exp_enc);

            /* 2. 经扩展特性登记表：VIDEO 报不报与节点的期望表相同；登记表里
             *    的着色器缓存（特性 4）恒报，排在 VIDEO 之后；渲染通道（特性 10）
             *    报不报按登记表同一判定 d3d12_caps_render_pass_feature_supported，
             *    报出时排在着色器缓存之后；VIDEO 报出时 Versions(2) 为
             *    [44, 30]。
             *    开关缺省时报，"0" 时不报，期望按开关写死，再核判定函数与之相同。 */
            exp_rp = rp_reported;
            CHECK((d3d12_caps_render_pass_feature_supported(hdevice()) != 0) ==
                  exp_rp);
            features = (UINT32)(sizeof(fbuf) / sizeof(fbuf[0]));
            CHECK(ext.pfnGetSupportedExtendedFeatures(
                     hdevice(), (D3D12DDI_FEATURE_0020)13, &features,
                     fbuf) == S_OK);
            CHECK(features == (unsigned)exp_video + 1u + (unsigned)exp_rp);
            if (exp_video)
               CHECK(fbuf[0] == D3D12DDI_FEATURE_0020_VIDEO);
            CHECK(fbuf[exp_video] == D3D12DDI_FEATURE_0021_SHADERCACHING);
            if (exp_rp)
               CHECK(fbuf[exp_video + 1] == D3D12DDI_FEATURE_0043_RENDER_PASS);
            versions = 7;
            CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
                     hdevice(), D3D12DDI_FEATURE_0020_VIDEO, &versions,
                     NULL) == S_OK);
            CHECK(versions == (unsigned)exp_video * 2u);
            if (exp_video) {
               versions = 2;
               CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
                        hdevice(), D3D12DDI_FEATURE_0020_VIDEO, &versions,
                        vbuf) == S_OK);
               CHECK(versions == 2);
               CHECK(vbuf[0] == D3D12DDI_FEATURE_VERSION_VIDEO_0113_0);
               CHECK(vbuf[1] == D3D12DDI_FEATURE_VERSION_VIDEO_0099_0);
            }
         }
      }
   }
}

static void
case_truth_table(void)
{
   d3d12_caps_set_test_switches(&rpass_off);
   truth_table_pass(0);
   d3d12_caps_set_test_switches(&rpass_default);
   truth_table_pass(1);

   /* 常量全 0 且实验关时三类都假（期望表），三组确认一次（C1 none 组合）。 */
   d3d12_video_caps_set_test_implemented(0, 0, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_combos[0]);
   {
      D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053 data;

      memset(&data, 0, sizeof data);
      CHECK(query_feature_area(&data) == S_OK);
      CHECK(data.VideoDecodeSupport == FALSE &&
            data.VideoProcessSupport == FALSE &&
            data.VideoEncodeSupport == FALSE);
      /* 判定行与关键行：设备第一次视频查询写一行三类判定，类 19 第一次回答写
       * 一行关键行（本次组合各一行）。 */
      CHECK(sink_count("video: caps verdict device ") == 1);
      CHECK(sink_count("pfnGetCaps(video): Type=19 DataSize=16 answer=") == 1);
      CHECK(sink_contains("answer=decode=0 process=0 encode=0"));
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 3. NodeIndex = 1 ------------------------------------------------------- */

static void
case_node_index(void)
{
   D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053 data;

   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_combos[0]);

   memset(&data, 0, sizeof data);
   data.NodeIndex = 1;
   CHECK(query_feature_area(&data) == E_INVALIDARG);
   CHECK(sink_contains("NodeIndex=1"));
   CHECK(sink_contains("this device answers node 0 only"));
   /* 同一原因只写第一次：再查一次不写第二行。 */
   CHECK(query_feature_area(&data) == E_INVALIDARG);
   CHECK(sink_count("NodeIndex=1") == 1);
}

/* ---- 4、8. 56 类的可收大小与分派 ------------------------------------------- */

/* 56 类（按回答所属的能力节分组，1、11、19、15、10）与各类在 WDK 头里的各版
 * 结构（与 d3d12_video_caps.c 的回答表同一份，按大小认版本）。 */
struct size_case {
   D3D12DDICAPS_TYPE_VIDEO_0020 type;
   const char *group;
   UINT sizes[3];
   unsigned n;
};

#define SZ1(t, g, s) { t, g, { sizeof(s) }, 1 }
#define SZ2(t, g, s1, s2) { t, g, { sizeof(s1), sizeof(s2) }, 2 }
#define SZ3(t, g, s1, s2, s3) { t, g, { sizeof(s1), sizeof(s2), sizeof(s3) }, 3 }

static const struct size_case size_cases[] = {
   /* T5：解码 11 类。 */
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_SUPPORT, "T5",
       D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_PROFILES, "T5",
       D3D12DDI_VIDEO_DECODE_PROFILES_DATA_0020),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_FORMATS, "T5",
       D3D12DDI_VIDEO_DECODE_FORMATS_DATA_0020),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_CONVERSION_SUPPORT, "T5",
       D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_BITSTREAM_ENCRYPTION_SCHEMES, "T5",
       D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEMES_DATA_0020),
   SZ2(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, "T5",
       D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0033,
       D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0072),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT, "T5",
       D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_FORMAT_COUNT, "T5",
       D3D12DDI_VIDEO_DECODE_FORMAT_COUNT_DATA_0032),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT,
       "T5", D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT_DATA_0032),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0040_DECODE_HISTOGRAM, "T5",
       D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0072_DECODE_PROTECTED_RESOURCES, "T5",
       D3D12DDI_VIDEO_DECODE_PROTECTED_RESOURCES_DATA_0072),
   /* T6：处理、运动估计、扩展命令、加密与内容保护、架构，19 类。 */
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_SUPPORT, "T6",
       D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_MAX_INPUT_STREAMS, "T6",
       D3D12DDI_VIDEO_PROCESS_MAX_INPUT_STREAMS_DATA_0020),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO, "T6",
       D3D12DDI_VIDEO_PROCESS_REFERENCE_INFO_DATA_0020),
   SZ3(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, "T6",
       D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032,
       D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0043,
       D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0072_PROCESS_PROTECTED_RESOURCES, "T6",
       D3D12DDI_VIDEO_PROCESS_PROTECTED_RESOURCES_DATA_0072),
   SZ2(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR, "T6",
       D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0053,
       D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0060),
   SZ2(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR_SIZE, "T6",
       D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0053,
       D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0060),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0072_MOTION_ESTIMATOR_PROTECTED_RESOURCES, "T6",
       D3D12DDI_VIDEO_MOTION_ESTIMATOR_PROTECTED_RESOURCES_DATA_0072),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_COUNT, "T6",
       D3D12DDI_VIDEO_EXTENSION_COMMAND_COUNT_DATA_0063),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMANDS, "T6",
       D3D12DDI_VIDEO_EXTENSION_COMMANDS_DATA_0063),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_PARAMETER_COUNT, "T6",
       D3D12DDI_VIDEO_EXTENSION_COMMAND_PARAMETER_COUNT_DATA_0063),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_PARAMETERS, "T6",
       D3D12DDI_VIDEO_EXTENSION_COMMAND_PARAMETERS_DATA_0063),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_CAPS, "T6",
       D3D12DDI_VIDEO_EXTENSION_COMMAND_CAPS_DATA_0063),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_SIZE, "T6",
       D3D12DDI_VIDEO_EXTENSION_COMMAND_SIZE_DATA_0063),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0032_CRYPTO_SESSION_SUPPORT, "T6",
       D3D12DDI_VIDEO_CRYPTO_SESSION_SUPPORT_DATA_0030),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0032_CONTENT_PROTECTION_SYSTEM_COUNT, "T6",
       D3D12DDI_VIDEO_CONTENT_PROTECTION_SYSTEM_COUNT_DATA_0030),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0032_CONTENT_PROTECTION_SYSTEM_SUPPORT, "T6",
       D3D12DDI_VIDEO_CONTENT_PROTECTION_SYSTEM_SUPPORT_DATA_0030),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0032_CRYPTO_SESSION_TRANSFORM_SUPPORT, "T6",
       D3D12DDI_VIDEO_CRYPTO_SESSION_TRANSFORM_SUPPORT_DATA_0030),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0098_ARCHITECTURE, "T6",
       D3D12DDICAPS_TYPE_VIDEO_ARCHITECTURE_DATA_0098),
   /* T4：FEATURE_AREA_SUPPORT（1 类）。 */
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0053_FEATURE_AREA_SUPPORT, "T4",
       D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053),
   /* T7：编码 15 类。 */
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_CODEC_DATA_0080),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_PROFILE_LEVEL_DATA_0080_2),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT,
       "T7", D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT_DATA_0080_2),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_DATA_0080_2),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INPUT_FORMAT, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_INPUT_FORMAT_DATA_0080_2),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RATE_CONTROL_MODE, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_MODE_DATA_0080),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_INTRA_REFRESH_MODE_DATA_0080_2),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_DATA_0080_2),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0080_2),
   SZ3(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0080_2,
       D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0082_0,
       D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0083_0),
   SZ3(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2,
       D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0082_0,
       D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
       "T7", D3D12DDICAPS_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_DATA_0080_2),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RESOURCE_REQUIREMENTS, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0095_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG, "T7",
       D3D12DDI_FEATURE_DATA_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG_0095),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, "T7",
       D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096),
   /* 视频特性版本 44 新增的十类（47～56）。 */
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0102_ENCODER_RESOURCE_REQUIREMENTS1, "cap44",
       D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_QPMAP_INPUT, "cap44",
       D3D12DDICAPS_VIDEO_ENCODER_QPMAP_INPUT_0103),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_DIRTY_REGIONS, "cap44",
       D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_MOTION_SEARCH, "cap44",
       D3D12DDICAPS_VIDEO_ENCODER_MOTION_SEARCH_0107),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT, "cap44",
       D3D12DDICAPS_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_0103),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, "cap44",
       D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, "cap44",
       D3D12DDI_VIDEO_PROCESSOR_SIZE2_DATA_0106),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, "cap44",
       D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_HEAP_SIZE1, "cap44",
       D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0110_0),
   SZ1(D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_RATE_CONTROL_FRAME_ANALYSIS, "cap44",
       D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_DATA_0110_0),
};

static HRESULT
query_type(D3D12DDICAPS_TYPE_VIDEO_0020 type, void *data, UINT data_size)
{
   D3D12DDIARG_VIDEO_GETCAPS_0020 args;

   memset(&args, 0, sizeof args);
   args.Type = type;
   args.pData = data;
   args.DataSize = data_size;
   return video_table.pfnGetCaps(hdevice(), &args);
}

/* 4. 56 类各以错误的 DataSize（实际大小减 4）查一次：都 E_INVALIDARG，行内写
 * 可收的大小。 */
static void
case_wrong_sizes(void)
{
   static unsigned char buf[8192];
   unsigned i, k;
   unsigned counts[5] = { 0, 0, 0, 0, 0 };

   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_combos[0]);
   CHECK(sizeof(size_cases) / sizeof(size_cases[0]) == 56);
   for (i = 0; i < 56; ++i) {
      const struct size_case *sc = &size_cases[i];
      /* 错误大小取最小一版减 4：同一类的各版结构不按版本递增（MOTION_ESTIMATOR
       * 的 0060 版比 0053 版少一个字段），取最小的一版减 4 才不会落进另一版。 */
      UINT smallest = sc->sizes[0];
      UINT wrong;
      char prefix[64];
      unsigned k2;

      for (k = 1; k < sc->n; ++k)
         if (sc->sizes[k] < smallest)
            smallest = sc->sizes[k];
      wrong = smallest - 4;

      /* 造表自检：错误大小不是该类的任一版结构大小。 */
      for (k2 = 0; k2 < sc->n; ++k2)
         CHECK(wrong != sc->sizes[k2]);

      sink_reset();
      CHECK(query_type(sc->type, buf, wrong) == E_INVALIDARG);
      snprintf(prefix, sizeof prefix, "pfnGetCaps(video): invalid argument: "
               "Type=%u DataSize=%u", (unsigned)sc->type, (unsigned)wrong);
      CHECK(sink_contains(prefix));
      CHECK(sink_contains("accepted DataSize="));
   }
   /* 分组个数按能力节：1、11、19、15、10，与回答表的分节一致。 */
   for (i = 0; i < 56; ++i) {
      unsigned g = strcmp(size_cases[i].group, "cap44") == 0
                      ? 4u
                      : (unsigned)(size_cases[i].group[1] - '4');

      CHECK(g < 5);
      counts[g]++;
   }
   CHECK(counts[0] == 1 && counts[1] == 11 && counts[2] == 19 &&
         counts[3] == 15 && counts[4] == 10);
}

/* T6 里回 E_INVALIDARG 的 9 类：扩展命令 23～27（没有扩展命令可查）与加密、
 * 内容保护 13～16（不报内容保护特性）。 */
static int
type_answers_einvalid(D3D12DDICAPS_TYPE_VIDEO_0020 type)
{
   switch (type) {
   case D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMANDS:
   case D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_PARAMETER_COUNT:
   case D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_PARAMETERS:
   case D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_CAPS:
   case D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_SIZE:
   case D3D12DDICAPS_TYPE_VIDEO_0032_CRYPTO_SESSION_SUPPORT:
   case D3D12DDICAPS_TYPE_VIDEO_0032_CONTENT_PROTECTION_SYSTEM_COUNT:
   case D3D12DDICAPS_TYPE_VIDEO_0032_CONTENT_PROTECTION_SYSTEM_SUPPORT:
   case D3D12DDICAPS_TYPE_VIDEO_0032_CRYPTO_SESSION_TRANSFORM_SUPPORT:
      return 1;
   default:
      return 0;
   }
}

/* 8. 分派表：56 项各按它的每一版结构大小查一次；除扩展命令五类与加密、内容
 * 保护四类（没有可查的对象，回 E_INVALIDARG 并各写一行原因）外都回 S_OK（对
 * 清零的入参答"不支持"）。 */
static void
case_dispatch(void)
{
   static unsigned char buf[8192];
   unsigned i, k;

   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_combos[0]);
   for (i = 0; i < 56; ++i) {
      const struct size_case *sc = &size_cases[i];
      HRESULT expect;

      if (sc->group[1] == '6')
         expect = type_answers_einvalid(sc->type) ? E_INVALIDARG : S_OK;
      else
         expect = S_OK;

      for (k = 0; k < sc->n; ++k) {
         HRESULT hr;

         /* 回答只写出参、不清入参：上一类写下的出参不能留给下一类当入参（例如
          * 第 34 类的 ResolutionRatiosCount、解码清单的个数与指针），每次查询前
          * 把入参重新清零。 */
         memset(buf, 0, sizeof buf);
         hr = query_type(sc->type, buf, sc->sizes[k]);
         CHECK(hr == expect);
      }
   }
}

/* ---- 5. 表外类型 ------------------------------------------------------------ */

static void
case_out_of_table(void)
{
   static unsigned char buf[64];

   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_combos[0]);

   /* 枚举 0～56 里没有 17（头文件跳过）；57 与 0xFFFFFFFF 也表外。三类各查两
    * 次：都 E_NOTIMPL，以类型号为原因键只写一次。 */
   sink_reset();
   CHECK(query_type((D3D12DDICAPS_TYPE_VIDEO_0020)17, buf, 8) == E_NOTIMPL);
   CHECK(query_type((D3D12DDICAPS_TYPE_VIDEO_0020)17, buf, 8) == E_NOTIMPL);
   CHECK(sink_contains("pfnGetCaps(video): unsupported Type=17"));
   CHECK(sink_count("Type=17 ") == 1);
   sink_reset();
   CHECK(query_type((D3D12DDICAPS_TYPE_VIDEO_0020)57, buf, 8) == E_NOTIMPL);
   CHECK(query_type((D3D12DDICAPS_TYPE_VIDEO_0020)57, buf, 8) == E_NOTIMPL);
   CHECK(sink_contains("pfnGetCaps(video): unsupported Type=57"));
   CHECK(sink_count("Type=57 ") == 1);
   sink_reset();
   CHECK(query_type((D3D12DDICAPS_TYPE_VIDEO_0020)0xFFFFFFFFu, buf, 8) ==
         E_NOTIMPL);
   CHECK(query_type((D3D12DDICAPS_TYPE_VIDEO_0020)0xFFFFFFFFu, buf, 8) ==
         E_NOTIMPL);
   CHECK(sink_contains("pfnGetCaps(video): unsupported Type=4294967295"));
   CHECK(sink_count("Type=4294967295 ") == 1);
}

/* ---- 6. pData 为空 ----------------------------------------------------------- */

static void
case_null_pdata(void)
{
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_combos[0]);

   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0053_FEATURE_AREA_SUPPORT, NULL,
                    (UINT)sizeof(D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053)) ==
         E_INVALIDARG);
   CHECK(sink_contains("pData=NULL"));
   CHECK(sink_contains("accepted DataSize=16"));
}

/* ---- 7. 同一设备连查 35 次 --------------------------------------------------- */

static void
case_read_once(void)
{
   D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053 data;
   int first_dec, first_proc, first_enc, i;

   /* 实验开关开：C1 的能力三位是 dec+proc（编码两个开关都没设）。 */
   d3d12_video_facts_set_test_video_caps_env("1");
   open_case_adapter(&node_cases[0], &sw_combos[0]);

   memset(&data, 0, sizeof data);
   CHECK(query_feature_area(&data) == S_OK);
   first_dec = (int)data.VideoDecodeSupport;
   first_proc = (int)data.VideoProcessSupport;
   first_enc = (int)data.VideoEncodeSupport;
   CHECK(first_dec == 1 && first_proc == 1 && first_enc == 0);

   for (i = 0; i < 34; ++i) {
      memset(&data, 0, sizeof data);
      CHECK(query_feature_area(&data) == S_OK);
      CHECK((int)data.VideoDecodeSupport == first_dec);
      CHECK((int)data.VideoProcessSupport == first_proc);
      CHECK((int)data.VideoEncodeSupport == first_enc);
   }

   /* 视频事实只读一次：一轮 = 枚举两次（容量一次加清单一次）加转义一次；汇总
    * 行与三类判定行各只一行。 */
   CHECK(g_enum_calls == 2);
   CHECK(g_escape_calls == 1);
   CHECK(sink_count("video: caps summary ") == 1);
   CHECK(sink_count("video: caps verdict device ") == 1);
}

/* ---- 解码 11 类（T5） -------------------------------------------------------- */

/* 解码 profile 的 GUID（与 WDK 头的 D3D12DDI_VIDEO_DECODE_PROFILE_* 同值；与
 * D3D11 的同名 GUID 逐字节相同。前六项是 profile 计划在 C1～C9 报出的六行，次序即计划的次序，第 7 项
 * 只在补的节点组 C10 报出，见 GUID 表的注释）。按值写出：WDK 头的 DEFINE_GUID
 * 不带 INITGUID 只是声明，本测试不引 uuid 库。 */
enum { DXGI_FMT_TEST_NV12 = 103, DXGI_FMT_TEST_P010 = 104,
       DXGI_FMT_TEST_YUY2 = 107 };

/* D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_NONE 与 _HARDWARE_CENC 的 16 字节
 * （WDK 头 4324 行一带的 DEFINE_GUID 原值）。 */
static const GUID test_encryption_none = {
   0x1b81bed0, 0xa0c7, 0x11d3,
   { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 },
};
static const GUID test_encryption_cenc = {
   0x89d6ac4f, 0x0009, 0x4229,
   { 0xb2, 0xcd, 0x37, 0x74, 0x0a, 0x6d, 0xfd, 0x81 },
};

/* 报出的六行（H.264、HEVC Main、HEVC Main10、VP9 Profile 0、VP9 Profile 2、AV1
 * Main）与 MJPEG 4:2:2（第 6 项）：MJPEG 4:2:2 的两种输出格式是 NV12 与 YUY2，
 * 核输入为 YUY2 时的直方图与转换拒绝要有它（GUID 取自 VideoCaps.h 的 PROFILE_TABLE，
 * 与 d3d11.h 的 D3D11_DECODER_PROFILE_MJPEG_VLD_422 同值）。 */
static const GUID decode_profile_guids[7] = {
   { 0x1b81be68, 0xa0c7, 0x11d3,
     { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } },
   { 0x5b11d51b, 0x2f4c, 0x4452,
     { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } },
   { 0x107af0e0, 0xef1a, 0x4d19,
     { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 } },
   { 0x463707f8, 0xa1d0, 0x4585,
     { 0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e } },
   { 0xa4c749ef, 0x6ecf, 0x48aa,
     { 0x84, 0x48, 0x50, 0xa7, 0xa1, 0x16, 0x5f, 0xf7 } },
   { 0xb8be4ccb, 0xcf53, 0x46ba,
     { 0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a } },
   { 0x5b77b9cd, 0x1a35, 0x4c30,
     { 0x9f, 0xd8, 0xef, 0x4b, 0x60, 0xc0, 0x35, 0xdd } },
};

/* 解码配置的构造（逐项查询用）。 */
static D3D12DDI_VIDEO_DECODE_CONFIGURATION_0020
decode_config(const GUID *profile, const GUID *encryption, unsigned interlace)
{
   D3D12DDI_VIDEO_DECODE_CONFIGURATION_0020 c;

   c.DecodeProfile = *profile;
   c.BitstreamEncryption = *encryption;
   c.InterlaceType =
      (D3D12DDI_VIDEO_CODED_INTERLACE_TYPE_0020)interlace;
   return c;
}

/* DECODE_SUPPORT 的一次查询（其余入参清零）。 */
static HRESULT
query_decode_support(const GUID *profile, const GUID *encryption,
                     unsigned interlace, unsigned width, unsigned height,
                     unsigned format, D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020 *d)
{
   memset(d, 0, sizeof *d);
   d->Configuration = decode_config(profile, encryption, interlace);
   d->Width = width;
   d->Height = height;
   d->DecodeFormat = (DXGI_FORMAT)format;
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_SUPPORT, d, sizeof *d);
}

/* 单测 1、2、3、7：profile 清单与计数、每行的格式、加密方案。 */
static void
case_decode_lists(void)
{
   static GUID profiles[8];
   static UINT formats[8];
   unsigned i;

   d3d12_video_caps_set_test_implemented(1, 0, 0);
   d3d12_video_facts_set_test_video_caps_env("");

   /* 单测 1：C1，两个解码开关都开。PROFILE_COUNT 6；PROFILES 的 GUID 与次序是
    * H.264、HEVC Main、HEVC Main10、VP9、VP9 Profile 2、AV1 Profile 0。 */
   open_case_adapter(&node_cases[0], &sw_dec_both);
   {
      D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032 count;
      D3D12DDI_VIDEO_DECODE_PROFILES_DATA_0020 prof;

      memset(&count, 0, sizeof count);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT,
                       &count, sizeof count) == S_OK);
      CHECK(count.ProfileCount == 6);

      memset(&prof, 0, sizeof prof);
      prof.ProfileCount = 6;
      prof.pProfiles = profiles;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_PROFILES, &prof,
                       sizeof prof) == S_OK);
      for (i = 0; i < 6; ++i)
         CHECK(memcmp(&profiles[i], &decode_profile_guids[i], 16) == 0);

      /* NodeIndex 不为 0 与输出数组缺失各回 E_INVALIDARG（各写一行原因）。 */
      sink_reset();
      memset(&count, 0, sizeof count);
      count.NodeIndex = 1;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT,
                       &count, sizeof count) == E_INVALIDARG);
      CHECK(sink_contains("NodeIndex=1"));
      memset(&prof, 0, sizeof prof);
      prof.ProfileCount = 6;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_PROFILES, &prof,
                       sizeof prof) == E_INVALIDARG);
      CHECK(sink_contains("pProfiles is NULL with count 6"));
   }

   /* 单测 3：每个报出的 profile 的 FORMAT_COUNT/FORMATS。H.264 与 AV1 两种（NV12 与
    * P010：8 位码流与 10 位码流各一种输出格式），其余各一种（8 位 NV12、10 位 P010）；
    * FormatCount 大于项数时多出的项不写。 */
   {
      static const struct {
         unsigned profile;
         unsigned count;
         unsigned f0, f1;
      } fmt_expect[6] = {
         { 0, 2, DXGI_FMT_TEST_NV12, DXGI_FMT_TEST_P010 },
         { 1, 1, DXGI_FMT_TEST_NV12, 0 },
         { 2, 1, DXGI_FMT_TEST_P010, 0 },
         { 3, 1, DXGI_FMT_TEST_NV12, 0 },
         { 4, 1, DXGI_FMT_TEST_P010, 0 },
         { 5, 2, DXGI_FMT_TEST_NV12, DXGI_FMT_TEST_P010 },
      };
      D3D12DDI_VIDEO_DECODE_FORMAT_COUNT_DATA_0032 fc;
      D3D12DDI_VIDEO_DECODE_FORMATS_DATA_0020 ff;

      for (i = 0; i < 6; ++i) {
         memset(&fc, 0, sizeof fc);
         fc.Configuration.DecodeProfile = decode_profile_guids[fmt_expect[i].profile];
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_FORMAT_COUNT,
                          &fc, sizeof fc) == S_OK);
         CHECK(fc.FormatCount == fmt_expect[i].count);

         memset(formats, 0xAB, sizeof formats);
         memset(&ff, 0, sizeof ff);
         ff.Configuration.DecodeProfile = decode_profile_guids[fmt_expect[i].profile];
         ff.FormatCount = 4;
         ff.pOutputFormats = (DXGI_FORMAT *)formats;
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_FORMATS, &ff,
                          sizeof ff) == S_OK);
         /* 回答不改入参：个数与数组指针原样保留，写出的格式经结构里的指针读。 */
         CHECK(ff.FormatCount == 4u);
         CHECK(ff.pOutputFormats == (DXGI_FORMAT *)formats);
         CHECK((unsigned)ff.pOutputFormats[0] == fmt_expect[i].f0);
         CHECK(formats[0] == fmt_expect[i].f0);
         if (fmt_expect[i].count == 2)
            CHECK(formats[1] == fmt_expect[i].f1);
         CHECK(formats[fmt_expect[i].count] == 0xABABABABu);
      }
      /* FormatCount 小于项数时按个数截断（H.264 与 AV1 都只写第一项）。 */
      memset(formats, 0xAB, sizeof formats);
      memset(&ff, 0, sizeof ff);
      ff.Configuration.DecodeProfile = decode_profile_guids[5];
      ff.FormatCount = 1;
      ff.pOutputFormats = (DXGI_FORMAT *)formats;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_FORMATS, &ff,
                       sizeof ff) == S_OK);
      CHECK((UINT)formats[0] == DXGI_FMT_TEST_NV12);
      CHECK(formats[1] == 0xABABABABu);
   }

   /* 单测 7：加密方案只有 NONE 一项（ENCRYPTION_SCHEME_COUNT 1、SCHEMES 写出
    * D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_NONE 的 16 字节）。 */
   {
      D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT_DATA_0032 sc;
      D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEMES_DATA_0020 ss;
      static GUID schemes[2];

      memset(&sc, 0, sizeof sc);
      sc.DecodeProfile = decode_profile_guids[0];
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT,
               &sc, sizeof sc) == S_OK);
      CHECK(sc.BitstreamEncryptionSchemeCount == 1);

      memset(&ss, 0, sizeof ss);
      ss.DecodeProfile = decode_profile_guids[0];
      ss.EncryptionSchemeCount = 1;
      ss.pEncryptionSchemes = schemes;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_BITSTREAM_ENCRYPTION_SCHEMES,
               &ss, sizeof ss) == S_OK);
      CHECK(memcmp(&schemes[0], &test_encryption_none, 16) == 0);
   }

   /* 单测 2：C1 两个解码开关都关（键里没有）：3（两行 VP9 与 AV1）；C2 两开：
    * 5（无 AV1，格式 0 项并写原因）；C7：0。 */
   d3d12_video_caps_set_test_implemented(1, 0, 0);
   open_case_adapter(&node_cases[0], &sw_combos[0]);
   {
      D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032 count;
      D3D12DDI_VIDEO_DECODE_PROFILES_DATA_0020 prof;

      memset(&count, 0, sizeof count);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT,
                       &count, sizeof count) == S_OK);
      CHECK(count.ProfileCount == 3);

      memset(&prof, 0, sizeof prof);
      prof.ProfileCount = 6;
      prof.pProfiles = profiles;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_PROFILES, &prof,
                       sizeof prof) == S_OK);
      CHECK(memcmp(&profiles[0], &decode_profile_guids[3], 16) == 0);
      CHECK(memcmp(&profiles[1], &decode_profile_guids[4], 16) == 0);
      CHECK(memcmp(&profiles[2], &decode_profile_guids[5], 16) == 0);
   }

   open_case_adapter(&node_cases[1], &sw_dec_both);
   {
      D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032 count;
      D3D12DDI_VIDEO_DECODE_FORMAT_COUNT_DATA_0032 fc;
      D3D12DDI_VIDEO_DECODE_FORMATS_DATA_0020 ff;

      memset(&count, 0, sizeof count);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT,
                       &count, sizeof count) == S_OK);
      CHECK(count.ProfileCount == 5);

      /* C2 的 AV1 行没报出（VDPU981 没有节点）：FORMAT_COUNT 0，FORMATS 一项
       * 不写并写一行原因（node-unavailable）。 */
      memset(&fc, 0, sizeof fc);
      fc.Configuration.DecodeProfile = decode_profile_guids[5];
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_FORMAT_COUNT, &fc,
                       sizeof fc) == S_OK);
      CHECK(fc.FormatCount == 0);
      sink_reset();
      memset(formats, 0xAB, sizeof formats);
      memset(&ff, 0, sizeof ff);
      ff.Configuration.DecodeProfile = decode_profile_guids[5];
      ff.FormatCount = 2;
      ff.pOutputFormats = (DXGI_FORMAT *)formats;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_FORMATS, &ff,
                       sizeof ff) == S_OK);
      CHECK(formats[0] == 0xABABABABu);
      CHECK(sink_contains("not supported (node-unavailable)"));
   }

   open_case_adapter(&node_cases[4], &sw_dec_both);
   {
      D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032 count;
      D3D12DDI_VIDEO_DECODE_PROFILES_DATA_0020 prof;

      memset(&count, 0, sizeof count);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT,
                       &count, sizeof count) == S_OK);
      CHECK(count.ProfileCount == 0);
      memset(&prof, 0, sizeof prof);
      prof.ProfileCount = 6;
      prof.pProfiles = profiles;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_PROFILES, &prof,
                       sizeof prof) == S_OK);
      CHECK(sink_contains("video decode not reported"));
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 五个解码单元都有节点（开发板的形状）时的 profile 清单：十七项，没有 MPEG-1。
 * D3D12 没有定义 MPEG-1 单独的 profile，运行时在清单里见到它就不交出视频设备。
 * 逐 profile 的查询与清单一致：MPEG-1 答 0 项格式、不支持并写原因，MPEG-1 码流
 * 可用的 MPEG1_AND_MPEG2 照旧支持。 */
static void
case_decode_no_mpeg1(void)
{
   static const struct node_case board = { "board", { 1, 2, 3, 4, 5 }, 1, 1 };
   static const GUID mpeg1 = {
      0x6f3ec719, 0x3735, 0x42cc,
      { 0x80, 0x63, 0x65, 0xcc, 0x3c, 0xb3, 0x66, 0x16 } };
   static const GUID mpeg2and1 = {
      0x86695f12, 0x340e, 0x4f04,
      { 0x9f, 0xd3, 0x92, 0x53, 0xdd, 0x32, 0x74, 0x60 } };
   D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032 count;
   D3D12DDI_VIDEO_DECODE_PROFILES_DATA_0020 prof;
   D3D12DDI_VIDEO_DECODE_FORMAT_COUNT_DATA_0032 fc;
   D3D12DDI_VIDEO_DECODE_FORMATS_DATA_0020 ff;
   D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020 d;
   static GUID profiles[20];
   static UINT formats[4];
   unsigned i, mpeg1_seen = 0, both_seen = 0;

   d3d12_video_caps_set_test_implemented(1, 0, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&board, &sw_dec_both);

   memset(&count, 0, sizeof count);
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT, &count,
                    sizeof count) == S_OK);
   CHECK(count.ProfileCount == 17);

   memset(profiles, 0xAB, sizeof profiles);
   memset(&prof, 0, sizeof prof);
   prof.ProfileCount = 20;
   prof.pProfiles = profiles;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_PROFILES, &prof,
                    sizeof prof) == S_OK);
   for (i = 0; i < 20; ++i) {
      mpeg1_seen += memcmp(&profiles[i], &mpeg1, 16) == 0;
      both_seen += memcmp(&profiles[i], &mpeg2and1, 16) == 0;
   }
   CHECK(mpeg1_seen == 0);
   CHECK(both_seen == 1);
   /* 第 17 项写了，第 18 项没写。 */
   CHECK(profiles[16].Data1 != 0xABABABABu);
   CHECK(profiles[17].Data1 == 0xABABABABu);

   memset(&fc, 0, sizeof fc);
   fc.Configuration.DecodeProfile = mpeg1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_FORMAT_COUNT, &fc,
                    sizeof fc) == S_OK);
   CHECK(fc.FormatCount == 0);

   sink_reset();
   memset(formats, 0xAB, sizeof formats);
   memset(&ff, 0, sizeof ff);
   ff.Configuration.DecodeProfile = mpeg1;
   ff.FormatCount = 2;
   ff.pOutputFormats = (DXGI_FORMAT *)formats;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_FORMATS, &ff,
                    sizeof ff) == S_OK);
   CHECK(formats[0] == 0xABABABABu);
   CHECK(sink_contains("not supported (d3d12-unsupported)"));

   CHECK(query_decode_support(&mpeg1, &test_encryption_none, 0, 352, 288,
                              DXGI_FMT_TEST_NV12, &d) == S_OK);
   CHECK((unsigned)d.SupportFlags == 0u);
   CHECK(query_decode_support(&mpeg2and1, &test_encryption_none, 0, 352, 288,
                              DXGI_FMT_TEST_NV12, &d) == S_OK);
   CHECK((unsigned)d.SupportFlags != 0u);

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 单测 4、5：DECODE_SUPPORT。 */
static void
case_decode_support(void)
{
   D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020 d;

   d3d12_video_caps_set_test_implemented(1, 0, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_dec_both);

   /* 单测 4 前三项：H.264 1920×1080 NV12 支持；16384×16384 支持（尺寸上界内，
    * 偶数）；16386×64 不支持（宽超出）。支持时 DecodeTier 1、ConfigurationFlags
    * 置 HEIGHT_ALIGNMENT_MULTIPLE_32_REQUIRED（0x1，VideoFormat.h 的解码布局按
    * 64 行对齐）与 POST_PROCESSING_SUPPORTED（0x2，解码之后可以按转换参数做直方
    * 图与格式转换）。 */
   CHECK(query_decode_support(&decode_profile_guids[0], &test_encryption_none,
                              0u, 1920u, 1080u, DXGI_FMT_TEST_NV12,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0x1u);
   CHECK(d.ConfigurationFlags == 0x3u);
   CHECK(d.DecodeTier == 1u);
   CHECK(query_decode_support(&decode_profile_guids[0], &test_encryption_none,
                              0u, 16384u, 16384u, DXGI_FMT_TEST_NV12,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0x1u && d.DecodeTier == 1u);
   sink_reset();
   CHECK(query_decode_support(&decode_profile_guids[0], &test_encryption_none,
                              0u, 16386u, 64u, DXGI_FMT_TEST_NV12,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0u && d.DecodeTier == 0u &&
         d.ConfigurationFlags == 0u);
   CHECK(sink_contains("not supported (size)"));
   CHECK(sink_contains("16386x64"));

   /* 单测 4 后四项：HEVC Main10 P010 3840×2160 支持；HEVC Main10 NV12 不支持
    * （格式）；AV1 4096×2304 P010 支持；AV1 4097×2304 不支持（尺寸）。 */
   CHECK(query_decode_support(&decode_profile_guids[2], &test_encryption_none,
                              0u, 3840u, 2160u, DXGI_FMT_TEST_P010,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0x1u && d.DecodeTier == 1u);
   sink_reset();
   CHECK(query_decode_support(&decode_profile_guids[2], &test_encryption_none,
                              0u, 3840u, 2160u, DXGI_FMT_TEST_NV12,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0u);
   CHECK(sink_contains("not supported (decode-format)"));
   CHECK(sink_contains("DecodeFormat=103"));
   CHECK(query_decode_support(&decode_profile_guids[5], &test_encryption_none,
                              0u, 4096u, 2304u, DXGI_FMT_TEST_P010,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0x1u && d.DecodeTier == 1u);
   sink_reset();
   CHECK(query_decode_support(&decode_profile_guids[5], &test_encryption_none,
                              0u, 4097u, 2304u, DXGI_FMT_TEST_P010,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0u);
   CHECK(sink_contains("not supported (size)"));
   CHECK(sink_contains("4097x2304"));

   /* 单测 5：加密 GUID 非 NONE 与隔行非逐行各不支持，各写一行原因。 */
   sink_reset();
   CHECK(query_decode_support(&decode_profile_guids[0], &test_encryption_cenc,
                              0u, 1920u, 1080u, DXGI_FMT_TEST_NV12,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0u);
   CHECK(sink_contains("not supported (encryption)"));
   CHECK(sink_contains("BitstreamEncryption=89D6AC4F-0009-4229"));
   sink_reset();
   CHECK(query_decode_support(&decode_profile_guids[0], &test_encryption_none,
                              1u /* FIELD_BASED */, 1920u, 1080u,
                              DXGI_FMT_TEST_NV12, &d) == S_OK);
   CHECK(d.SupportFlags == 0u);
   CHECK(sink_contains("not supported (interlace)"));
   CHECK(sink_contains("InterlaceType=1"));

   /* 表外的 GUID（全零）与 NodeIndex 不为 0。 */
   {
      static const GUID unknown = { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } };

      sink_reset();
      CHECK(query_decode_support(&unknown, &test_encryption_none, 0u,
                                 1920u, 1080u, DXGI_FMT_TEST_NV12,
                                 &d) == S_OK);
      CHECK(d.SupportFlags == 0u);
      CHECK(sink_contains("not supported (profile-not-in-table)"));
      memset(&d, 0, sizeof d);
      d.NodeIndex = 1;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_SUPPORT, &d,
                       sizeof d) == E_INVALIDARG);
      CHECK(sink_contains("NodeIndex=1"));
   }

   /* 解码类没报出（"已实现"覆盖回 0）：S_OK、全 0，写一行"not reported"。 */
   d3d12_video_caps_set_test_implemented(0, 0, 0);
   open_case_adapter(&node_cases[0], &sw_dec_both);
   sink_reset();
   CHECK(query_decode_support(&decode_profile_guids[0], &test_encryption_none,
                              0u, 1920u, 1080u, DXGI_FMT_TEST_NV12,
                              &d) == S_OK);
   CHECK(d.SupportFlags == 0u && d.DecodeTier == 0u);
   CHECK(sink_contains("video decode not reported"));
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 单测 6：CONVERSION_SUPPORT、HISTOGRAM、PROTECTED_RESOURCES。前两类的回答
 * 由解码的原生输出与视频处理的换算共同决定（尺寸取探针 -vdec 实际交的取值），
 * 受保护的资源仍不支持。 */

/* 一次转换能力查询：四组格式与颜色空间、解码尺寸都按 WDK 头的结构填。 */
static HRESULT
query_decode_conversion(const GUID *profile, unsigned width, unsigned height,
                        unsigned in_format, unsigned in_color_space,
                        unsigned out_format, unsigned out_color_space,
                        D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032 *d)
{
   memset(d, 0, sizeof *d);
   d->Configuration.DecodeProfile = *profile;
   d->DecodeSample.Width = width;
   d->DecodeSample.Height = height;
   d->DecodeSample.Format.Format = (DXGI_FORMAT)in_format;
   d->DecodeSample.Format.ColorSpace = (DXGI_COLOR_SPACE_TYPE)in_color_space;
   d->OutputFormat.Format = (DXGI_FORMAT)out_format;
   d->OutputFormat.ColorSpace = (DXGI_COLOR_SPACE_TYPE)out_color_space;
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_CONVERSION_SUPPORT, d,
                     sizeof *d);
}

/* 一次直方图能力查询。 */
static HRESULT
query_decode_histogram(const GUID *profile, unsigned width, unsigned height,
                       unsigned format,
                       D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041 *d)
{
   memset(d, 0, sizeof *d);
   d->DecodeProfile = *profile;
   d->Width = width;
   d->Height = height;
   d->DecodeFormat = (DXGI_FORMAT)format;
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0040_DECODE_HISTOGRAM, d,
                     sizeof *d);
}

/* 单测 6a：解码转换能力。尺寸取探针 -vdec 交的 320×240 与 320×256。 */
static void
case_decode_conversion(void)
{
   D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032 conv;
   const char *pair_why = NULL;

   d3d12_video_caps_set_test_implemented(1, 0, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_dec_both);

   /* 探针 -vdec 的 H.264 段 320×240 NV12，颜色空间 YCbCr 限范围 BT.709（8，
    * DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709）：输出同格式同空间时支持，
    * 范围 2×2～320×240，Flags 为 EVEN_DIMENSIONS_ONLY。 */
   CHECK(query_decode_conversion(&decode_profile_guids[0], 320u, 240u,
                                 DXGI_FMT_TEST_NV12, 8u, DXGI_FMT_TEST_NV12,
                                 8u, &conv) == S_OK);
   CHECK(conv.SupportFlags == 0x1u);
   CHECK(conv.ScaleSupport.OutputSizeRange.MinWidth == 2u &&
         conv.ScaleSupport.OutputSizeRange.MinHeight == 2u);
   CHECK(conv.ScaleSupport.OutputSizeRange.MaxWidth == 320u &&
         conv.ScaleSupport.OutputSizeRange.MaxHeight == 240u);
   CHECK(conv.ScaleSupport.Flags == 0x2u);
   CHECK(sink_contains("answer=conversion=0x1"));

   /* 探针 -vdec 的 HEVC Main10 段 320×256 P010，YCbCr 限范围 BT.2020 G2084
    * （13，DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020）→ NV12、BT.709 限范围
    * （8）：两侧都是 YCbCr，传输特性 2084 与 22 都能换算，共用的格式对判定通过
    * （本用例对同一对输入调一次该函数核对）。 */
   CHECK(d3d12_video_process_pair_check(DXGI_FMT_TEST_P010, 13u,
                                        DXGI_FMT_TEST_NV12, 8u, 320u, 256u,
                                        0, &pair_why) == 1);
   CHECK(pair_why == NULL);
   CHECK(query_decode_conversion(&decode_profile_guids[2], 320u, 256u,
                                 DXGI_FMT_TEST_P010, 13u, DXGI_FMT_TEST_NV12,
                                 8u, &conv) == S_OK);
   CHECK(conv.SupportFlags == 0x1u);
   CHECK(conv.ScaleSupport.OutputSizeRange.MaxWidth == 320u &&
         conv.ScaleSupport.OutputSizeRange.MaxHeight == 256u);

   /* 输出 R8G8B8A8_UNORM：全 0，原因 output-format。 */
   sink_reset();
   CHECK(query_decode_conversion(&decode_profile_guids[0], 320u, 240u,
                                 DXGI_FMT_TEST_NV12, 8u, 28u, 0u,
                                 &conv) == S_OK);
   CHECK(conv.SupportFlags == 0u);
   CHECK(conv.ScaleSupport.OutputSizeRange.MaxWidth == 0u &&
         conv.ScaleSupport.OutputSizeRange.MaxHeight == 0u);
   CHECK(conv.ScaleSupport.Flags == 0u);
   CHECK(sink_contains("not supported (output-format)"));

   /* DecodeColorSpace 取 4（DXGI_COLOR_SPACE_RESERVED，未定一类的取值）、17
    * （RGB 全范围 BT.2020，与 NV12 的类型不符）与 0xFFFFFFFF（CUSTOM）：全 0，
    * 原因 color-space（共用判定的短词），行内带输入的取值。 */
   sink_reset();
   CHECK(query_decode_conversion(&decode_profile_guids[0], 320u, 240u,
                                 DXGI_FMT_TEST_NV12, 4u, DXGI_FMT_TEST_NV12,
                                 8u, &conv) == S_OK);
   CHECK(conv.SupportFlags == 0u);
   CHECK(sink_contains("not supported (color-space)"));
   CHECK(sink_contains("DecodeColorSpace=4"));
   sink_reset();
   CHECK(query_decode_conversion(&decode_profile_guids[0], 320u, 240u,
                                 DXGI_FMT_TEST_NV12, 17u, DXGI_FMT_TEST_NV12,
                                 8u, &conv) == S_OK);
   CHECK(conv.SupportFlags == 0u);
   CHECK(sink_contains("not supported (color-space)"));
   CHECK(sink_contains("DecodeColorSpace=17"));
   sink_reset();
   CHECK(query_decode_conversion(&decode_profile_guids[0], 320u, 240u,
                                 DXGI_FMT_TEST_NV12, 0xFFFFFFFFu,
                                 DXGI_FMT_TEST_NV12, 8u, &conv) == S_OK);
   CHECK(conv.SupportFlags == 0u);
   CHECK(sink_contains("not supported (color-space)"));

   /* 解码尺寸出界（H.264 的宽上限 16384，宽高须为偶数）：size。 */
   sink_reset();
   CHECK(query_decode_conversion(&decode_profile_guids[0], 16386u, 64u,
                                 DXGI_FMT_TEST_NV12, 8u, DXGI_FMT_TEST_NV12,
                                 8u, &conv) == S_OK);
   CHECK(conv.SupportFlags == 0u);
   CHECK(sink_contains("not supported (size)"));

   /* 补的节点组 C10 带 rkjpegd 的节点：MJPEG 4:2:2 的两种输出格式是 NV12 与
    * YUY2。输入给 YUY2（107）时，该格式是这一行的输出格式之一，但不是解码原生
    * 输出：全 0，原因 decode-format，行内带输入的格式。 */
   open_case_adapter(&node_cases[7], &sw_dec_both);
   sink_reset();
   CHECK(query_decode_conversion(&decode_profile_guids[6], 320u, 240u,
                                 DXGI_FMT_TEST_YUY2, 8u, DXGI_FMT_TEST_NV12,
                                 8u, &conv) == S_OK);
   CHECK(conv.SupportFlags == 0u);
   CHECK(conv.ScaleSupport.OutputSizeRange.MaxWidth == 0u &&
         conv.ScaleSupport.OutputSizeRange.MaxHeight == 0u);
   CHECK(conv.ScaleSupport.Flags == 0u);
   CHECK(sink_contains("not supported (decode-format)"));
   CHECK(sink_contains("DecodeFormat=107"));

   /* 解码类没报出：全 0，写一行 not reported。 */
   d3d12_video_caps_set_test_implemented(0, 0, 0);
   open_case_adapter(&node_cases[0], &sw_dec_both);
   sink_reset();
   CHECK(query_decode_conversion(&decode_profile_guids[0], 320u, 240u,
                                 DXGI_FMT_TEST_NV12, 8u, DXGI_FMT_TEST_NV12,
                                 8u, &conv) == S_OK);
   CHECK(conv.SupportFlags == 0u);
   CHECK(sink_contains("video decode not reported"));

   /* NodeIndex 不为 0 回 E_INVALIDARG 并写一行原因。 */
   {
      D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032 d;

      memset(&d, 0, sizeof d);
      d.NodeIndex = 1;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_CONVERSION_SUPPORT,
                       &d, sizeof d) == E_INVALIDARG);
      CHECK(sink_contains("NodeIndex=1"));
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 单测 6b：解码直方图能力。尺寸取探针 -vdec 交的 320×240 与 320×256。 */
static void
case_decode_histogram(void)
{
   D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041 hist;

   d3d12_video_caps_set_test_implemented(1, 0, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_dec_both);

   /* H.264 NV12：Y、U、V 三位，256 箱，计数 32 位。 */
   CHECK(query_decode_histogram(&decode_profile_guids[0], 320u, 240u,
                                DXGI_FMT_TEST_NV12, &hist) == S_OK);
   CHECK((unsigned)hist.Components == 0x7u);
   CHECK(hist.BinCount == 256u);
   CHECK(hist.CounterBitDepth == 32u);
   CHECK(sink_contains("answer=histogram=0x7/256/32"));

   /* HEVC Main10 P010：同上。 */
   CHECK(query_decode_histogram(&decode_profile_guids[2], 320u, 256u,
                                DXGI_FMT_TEST_P010, &hist) == S_OK);
   CHECK((unsigned)hist.Components == 0x7u && hist.BinCount == 256u &&
         hist.CounterBitDepth == 32u);

   /* HEVC Main10 的输出格式只有 P010：DecodeFormat 给 NV12 时全 0，原因 format。 */
   sink_reset();
   CHECK(query_decode_histogram(&decode_profile_guids[2], 320u, 256u,
                                DXGI_FMT_TEST_NV12, &hist) == S_OK);
   CHECK(hist.Components == 0u && hist.BinCount == 0u &&
         hist.CounterBitDepth == 0u);
   CHECK(sink_contains("not supported (format)"));
   CHECK(sink_contains("DecodeFormat=103"));

   /* H.264 的尺寸出界（宽上限 16384、宽高须为偶数）：全 0，原因 size。 */
   sink_reset();
   CHECK(query_decode_histogram(&decode_profile_guids[0], 16386u, 64u,
                                DXGI_FMT_TEST_NV12, &hist) == S_OK);
   CHECK(hist.Components == 0u);
   CHECK(sink_contains("not supported (size)"));
   CHECK(sink_contains("16386x64"));

   /* 补的节点组 C10（rkjpegd 有节点）：MJPEG 4:2:2 的 DecodeFormat 给 YUY2（107）
    * 时，它是这一行的输出格式之一，但直方图只支持 NV12 与 P010：全 0，原因
    * format，摘要 histogram=none (format)，行内带输入的格式。 */
   open_case_adapter(&node_cases[7], &sw_dec_both);
   sink_reset();
   CHECK(query_decode_histogram(&decode_profile_guids[6], 320u, 240u,
                                DXGI_FMT_TEST_YUY2, &hist) == S_OK);
   CHECK(hist.Components == 0u && hist.BinCount == 0u &&
         hist.CounterBitDepth == 0u);
   CHECK(sink_contains("histogram=none (format)"));
   CHECK(sink_contains("DecodeFormat=107"));

   /* 表外的 profile（全零 GUID）：全 0，原因 profile。 */
   {
      static const GUID unknown = { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } };

      sink_reset();
      CHECK(query_decode_histogram(&unknown, 320u, 240u, DXGI_FMT_TEST_NV12,
                                   &hist) == S_OK);
      CHECK(hist.Components == 0u);
      CHECK(sink_contains("not supported (profile)"));
   }

   /* 解码类没报出：全 0，写一行 not reported。 */
   d3d12_video_caps_set_test_implemented(0, 0, 0);
   open_case_adapter(&node_cases[0], &sw_dec_both);
   sink_reset();
   CHECK(query_decode_histogram(&decode_profile_guids[0], 320u, 240u,
                                DXGI_FMT_TEST_NV12, &hist) == S_OK);
   CHECK(hist.Components == 0u);
   CHECK(sink_contains("video decode not reported"));

   /* NodeIndex 不为 0 回 E_INVALIDARG 并写一行原因。 */
   {
      D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041 d;

      memset(&d, 0, sizeof d);
      d.NodeIndex = 1;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0040_DECODE_HISTOGRAM, &d,
                       sizeof d) == E_INVALIDARG);
      CHECK(sink_contains("NodeIndex=1"));
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 单测 6c：受保护的解码资源仍不支持（SupportFlags 0）。 */
static void
case_decode_protected(void)
{
   D3D12DDI_VIDEO_DECODE_PROTECTED_RESOURCES_DATA_0072 prot;

   d3d12_video_caps_set_test_implemented(1, 0, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_dec_both);
   sink_reset();

   memset(&prot, 0, sizeof prot);
   prot.Configuration.DecodeProfile = decode_profile_guids[0];
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0072_DECODE_PROTECTED_RESOURCES,
                    &prot, sizeof prot) == S_OK);
   CHECK(prot.SupportFlags == 0u);
   CHECK(sink_contains("decode protected resources not supported"));

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 单测 8：DECODER_HEAP_SIZE。L0 等于 C 外壳 vcore_c_dec_heap_bytes 对同一输入
 * 的结果（各块的字节数由 vcore 一侧的用例按同一组库函数逐块求和核对），L1 为
 * 0；两版结构同答。 */
static void
case_decoder_heap_size(void)
{
   D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0033 d33;
   D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0072 d72;
   uint64_t want = 0;
   HRESULT hr;

   d3d12_video_caps_set_test_implemented(1, 0, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_dec_both);

   /* H.264 1920×1088 NV12、DPB 17：0033 与 0072 两版同答。 */
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_H264, 1920u, 1088u,
                                DXGI_FMT_TEST_NV12, 17u, &want) == 0);
   memset(&d33, 0, sizeof d33);
   d33.VideoDecoderHeapDesc.NodeMask = 1;
   d33.VideoDecoderHeapDesc.Configuration.DecodeProfile = decode_profile_guids[0];
   d33.VideoDecoderHeapDesc.DecodeWidth = 1920;
   d33.VideoDecoderHeapDesc.DecodeHeight = 1088;
   d33.VideoDecoderHeapDesc.Format = DXGI_FMT_TEST_NV12;
   d33.VideoDecoderHeapDesc.MaxDecodePictureBufferCount = 17;
   hr = query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d33,
                   sizeof d33);
   CHECK(hr == S_OK);
   CHECK(d33.MemoryPoolL0Size == want);
   CHECK(d33.MemoryPoolL1Size == 0);

   memset(&d72, 0, sizeof d72);
   d72.NodeMask = 1;
   d72.Configuration.DecodeProfile = decode_profile_guids[0];
   d72.DecodeWidth = 1920;
   d72.DecodeHeight = 1088;
   d72.Format = DXGI_FMT_TEST_NV12;
   d72.MaxDecodePictureBufferCount = 17;
   hr = query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d72,
                   sizeof d72);
   CHECK(hr == S_OK);
   CHECK(d72.MemoryPoolL0Size == want);
   CHECK(d72.MemoryPoolL1Size == 0);

   /* 旧版 _0033：堆描述之后的 4 个字节是补齐字节（_0072 的 Protected 在同一
    * 位置）。设备启用的视频扩展特性版本早于 0072_0（这里取 0063_0）时按旧版答，
    * 补齐字节填 0xCD 回答不变；没有启用记录时按本驱动唯一可报的 0099_0 读
    * Protected，同一块字节读成受保护，L0 为 0。 */
   {
      unsigned char *pad =
         (unsigned char *)&d33 + sizeof(d33.VideoDecoderHeapDesc);

      CHECK(sizeof(d33.VideoDecoderHeapDesc) + 4u ==
            offsetof(D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0033,
                     MemoryPoolL0Size));
      dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] =
         D3D12DDI_FEATURE_VERSION_VIDEO_0063_0;
      memset(pad, 0xCD, 4u);
      d33.MemoryPoolL0Size = 0xCDCDu;
      d33.MemoryPoolL1Size = 0xCDCDu;
      sink_reset();
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d33,
                       sizeof d33) == S_OK);
      CHECK(d33.MemoryPoolL0Size == want);
      CHECK(d33.MemoryPoolL1Size == 0);
      CHECK(pad[0] == 0xCDu && pad[3] == 0xCDu);
      CHECK(sink_contains("Type=8: enabled video feature version 15 is older "
                          "than D3D12DDI_FEATURE_VERSION_VIDEO_0072_0 (16)"));
      CHECK(!sink_contains("not supported (protected)"));

      dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] = 0u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d33,
                       sizeof d33) == S_OK);
      CHECK(d33.MemoryPoolL0Size == 0);
   }

   /* 0072 的 Protected = 1：L0 0 并写一行原因。 */
   sink_reset();
   d72.Protected = TRUE;
   hr = query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d72,
                   sizeof d72);
   CHECK(hr == S_OK);
   CHECK(d72.MemoryPoolL0Size == 0);
   CHECK(sink_contains("not supported (protected)"));

   /* NodeMask 只收 0（缺省）与 1（节点 0）。 */
   d72.NodeMask = 2;
   d72.Protected = FALSE;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d72,
                    sizeof d72) == E_INVALIDARG);
   CHECK(sink_contains("NodeMask=2"));

   /* HEVC Main10 3840×2160 P010、DPB 17；AV1 1920×1080 NV12、DPB 10。 */
   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_HEVC_MAIN10, 3840u, 2160u,
                                DXGI_FMT_TEST_P010, 17u, &want) == 0);
   memset(&d33, 0, sizeof d33);
   d33.VideoDecoderHeapDesc.Configuration.DecodeProfile = decode_profile_guids[2];
   d33.VideoDecoderHeapDesc.DecodeWidth = 3840;
   d33.VideoDecoderHeapDesc.DecodeHeight = 2160;
   d33.VideoDecoderHeapDesc.Format = DXGI_FMT_TEST_P010;
   d33.VideoDecoderHeapDesc.MaxDecodePictureBufferCount = 17;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d33,
                    sizeof d33) == S_OK);
   CHECK(d33.MemoryPoolL0Size == want);
   CHECK(d33.MemoryPoolL1Size == 0);

   CHECK(vcore_c_dec_heap_bytes(VCORE_C_CODEC_AV1_MAIN, 1920u, 1080u,
                                DXGI_FMT_TEST_NV12, 10u, &want) == 0);
   memset(&d33, 0, sizeof d33);
   d33.VideoDecoderHeapDesc.Configuration.DecodeProfile = decode_profile_guids[5];
   d33.VideoDecoderHeapDesc.DecodeWidth = 1920;
   d33.VideoDecoderHeapDesc.DecodeHeight = 1080;
   d33.VideoDecoderHeapDesc.Format = DXGI_FMT_TEST_NV12;
   d33.VideoDecoderHeapDesc.MaxDecodePictureBufferCount = 10;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d33,
                    sizeof d33) == S_OK);
   CHECK(d33.MemoryPoolL0Size == want);
   CHECK(d33.MemoryPoolL1Size == 0);

   /* C2 的 AV1 行没报出（VDPU981 没有节点）：L0 0 并写一行原因。 */
   open_case_adapter(&node_cases[1], &sw_dec_both);
   sink_reset();
   memset(&d33, 0, sizeof d33);
   d33.VideoDecoderHeapDesc.Configuration.DecodeProfile = decode_profile_guids[5];
   d33.VideoDecoderHeapDesc.DecodeWidth = 1920;
   d33.VideoDecoderHeapDesc.DecodeHeight = 1080;
   d33.VideoDecoderHeapDesc.Format = DXGI_FMT_TEST_NV12;
   d33.VideoDecoderHeapDesc.MaxDecodePictureBufferCount = 10;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE, &d33,
                    sizeof d33) == S_OK);
   CHECK(d33.MemoryPoolL0Size == 0);
   CHECK(sink_contains("not supported (node-unavailable)"));

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 处理与其余 19 类 --------------------------------------------------------- */

/* 本组用到的 DXGI_FORMAT 值（处理各值与 VideoProcessorState.h 的 DxgiFormat 同
 * 值；R8_UNORM 不在处理格式表里，按 SDK 头 dxgiformat.h 的原值输入。YUY2 在上面
 * 解码用例的枚举里已定义）。 */
enum {
   DXGI_FMT_TEST_R16G16B16A16_FLOAT = 10,
   DXGI_FMT_TEST_R10G10B10A2_UNORM = 24,
   DXGI_FMT_TEST_R8G8B8A8_UNORM = 28,
   DXGI_FMT_TEST_R8_UNORM = 61,
   DXGI_FMT_TEST_B8G8R8A8_UNORM = 87,
   DXGI_FMT_TEST_AYUV = 100,
};

/* 本组用到的 DXGI_COLOR_SPACE_TYPE 值（D3DDDI_COLOR_SPACE_TYPE 的原值：RGB 全
 * 范围 BT.709 与 BT.2020、YCbCr 有限范围 BT.709、CUSTOM）。 */
enum {
   DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 = 0,
   DXGI_CS_TEST_RGB_FULL_G2084_NONE_P2020 = 12,
   DXGI_CS_TEST_YCBCR_STUDIO_G2084_LEFT_P2020 = 13,
   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 = 8,
};

#define DXGI_CS_TEST_CUSTOM 0xFFFFFFFFu

/* PROCESS_SUPPORT 的一次查询（立体 MONO、隔行 NONE、两侧帧率 30/1、其余清
 * 零；帧率照 mesa 的 get_video_param 传入——两侧都是 30/1）。 */
static HRESULT
query_process_support(unsigned width, unsigned height, unsigned in_fmt,
                      unsigned in_cs, unsigned out_fmt, unsigned out_cs,
                      D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 *d)
{
   memset(d, 0, sizeof *d);
   d->InputSample.Width = width;
   d->InputSample.Height = height;
   d->InputSample.Format.Format = (DXGI_FORMAT)in_fmt;
   d->InputSample.Format.ColorSpace = (DXGI_COLOR_SPACE_TYPE)in_cs;
   d->InputFrameRate.Numerator = 30;
   d->InputFrameRate.Denominator = 1;
   d->OutputFormat.Format = (DXGI_FORMAT)out_fmt;
   d->OutputFormat.ColorSpace = (DXGI_COLOR_SPACE_TYPE)out_cs;
   d->OutputFrameRate.Numerator = 30;
   d->OutputFrameRate.Denominator = 1;
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_SUPPORT, d,
                     sizeof *d);
}

/* 支持时回答里的特性位与滤镜位（与 WDK 头的枚举同值：ALPHA_FILL、
 * ALPHA_BLENDING、ROTATION、FLIP；亮度、对比度、色调、饱和度）。 */
#define PROCESS_FEAT_TEST \
   (D3D12DDI_VIDEO_PROCESS_FEATURE_SUPPORT_FLAG_0020_ALPHA_FILL |          \
    D3D12DDI_VIDEO_PROCESS_FEATURE_SUPPORT_FLAG_0020_ALPHA_BLENDING |      \
    D3D12DDI_VIDEO_PROCESS_FEATURE_SUPPORT_FLAG_0020_ROTATION |            \
    D3D12DDI_VIDEO_PROCESS_FEATURE_SUPPORT_FLAG_0020_FLIP)
#define PROCESS_FILTERS_TEST \
   (D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_BRIGHTNESS |                   \
    D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_CONTRAST |                     \
    D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_HUE |                          \
    D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_SATURATION)

/* 四个可调滤镜的范围期望（与 VideoProcessorState_test.cpp 对同一滤镜的期望相
 * 同：亮度 -100～100 缺省 0 乘 0.01、对比度 0～200 缺省 100 乘 0.01、色调
 * -180～180 缺省 0 乘 1、饱和度 0～200 缺省 100 乘 0.01；下标即滤镜序号）。 */
static const struct {
   int minimum, maximum, def;
   float multiplier;
} filter_range_expect[4] = {
   { -100, 100, 0, 0.01f },
   { 0, 200, 100, 0.01f },
   { -180, 180, 0, 1.0f },
   { 0, 200, 100, 0.01f },
};

/* 支持回答的逐项核对（四种输入输出组合共用）。 */
static void
check_process_support_answer(const D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 *d)
{
   unsigned i;

   CHECK(d->SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
   CHECK(d->FeatureSupport == PROCESS_FEAT_TEST);
   CHECK(d->DeinterlaceSupport ==
         D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB);
   CHECK(d->AutoProcessingSupport == 0u);
   CHECK(d->FilterSupport == PROCESS_FILTERS_TEST);
   CHECK(d->ScaleSupport.Flags == D3D12DDI_VIDEO_SCALE_SUPPORT_FLAG_0022_NONE);
   CHECK(d->ScaleSupport.OutputSizeRange.MaxWidth ==
         D3D12_VIDEO_PROCESS_MAX_SIZE);
   CHECK(d->ScaleSupport.OutputSizeRange.MaxHeight ==
         D3D12_VIDEO_PROCESS_MAX_SIZE);
   CHECK(d->ScaleSupport.OutputSizeRange.MinWidth == 1u);
   CHECK(d->ScaleSupport.OutputSizeRange.MinHeight == 1u);
   for (i = 0; i < 4; ++i) {
      CHECK(d->FilterRangeSupport[i].Minimum ==
            filter_range_expect[i].minimum);
      CHECK(d->FilterRangeSupport[i].Maximum ==
            filter_range_expect[i].maximum);
      CHECK(d->FilterRangeSupport[i].Default == filter_range_expect[i].def);
      CHECK(d->FilterRangeSupport[i].Multiplier ==
            filter_range_expect[i].multiplier);
   }
   CHECK(d->FilterRangeSupport[4].Minimum == 0);
   CHECK(d->FilterRangeSupport[4].Maximum == 0);
   CHECK(d->FilterRangeSupport[4].Default == 0);
   CHECK(d->FilterRangeSupport[4].Multiplier == 0.0f);
}

/* 处理与其余一组（单测 1～10）。 */
static void
case_process_and_rest(void)
{
   D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 ps;
   D3D12DDI_VIDEO_PROCESS_MAX_INPUT_STREAMS_DATA_0020 ms;
   D3D12DDI_VIDEO_PROCESS_REFERENCE_INFO_DATA_0020 ri;
   D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0032 psz32;
   D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0043 psz43;
   D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072 psz72;
   D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0053 me53;
   D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0060 me60;
   D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0053 mes53;
   D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0060 mes60;
   D3D12DDI_VIDEO_MOTION_ESTIMATOR_PROTECTED_RESOURCES_DATA_0072 mep;
   D3D12DDI_VIDEO_EXTENSION_COMMAND_COUNT_DATA_0063 ecc;
   D3D12DDI_VIDEO_PROCESS_PROTECTED_RESOURCES_DATA_0072 pp;
   D3D12DDICAPS_TYPE_VIDEO_ARCHITECTURE_DATA_0098 arch;

   /* 处理报出（覆盖常量把处理置 1）；解码与编码按常量（0），与本组无关。 */
   d3d12_video_caps_set_test_implemented(0, 1, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_combos[0]);

   /* 单测 1：NV12→B8G8R8A8、P010→NV12、YUY2→R10G10B10A2、AYUV→
    * R16G16B16A16_FLOAT 都支持；特性位只有那四位、去隔行只有 BOB、滤镜四项的
    * 范围与 VideoProcessorState_test.cpp 的期望相同。 */
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   check_process_support_answer(&ps);
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_P010,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               &ps) == S_OK);
   check_process_support_answer(&ps);
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_YUY2,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_R10G10B10A2_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   check_process_support_answer(&ps);
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_AYUV,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_R16G16B16A16_FLOAT,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   check_process_support_answer(&ps);

   /* 单测 2：输入 R8_UNORM（不在格式表）、输出 P010（表里只作输入）、宽 16385
    * （超出纹理上限）各不支持，各写一行原因。 */
   sink_reset();
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_R8_UNORM,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == 0u);
   CHECK(sink_contains("process sample not supported (input-format)"));
   CHECK(sink_contains("InputFormat=61"));
   sink_reset();
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_P010,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == 0u);
   CHECK(sink_contains("process sample not supported (output-format)"));
   CHECK(sink_contains("OutputFormat=104"));
   sink_reset();
   CHECK(query_process_support(16385u, 1080u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == 0u);
   CHECK(sink_contains("process sample not supported (size)"));
   CHECK(sink_contains("16385x1080"));

   /* 单测 3：最大输入 8 路（VideoProcessorState.h 的 kMaxStreams）；
    * NodeIndex 不为 0 回 E_INVALIDARG。 */
   memset(&ms, 0, sizeof ms);
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_MAX_INPUT_STREAMS,
                    &ms, sizeof ms) == S_OK);
   CHECK(ms.MaxInputStreams == 8u);
   ms.NodeIndex = 1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_MAX_INPUT_STREAMS,
                    &ms, sizeof ms) == E_INVALIDARG);
   CHECK(sink_contains("NodeIndex=1"));

   /* 单测 4：REFERENCE_INFO（去隔行 BOB、帧率转换关）：过去帧 0、将来帧 0。 */
   memset(&ri, 0, sizeof ri);
   ri.DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   ri.InputFrameRate.Numerator = 30;
   ri.InputFrameRate.Denominator = 1;
   ri.OutputFrameRate.Numerator = 30;
   ri.OutputFrameRate.Denominator = 1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO,
                    &ri, sizeof ri) == S_OK);
   CHECK(ri.PastFrames == 0u && ri.FutureFrames == 0u);

   /* 单测 5：PROCESSOR_SIZE 三版结构都答 L0 0、L1 0（规则头的常量）；
    * _0072 的 Protected=1 写一行原因、NodeMask=2 回 E_INVALIDARG。 */
   memset(&psz32, 0, sizeof psz32);
   psz32.VideoProcessorDesc.NodeMask = 1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz32,
                    sizeof psz32) == S_OK);
   CHECK(psz32.MemoryPoolL0Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
   CHECK(psz32.MemoryPoolL1Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
   memset(&psz43, 0, sizeof psz43);
   psz43.VideoProcessorDesc.NodeMask = 1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz43,
                    sizeof psz43) == S_OK);
   CHECK(psz43.MemoryPoolL0Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
   memset(&psz72, 0, sizeof psz72);
   psz72.NodeMask = 1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz72,
                    sizeof psz72) == S_OK);
   CHECK(psz72.MemoryPoolL0Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
   sink_reset();
   psz72.Protected = TRUE;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz72,
                    sizeof psz72) == S_OK);
   CHECK(psz72.MemoryPoolL0Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
   CHECK(sink_contains("protected video processor not supported"));
   psz72.Protected = FALSE;
   psz72.NodeMask = 2;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz72,
                    sizeof psz72) == E_INVALIDARG);
   CHECK(sink_contains("NodeMask=2"));

#if !defined(_M_IX86)
   /* 64 位下旧版 _0032/_0043 处理器描述（含指针、按 8 字节对齐）在
    * NumInputStreams 之后有 4 个尾部补齐字节（_0072 的 Protected 在同一位置），
    * 三版同大小。
    *  - 启用的视频扩展特性版本早于 0072_0（_0032 取 0041_1，_0043 取 0063_0）：
    *    补齐字节填 0xCD 回答不变（L0、L1 是常量），不写受保护一行，补齐字节不被
    *    改写；按旧版回答的一行每个类型只写一次。
    *  - 版本 0072_0 与 0099_0：_0072 的 Protected=1 照旧写受保护一行。
    *  - 没有启用记录（0）：按 0099_0 读 Protected，同一块 0xCD 读成受保护。 */
   {
      const size_t pad_off =
         offsetof(D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0032, NumInputStreams) +
         sizeof(UINT);
      unsigned char *pad32 = (unsigned char *)&psz32 + pad_off;
      unsigned char *pad43 = (unsigned char *)&psz43 + pad_off;
      static const UINT32 new_versions[2] = {
         D3D12DDI_FEATURE_VERSION_VIDEO_0072_0,
         D3D12DDI_FEATURE_VERSION_VIDEO_0099_0,
      };
      unsigned v;

      CHECK(sizeof psz32 == sizeof psz72 && sizeof psz43 == sizeof psz72);
      CHECK(pad_off + 4u == sizeof(psz32.VideoProcessorDesc) &&
            pad_off + 4u == sizeof(psz43.VideoProcessorDesc));
      CHECK(offsetof(D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072, Protected) ==
            pad_off);

      sink_reset();
      memset(&psz32, 0, sizeof psz32);
      psz32.VideoProcessorDesc.NodeMask = 1;
      memset(pad32, 0xCD, 4u);
      psz32.MemoryPoolL0Size = 0xCDCDu;
      psz32.MemoryPoolL1Size = 0xCDCDu;
      dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] =
         D3D12DDI_FEATURE_VERSION_VIDEO_0041_1;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz32,
                       sizeof psz32) == S_OK);
      CHECK(psz32.MemoryPoolL0Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
      CHECK(psz32.MemoryPoolL1Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
      CHECK(pad32[0] == 0xCDu && pad32[3] == 0xCDu);

      memset(&psz43, 0, sizeof psz43);
      psz43.VideoProcessorDesc.NodeMask = 1;
      memset(pad43, 0xCD, 4u);
      psz43.MemoryPoolL0Size = 0xCDCDu;
      psz43.MemoryPoolL1Size = 0xCDCDu;
      dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] =
         D3D12DDI_FEATURE_VERSION_VIDEO_0063_0;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz43,
                       sizeof psz43) == S_OK);
      CHECK(psz43.MemoryPoolL0Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
      CHECK(psz43.MemoryPoolL1Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
      CHECK(pad43[0] == 0xCDu && pad43[3] == 0xCDu);
      CHECK(!sink_contains("protected video processor not supported"));
      CHECK(sink_count("Type=9: enabled video feature version") == 1);
      CHECK(sink_contains("Type=9: enabled video feature version 11 is older "
                          "than D3D12DDI_FEATURE_VERSION_VIDEO_0072_0 (16), "
                          "struct has no Protected field, padding not read, "
                          "answer as not protected"));

      for (v = 0; v < 2u; ++v) {
         sink_reset();
         dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] =
            new_versions[v];
         memset(&psz72, 0, sizeof psz72);
         psz72.NodeMask = 1;
         psz72.Protected = TRUE;
         psz72.MemoryPoolL0Size = 0xCDCDu;
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz72,
                          sizeof psz72) == S_OK);
         CHECK(psz72.MemoryPoolL0Size ==
               D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
         CHECK(sink_contains("Type=9: protected video processor not "
                             "supported (Protected=1)"));
         CHECK(!sink_contains("enabled video feature version"));
      }

      sink_reset();
      dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] = 0u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &psz43,
                       sizeof psz43) == S_OK);
      CHECK(psz43.MemoryPoolL0Size == D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES);
      CHECK(sink_contains("protected video processor not supported"));
      CHECK(!sink_contains("enabled video feature version"));
   }
#endif

   /* 单测 6：运动估计 20、21、30 答 NONE 与全 0（20 与 21 的两版结构同答）；
    * NodeIndex / NodeMask 不为 0 各回 E_INVALIDARG。 */
   memset(&me53, 0, sizeof me53);
   me53.InputFormat = DXGI_FMT_TEST_NV12;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR, &me53,
                    sizeof me53) == S_OK);
   CHECK(me53.BlockSizeFlags == 0u && me53.PrecisionFlags == 0u &&
         me53.DifferencesMetricFlags == 0u);
   CHECK(me53.SizeRange.MaxWidth == 0u && me53.SizeRange.MinHeight == 0u);
   memset(&me60, 0, sizeof me60);
   me60.InputFormat = DXGI_FMT_TEST_NV12;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR, &me60,
                    sizeof me60) == S_OK);
   CHECK(me60.BlockSizeFlags == 0u && me60.SizeRange.MaxHeight == 0u);
   memset(&mes53, 0, sizeof mes53);
   mes53.NodeMask = 1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR_SIZE,
                    &mes53, sizeof mes53) == S_OK);
   CHECK(mes53.MotionEstimatorMemoryPoolL0Size == 0u &&
         mes53.MotionEstimatorMemoryPoolL1Size == 0u &&
         mes53.MotionVectorHeapMemoryPoolL0Size == 0u &&
         mes53.MotionVectorHeapMemoryPoolL1Size == 0u);
   memset(&mes60, 0, sizeof mes60);
   mes60.NodeMask = 1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR_SIZE,
                    &mes60, sizeof mes60) == S_OK);
   CHECK(mes60.MotionVectorHeapMemoryPoolL1Size == 0u);
   memset(&mep, 0, sizeof mep);
   CHECK(query_type(
            D3D12DDICAPS_TYPE_VIDEO_0072_MOTION_ESTIMATOR_PROTECTED_RESOURCES,
            &mep, sizeof mep) == S_OK);
   CHECK(mep.SupportFlags == 0u);
   me53.NodeIndex = 1;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR, &me53,
                    sizeof me53) == E_INVALIDARG);
   mep.NodeIndex = 1;
   CHECK(query_type(
            D3D12DDICAPS_TYPE_VIDEO_0072_MOTION_ESTIMATOR_PROTECTED_RESOURCES,
            &mep, sizeof mep) == E_INVALIDARG);
   mes60.NodeMask = 2;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR_SIZE,
                    &mes60, sizeof mes60) == E_INVALIDARG);

   /* 单测 7：EXTENSION_COMMAND_COUNT 答 0 条。 */
   memset(&ecc, 0, sizeof ecc);
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_COUNT,
                    &ecc, sizeof ecc) == S_OK);
   CHECK(ecc.CommandCount == 0u);

   /* 单测 8：扩展命令 23～27 与加密、内容保护 13～16 回 E_INVALIDARG，各写一
    * 行（同一类型只写第一次）。 */
   {
      static const struct {
         D3D12DDICAPS_TYPE_VIDEO_0020 type;
         UINT size;
         const char *line;
      } invalid_cases[9] = {
         { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMANDS,
           sizeof(D3D12DDI_VIDEO_EXTENSION_COMMANDS_DATA_0063), "Type=23 " },
         { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_PARAMETER_COUNT,
           sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_PARAMETER_COUNT_DATA_0063),
           "Type=24 " },
         { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_PARAMETERS,
           sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_PARAMETERS_DATA_0063),
           "Type=25 " },
         { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_CAPS,
           sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_CAPS_DATA_0063),
           "Type=26 " },
         { D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_SIZE,
           sizeof(D3D12DDI_VIDEO_EXTENSION_COMMAND_SIZE_DATA_0063),
           "Type=27 " },
         { D3D12DDICAPS_TYPE_VIDEO_0032_CRYPTO_SESSION_SUPPORT,
           sizeof(D3D12DDI_VIDEO_CRYPTO_SESSION_SUPPORT_DATA_0030),
           "Type=13 " },
         { D3D12DDICAPS_TYPE_VIDEO_0032_CONTENT_PROTECTION_SYSTEM_COUNT,
           sizeof(D3D12DDI_VIDEO_CONTENT_PROTECTION_SYSTEM_COUNT_DATA_0030),
           "Type=14 " },
         { D3D12DDICAPS_TYPE_VIDEO_0032_CONTENT_PROTECTION_SYSTEM_SUPPORT,
           sizeof(D3D12DDI_VIDEO_CONTENT_PROTECTION_SYSTEM_SUPPORT_DATA_0030),
           "Type=15 " },
         { D3D12DDICAPS_TYPE_VIDEO_0032_CRYPTO_SESSION_TRANSFORM_SUPPORT,
           sizeof(D3D12DDI_VIDEO_CRYPTO_SESSION_TRANSFORM_SUPPORT_DATA_0030),
           "Type=16 " },
      };
      static unsigned char invbuf[512];
      unsigned i;

      for (i = 0; i < sizeof(invalid_cases) / sizeof(invalid_cases[0]); ++i) {
         sink_reset();
         memset(invbuf, 0, sizeof invbuf);
         CHECK(query_type(invalid_cases[i].type, invbuf,
                          invalid_cases[i].size) == E_INVALIDARG);
         CHECK(query_type(invalid_cases[i].type, invbuf,
                          invalid_cases[i].size) == E_INVALIDARG);
         CHECK(sink_count(invalid_cases[i].line) == 1);
         CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));
      }
   }

   /* 单测 9：架构 IOCoherent 为真（全堆 MmWriteCombined 写合并无 CPU 缓存，满足
    * Chromium/Edge READBACK 码流与解析缓冲的运行时校验）。查询前分别预填 0x5A 字节与
    * FALSE，防止未写入出参时误判通过；同时核对能力 1002 仍按实体架构回答不变。 */
   {
      D3D12DDI_MEMORY_ARCHITECTURE_CAPS mem_arch;
      D3D12DDIARG_GETCAPS core_caps;

      sink_reset();
      memset(&mem_arch, 0x5A, sizeof mem_arch);
      memset(&core_caps, 0, sizeof core_caps);
      core_caps.Type = D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE;
      core_caps.pData = &mem_arch;
      core_caps.DataSize = sizeof mem_arch;
      CHECK(d3d12_caps_get(NULL, &core_caps) == S_OK);
      CHECK(mem_arch.IOCoherent ==
            (d3d12_caps_iocoherent_for_entity_arch() ? TRUE : FALSE));
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || \
   defined(__i386__)
      CHECK(mem_arch.IOCoherent == TRUE);
#endif

      sink_reset();
      memset(&arch, 0x5A, sizeof arch);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0098_ARCHITECTURE, &arch,
                       sizeof arch) == S_OK);
      CHECK(arch.IOCoherent == TRUE);
      CHECK(sink_contains("Type=46: architecture IOCoherent=TRUE"));
      CHECK(sink_contains("Type=46 DataSize=4 answer=io-coherent=1"));

      arch.IOCoherent = FALSE;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0098_ARCHITECTURE, &arch,
                       sizeof arch) == S_OK);
      CHECK(arch.IOCoherent == TRUE);
   }

   /* 单测 10：处理的受保护资源 NONE。 */
   memset(&pp, 0, sizeof pp);
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0072_PROCESS_PROTECTED_RESOURCES,
                    &pp, sizeof pp) == S_OK);
   CHECK(pp.SupportFlags == 0u);
   CHECK(sink_contains("process protected resources not supported"));

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 上游 gallium d3d12 每次 get_video_param(ENCODE, …) 都把 PROCESS_SUPPORT 按
 * 23 种尺寸从 8192x8192 查到 1x1（d3d12_video_screen.cpp 的
 * d3d12_has_video_process_support），编码 MFT 的建立阶段调用约 100 次。开发板
 * 实测（x64 hmftenc 经 -enum 激活上游 H.264 MFT）：输入 NV12（103）、两侧色彩
 * 空间 YCBCR_STUDIO_G22_LEFT_P709（8）、帧率 30/1，23 种尺寸每种 89～90 次，
 * 回答都是支持；同一进程在此之前已登记两千多个"只写一次"的键（格式支持与多重
 * 采样的答复行）。本例先登记 3000 个键，再按同一输入查 89 轮：每种尺寸都答支
 * 持，关键行只写一次，其后只计数。关键行每行都立即写盘，每次都写时建立阶段
 * 超过 30 s。 */
static void
case_process_repeat_board(void)
{
   static const unsigned sizes[][2] = {
      { 8192, 8192 }, { 8192, 4320 }, { 7680, 4800 }, { 7680, 4320 },
      { 4096, 2304 }, { 4096, 2160 }, { 2560, 1440 }, { 1920, 1200 },
      { 1920, 1080 }, { 1280, 720 },  { 800, 600 },   { 352, 480 },
      { 352, 240 },   { 176, 144 },   { 128, 128 },   { 96, 96 },
      { 64, 64 },     { 32, 32 },     { 16, 16 },     { 8, 8 },
      { 4, 4 },       { 2, 2 },       { 1, 1 },
   };
   D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 ps;
   char key[32];
   char line_prefix[96];
   unsigned round, i, unsupported = 0;

   d3d12_video_caps_set_test_implemented(0, 1, 0);
   d3d12_video_facts_set_test_video_caps_env("");
   open_case_adapter(&node_cases[0], &sw_combos[0]);
   for (i = 0; i < 3000u; i++) {
      snprintf(key, sizeof key, "prefill %u", i);
      (void)d3d12_log_count("case_process_repeat_board", key);
   }
   for (round = 0; round < 89u; round++) {
      for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
         if (query_process_support(sizes[i][0], sizes[i][1],
                                   DXGI_FMT_TEST_NV12,
                                   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                   DXGI_FMT_TEST_NV12,
                                   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                   &ps) != S_OK ||
             ps.SupportFlags !=
                D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED)
            unsupported++;
      }
   }
   CHECK(unsupported == 0u);
   snprintf(line_prefix, sizeof line_prefix,
            "pfnGetCaps(video): Type=%u DataSize=%u answer=",
            (unsigned)D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_SUPPORT,
            (unsigned)sizeof ps);
   CHECK(sink_count(line_prefix) == 1);

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 编码 15 类与协商 --------------------------------------------------------- */

/* 编码一节用到的 level 枚举上限（WDK 头）；输入格式用本文件既有的
 * DXGI_FMT_TEST_*（DDI 头的 DXGI_FORMAT 值，NV12 是 103，与 SDK 头
 * dxgiformat.h 的 70 不同）。 */
#define ENC_LVL_TEST_H264_MAX (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_52)
#define ENC_LVL_TEST_HEVC_MAX (D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_6)

/* 一次 profile DESC 的装配（调用方给存储，运行时同款）。 */
static void
enc_profile_h264(D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 *d,
                 D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 *v, unsigned p)
{
   *v = (D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080)p;
   memset(d, 0, sizeof *d);
   d->DataSize = sizeof *v;
   d->pH264Profile = v;
}

static void
enc_profile_hevc(D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 *d,
                 D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 *v, unsigned p)
{
   *v = (D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080)p;
   memset(d, 0, sizeof *d);
   d->DataSize = sizeof *v;
   d->pHEVCProfile = v;
}

/* 一次 level SETTING 的装配。 */
static void
enc_level_h264(D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 *d,
               D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 *v, unsigned level)
{
   *v = (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)level;
   memset(d, 0, sizeof *d);
   d->DataSize = sizeof *v;
   d->pH264LevelSetting = v;
}

static void
enc_level_hevc(D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 *d,
               D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 *v,
               unsigned level, unsigned tier)
{
   v->Level = (D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080)level;
   v->Tier = (D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080)tier;
   memset(d, 0, sizeof *d);
   d->DataSize = sizeof *v;
   d->pHEVCLevelSetting = v;
}

/* 编码用例共用的 profile 存储（DESC 装配指到它）。 */
static D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 d_h264_profile;

/* 下一次综合查询的码率控制标志（query_enc_support_h264 填进 RateControl.Flags）。
 * 缺省 0；QP 图的用例设成 ENABLE_DELTA_QP 等取值，用完复原。 */
static unsigned d_support_rc_flags;

/* 下一次综合查询 CBR 的平均码率（bit/s，query_enc_support_h264 填进 CBR 的
 * TargetBitRate）。缺省 4 Mbit/s；低于下限的用例设成更小的值，用完复原。 */
static uint32_t d_support_cbr_bps = 4000000u;

/* 下一次综合查询取 ABSOLUTE_QP_MAP 时的参数描述：DataSize 恒为 4（运行时照抄 API
 * 的 DataSize），指针取这一项。开发板实测：码率标志不含 ENABLE_EXTENSION1_SUPPORT
 * 时运行时传空指针（"RateControl mode=0 flags=0x0 bytes=4"）。缺省为空。 */
static const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_ABSOLUTE_QP_MAP_0096
   *d_support_abs_params;
static UINT d_support_abs_bytes =
   (UINT)sizeof(D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_ABSOLUTE_QP_MAP_0096);

/* H.264 编码 SUPPORT 查询（_0082_0 版，mesa 运行时的 H264 结构同大小同布局，
 * 出参语义：调用方指着的结构由回答填）。 */
static HRESULT
query_enc_cfg_h264(unsigned profile,
                   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_0082_0 *h,
                   D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0082_0 *d)
{
   memset(d, 0, sizeof *d);
   d->Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&d->Profile, &d_h264_profile, profile);
   d->CodecSupportLimits.DataSize = sizeof *h;
   d->CodecSupportLimits.pH264Support = h;
   return query_type(
      D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT, d,
      sizeof *d);
}

/* 一次编码 SUPPORT 判定查询（_0083_0 版，mesa 的 SUPPORT2 同布局）：入参照
 * mesa 的协商抄——码率模式与码率配置、分辨率清单、GOP（IPPP、POC 类型按给
 * 值、两个长度位取上游 MFT 的缺省 4/5）、DPB 一个参考；出参指到本函数局部的
 * 存储。码率配置的其余字段（初始 QP、VBV）mesa 按客户端给值填，判定不看它
 * 们，这里置 0。 */
static HRESULT
query_enc_support_h264(unsigned rate_mode, unsigned width, unsigned height,
                       unsigned poc_type,
                       D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 *d)
{
   static D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 cbr_cfg;
   static D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 cqp_cfg;
   static D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_VBR_0080 vbr_cfg;
   static D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_QVBR_0080_2 qvbr_cfg;
   static D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_H264_0082_0 gop;
   static D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 cfg;
   static D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   static D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lvl;
   static D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 resolution;
   static D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 limits;

   memset(d, 0, sizeof *d);
   d->NodeIndex = 0;
   d->Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   /* _0083_0 没有 TargetProfile 与 TargetLevel（API 的 SUPPORT2 同样没有）；
    * profile 的档在协商的前几步（CODEC、PROFILE_LEVEL、CONFIG_SUPPORT）定，
    * 这一步只判 codec 一级的输入。 */
   d->InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   cfg.ConfigurationFlags =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAGS_0080)
         VENC_D3D12_H264_FLAG_CABAC_ENCODING;
   cfg.DirectModeConfig =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080)
         VENC_D3D12_H264_DIRECT_DISABLED;
   cfg.DisableDeblockingFilterConfig =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODES_0082_0)
         0u;
   d->CodecConfiguration.DataSize = sizeof cfg;
   d->CodecConfiguration.pH264Config = &cfg;
   gop.GOPLength = 60u;
   gop.PPicturePeriod = 1u;
   gop.pic_order_cnt_type = (UCHAR)poc_type;
   gop.log2_max_frame_num_minus4 = 4u;
   gop.log2_max_pic_order_cnt_lsb_minus4 = 5u;
   d->CodecGopSequence.DataSize = sizeof gop;
   d->CodecGopSequence.pH264GroupOfPictures = &gop;
   d->RateControl.Mode =
      (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080)rate_mode;
   d->RateControl.Flags =
      (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080)d_support_rc_flags;
   d->RateControl.TargetFrameRate.Numerator = 30;
   d->RateControl.TargetFrameRate.Denominator = 1;
   switch (rate_mode) {
   case VENC_D3D12_RC_ABSOLUTE_QP_MAP:
      d->RateControl.ConfigParams.DataSize = d_support_abs_bytes;
      d->RateControl.ConfigParams.pConfiguration_AbsoluteQPMap =
         d_support_abs_params;
      break;
   case VENC_D3D12_RC_CQP:
      d->RateControl.ConfigParams.DataSize = sizeof cqp_cfg;
      d->RateControl.ConfigParams.pConfiguration_CQP = &cqp_cfg;
      break;
   case VENC_D3D12_RC_CBR:
      /* CBR 4 Mbit/s（与编码探针的同一档）；低于下限的用例经 d_support_cbr_bps 改。 */
      cbr_cfg.TargetBitRate = d_support_cbr_bps;
      d->RateControl.ConfigParams.DataSize = sizeof cbr_cfg;
      d->RateControl.ConfigParams.pConfiguration_CBR = &cbr_cfg;
      break;
   case VENC_D3D12_RC_VBR:
      vbr_cfg.TargetAvgBitRate = 4000000u;
      vbr_cfg.PeakBitRate = 8000000u;
      d->RateControl.ConfigParams.DataSize = sizeof vbr_cfg;
      d->RateControl.ConfigParams.pConfiguration_VBR = &vbr_cfg;
      break;
   default:
      qvbr_cfg.TargetAvgBitRate = 4000000u;
      qvbr_cfg.PeakBitRate = 8000000u;
      d->RateControl.ConfigParams.DataSize = sizeof qvbr_cfg;
      d->RateControl.ConfigParams.pConfiguration_QVBR = &qvbr_cfg;
      break;
   }
   d->IntraRefresh =
      D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   d->SubregionFrameEncoding =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
   resolution.Width = width;
   resolution.Height = height;
   d->ResolutionsListCount = 1;
   d->pResolutionList = &resolution;
   d->MaxReferenceFramesInDPB = 1u;
   d->SuggestedProfile.pH264Profile = &prof;
   d->SuggestedProfile.DataSize = sizeof prof;
   d->SuggestedLevel.pH264LevelSetting = &lvl;
   d->SuggestedLevel.DataSize = sizeof lvl;
   d->pResolutionDependentSupport = &limits;
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, d,
                     sizeof *d);
}

/* HEVC 编码 SUPPORT 判定查询（_0083_0 版，mesa 的 SUPPORT2 同布局）：配置的 TU
 * 尺寸与两个变换层次深度由调用方给出，其余入参与 H.264 的一例相同（CU 8×8～
 * 64×64、CBR、一帧一个 P、1920×1080），DPB 由调用方给。仅装配，不查询。 */
static void
fill_enc_support_hevc_cfg(unsigned width, unsigned height,
                          unsigned min_tu, unsigned max_tu,
                          unsigned depth_inter, unsigned depth_intra,
                          unsigned dpb,
                          D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 *d)
{
   static D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_HEVC_0082_0 gop;
   static D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 cfg;
   static D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 cbr_cfg;
   static D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 prof;
   static D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 lvl;
   static D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 resolution;
   static D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 limits;

   memset(d, 0, sizeof *d);
   d->NodeIndex = 0;
   d->Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   d->InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   cfg.ConfigurationFlags =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAGS_0082_0)0;
   cfg.MinLumaCodingUnitSize =
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_8x8;
   cfg.MaxLumaCodingUnitSize =
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_64x64;
   cfg.MinLumaTransformUnitSize =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0)min_tu;
   cfg.MaxLumaTransformUnitSize =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0)max_tu;
   cfg.max_transform_hierarchy_depth_inter = (UCHAR)depth_inter;
   cfg.max_transform_hierarchy_depth_intra = (UCHAR)depth_intra;
   d->CodecConfiguration.DataSize = sizeof cfg;
   d->CodecConfiguration.pHEVCConfig = &cfg;
   gop.GOPLength = 60u;
   gop.PPicturePeriod = 1u;
   gop.log2_max_pic_order_cnt_lsb_minus4 = 4u;
   d->CodecGopSequence.DataSize = sizeof gop;
   d->CodecGopSequence.pHEVCGroupOfPictures = &gop;
   cbr_cfg.TargetBitRate = 4000000u;
   d->RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
   d->RateControl.Flags =
      (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080)d_support_rc_flags;
   d->RateControl.TargetFrameRate.Numerator = 30;
   d->RateControl.TargetFrameRate.Denominator = 1;
   d->RateControl.ConfigParams.DataSize = sizeof cbr_cfg;
   d->RateControl.ConfigParams.pConfiguration_CBR = &cbr_cfg;
   d->IntraRefresh = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   d->SubregionFrameEncoding =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
   resolution.Width = width;
   resolution.Height = height;
   d->ResolutionsListCount = 1;
   d->pResolutionList = &resolution;
   d->MaxReferenceFramesInDPB = (UINT)dpb;
   d->SuggestedProfile.pHEVCProfile = &prof;
   d->SuggestedProfile.DataSize = sizeof prof;
   d->SuggestedLevel.pHEVCLevelSetting = &lvl;
   d->SuggestedLevel.DataSize = sizeof lvl;
   d->pResolutionDependentSupport = &limits;
}

/* 同上并发出查询，DPB 一个参考。 */
static HRESULT
query_enc_support_hevc_cfg(unsigned width, unsigned height,
                           unsigned min_tu, unsigned max_tu,
                           unsigned depth_inter, unsigned depth_intra,
                           D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 *d)
{
   fill_enc_support_hevc_cfg(width, height, min_tu, max_tu, depth_inter,
                             depth_intra, 1u, d);
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, d,
                     sizeof *d);
}

/* 同上的常规查询：配置取编码库收下的组合（TU 4×4～32×32、两个深度 0/0）。 */
static HRESULT
query_enc_support_hevc(unsigned width, unsigned height,
                       D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 *d)
{
   return query_enc_support_hevc_cfg(width, height, VENC_D3D12_HEVC_TU_4X4,
                                     VENC_D3D12_HEVC_TU_32X32, 0u, 0u, d);
}

/* 同上，仅改 MaxReferenceFramesInDPB（库收的配置、1920×1080）：上游 d3d12 驱动对
 * HEVC 在每一次综合查询里填编码标准的上限 15。 */
static HRESULT
query_enc_support_hevc_dpb(unsigned width, unsigned height, unsigned dpb,
                           D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 *d)
{
   fill_enc_support_hevc_cfg(width, height, VENC_D3D12_HEVC_TU_4X4,
                             VENC_D3D12_HEVC_TU_32X32, 0u, 0u, dpb, d);
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, d,
                     sizeof *d);
}

/* 一片重建帧的合计：体紧接头之后，缩略帧与同位运动矢量的起点按 4096 取整，末尾
 * 按同一对齐补齐（按库的四个大小另算，不调用被测的 d3d12_video_enc_recon_layout）。 */
static uint64_t
expected_recon_total(uint64_t fbc_hdr, uint64_t fbc_bdy, uint64_t thumb,
                     uint64_t cmv)
{
   uint64_t off = fbc_hdr + fbc_bdy;

   off = (off + thumb + D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
         D3D12_VIDEO_ENC_RECON_ALIGN * D3D12_VIDEO_ENC_RECON_ALIGN;
   return (off + cmv + D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
          D3D12_VIDEO_ENC_RECON_ALIGN * D3D12_VIDEO_ENC_RECON_ALIGN;
}

/* 堆里 ROI 配置块两槽的字节数：基础块与 QP 块各按 4096 取整（编码库的
 * venc_roi_size 给两块的字节数），一槽是两者之和，两槽连续。 */
static uint64_t
expected_roi_bytes(unsigned codec, unsigned width, unsigned height)
{
   VENC_ROI_SIZE size;
   const uint32_t roi_codec = codec == D3D12_VIDEO_ENC_CODEC_H264
                                 ? VENC_ROI_CODEC_H264
                                 : VENC_ROI_CODEC_HEVC;
   uint64_t slot;

   if (venc_roi_size(roi_codec, width, height, &size, NULL) != VENC_ROI_OK)
      return 0;
   slot = (uint64_t)((size.BaseBytes + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
                     D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN) +
          (uint64_t)((size.QpBytes + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
                     D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN);
   return slot * D3D12_VIDEO_ENC_ROI_SLOTS;
}

/* 编码一组与协商用例（单测 1～15）。 */
static void
case_encode(void)
{
   D3D12DDICAPS_VIDEO_ENCODER_CODEC_DATA_0080 codec;
   D3D12DDICAPS_VIDEO_ENCODER_PROFILE_LEVEL_DATA_0080_2 pl;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 h264p;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 hevcp;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 h264min, h264max;
   D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 hevcmin,
      hevcmax;
   D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT_DATA_0080_2 rc;
   D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_DATA_0080_2 ores;
   D3D12DDICAPS_VIDEO_ENCODER_INPUT_FORMAT_DATA_0080_2 ifmt;
   D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_MODE_DATA_0080 rcm;
   D3D12DDICAPS_VIDEO_ENCODER_INTRA_REFRESH_MODE_DATA_0080_2 irm;
   D3D12DDICAPS_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_DATA_0080_2 srm;
   D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0082_0 cfgs;
   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_0082_0 hevc_req;
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 sup;
   D3D12DDICAPS_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_DATA_0080_2 pcs;
   D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_H264_0080_2 pcs_h264;
   D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2 rr;
   D3D12DDI_FEATURE_DATA_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG_0095 sconf;
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 sup1;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 sup1_prof;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 sup1_lvl;
   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 sup1_cfg;
   D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_H264_0082_0 sup1_gop;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 sup1_cbr;
   D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 sup1_lim;
   D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0080_2 heap;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 heap_hevc_prof;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 heap_h264_prof;
   D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 heap_hevc_lvl;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 heap_h264_lvl;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 heap_res;
   struct VENC_H264_LAYOUT h264lay, h264rec;
   struct VENC_H265_LAYOUT h265lay, h265rec;
   unsigned u;
   uint64_t want;

   /* 单测 1：编码报（C1、VideoEncodeH264 = 1、实验开关开）。H.264 真，HEVC
    * 假（开关关）、AV1 假。 */
   d3d12_video_facts_set_test_video_caps_env("1");
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   open_case_adapter(&node_cases[0], &sw_combos[1]);
   memset(&codec, 0, sizeof codec);
   codec.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, &codec,
                    sizeof codec) == S_OK);
   CHECK(codec.IsSupported == TRUE);
   memset(&codec, 0, sizeof codec);
   codec.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, &codec,
                    sizeof codec) == S_OK);
   CHECK(codec.IsSupported == FALSE);
   CHECK(sink_contains("(switch-off)"));
   memset(&codec, 0, sizeof codec);
   codec.Codec = (D3D12DDI_VIDEO_ENCODER_CODEC_0080)2 /* AV1 */;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, &codec,
                    sizeof codec) == S_OK);
   CHECK(codec.IsSupported == FALSE);
   CHECK(sink_contains("(codec)"));

   /* 单测 2：VideoEncodeHevc 也开——HEVC 真，AV1 仍假。 */
   open_case_adapter(&node_cases[0], &sw_combos[3]);
   memset(&codec, 0, sizeof codec);
   codec.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, &codec,
                    sizeof codec) == S_OK);
   CHECK(codec.IsSupported == TRUE);
   memset(&codec, 0, sizeof codec);
   codec.Codec = (D3D12DDI_VIDEO_ENCODER_CODEC_0080)2;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, &codec,
                    sizeof codec) == S_OK);
   CHECK(codec.IsSupported == FALSE);

   /* 单测 3：编码不报（C3：没有 VEPU580 的节点）——三个标准都假，其余各类
    * 仍然回答"不支持"，不回错误码。 */
   open_case_adapter(&node_cases[2], &sw_combos[3]);
   for (u = 0; u < 3; ++u) {
      memset(&codec, 0, sizeof codec);
      codec.Codec = (D3D12DDI_VIDEO_ENCODER_CODEC_0080)u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, &codec,
                       sizeof codec) == S_OK);
      CHECK(codec.IsSupported == FALSE);
   }
   CHECK(sink_contains("video encode not reported"));
   memset(&pl, 0, sizeof pl);
   pl.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&pl.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL, &pl,
                    sizeof pl) == S_OK);
   CHECK(pl.IsSupported == FALSE);
   memset(&ifmt, 0, sizeof ifmt);
   ifmt.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&ifmt.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   ifmt.Format = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INPUT_FORMAT, &ifmt,
                    sizeof ifmt) == S_OK);
   CHECK(ifmt.IsSupported == FALSE);
   CHECK(sink_contains("(not-reported)"));

   /* 单测 4：PROFILE_LEVEL——H.264 MAIN 与 HIGH 支持（min 0、max 16），
    * HIGH_10 不支持；HEVC MAIN 支持（0～10、tier MAIN），MAIN10 不支持；两个
    * 不支持的档次描述都按调用方原值保留。 */
   open_case_adapter(&node_cases[0], &sw_combos[3]);
   memset(&pl, 0, sizeof pl);
   pl.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&pl.Profile, &h264p, VENC_D3D12_H264_PROFILE_MAIN);
   pl.MinSupportedLevel.pH264LevelSetting = &h264min;
   pl.MinSupportedLevel.DataSize = sizeof h264min;
   pl.MaxSupportedLevel.pH264LevelSetting = &h264max;
   pl.MaxSupportedLevel.DataSize = sizeof h264max;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL, &pl,
                    sizeof pl) == S_OK);
   CHECK(pl.IsSupported == TRUE);
   CHECK(h264min == (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)
                       VENC_D3D12_H264_LEVEL_1);
   CHECK(h264max == ENC_LVL_TEST_H264_MAX);
   enc_profile_h264(&pl.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL, &pl,
                    sizeof pl) == S_OK);
   CHECK(pl.IsSupported == TRUE);
   enc_profile_h264(&pl.Profile, &h264p, 2u /* HIGH_10 */);
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL, &pl,
                    sizeof pl) == S_OK);
   CHECK(pl.IsSupported == FALSE);
   /* 不支持的档次描述按调用方原值保留、level 写进指针指向的存储：描述被清零时
    * 运行时以 0x887A0020 拒收这一查询（开发板实测）。 */
   CHECK(pl.MinSupportedLevel.DataSize == sizeof h264min);
   CHECK(pl.MinSupportedLevel.pH264LevelSetting == &h264min);
   CHECK(pl.MaxSupportedLevel.DataSize == sizeof h264max);
   CHECK(pl.MaxSupportedLevel.pH264LevelSetting == &h264max);
   CHECK(h264max == ENC_LVL_TEST_H264_MAX);
   CHECK(sink_contains("(profile)"));
   memset(&pl, 0, sizeof pl);
   pl.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   enc_profile_hevc(&pl.Profile, &hevcp, VENC_D3D12_HEVC_PROFILE_MAIN);
   pl.MinSupportedLevel.pHEVCLevelSetting = &hevcmin;
   pl.MinSupportedLevel.DataSize = sizeof hevcmin;
   pl.MaxSupportedLevel.pHEVCLevelSetting = &hevcmax;
   pl.MaxSupportedLevel.DataSize = sizeof hevcmax;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL, &pl,
                    sizeof pl) == S_OK);
   CHECK(pl.IsSupported == TRUE);
   CHECK(hevcmin.Level == (D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080)
                             VENC_D3D12_HEVC_LEVEL_1);
   CHECK(hevcmin.Tier ==
         D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN);
   CHECK(hevcmax.Level == ENC_LVL_TEST_HEVC_MAX);
   enc_profile_hevc(&pl.Profile, &hevcp, 1u /* MAIN10 */);
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL, &pl,
                    sizeof pl) == S_OK);
   CHECK(pl.IsSupported == FALSE);
   CHECK(pl.MinSupportedLevel.DataSize == sizeof hevcmin);
   CHECK(pl.MinSupportedLevel.pHEVCLevelSetting == &hevcmin);
   CHECK(pl.MaxSupportedLevel.DataSize == sizeof hevcmax);
   CHECK(pl.MaxSupportedLevel.pHEVCLevelSetting == &hevcmax);
   CHECK(hevcmax.Level == ENC_LVL_TEST_HEVC_MAX);
   CHECK(hevcmax.Tier ==
         D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN);

   /* 单测 5：RATIOS_COUNT 0 项；OUTPUT_RESOLUTION 64×64～4096×2304、宽高倍
    * 数 2。 */
   memset(&rc, 0, sizeof rc);
   rc.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   CHECK(query_type(
            D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT,
            &rc, sizeof rc) == S_OK);
   CHECK(rc.ResolutionRatiosCount == 0u);
   memset(&ores, 0, sizeof ores);
   ores.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION,
                    &ores, sizeof ores) == S_OK);
   CHECK(ores.IsSupported == TRUE);
   CHECK(ores.MinResolutionSupported.Width == VENC_H264_MIN_DIM);
   CHECK(ores.MinResolutionSupported.Height == VENC_H264_MIN_DIM);
   CHECK(ores.MaxResolutionSupported.Width == VENC_H264_MAX_WIDTH);
   CHECK(ores.MaxResolutionSupported.Height == VENC_H264_MAX_HEIGHT);
   CHECK(ores.ResolutionWidthMultipleRequirement == 2u);
   CHECK(ores.ResolutionHeightMultipleRequirement == 2u);

   /* 单测 6：INPUT_FORMAT——NV12 真、P010 假、YUY2 假。 */
   memset(&ifmt, 0, sizeof ifmt);
   ifmt.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&ifmt.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   ifmt.Format = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INPUT_FORMAT, &ifmt,
                    sizeof ifmt) == S_OK);
   CHECK(ifmt.IsSupported == TRUE);
   /* 回答不改入参：同一结构只换 Format，再查 P010 与 YUY2（都不支持）。 */
   CHECK(ifmt.Codec == D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264);
   CHECK(ifmt.Profile.pH264Profile == &h264p &&
         ifmt.Profile.DataSize == sizeof h264p);
   ifmt.Format = (DXGI_FORMAT)DXGI_FMT_TEST_P010;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INPUT_FORMAT, &ifmt,
                    sizeof ifmt) == S_OK);
   CHECK(ifmt.IsSupported == FALSE);
   CHECK(sink_contains("(format)"));
   ifmt.Format = (DXGI_FORMAT)DXGI_FMT_TEST_YUY2;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INPUT_FORMAT, &ifmt,
                    sizeof ifmt) == S_OK);
   CHECK(ifmt.IsSupported == FALSE);

   /* 单测 7：RATE_CONTROL_MODE 0～4——绝对 QP 图、CQP、CBR、VBR 为真，QVBR 为假。 */
   for (u = 0; u < 5; ++u) {
      memset(&rcm, 0, sizeof rcm);
      rcm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      rcm.RateControlMode = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080)u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RATE_CONTROL_MODE,
                       &rcm, sizeof rcm) == S_OK);
      CHECK(rcm.IsSupported ==
            (u == (unsigned)VENC_D3D12_RC_ABSOLUTE_QP_MAP ||
             u == (unsigned)VENC_D3D12_RC_CQP ||
             u == (unsigned)VENC_D3D12_RC_CBR ||
             u == (unsigned)VENC_D3D12_RC_VBR) ? TRUE : FALSE);
   }
   CHECK(sink_contains("(rate-control-mode)"));

   /* 单测 8：INTRA_REFRESH_MODE 只有 NONE 真；SUBREGION_LAYOUT_MODE 0～6 只
    * 有 FULL_FRAME 真；44 对 H.264 回不支持。 */
   memset(&irm, 0, sizeof irm);
   irm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&irm.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   enc_level_h264(&irm.Level, &h264min, 0u);
   irm.IntraRefreshMode = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                    &irm, sizeof irm) == S_OK);
   CHECK(irm.IsSupported == TRUE);
   irm.IntraRefreshMode =
      D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_ROW_BASED_0080;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                    &irm, sizeof irm) == S_OK);
   CHECK(irm.IsSupported == FALSE);
   CHECK(sink_contains("(intra-refresh)"));
   for (u = 0; u < 7; ++u) {
      memset(&srm, 0, sizeof srm);
      srm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&srm.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
      enc_level_h264(&srm.Level, &h264min, 0u);
      srm.SubregionMode =
         (D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080)u;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
               &srm, sizeof srm) == S_OK);
      CHECK(srm.IsSupported ==
            (u == (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME) ? TRUE : FALSE);
   }
   CHECK(sink_contains("(subregion)"));
   memset(&sconf, 0, sizeof sconf);
   sconf.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&sconf.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   enc_level_h264(&sconf.Level, &h264min, 0u);
   sconf.SubregionMode =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
   CHECK(query_type(
            D3D12DDICAPS_TYPE_VIDEO_0095_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG,
            &sconf, sizeof sconf) == S_OK);
   CHECK(sconf.IsSupported == FALSE);
   CHECK(sink_contains("encode query not supported (codec)"));

   /* 单测 9：CODEC_CONFIGURATION_SUPPORT——H.264 出参语义（MAIN 报 0x41：
    * CABAC 与受限帧内预测、HIGH 报 0x49：另加自适应 8×8 变换、去块位 0x7），
    * 答复里的 CodecSupportLimits 描述（DataSize 与指针）原样保留；mesa 依次试
    * 的六组 HEVC 配置全不支持，库收的组合（CU 8×8～64×64、TU 4×4～32×32、深度
    * 0/0）支持且把支持位 0x88 写进调用方指着的结构。 */
   {
      static const struct {
         unsigned min_cu, max_cu, min_tu, max_tu, dinter, dintra;
      } mesa_groups[6] = {
         { 1u, 2u, 0u, 3u, 3u, 3u },
         { 0u, 2u, 0u, 3u, 3u, 3u },
         { 0u, 2u, 0u, 3u, 0u, 0u },
         { 0u, 2u, 0u, 3u, 2u, 2u },
         { 0u, 3u, 0u, 3u, 2u, 2u },
         { 0u, 3u, 0u, 3u, 4u, 4u },
      };
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_0082_0 h264lim;

      memset(&h264lim, 0, sizeof h264lim);
      CHECK(query_enc_cfg_h264(VENC_D3D12_H264_PROFILE_MAIN, &h264lim,
                               &cfgs) == S_OK);
      CHECK(cfgs.IsSupported == TRUE);
      CHECK(h264lim.SupportFlags == 0x41u);
      CHECK(h264lim.DisableDeblockingFilterSupportedModes == 0x7u);
      CHECK(cfgs.CodecSupportLimits.DataSize == sizeof h264lim);
      CHECK(cfgs.CodecSupportLimits.pH264Support == &h264lim);
      memset(&h264lim, 0, sizeof h264lim);
      CHECK(query_enc_cfg_h264(VENC_D3D12_H264_PROFILE_HIGH, &h264lim,
                               &cfgs) == S_OK);
      CHECK(cfgs.IsSupported == TRUE);
      CHECK(h264lim.SupportFlags == 0x49u);
      CHECK(h264lim.DisableDeblockingFilterSupportedModes == 0x7u);
      CHECK(cfgs.CodecSupportLimits.DataSize == sizeof h264lim);
      CHECK(cfgs.CodecSupportLimits.pH264Support == &h264lim);
      CHECK(query_enc_cfg_h264(2u /* HIGH_10 */, &h264lim, &cfgs) == S_OK);
      CHECK(cfgs.IsSupported == FALSE);
      CHECK(cfgs.CodecSupportLimits.DataSize == sizeof h264lim);
      CHECK(cfgs.CodecSupportLimits.pH264Support == &h264lim);
      CHECK(sink_contains("(profile)"));

      for (u = 0; u < 6; ++u) {
         memset(&hevc_req, 0, sizeof hevc_req);
         hevc_req.MinLumaCodingUnitSize =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_CUSIZE_0080)
               mesa_groups[u].min_cu;
         hevc_req.MaxLumaCodingUnitSize =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_CUSIZE_0080)
               mesa_groups[u].max_cu;
         hevc_req.MinLumaTransformUnitSize =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0)
               mesa_groups[u].min_tu;
         hevc_req.MaxLumaTransformUnitSize =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0)
               mesa_groups[u].max_tu;
         hevc_req.max_transform_hierarchy_depth_inter = mesa_groups[u].dinter;
         hevc_req.max_transform_hierarchy_depth_intra = mesa_groups[u].dintra;
         memset(&cfgs, 0, sizeof cfgs);
         cfgs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
         enc_profile_hevc(&cfgs.Profile, &hevcp, VENC_D3D12_HEVC_PROFILE_MAIN);
         cfgs.CodecSupportLimits.DataSize = sizeof hevc_req;
         cfgs.CodecSupportLimits.pHEVCSupport = &hevc_req;
         CHECK(query_type(
                  D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT,
                  &cfgs, sizeof cfgs) == S_OK);
         CHECK(cfgs.IsSupported == FALSE);
      }
      CHECK(sink_contains("(configuration)"));
      /* 库收的组合：支持。 */
      memset(&hevc_req, 0, sizeof hevc_req);
      hevc_req.MinLumaCodingUnitSize =
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_8x8;
      hevc_req.MaxLumaCodingUnitSize =
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_64x64;
      hevc_req.MinLumaTransformUnitSize =
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_4x4;
      hevc_req.MaxLumaTransformUnitSize =
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_32x32;
      memset(&cfgs, 0, sizeof cfgs);
      cfgs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
      enc_profile_hevc(&cfgs.Profile, &hevcp, VENC_D3D12_HEVC_PROFILE_MAIN);
      cfgs.CodecSupportLimits.DataSize = sizeof hevc_req;
      cfgs.CodecSupportLimits.pHEVCSupport = &hevc_req;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT,
               &cfgs, sizeof cfgs) == S_OK);
      CHECK(cfgs.IsSupported == TRUE);
      CHECK(cfgs.CodecSupportLimits.DataSize == sizeof hevc_req);
      CHECK(cfgs.CodecSupportLimits.pHEVCSupport == &hevc_req);
      /* 支持位写进调用方指着的结构（SAO 0x8、非对称运动分割的"支持"0x10 与跨片
       * 环路滤波关闭 0x80，合计 0x98）：运行时建编码器按答复里的支持位逐位核对应用
       * 给的配置标志。"要求"位（0x20）意味着"恒开"，本驱动不恒开，不报也不回显。 */
      CHECK(hevc_req.SupportFlags == 0x98u);
      CHECK(((unsigned)hevc_req.SupportFlags &
             (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_FLAG_0082_0_ASYMETRIC_MOTION_PARTITION_SUPPORT) != 0u);
      CHECK(((unsigned)hevc_req.SupportFlags &
             (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_FLAG_0082_0_ASYMETRIC_MOTION_PARTITION_REQUIRED) == 0u);

      /* 入参的支持位：带"支持"0x10 的同一组照答支持并写回 0x98；带"要求"0x20 的
       * 答不支持（规范把它定义成"恒开"，本驱动不恒开），原因行写 am-required 与读到的
       * 0x20；表外的位（这里取 0x100）答不支持，原因行写 support-flags；两种情况子
       * 结构的支持位都不改。 */
      hevc_req.SupportFlags =
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_FLAG_0082_0_ASYMETRIC_MOTION_PARTITION_SUPPORT;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT,
               &cfgs, sizeof cfgs) == S_OK);
      CHECK(cfgs.IsSupported == TRUE);
      CHECK(hevc_req.SupportFlags == 0x98u);
      hevc_req.SupportFlags =
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_FLAG_0082_0_ASYMETRIC_MOTION_PARTITION_REQUIRED;
      sink_reset();
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT,
               &cfgs, sizeof cfgs) == S_OK);
      CHECK(cfgs.IsSupported == FALSE);
      CHECK(hevc_req.SupportFlags == 0x20u);
      CHECK(sink_contains("(am-required)"));
      CHECK(sink_contains("SupportFlags=0x20"));
      hevc_req.SupportFlags =
         (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_FLAGS_0082_0)0x100;
      sink_reset();
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT,
               &cfgs, sizeof cfgs) == S_OK);
      CHECK(cfgs.IsSupported == FALSE);
      CHECK(hevc_req.SupportFlags == 0x100u);
      CHECK(sink_contains("(support-flags)"));
      CHECK(sink_contains("SupportFlags=0x100"));
   }

   /* 单测 10：按 mesa 的次序协商 H.264 HIGH 1920×1080、CBR——CODEC、
    * PROFILE_LEVEL、CODEC_CONFIGURATION_SUPPORT、INPUT_FORMAT、ENCODER_SUPPORT
    * 每一步都通过；ENCODER_SUPPORT 报 GENERAL_SUPPORT_OK 与码率控制的四个支持位
    * （重配置 0x2、逐块 QP 调整 0x40、可调 QP 范围 0x100、起始 QP 0x200，合计 0x343）、
    * ValidationFlags 0、MaxSubregionsNumber 1、QPMapRegionPixelsSize 16、
    * SubregionBlockPixelsSize 16、建议 level 是库按尺寸取的档。 */
   memset(&codec, 0, sizeof codec);
   codec.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC, &codec,
                    sizeof codec) == S_OK);
   CHECK(codec.IsSupported == TRUE);
   memset(&pl, 0, sizeof pl);
   pl.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&pl.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   pl.MinSupportedLevel.pH264LevelSetting = &h264min;
   pl.MinSupportedLevel.DataSize = sizeof h264min;
   pl.MaxSupportedLevel.pH264LevelSetting = &h264max;
   pl.MaxSupportedLevel.DataSize = sizeof h264max;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL, &pl,
                    sizeof pl) == S_OK);
   CHECK(pl.IsSupported == TRUE);
   {
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_0082_0 h264lim;

      memset(&h264lim, 0, sizeof h264lim);
      CHECK(query_enc_cfg_h264(VENC_D3D12_H264_PROFILE_HIGH, &h264lim,
                               &cfgs) == S_OK);
      CHECK(cfgs.IsSupported == TRUE);
      CHECK((h264lim.DisableDeblockingFilterSupportedModes &
             (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODE_FLAGS_0082_0)
                1u) != 0u);
   }
   memset(&ifmt, 0, sizeof ifmt);
   ifmt.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&ifmt.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   ifmt.Format = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INPUT_FORMAT, &ifmt,
                    sizeof ifmt) == S_OK);
   CHECK(ifmt.IsSupported == TRUE);
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CBR, 1920u, 1080u,
                                2u, &sup) == S_OK);
   CHECK(sup.SupportFlags ==
         (D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0083_0)0x343u);
   CHECK(sup.ValidationFlags == 0u);
   CHECK(sup.pResolutionDependentSupport->MaxSubregionsNumber == 1u);
   CHECK(sup.pResolutionDependentSupport->QPMapRegionPixelsSize == 16u);
   CHECK(sup.pResolutionDependentSupport->SubregionBlockPixelsSize ==
         D3D12_VIDEO_ENC_SUBREGION_BLOCK_H264);
   {
      unsigned lvl = 0;

      CHECK(venc_d3d12_h264_level_for_size(1920u, 1080u, &lvl, NULL) ==
            VENC_D3D12_OK);
      CHECK(*(D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 *)
               sup.SuggestedLevel.pH264LevelSetting ==
            (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)lvl);
      CHECK(lvl == 11u);
   }

   /* 单测 10 的另一半：_0080_2 版的支持位只加重配置一位（该版枚举里没有可调
    * QP 范围与起始 QP 的名字），答案为 0x3。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2 sup0;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 sup0_prof;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 sup0_lvl;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0080_2 sup0_cfg;
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 sup0_cqp;
      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 sup0_lim;

      memset(&sup0, 0, sizeof sup0);
      memset(&sup0_cfg, 0, sizeof sup0_cfg);
      memset(&sup0_cqp, 0, sizeof sup0_cqp);
      memset(&sup0_lim, 0, sizeof sup0_lim);
      sup0.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&sup0.TargetProfile, &sup0_prof,
                       VENC_D3D12_H264_PROFILE_HIGH);
      enc_level_h264(&sup0.TargetLevel, &sup0_lvl, ENC_LVL_TEST_H264_MAX);
      sup0.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      sup0_cfg.ConfigurationFlags =
         (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAGS_0080)
            VENC_D3D12_H264_FLAG_CABAC_ENCODING;
      sup0.CodecConfiguration.DataSize = sizeof sup0_cfg;
      sup0.CodecConfiguration.pH264Config = &sup0_cfg;
      sup0_cqp.ConstantQP_FullIntracodedFrame = 30u;
      sup0_cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = 30u;
      sup0_cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = 30u;
      sup0.RateControl.Mode =
         D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
      sup0.RateControl.ConfigParams.DataSize = sizeof sup0_cqp;
      sup0.RateControl.ConfigParams.pConfiguration_CQP = &sup0_cqp;
      sup0.RateControl.TargetFrameRate.Numerator = 30u;
      sup0.RateControl.TargetFrameRate.Denominator = 1u;
      sup0.IntraRefresh =
         D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
      sup0.SubregionFrameEncoding =
         D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
      heap_res.Width = 1920u;
      heap_res.Height = 1080u;
      sup0.ResolutionsListCount = 1u;
      sup0.pResolutionList = &heap_res;
      sup0.pResolutionDependentSupport = &sup0_lim;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, &sup0,
                       sizeof sup0) == S_OK);
      CHECK((unsigned)sup0.SupportFlags == 0x43u);
      CHECK((unsigned)sup0.ValidationFlags == 0u);

      /* 同一输入带 ENABLE_DELTA_QP：_0080_2 版同样收这一位，支持位不变
       * （0x40 在该版叫 RATE_CONTROL_DELTA_QP_AVAILABLE）。 */
      sup0.RateControl.Flags =
         D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, &sup0,
                       sizeof sup0) == S_OK);
      CHECK((unsigned)sup0.SupportFlags == 0x43u);
      CHECK((unsigned)sup0.ValidationFlags == 0u);
   }

   /* 单测 11：HEVC MAIN 用编码库收下的配置组合全通过——GENERAL_SUPPORT_OK、
    * ValidationFlags 0、QPMapRegionPixelsSize 16、SubregionBlockPixelsSize 8。 */
   CHECK(query_enc_support_hevc(1920u, 1080u, &sup) == S_OK);
   CHECK(sup.SupportFlags ==
         (D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0083_0)0x343u);
   CHECK(sup.ValidationFlags == 0u);
   CHECK(sup.pResolutionDependentSupport->MaxSubregionsNumber == 1u);
   CHECK(sup.pResolutionDependentSupport->QPMapRegionPixelsSize == 16u);
   CHECK(sup.pResolutionDependentSupport->SubregionBlockPixelsSize ==
         D3D12_VIDEO_ENC_SUBREGION_BLOCK_HEVC);

   /* 单测 11a：GOP 分别用 POC 类型 0 与 2，两种都通过（类型 2 的片头由编码
    * 库改写）。 */
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CBR, 1920u, 1080u,
                                0u, &sup) == S_OK);
   CHECK(sup.SupportFlags != 0u && sup.ValidationFlags == 0u);
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CBR, 1920u, 1080u,
                                2u, &sup) == S_OK);
   CHECK(sup.SupportFlags != 0u && sup.ValidationFlags == 0u);

   /* 单测 11b：TU 的尺寸与两个变换层次深度不在库收的组合里——min 取 8×8、
    * max 取 16×16 或深度取 1 都答不支持，验证位是配置位（0x10）。 */
   CHECK(query_enc_support_hevc_cfg(1920u, 1080u, VENC_D3D12_HEVC_TU_8X8,
                                    VENC_D3D12_HEVC_TU_32X32, 0u, 0u,
                                    &sup) == S_OK);
   CHECK(sup.SupportFlags == 0u && sup.ValidationFlags == 0x10u);
   CHECK(query_enc_support_hevc_cfg(1920u, 1080u, VENC_D3D12_HEVC_TU_4X4,
                                    VENC_D3D12_HEVC_TU_16X16, 0u, 0u,
                                    &sup) == S_OK);
   CHECK(sup.SupportFlags == 0u && sup.ValidationFlags == 0x10u);
   CHECK(query_enc_support_hevc_cfg(1920u, 1080u, VENC_D3D12_HEVC_TU_4X4,
                                    VENC_D3D12_HEVC_TU_32X32, 1u, 0u,
                                    &sup) == S_OK);
   CHECK(sup.SupportFlags == 0u && sup.ValidationFlags == 0x10u);

   /* 单测 11c：配置标志带 USE_ASYMETRIC_MOTION_PARTITION（0x10）的综合查询通过，
    * 与 SAO 同带（0x14）同样通过；变换跳过（0x20）与长期参考（0x8）照旧按配置位
    * （0x10）拒绝。 */
   {
      static const struct {
         unsigned flags;
         unsigned validation;
      } amp_cases[] = {
         { 0x10u, 0u },
         { 0x14u, 0u },
         { 0x30u, 0x10u },
         { 0x18u, 0x10u },
      };
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 *amp_cfg;

      /* fill_enc_support_hevc_cfg 每次把配置标志重置为 0，这里只改这一项。 */
      for (u = 0; u < sizeof amp_cases / sizeof amp_cases[0]; ++u) {
         fill_enc_support_hevc_cfg(1920u, 1080u, VENC_D3D12_HEVC_TU_4X4,
                                   VENC_D3D12_HEVC_TU_32X32, 0u, 0u, 1u, &sup);
         amp_cfg = sup.CodecConfiguration.pHEVCConfig;
         amp_cfg->ConfigurationFlags =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAGS_0082_0)
               amp_cases[u].flags;
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, &sup,
                          sizeof sup) == S_OK);
         CHECK((unsigned)sup.ValidationFlags == amp_cases[u].validation);
         CHECK((unsigned)sup.SupportFlags ==
               (amp_cases[u].validation == 0u ? 0x343u : 0u));
      }
   }

   /* 单测 12：CQP 与 VBR 通过，QVBR 不通过（验证位写码率模式位）；分辨率
    * 4096×2304 通过、4098×2304 不通过（分辨率位）。 */
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CQP, 1920u, 1080u,
                                2u, &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0u);
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_VBR, 1920u, 1080u,
                                2u, &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0u);
   CHECK(query_enc_support_h264(4u /* QVBR */, 1920u, 1080u, 2u, &sup) ==
         S_OK);
   CHECK(sup.SupportFlags == 0u);
   CHECK(sup.ValidationFlags == 0x20u);
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CBR, 4096u, 2304u,
                                2u, &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0u);
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CBR, 4098u, 2304u,
                                2u, &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0x200u);

   /* 单测 12b：CBR 的平均码率低于下限（1000 bit/s）——验证位是码率配置位
    * （0x40），拒收行要写出原因码名、字段名、取值、当时的宽高与下限。这一行
    * 就是「拒收行不写字段与值」那半句的钉子：出参传 NULL 时行里只剩 mode 与
    * bytes，读日志看不出差在哪一项、差多少。 */
   sink_reset();
   d_support_cbr_bps = 500u;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CBR, 1920u, 1080u,
                                2u, &sup) == S_OK);
   d_support_cbr_bps = 4000000u;
   CHECK(sup.SupportFlags == 0u);
   CHECK(sup.ValidationFlags == 0x40u);
   CHECK(sink_contains("Type=41: encode query not supported "
                       "(rate-control-config) RateControl mode=2 flags=0x0 "
                       "bytes="));
   CHECK(sink_contains(" rate control BITRATE at target_bps=500 "
                       "(width 1920, height 1080, floor VENC_RC_BPS_MIN 1000)"));

   /* 单测 13：PICTURE_CONTROL_SUPPORT——L0 的 P 一个参考、L1 0、H.264 的长期
    * 参考 1 与 DPB 容量 2（缺省开着的那一侧）；答复里的 PictureSupport 描述
    * （DataSize 与指针）原样保留。 */
   memset(&pcs, 0, sizeof pcs);
   pcs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&pcs.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   pcs.PictureSupport.DataSize = sizeof pcs_h264;
   pcs.PictureSupport.pH264Support = &pcs_h264;
   CHECK(query_type(
            D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
            &pcs, sizeof pcs) == S_OK);
   CHECK(pcs.IsSupported == TRUE);
   CHECK(pcs_h264.MaxL0ReferencesForP == 1u);
   CHECK(pcs_h264.MaxL0ReferencesForB == 0u);
   CHECK(pcs_h264.MaxL1ReferencesForB == 0u);
   CHECK(pcs_h264.MaxLongTermReferences == 1u);
   CHECK(pcs_h264.MaxDPBCapacity == 2u);
   CHECK(pcs.PictureSupport.DataSize == sizeof pcs_h264);
   CHECK(pcs.PictureSupport.pH264Support == &pcs_h264);

   /* 单测 14：RESOURCE_REQUIREMENTS 的对齐与元数据大小；ENCODER_HEAP_SIZE 的
    * 堆大小按堆里的块另算（测试按库的布局函数与对齐常量算出，不调用被测的
    * d3d12_video_enc_heap_bytes）。 */
   memset(&rr, 0, sizeof rr);
   rr.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&rr.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   rr.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   rr.PictureTargetResolution.Width = 1920u;
   rr.PictureTargetResolution.Height = 1080u;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RESOURCE_REQUIREMENTS,
                    &rr, sizeof rr) == S_OK);
   CHECK(rr.IsSupported == TRUE);
   CHECK(rr.CompressedBitstreamBufferAccessAlignment ==
         (UINT)D3D12_VIDEO_ENC_BITSTREAM_ALIGN);
   CHECK(rr.EncoderMetadataBufferAccessAlignment ==
         (UINT)D3D12_VIDEO_ENC_METADATA_ALIGN);
   /* 这个数是 8：答复与录制的 Offset 核对用布局头的同一个宏，这里另写一次数，
    * 宏被改小时测试也拦住。 */
   CHECK(rr.EncoderMetadataBufferAccessAlignment == 8u);
   CHECK(rr.MaxEncoderOutputMetadataBufferSize ==
         (UINT)sizeof(struct d3d12_video_enc_metadata));
   CHECK(sizeof(struct d3d12_video_enc_metadata) >= 96u);
   CHECK(sizeof(struct d3d12_video_enc_metadata) % 8u == 0);

   memset(&heap, 0, sizeof heap);
   heap.HeapDesc.NodeMask = 1u;
   heap.HeapDesc.EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&heap.HeapDesc.EncodeProfile, &heap_h264_prof,
                    VENC_D3D12_H264_PROFILE_HIGH);
   enc_level_h264(&heap.HeapDesc.EncodeLevel, &heap_h264_lvl,
                  ENC_LVL_TEST_H264_MAX);
   heap_res.Width = 1920u;
   heap_res.Height = 1080u;
   heap.HeapDesc.ResolutionsListCount = 1u;
   heap.HeapDesc.pResolutionList = &heap_res;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, &heap,
                    sizeof heap) == S_OK);
   CHECK(heap.IsSupported == TRUE);
   CHECK(venc_h264_layout(1920u, 1080u, VENC_H264_PROFILE_HIGH,
                          (1920u + D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN - 1u) /
                             D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN *
                             D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN,
                          &h264lay, NULL) == VENC_H264_LAYOUT_OK);
   CHECK(venc_h264_layout(1920u, 1080u, VENC_H264_PROFILE_HIGH, 1920u,
                          &h264rec, NULL) == VENC_H264_LAYOUT_OK);
   /* 堆内包含输入副本面一块、POC 类型 2 暂存两半、16 槽元数据暂存与临时重建帧区、
    * ROI 配置块两槽。 */
   want = (h264lay.InputSize + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
          D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN;
   want = want * 3u +
          (uint64_t)D3D12_VIDEO_ENC_META_SLOTS *
             D3D12_VIDEO_ENC_META_SLOT_BYTES +
          expected_recon_total(h264rec.FbcHdrSize, h264rec.FbcBdySize,
                               h264rec.ThumbSize, 0u) +
          expected_roi_bytes(D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u);
   CHECK(heap.MemoryPoolL0Size == want);
   CHECK(heap.MemoryPoolL1Size == 0u);
   /* HeapDesc 是入参，回答不改：同一结构只换分辨率项再查。 */
   heap_res.Width = 4096u;
   heap_res.Height = 2304u;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, &heap,
                    sizeof heap) == S_OK);
   CHECK(heap.IsSupported == TRUE);
   CHECK(venc_h264_layout(4096u, 2304u, VENC_H264_PROFILE_HIGH, 4096u,
                          &h264lay, NULL) == VENC_H264_LAYOUT_OK);
   /* 4096 同时是 256 与 16 的倍数：同一布局兼含输入面大小与重建帧各块大小。 */
   want = (h264lay.InputSize + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
          D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN;
   want = want * 3u +
          (uint64_t)D3D12_VIDEO_ENC_META_SLOTS *
             D3D12_VIDEO_ENC_META_SLOT_BYTES +
          expected_recon_total(h264lay.FbcHdrSize, h264lay.FbcBdySize,
                               h264lay.ThumbSize, 0u) +
          expected_roi_bytes(D3D12_VIDEO_ENC_CODEC_H264, 4096u, 2304u);
   CHECK(heap.MemoryPoolL0Size == want);
   memset(&heap, 0, sizeof heap);
   heap.HeapDesc.EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   enc_profile_hevc(&heap.HeapDesc.EncodeProfile, &heap_hevc_prof,
                    VENC_D3D12_HEVC_PROFILE_MAIN);
   enc_level_hevc(&heap.HeapDesc.EncodeLevel, &heap_hevc_lvl,
                  ENC_LVL_TEST_HEVC_MAX,
                  (unsigned)D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN);
   heap_res.Width = 1920u;
   heap_res.Height = 1080u;
   heap.HeapDesc.ResolutionsListCount = 1u;
   heap.HeapDesc.pResolutionList = &heap_res;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, &heap,
                    sizeof heap) == S_OK);
   CHECK(heap.IsSupported == TRUE);
   CHECK(venc_h265_layout(1920u, 1080u, VENC_H265_PROFILE_MAIN,
                          (1920u + D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN - 1u) /
                             D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN *
                             D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN,
                          &h265lay, NULL) == VENC_H265_LAYOUT_OK);
   CHECK(venc_h265_layout(1920u, 1080u, VENC_H265_PROFILE_MAIN, 1920u,
                          &h265rec, NULL) == VENC_H265_LAYOUT_OK);
   /* HEVC 的堆无 POC 类型 2 暂存，包含输入副本面、16 槽元数据暂存与临时重建帧区、
    * ROI 配置块两槽。 */
   want = (h265lay.InputSize + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
          D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN;
   want += (uint64_t)D3D12_VIDEO_ENC_META_SLOTS *
              D3D12_VIDEO_ENC_META_SLOT_BYTES +
           expected_recon_total(h265rec.FbcHdrSize, h265rec.FbcBdySize,
                                h265rec.ThumbSize, h265rec.CmvSize) +
           expected_roi_bytes(D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u);
   CHECK(heap.MemoryPoolL0Size == want);
   /* HeapDesc 是入参：回答只写 IsSupported 与两个容量，描述与指针原样保留。 */
   CHECK(heap.HeapDesc.EncodeCodec == D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC);
   CHECK(heap.HeapDesc.EncodeProfile.pHEVCProfile == &heap_hevc_prof);
   CHECK(heap.HeapDesc.EncodeLevel.pHEVCLevelSetting == &heap_hevc_lvl);
   CHECK(heap.HeapDesc.ResolutionsListCount == 1u);
   CHECK(heap.HeapDesc.pResolutionList == &heap_res);

   /* 堆描述的拒绝（建堆一侧对同一输入的结论在 d3d12_video_enc_test 成对核对）：
    * H.264 MAIN、开发板实测的级别枚举 14 与 {320×240}，容量 774144（757760 加 ROI
    * 配置块的两槽）；Flags=1 不支持；两项清单不支持（本驱动不报分辨率重配置）；
    * 4096×2304 在级别 1.0 不支持，5.1 与 5.2 支持（堆的核对不含帧率，最低级别是
    * 5.1）。不支持时两个容量为 0。 */
   {
      static const D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080
         two[2] = { { 4096u, 64u }, { 64u, 2304u } };
      static const struct {
         unsigned flags, level, count, width, height;
         int supported;
      } rows[] = {
         { 0u, 14u, 1u, 320u, 240u, 1 },
         { 1u, 14u, 1u, 320u, 240u, 0 },
         { 0u, (unsigned)VENC_D3D12_H264_LEVEL_52, 2u, 0u, 0u, 0 },
         { 0u, (unsigned)VENC_D3D12_H264_LEVEL_1, 1u, 4096u, 2304u, 0 },
         { 0u, (unsigned)VENC_D3D12_H264_LEVEL_51, 1u, 4096u, 2304u, 1 },
         { 0u, (unsigned)VENC_D3D12_H264_LEVEL_52, 1u, 4096u, 2304u, 1 },
      };

      for (u = 0; u < sizeof(rows) / sizeof(rows[0]); ++u) {
         memset(&heap, 0, sizeof heap);
         heap.HeapDesc.Flags =
            (D3D12DDI_VIDEO_ENCODER_HEAP_FLAGS_0080)rows[u].flags;
         heap.HeapDesc.EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
         enc_profile_h264(&heap.HeapDesc.EncodeProfile, &heap_h264_prof,
                          VENC_D3D12_H264_PROFILE_MAIN);
         enc_level_h264(&heap.HeapDesc.EncodeLevel, &heap_h264_lvl,
                        rows[u].level);
         heap_res.Width = rows[u].width;
         heap_res.Height = rows[u].height;
         heap.HeapDesc.ResolutionsListCount = rows[u].count;
         heap.HeapDesc.pResolutionList = rows[u].count == 2u ? two : &heap_res;
         heap.IsSupported = 7;
         heap.MemoryPoolL0Size = 0xCDCDu;
         heap.MemoryPoolL1Size = 0xCDCDu;
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, &heap,
                          sizeof heap) == S_OK);
         CHECK((int)heap.IsSupported == rows[u].supported);
         CHECK(heap.MemoryPoolL1Size == 0u);
         if (u == 0)
            CHECK(heap.MemoryPoolL0Size == 774144u);
         if (!rows[u].supported)
            CHECK(heap.MemoryPoolL0Size == 0u);
         CHECK((unsigned)heap.HeapDesc.Flags == rows[u].flags);
      }

      /* 清单指针为空与尺寸不合布局是两种原因：短词分开（resolution-list 与
       * resolution），先后各查一次，两行都写出，后一行不被前一行吞掉。 */
      sink_reset();
      memset(&heap, 0, sizeof heap);
      heap.HeapDesc.EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&heap.HeapDesc.EncodeProfile, &heap_h264_prof,
                       VENC_D3D12_H264_PROFILE_MAIN);
      enc_level_h264(&heap.HeapDesc.EncodeLevel, &heap_h264_lvl, 14u);
      heap.HeapDesc.ResolutionsListCount = 1u;
      heap.HeapDesc.pResolutionList = NULL;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, &heap,
                       sizeof heap) == S_OK);
      CHECK(heap.IsSupported == FALSE);
      heap_res.Width = 65u;
      heap_res.Height = 64u;
      heap.HeapDesc.pResolutionList = &heap_res;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, &heap,
                       sizeof heap) == S_OK);
      CHECK(heap.IsSupported == FALSE);
      CHECK(sink_contains("Type=39: encode query not supported "
                          "(resolution-list) ResolutionsListCount=1 "
                          "pResolutionList=NULL"));
      CHECK(sink_contains("Type=39: encode query not supported (resolution) "
                          "Codec=0 65x64"));
   }

   /* 单测 15：SUPPORT1（45）同第 10 行的入参——同一结论。 */
   memset(&sup1, 0, sizeof sup1);
   memset(&sup1_lim, 0, sizeof sup1_lim);
   memset(&pcs_h264, 0, sizeof pcs_h264);
   sup1.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   sup1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   sup1_cfg.ConfigurationFlags =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAGS_0080)
         VENC_D3D12_H264_FLAG_CABAC_ENCODING;
   sup1_cfg.DirectModeConfig =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080)
         VENC_D3D12_H264_DIRECT_DISABLED;
   sup1_cfg.DisableDeblockingFilterConfig =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODES_0082_0)
         0u;
   sup1.CodecConfiguration.DataSize = sizeof sup1_cfg;
   sup1.CodecConfiguration.pH264Config = &sup1_cfg;
   sup1_gop.GOPLength = 60u;
   sup1_gop.PPicturePeriod = 1u;
   sup1_gop.pic_order_cnt_type = 2u;
   sup1_gop.log2_max_frame_num_minus4 = 4u;
   sup1_gop.log2_max_pic_order_cnt_lsb_minus4 = 5u;
   sup1.CodecGopSequence.DataSize = sizeof sup1_gop;
   sup1.CodecGopSequence.pH264GroupOfPictures = &sup1_gop;
   sup1.RateControl.Mode = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080)
      VENC_D3D12_RC_CBR;
   sup1.RateControl.TargetFrameRate.Numerator = 30;
   sup1.RateControl.TargetFrameRate.Denominator = 1;
   sup1_cbr.TargetBitRate = 4000000u;
   sup1.RateControl.ConfigParams.DataSize = sizeof sup1_cbr;
   sup1.RateControl.ConfigParams.pConfiguration_CBR = &sup1_cbr;
   sup1.IntraRefresh = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   sup1.SubregionFrameEncoding =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
   heap_res.Width = 1920u;
   heap_res.Height = 1080u;
   sup1.ResolutionsListCount = 1u;
   sup1.pResolutionList = &heap_res;
   sup1.MaxReferenceFramesInDPB = 1u;
   sup1.SuggestedProfile.pH264Profile = &sup1_prof;
   sup1.SuggestedProfile.DataSize = sizeof sup1_prof;
   sup1.SuggestedLevel.pH264LevelSetting = &sup1_lvl;
   sup1.SuggestedLevel.DataSize = sizeof sup1_lvl;
   sup1.pResolutionDependentSupport = &sup1_lim;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &sup1,
                    sizeof sup1) == S_OK);
   CHECK(sup1.SupportFlags ==
         (D3D12DDI_VIDEO_ENCODER_SUPPORT_FLAGS_0083_0)0x343u);
   CHECK(sup1.ValidationFlags == 0u);
   CHECK(sup1_lim.MaxSubregionsNumber == 1u);
   CHECK(sup1_lim.QPMapRegionPixelsSize == 16u);
   CHECK(sup1_lim.SubregionBlockPixelsSize ==
         D3D12_VIDEO_ENC_SUBREGION_BLOCK_H264);
   CHECK(sup1.MaxQualityVsSpeed == 0u);
   CHECK(sup1_prof == D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_MAIN);
   CHECK((unsigned)sup1_lvl == 11u);

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* QP 图的能力答复：码率标志收 ENABLE_DELTA_QP（与 QP_RANGE 一起收）、仍拒
 * FRAME_ANALYSIS，逐块 QP 调整的支持位 0x40 计入 0x343；HEVC 的
 * QPMapRegionPixelsSize 由 64 改为 16（两种标准都是每 16×16 一块）。 */
static void
case_encode_qpmap(void)
{
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 sup;
   const unsigned delta =
      (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
   const unsigned qp_range =
      (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_QP_RANGE;

   d3d12_video_caps_set_test_implemented(-1, -1, 1);
   d3d12_video_facts_set_test_video_caps_env("1");
   open_case_adapter(&node_cases[0], &sw_combos[3]);

   /* 1：H.264 HIGH 的协商组、CQP、码率标志 ENABLE_DELTA_QP、1920×1080。 */
   d_support_rc_flags = delta;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CQP, 1920u, 1080u, 2u,
                                &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0u);
   CHECK((unsigned)sup.SupportFlags == 0x343u);
   CHECK(sup.pResolutionDependentSupport->QPMapRegionPixelsSize == 16u);

   /* 5：DELTA_QP 与 QP_RANGE 一起收。 */
   d_support_rc_flags = delta | qp_range;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CQP, 1920u, 1080u, 2u,
                                &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0u);
   CHECK((unsigned)sup.SupportFlags == 0x343u);

   /* 5：FRAME_ANALYSIS 没有报支持位，仍按原规则拒（码率配置位 0x40）。 */
   d_support_rc_flags =
      (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_FRAME_ANALYSIS;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CQP, 1920u, 1080u, 2u,
                                &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0x40u);
   CHECK(sup.SupportFlags == 0u);

   /* 3：HEVC MAIN 同上——0x343 与 QPMapRegionPixelsSize 16（原为 64）。 */
   d_support_rc_flags = delta;
   CHECK(query_enc_support_hevc(1920u, 1080u, &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0u);
   CHECK((unsigned)sup.SupportFlags == 0x343u);
   CHECK(sup.pResolutionDependentSupport->QPMapRegionPixelsSize == 16u);
   /* 同一条按 1280×720 再查一次：图块数按每 16×16 一块算（80 × 45），区域像素
    * 仍是 16。 */
   CHECK(query_enc_support_hevc(1280u, 720u, &sup) == S_OK);
   CHECK(sup.pResolutionDependentSupport->QPMapRegionPixelsSize == 16u);
   CHECK((unsigned)sup.SupportFlags == 0x343u);

   d_support_rc_flags = 0u;
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 第 45 类（SUPPORT1）：入参取第 41 类 _0083_0 的同一份装配（两版到
 * MaxReferenceFramesInDPB 为止同布局），出参指回原处。 */
static HRESULT
query_enc_support1_from(const D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 *d,
                        D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 *s1)
{
   memset(s1, 0, sizeof *s1);
   memcpy(s1, d, sizeof *d);
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, s1,
                     sizeof *s1);
}

/* QP 图的报告随启用的视频特性版本：运行时在版本低于 0110_0（41）时不把 QP 图交给
 * 驱动（EncodeFrame 前的 SUPPORT2 核对由运行时自己判不支持），本驱动在这些版本不报
 * ABSOLUTE_QP_MAP 与 RATE_CONTROL_DELTA_QP_AVAILABLE。用例：
 *   - 第 36 类：码率模式枚举 0～4 在开发板实测的版本 30（0099_0）、界限两侧的 40 与
 *     41、本驱动可报的最新版本 44 与没有启用记录的 0 下各查一遍；
 *   - 第 45 类：开发板实测的输入（H.264 HIGH 协商组、1280×720、ABSOLUTE_QP_MAP、
 *     DataSize 4、指针为空），完整参数结构（指针非空、DataSize 4），指针非空而
 *     DataSize 8；
 *   - 第 41 类：版本 30 下码率模式 0～4 与 CQP 带 ENABLE_DELTA_QP。 */
static void
case_encode_qpmap_video_version(void)
{
   static const UINT versions[] = { 0u, D3D12DDI_FEATURE_VERSION_VIDEO_0099_0,
                                    D3D12DDI_FEATURE_VERSION_VIDEO_0109_0,
                                    D3D12DDI_FEATURE_VERSION_VIDEO_0110_0,
                                    D3D12DDI_FEATURE_VERSION_VIDEO_0113_0 };
   static const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_ABSOLUTE_QP_MAP_0096
      abs_params = { 0u };
   D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_MODE_DATA_0080 rcm;
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 sup;
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 s1;
   const UINT v30 = D3D12DDI_FEATURE_VERSION_VIDEO_0099_0;
   const UINT v44 = D3D12DDI_FEATURE_VERSION_VIDEO_0113_0;
   unsigned vi, u;

   d3d12_video_caps_set_test_implemented(-1, -1, 1);
   d3d12_video_facts_set_test_video_caps_env("1");
   open_case_adapter(&node_cases[0], &sw_combos[3]);

   for (vi = 0; vi < sizeof versions / sizeof versions[0]; ++vi) {
      const int usable = versions[vi] == 0u ||
                         versions[vi] >= D3D12DDI_FEATURE_VERSION_VIDEO_0110_0;

      dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] = versions[vi];
      for (u = 0; u < 5; ++u) {
         memset(&rcm, 0, sizeof rcm);
         rcm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
         rcm.RateControlMode = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080)u;
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RATE_CONTROL_MODE,
                          &rcm, sizeof rcm) == S_OK);
         if (u == (unsigned)VENC_D3D12_RC_ABSOLUTE_QP_MAP)
            CHECK(rcm.IsSupported == (usable ? TRUE : FALSE));
         else
            CHECK(rcm.IsSupported ==
                  (u == (unsigned)VENC_D3D12_RC_QVBR ? FALSE : TRUE));
      }
   }

   /* 版本 30 的第 36 类：原因行写出版本与界限。 */
   sink_reset();
   dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] =
      D3D12DDI_FEATURE_VERSION_VIDEO_0098_0;
   memset(&rcm, 0, sizeof rcm);
   rcm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   rcm.RateControlMode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_ABSOLUTE_QP_MAP;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RATE_CONTROL_MODE,
                    &rcm, sizeof rcm) == S_OK);
   CHECK(rcm.IsSupported == FALSE);
   CHECK(sink_contains("(qp-map-video-version) Codec=0 RateControlMode=0 "
                       "video feature version 29 is below 41"));

   /* 第 45 类，版本 44：开发板实测的输入（指针为空、DataSize 4）收下，支持位
    * 0x343、块边长 16；完整参数结构同样收下；指针非空而 DataSize 8 判码率配置
    * 不支持（0x40）。 */
   dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] = v44;
   d_support_abs_params = NULL;
   d_support_abs_bytes = 4u;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_ABSOLUTE_QP_MAP, 1280u,
                                720u, 2u, &sup) == S_OK);
   CHECK(query_enc_support1_from(&sup, &s1) == S_OK);
   CHECK(s1.ValidationFlags == 0u);
   CHECK((unsigned)s1.SupportFlags == 0x343u);
   CHECK(s1.pResolutionDependentSupport->QPMapRegionPixelsSize == 16u);
   d_support_abs_params = &abs_params;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_ABSOLUTE_QP_MAP, 1280u,
                                720u, 2u, &sup) == S_OK);
   CHECK(query_enc_support1_from(&sup, &s1) == S_OK);
   CHECK(s1.ValidationFlags == 0u);
   CHECK((unsigned)s1.SupportFlags == 0x343u);
   d_support_abs_bytes = 8u;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_ABSOLUTE_QP_MAP, 1280u,
                                720u, 2u, &sup) == S_OK);
   CHECK(query_enc_support1_from(&sup, &s1) == S_OK);
   CHECK(s1.ValidationFlags == 0x40u);
   CHECK(s1.SupportFlags == 0u);
   d_support_abs_bytes = 4u;
   d_support_abs_params = NULL;

   /* 第 45 类，版本 30（开发板实测）：同一输入判码率模式不支持（0x20），原因行写
    * 出版本与界限。 */
   sink_reset();
   dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] = v30;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_ABSOLUTE_QP_MAP, 1280u,
                                720u, 2u, &sup) == S_OK);
   CHECK(query_enc_support1_from(&sup, &s1) == S_OK);
   CHECK(s1.ValidationFlags == 0x20u);
   CHECK(s1.SupportFlags == 0u);
   CHECK(sink_contains("Type=45: encode query not supported "
                       "(qp-map-video-version) RateControl mode=0 flags=0x0, "
                       "video feature version 30 is below 41"));

   /* 第 41 类，版本 30：码率模式 0～4。ABSOLUTE_QP_MAP 与 QVBR 判码率模式不支持；
    * CQP、CBR、VBR 支持，支持位不含逐块 QP 调整（0x303），块边长 0。 */
   for (u = 0; u < 5; ++u) {
      const int mode_ok = u == (unsigned)VENC_D3D12_RC_CQP ||
                          u == (unsigned)VENC_D3D12_RC_CBR ||
                          u == (unsigned)VENC_D3D12_RC_VBR;

      CHECK(query_enc_support_h264(u, 1920u, 1080u, 2u, &sup) == S_OK);
      CHECK(sup.ValidationFlags == (mode_ok ? 0u : 0x20u));
      CHECK((unsigned)sup.SupportFlags == (mode_ok ? 0x303u : 0u));
      CHECK(sup.pResolutionDependentSupport->QPMapRegionPixelsSize == 0u);
   }

   /* 第 41 类，版本 30：CQP 带 ENABLE_DELTA_QP 判码率配置不支持（0x40）；版本 44
    * 下同一输入支持（0x343）。 */
   d_support_rc_flags =
      (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CQP, 1920u, 1080u, 2u,
                                &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0x40u);
   CHECK(sup.SupportFlags == 0u);
   dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] = v44;
   CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CQP, 1920u, 1080u, 2u,
                                &sup) == S_OK);
   CHECK(sup.ValidationFlags == 0u);
   CHECK((unsigned)sup.SupportFlags == 0x343u);

   d_support_rc_flags = 0u;
   dev.ext_feature_version[D3D12DDI_FEATURE_0020_VIDEO] = 0u;
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 探针与开发板真实查询组合的一致性单测：覆盖 -vcaps 两条编码序列与 -venc 五项
 * （venc_h264_cqp、venc_h264_cbr、venc_hevc_cqp、venc_hevc_cbr、venc_nonref）在
 * 协商（MaxReferenceFramesInDPB = 1）与运行时首帧 IDR 校验（MaxReferenceFramesInDPB = 0）
 * 下的 SUPPORT / SUPPORT1 答复、SuggestedProfile / SuggestedLevel 取值，以及单项
 * 查询与综合查询逐位一致的不变量。 */
static void
case_encode_board_consistency(void)
{
   static const struct {
      unsigned codec;
      unsigned width;
      unsigned height;
      unsigned frames;
      int cbr;
      unsigned flags;
      unsigned poc_type;
      unsigned l2fn;
      unsigned l2poc;
      unsigned want_sug_profile;
      unsigned want_sug_level;
   } board_cases[7] = {
      /* vcaps_encode_h264：1920x1080 CBR 4 Mbps 30/1，flags=0，poc_type=2 */
      { D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 60u, 1, 0u, 2u, 4u, 5u,
        VENC_D3D12_H264_PROFILE_MAIN, 11u },
      /* vcaps_encode_hevc / venc_hevc_cbr：1920x1080 CBR 4 Mbps 30/1 */
      { D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 60u, 1,
        VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES, 0u, 0u, 4u,
        VENC_D3D12_HEVC_PROFILE_MAIN, 5u },
      /* venc_h264_cqp：1280x720 High CABAC + 自适应 8x8，CQP 26，poc_type=2 */
      { D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 60u, 0,
        VENC_D3D12_H264_FLAG_CABAC_ENCODING |
           VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM,
        2u, 4u, 5u, VENC_D3D12_H264_PROFILE_HIGH, 9u },
      /* venc_h264_cbr：1920x1080 Main 受限帧内，CBR 4 Mbps，poc_type=0 */
      { D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 60u, 1,
        VENC_D3D12_H264_FLAG_CONSTRAINED_INTRAPREDICTION, 0u, 0u, 2u,
        VENC_D3D12_H264_PROFILE_MAIN, 11u },
      /* venc_hevc_cqp：1280x720 Main SAO，CQP 26 */
      { D3D12_VIDEO_ENC_CODEC_HEVC, 1280u, 720u, 60u, 0,
        VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER, 0u, 0u, 4u,
        VENC_D3D12_HEVC_PROFILE_MAIN, 4u },
      /* venc_hevc_cbr：1920x1080 Main 跨片环路滤波关，CBR 4 Mbps */
      { D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 60u, 1,
        VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES, 0u, 0u, 4u,
        VENC_D3D12_HEVC_PROFILE_MAIN, 5u },
      /* venc_nonref：352x288 High CABAC + 自适应 8x8，CQP 26，10 帧 */
      { D3D12_VIDEO_ENC_CODEC_H264, 352u, 288u, 10u, 0,
        VENC_D3D12_H264_FLAG_CABAC_ENCODING |
           VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM,
        2u, 4u, 5u, VENC_D3D12_H264_PROFILE_HIGH, 4u },
   };
   unsigned idx, dpb;

   d3d12_video_facts_set_test_video_caps_env("1");
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   open_case_adapter(&node_cases[0], &sw_combos[3]);

   for (idx = 0; idx < sizeof(board_cases) / sizeof(board_cases[0]); ++idx) {
      for (dpb = 0u; dpb <= 1u; ++dpb) {
         D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 s1;
         D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 s0;
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 c264;
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 c265;
         D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_H264_0082_0 g264;
         D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_HEVC_0082_0 g265;
         D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 cqp;
         D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 cbr;
         D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
         D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 lim1, lim0;
         D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 sp264_1, sp264_0;
         D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 sp265_1, sp265_0;
         D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 sl264_1, sl264_0;
         D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 sl265_1, sl265_0;
         D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_SUBREGIONS_LAYOUT_DATA_SLICES_0080 slices;
         const int h264 = board_cases[idx].codec == D3D12_VIDEO_ENC_CODEC_H264;

         memset(&s1, 0, sizeof s1);
         memset(&c264, 0, sizeof c264);
         memset(&c265, 0, sizeof c265);
         memset(&g264, 0, sizeof g264);
         memset(&g265, 0, sizeof g265);
         memset(&cqp, 0, sizeof cqp);
         memset(&cbr, 0, sizeof cbr);
         memset(&lim1, 0, sizeof lim1);
         memset(&lim0, 0, sizeof lim0);
         memset(&slices, 0, sizeof slices);

         res.Width = board_cases[idx].width;
         res.Height = board_cases[idx].height;
         s1.Codec = (D3D12DDI_VIDEO_ENCODER_CODEC_0080)board_cases[idx].codec;
         s1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
         if (h264) {
            c264.ConfigurationFlags =
               (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAGS_0080)
                  board_cases[idx].flags;
            s1.CodecConfiguration.DataSize = sizeof c264;
            s1.CodecConfiguration.pH264Config = &c264;
            g264.GOPLength = board_cases[idx].frames;
            g264.PPicturePeriod = 1u;
            g264.pic_order_cnt_type = (UCHAR)board_cases[idx].poc_type;
            g264.log2_max_frame_num_minus4 = (UCHAR)board_cases[idx].l2fn;
            g264.log2_max_pic_order_cnt_lsb_minus4 = (UCHAR)board_cases[idx].l2poc;
            s1.CodecGopSequence.DataSize = sizeof g264;
            s1.CodecGopSequence.pH264GroupOfPictures = &g264;
            sp264_1 = (D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080)0x7Fu;
            sl264_1 = (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)0x7Fu;
            s1.SuggestedProfile.DataSize = sizeof sp264_1;
            s1.SuggestedProfile.pH264Profile = &sp264_1;
            s1.SuggestedLevel.DataSize = sizeof sl264_1;
            s1.SuggestedLevel.pH264LevelSetting = &sl264_1;
         } else {
            c265.ConfigurationFlags =
               (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAGS_0082_0)
                  board_cases[idx].flags;
            c265.MinLumaCodingUnitSize =
               D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_8x8;
            c265.MaxLumaCodingUnitSize =
               D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_64x64;
            c265.MinLumaTransformUnitSize =
               D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_4x4;
            c265.MaxLumaTransformUnitSize =
               D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_32x32;
            s1.CodecConfiguration.DataSize = sizeof c265;
            s1.CodecConfiguration.pHEVCConfig = &c265;
            g265.GOPLength = board_cases[idx].frames;
            g265.PPicturePeriod = 1u;
            g265.log2_max_pic_order_cnt_lsb_minus4 = (UCHAR)board_cases[idx].l2poc;
            s1.CodecGopSequence.DataSize = sizeof g265;
            s1.CodecGopSequence.pHEVCGroupOfPictures = &g265;
            sp265_1 = (D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080)0x7Fu;
            sl265_1.Level = (D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080)0x7Fu;
            sl265_1.Tier = D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_HIGH;
            s1.SuggestedProfile.DataSize = sizeof sp265_1;
            s1.SuggestedProfile.pHEVCProfile = &sp265_1;
            s1.SuggestedLevel.DataSize = sizeof sl265_1;
            s1.SuggestedLevel.pHEVCLevelSetting = &sl265_1;
         }
         s1.RateControl.TargetFrameRate.Numerator = 30u;
         s1.RateControl.TargetFrameRate.Denominator = 1u;
         if (board_cases[idx].cbr) {
            cbr.TargetBitRate = 4000000u;
            s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
            s1.RateControl.ConfigParams.DataSize = sizeof cbr;
            s1.RateControl.ConfigParams.pConfiguration_CBR = &cbr;
         } else {
            cqp.ConstantQP_FullIntracodedFrame = 26u;
            cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = 26u;
            cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = 26u;
            s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
            s1.RateControl.ConfigParams.DataSize = sizeof cqp;
            s1.RateControl.ConfigParams.pConfiguration_CQP = &cqp;
         }
         s1.IntraRefresh = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
         s1.SubregionFrameEncoding =
            D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
         s1.ResolutionsListCount = 1u;
         s1.pResolutionList = &res;
         s1.MaxReferenceFramesInDPB = dpb;
         s1.pResolutionDependentSupport = &lim1;
         s1.SubregionFrameEncodingData.DataSize = sizeof slices;
         s1.SubregionFrameEncodingData.pSlicesPartition_H264 = &slices;

         /* 同时复制一份传入 Type 41（_0083_0），核对两版综合查询完全一致。 */
         memcpy(&s0, &s1, sizeof s0);
         s0.pResolutionDependentSupport = &lim0;
         if (h264) {
            sp264_0 = (D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080)0x7Fu;
            sl264_0 = (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)0x7Fu;
            s0.SuggestedProfile.pH264Profile = &sp264_0;
            s0.SuggestedLevel.pH264LevelSetting = &sl264_0;
         } else {
            sp265_0 = (D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080)0x7Fu;
            sl265_0.Level = (D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080)0x7Fu;
            sl265_0.Tier = D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_HIGH;
            s0.SuggestedProfile.pHEVCProfile = &sp265_0;
            s0.SuggestedLevel.pHEVCLevelSetting = &sl265_0;
         }

         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                          sizeof s1) == S_OK);
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, &s0,
                          sizeof s0) == S_OK);
         CHECK((unsigned)s1.ValidationFlags == 0u);
         CHECK((unsigned)s1.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
         CHECK((unsigned)s0.ValidationFlags == 0u);
         CHECK((unsigned)s0.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
         CHECK(memcmp(&lim1, &lim0, sizeof lim1) == 0);

         if (h264) {
            D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0082_0 cs;
            D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_H264_0082_0 hlim;

            CHECK((unsigned)sp264_1 == board_cases[idx].want_sug_profile);
            CHECK((unsigned)sp264_0 == board_cases[idx].want_sug_profile);
            CHECK((unsigned)sl264_1 == board_cases[idx].want_sug_level);
            CHECK((unsigned)sl264_0 == board_cases[idx].want_sug_level);

            /* 按运行时做法：把 SUPPORT1 返回的 SuggestedProfile 送进 Type 40
             * 核对配置支持位，自适应 8x8 变换必须与返回的档次自洽。 */
            memset(&hlim, 0, sizeof hlim);
            CHECK(query_enc_cfg_h264((unsigned)sp264_1, &hlim, &cs) == S_OK);
            CHECK(cs.IsSupported == TRUE);
            if ((board_cases[idx].flags &
                 VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM) != 0u)
               CHECK(((unsigned)hlim.SupportFlags & 0x8u) != 0u);
         } else {
            CHECK((unsigned)sp265_1 == board_cases[idx].want_sug_profile);
            CHECK((unsigned)sp265_0 == board_cases[idx].want_sug_profile);
            CHECK((unsigned)sl265_1.Level == board_cases[idx].want_sug_level);
            CHECK((unsigned)sl265_0.Level == board_cases[idx].want_sug_level);
            CHECK(sl265_1.Tier == D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN);
            CHECK(sl265_0.Tier == D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN);
         }
      }
   }

   /* 逐项破坏输入，核对单项查询拒收时 SUPPORT1 必置对应 ValidationFlag 且
    * SupportFlags 为 0（不置 GENERAL_SUPPORT_OK）：
    * 1) DPB = 2：MaxReferenceFramesInDPB 不是判据（见 case_encode_support_dpb），
    *    这一例仅证明它不掩盖别的判定：其余输入全部合法，结论与 DPB = 1 相同；
    * 2) 码率标志包含 ENABLE_VBV_SIZES 或 ENABLE_EXTENSION1_SUPPORT，或 CBR 码率 0，
    *    或 CQP 常数 QP 52 -> RC_CONFIG 位 0x40；
    * 3) 配置描述指针为空，或 GOP 描述指针为空 -> 0x10 / 0x800；
    * 4) 1920x1080 60fps 升档到 Level 4.2（13），30 Mbps Main 升档到 Level 4.1（12）；
    * 5) Type 44（SUBREGION_LAYOUT_CONFIG）保留 CodecSupport 描述。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 s1;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 c264;
      D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_H264_0082_0 g264;
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 cbr;
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 cqp;
      D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 sp;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 sl;
      D3D12DDI_FEATURE_DATA_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG_0095 sc;
      D3D12DDI_VIDEO_ENCODER_AV1_FRAME_SUBREGION_LAYOUT_CONFIG_SUPPORT_0095 av1s;

      /* DPB = 2：支持，结论与 DPB = 1 相同。 */
      memset(&s1, 0, sizeof s1);
      memset(&c264, 0, sizeof c264);
      memset(&g264, 0, sizeof g264);
      memset(&cbr, 0, sizeof cbr);
      res.Width = 1920u;
      res.Height = 1080u;
      cbr.TargetBitRate = 4000000u;
      g264.GOPLength = 60u;
      g264.PPicturePeriod = 1u;
      g264.pic_order_cnt_type = 2u;
      s1.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      s1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      s1.CodecConfiguration.DataSize = sizeof c264;
      s1.CodecConfiguration.pH264Config = &c264;
      s1.CodecGopSequence.DataSize = sizeof g264;
      s1.CodecGopSequence.pH264GroupOfPictures = &g264;
      s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
      s1.RateControl.TargetFrameRate.Numerator = 30u;
      s1.RateControl.TargetFrameRate.Denominator = 1u;
      s1.RateControl.ConfigParams.DataSize = sizeof cbr;
      s1.RateControl.ConfigParams.pConfiguration_CBR = &cbr;
      s1.ResolutionsListCount = 1u;
      s1.pResolutionList = &res;
      s1.MaxReferenceFramesInDPB = 2u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK((unsigned)s1.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      CHECK((unsigned)s1.ValidationFlags == 0u);

      /* ENABLE_VBV_SIZES -> 0x40 */
      memset(&s1, 0, sizeof s1);
      s1.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      s1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      s1.CodecConfiguration.DataSize = sizeof c264;
      s1.CodecConfiguration.pH264Config = &c264;
      s1.CodecGopSequence.DataSize = sizeof g264;
      s1.CodecGopSequence.pH264GroupOfPictures = &g264;
      s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
      s1.RateControl.Flags =
         D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_1_ENABLE_VBV_SIZES;
      s1.RateControl.TargetFrameRate.Numerator = 30u;
      s1.RateControl.TargetFrameRate.Denominator = 1u;
      s1.RateControl.ConfigParams.DataSize = sizeof cbr;
      s1.RateControl.ConfigParams.pConfiguration_CBR = &cbr;
      s1.ResolutionsListCount = 1u;
      s1.pResolutionList = &res;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK((unsigned)s1.SupportFlags == 0u);
      CHECK((unsigned)s1.ValidationFlags == D3D12_VIDEO_ENC_VALID_RC_CONFIG);

      /* ENABLE_EXTENSION1_SUPPORT (0x40) -> 0x40 */
      memset(&s1, 0, sizeof s1);
      s1.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      s1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      s1.CodecConfiguration.DataSize = sizeof c264;
      s1.CodecConfiguration.pH264Config = &c264;
      s1.CodecGopSequence.DataSize = sizeof g264;
      s1.CodecGopSequence.pH264GroupOfPictures = &g264;
      s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
      s1.RateControl.Flags =
         D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0096_ENABLE_EXTENSION1_SUPPORT;
      s1.RateControl.TargetFrameRate.Numerator = 30u;
      s1.RateControl.TargetFrameRate.Denominator = 1u;
      s1.RateControl.ConfigParams.DataSize = sizeof cbr;
      s1.RateControl.ConfigParams.pConfiguration_CBR = &cbr;
      s1.ResolutionsListCount = 1u;
      s1.pResolutionList = &res;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK((unsigned)s1.SupportFlags == 0u);
      CHECK((unsigned)s1.ValidationFlags == D3D12_VIDEO_ENC_VALID_RC_CONFIG);

      /* CQP 常数 QP = 52 -> 0x40 */
      memset(&s1, 0, sizeof s1);
      memset(&cqp, 0, sizeof cqp);
      cqp.ConstantQP_FullIntracodedFrame = 52u;
      s1.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      s1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      s1.CodecConfiguration.DataSize = sizeof c264;
      s1.CodecConfiguration.pH264Config = &c264;
      s1.CodecGopSequence.DataSize = sizeof g264;
      s1.CodecGopSequence.pH264GroupOfPictures = &g264;
      s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
      s1.RateControl.TargetFrameRate.Numerator = 30u;
      s1.RateControl.TargetFrameRate.Denominator = 1u;
      s1.RateControl.ConfigParams.DataSize = sizeof cqp;
      s1.RateControl.ConfigParams.pConfiguration_CQP = &cqp;
      s1.ResolutionsListCount = 1u;
      s1.pResolutionList = &res;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK((unsigned)s1.SupportFlags == 0u);
      CHECK((unsigned)s1.ValidationFlags == D3D12_VIDEO_ENC_VALID_RC_CONFIG);

      /* 配置描述或 GOP 描述为空指针 -> 0x10 | 0x800 */
      memset(&s1, 0, sizeof s1);
      cqp.ConstantQP_FullIntracodedFrame = 26u;
      s1.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      s1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
      s1.RateControl.TargetFrameRate.Numerator = 30u;
      s1.RateControl.TargetFrameRate.Denominator = 1u;
      s1.RateControl.ConfigParams.DataSize = sizeof cqp;
      s1.RateControl.ConfigParams.pConfiguration_CQP = &cqp;
      s1.ResolutionsListCount = 1u;
      s1.pResolutionList = &res;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK((unsigned)s1.SupportFlags == 0u);
      CHECK((unsigned)s1.ValidationFlags ==
            (D3D12_VIDEO_ENC_VALID_CONFIG | D3D12_VIDEO_ENC_VALID_GOP));

      /* 1920x1080 60fps CQP -> Level 4.2（枚举 13）；30fps 30 Mbps Main -> Level 4.1（枚举 12） */
      memset(&s1, 0, sizeof s1);
      s1.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      s1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      s1.CodecConfiguration.DataSize = sizeof c264;
      s1.CodecConfiguration.pH264Config = &c264;
      s1.CodecGopSequence.DataSize = sizeof g264;
      s1.CodecGopSequence.pH264GroupOfPictures = &g264;
      s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
      s1.RateControl.TargetFrameRate.Numerator = 60u;
      s1.RateControl.TargetFrameRate.Denominator = 1u;
      s1.RateControl.ConfigParams.DataSize = sizeof cqp;
      s1.RateControl.ConfigParams.pConfiguration_CQP = &cqp;
      s1.ResolutionsListCount = 1u;
      s1.pResolutionList = &res;
      s1.SuggestedProfile.DataSize = sizeof sp;
      s1.SuggestedProfile.pH264Profile = &sp;
      s1.SuggestedLevel.DataSize = sizeof sl;
      s1.SuggestedLevel.pH264LevelSetting = &sl;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK((unsigned)s1.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      CHECK((unsigned)sl == 13u);

      memset(&s1, 0, sizeof s1);
      cbr.TargetBitRate = 30000000u;
      s1.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      s1.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      s1.CodecConfiguration.DataSize = sizeof c264;
      s1.CodecConfiguration.pH264Config = &c264;
      s1.CodecGopSequence.DataSize = sizeof g264;
      s1.CodecGopSequence.pH264GroupOfPictures = &g264;
      s1.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
      s1.RateControl.TargetFrameRate.Numerator = 30u;
      s1.RateControl.TargetFrameRate.Denominator = 1u;
      s1.RateControl.ConfigParams.DataSize = sizeof cbr;
      s1.RateControl.ConfigParams.pConfiguration_CBR = &cbr;
      s1.ResolutionsListCount = 1u;
      s1.pResolutionList = &res;
      s1.SuggestedProfile.DataSize = sizeof sp;
      s1.SuggestedProfile.pH264Profile = &sp;
      s1.SuggestedLevel.DataSize = sizeof sl;
      s1.SuggestedLevel.pH264LevelSetting = &sl;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK((unsigned)s1.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      CHECK((unsigned)sl == 12u);

      /* Type 44 保留 CodecSupport 描述。 */
      memset(&sc, 0, sizeof sc);
      memset(&av1s, 0, sizeof av1s);
      sc.Codec = (D3D12DDI_VIDEO_ENCODER_CODEC_0080)2u;
      sc.CodecSupport.DataSize = sizeof av1s;
      sc.CodecSupport.pAV1Support = &av1s;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0095_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG,
               &sc, sizeof sc) == S_OK);
      CHECK(sc.IsSupported == FALSE);
      CHECK(sc.CodecSupport.DataSize == sizeof av1s);
      CHECK(sc.CodecSupport.pAV1Support == &av1s);
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 8b. 综合查询的 MaxReferenceFramesInDPB --------------------------------- */

/* 一次 H.264 的 CQP 综合查询用到的入参存储：结构本体与它指向的各份子结构。 */
struct enc_support_h264 {
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 d;
   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 cfg;
   D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_H264_0082_0 gop;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 cqp;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lvl;
   D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 lim;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_SUBREGIONS_LAYOUT_DATA_SLICES_0080
      slices;
};

/* 按 b->d 已装好的输入查询：support1 为假走 41 号（_0083_0），为真走 45 号
 * （SUPPORT1，子区域布局数据的 DataSize 取 sub_data_size，为 0 时指针为空），
 * 45 号的回答按同布局的前缀抄回 b->d。回答只写出参，b->d 可以改几项入参直接
 * 再查。 */
static HRESULT
send_enc_support_h264(struct enc_support_h264 *b, unsigned sub_data_size,
                      int support1)
{
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 s1;
   HRESULT hr;

   if (!support1)
      return query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, &b->d,
                        sizeof b->d);
   memset(&s1, 0, sizeof s1);
   memcpy(&s1, &b->d, sizeof b->d);
   s1.SubregionFrameEncodingData.DataSize = sub_data_size;
   s1.SubregionFrameEncodingData.pSlicesPartition_H264 =
      sub_data_size != 0u ? &b->slices : NULL;
   hr = query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                   sizeof s1);
   memcpy(&b->d, &s1, sizeof b->d);
   return hr;
}

/* 装配一次 H.264 的 CQP 综合查询，不查询。配置标志、GOP 五项、CQP 三个常数 QP、
 * 帧率、分辨率、子区域方式与 MaxReferenceFramesInDPB 由调用方给；直接预测关、
 * 去块方式 0、无帧内刷新、分辨率清单一项。调用方从 b->d 读验证位与支持位，从
 * b->prof、b->lvl、b->lim 读建议档与每分辨率限制。 */
static void
fill_enc_support_h264_cqp(unsigned flags, unsigned gop_length,
                          unsigned p_period, unsigned poc_type,
                          unsigned l2fn, unsigned l2poc, unsigned qp_i,
                          unsigned qp_p, unsigned qp_b, unsigned fps_num,
                          unsigned fps_den, unsigned width, unsigned height,
                          unsigned subregion, unsigned dpb,
                          struct enc_support_h264 *b)
{
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 *d = &b->d;

   memset(b, 0, sizeof *b);
   b->cfg.ConfigurationFlags =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAGS_0080)flags;
   b->cfg.DirectModeConfig =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080)
         VENC_D3D12_H264_DIRECT_DISABLED;
   b->gop.GOPLength = gop_length;
   b->gop.PPicturePeriod = p_period;
   b->gop.pic_order_cnt_type = (UCHAR)poc_type;
   b->gop.log2_max_frame_num_minus4 = (UCHAR)l2fn;
   b->gop.log2_max_pic_order_cnt_lsb_minus4 = (UCHAR)l2poc;
   b->cqp.ConstantQP_FullIntracodedFrame = qp_i;
   b->cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = qp_p;
   b->cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = qp_b;
   b->res.Width = width;
   b->res.Height = height;
   d->NodeIndex = 0;
   d->Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   d->InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   d->CodecConfiguration.DataSize = sizeof b->cfg;
   d->CodecConfiguration.pH264Config = &b->cfg;
   d->CodecGopSequence.DataSize = sizeof b->gop;
   d->CodecGopSequence.pH264GroupOfPictures = &b->gop;
   d->RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
   d->RateControl.TargetFrameRate.Numerator = fps_num;
   d->RateControl.TargetFrameRate.Denominator = fps_den;
   d->RateControl.ConfigParams.DataSize = sizeof b->cqp;
   d->RateControl.ConfigParams.pConfiguration_CQP = &b->cqp;
   d->IntraRefresh = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   d->SubregionFrameEncoding =
      (D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080)subregion;
   d->ResolutionsListCount = 1u;
   d->pResolutionList = &b->res;
   d->MaxReferenceFramesInDPB = dpb;
   d->SuggestedProfile.DataSize = sizeof b->prof;
   d->SuggestedProfile.pH264Profile = &b->prof;
   d->SuggestedLevel.DataSize = sizeof b->lvl;
   d->SuggestedLevel.pH264LevelSetting = &b->lvl;
   d->pResolutionDependentSupport = &b->lim;
}

/* 装配并查询一次 H.264 的 CQP 综合查询（入参同 fill_enc_support_h264_cqp 与
 * send_enc_support_h264）。 */
static HRESULT
query_enc_support_h264_cqp(unsigned flags, unsigned gop_length,
                           unsigned p_period, unsigned poc_type,
                           unsigned l2fn, unsigned l2poc, unsigned qp_i,
                           unsigned qp_p, unsigned qp_b, unsigned fps_num,
                           unsigned fps_den, unsigned width, unsigned height,
                           unsigned subregion, unsigned dpb,
                           unsigned sub_data_size, int support1,
                           struct enc_support_h264 *b)
{
   fill_enc_support_h264_cqp(flags, gop_length, p_period, poc_type, l2fn,
                             l2poc, qp_i, qp_p, qp_b, fps_num, fps_den, width,
                             height, subregion, dpb, b);
   return send_enc_support_h264(b, sub_data_size, support1);
}

/* 两份 H.264 回答的支持结论逐项相同（验证位、支持位、建议 profile、每分辨率限
 * 制）。建议 level 随 DPB 变化，由调用方另行核对。 */
static int
enc_support_same_answer(const struct enc_support_h264 *a,
                        const struct enc_support_h264 *b)
{
   return a->d.ValidationFlags == b->d.ValidationFlags &&
          a->d.SupportFlags == b->d.SupportFlags && a->prof == b->prof &&
          memcmp(&a->lim, &b->lim, sizeof a->lim) == 0;
}

/*
 * HEVC 全帧内 GOP 的综合查询（第 45 类，开发板实测的输入）：上游 d3d12 驱动的能力
 * 探测送配置标志 0x1（跨片环路滤波关）、CU 8～64、TU 4～32、两个深度 0、GOP
 * {GOPLength 1, PPicturePeriod 0, log2_max_pic_order_cnt_lsb_minus4 0}、CQP 25、
 * 60/1、MaxReferenceFramesInDPB 1、子区域布局数据一份。开发板上这一查询回
 * flags=0x0 validation=0x800，上游 HEVC 编码 MFT 因此设输出类型被拒；改后 320×240
 * 与 4096×2304（HEVC 6 级容纳 60 帧/秒）都回 0x343 与 0。PPicturePeriod 2 仍置
 * 0x800。
 */
static void
case_encode_support_hevc_all_intra(void)
{
   static const unsigned sizes[][2] = { { 320u, 240u }, { 4096u, 2304u } };
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 d;
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 s1;
   D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_HEVC_0082_0 gop;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 cqp;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_SUBREGIONS_LAYOUT_DATA_SLICES_0080
      slices;
   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 *cfg;
   unsigned i, period;

   for (i = 0; i < 2u * (sizeof(sizes) / sizeof(sizes[0])); ++i) {
      period = (i < 2u) ? 0u : 2u;
      fill_enc_support_hevc_cfg(sizes[i % 2u][0], sizes[i % 2u][1],
                                VENC_D3D12_HEVC_TU_4X4, VENC_D3D12_HEVC_TU_32X32,
                                0u, 0u, 1u, &d);
      cfg = (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 *)
               d.CodecConfiguration.pHEVCConfig;
      cfg->ConfigurationFlags =
         (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAGS_0082_0)
            VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES;
      memset(&gop, 0, sizeof gop);
      gop.GOPLength = 1u;
      gop.PPicturePeriod = period;
      gop.log2_max_pic_order_cnt_lsb_minus4 = 0u;
      d.CodecGopSequence.DataSize = sizeof gop;
      d.CodecGopSequence.pHEVCGroupOfPictures = &gop;
      cqp.ConstantQP_FullIntracodedFrame = 25u;
      cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = 25u;
      cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = 25u;
      d.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
      d.RateControl.TargetFrameRate.Numerator = 60u;
      d.RateControl.TargetFrameRate.Denominator = 1u;
      d.RateControl.ConfigParams.DataSize = sizeof cqp;
      d.RateControl.ConfigParams.pConfiguration_CQP = &cqp;

      memset(&s1, 0, sizeof s1);
      memcpy(&s1, &d, sizeof d);
      memset(&slices, 0, sizeof slices);
      s1.SubregionFrameEncodingData.DataSize = sizeof slices;
      s1.SubregionFrameEncodingData.pSlicesPartition_HEVC = &slices;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      if (period == 0u) {
         CHECK((unsigned)s1.ValidationFlags == 0u);
         CHECK((unsigned)s1.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      } else {
         CHECK((unsigned)s1.ValidationFlags == D3D12_VIDEO_ENC_VALID_GOP);
         CHECK((unsigned)s1.SupportFlags == 0u);
      }
   }
}

/* 综合查询的 MaxReferenceFramesInDPB 不判支持。两组输入取自开发板上 hmftenc（上游
 * Media Foundation 编码前端的探针）一次会话的驱动日志：
 *  - 探测组（开发板实测的输入）：上游 d3d12 驱动每轮能力查询固定送 GOP
 *    {GOPLength 1, PPicturePeriod 0, POC 类型 0, 两个长度位 0}、CQP 25、60/1、
 *    4096×2304、MaxReferenceFramesInDPB 1。这个 GOP 是全帧内（规范的
 *    "A=1; B=0 => IIIIIIIII..."），本驱动收下，不置 GOP 位（两种标准相同）。
 *  - 致因组：前端设输出类型时经 get_encode_headers 送 MaxReferenceFramesInDPB 16
 *    （开发板实测，日志 "dpb-capacity DPB=16"）。其余字段日志没有打印，按上游
 *    源码推出：GOP 取前端的缺省值 30/1、POC 类型 2、两个长度位 4/5；CQP 帧内 26
 *    （P 与 B 的常数 QP 取自码率状态的初值 0，判定仅看不超过 51）；30/1；
 *    320×240；一帧一片；子区域布局数据不填。
 * 期望：DPB 取 0、1、2、16 时同一组输入的支持结论逐项相同，第 41 类与第 45 类
 * 的回答相同；DPB 只改变建议级别（320×240、30 帧/秒：DPB 16 为 2.2，枚举 7；
 * DPB 0～2 为 1.3，枚举 4）。DPB 大于 MaxDPBCapacity 时写一行说明（同一类型同一
 * 取值仅写一次），摘要行带 dpb=；它不掩盖别的判定；HEVC 同理（上游对 HEVC 填 15，
 * 1920×1080 建议 5，枚举 7；DPB 1 为 4，枚举 5）。
 * 探测组的 4096×2304、60 帧/秒需要 2,211,840 宏块/秒，超过本驱动最高级别 5.2 的
 * 2,073,600，另置 0x40（找不到级别）。 */
static void
case_encode_support_dpb(void)
{
   static const unsigned dpbs[] = { 0u, 1u, 2u };
   d3d12_video_facts_set_test_video_caps_env("1");
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   /* 本节核 MaxDPBCapacity=1 时的说明行与摘要行：把缺省开的 VideoEncodeH264Ltr
    * 显式关掉；缺省开（容量 2）的那一侧由 8d 一节核。 */
   open_case_adapter_ltr(&node_cases[0], &sw_combos[3], 1, 1, 0);

   /* 探测组（开发板实测）：全帧内的 GOP 收下，不置 GOP 位；4096×2304、60 帧/秒
    * 在 H.264 5.2 之内找不到级别，只置 0x40、支持位 0，45 与 41 同答。HEVC 的同一
    * 个 GOP 也收下。 */
   {
      struct enc_support_h264 p1, p0;

      sink_reset();
      CHECK(query_enc_support_h264_cqp(
               0u, 1u, 0u, 0u, 0u, 0u, 25u, 25u, 25u, 60u, 1u, 4096u, 2304u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 1u, sizeof p1.slices,
               1, &p1) == S_OK);
      CHECK((unsigned)p1.d.ValidationFlags == D3D12_VIDEO_ENC_VALID_RC_CONFIG);
      CHECK((unsigned)p1.d.SupportFlags == 0u);
      CHECK(query_enc_support_h264_cqp(
               0u, 1u, 0u, 0u, 0u, 0u, 25u, 25u, 25u, 60u, 1u, 4096u, 2304u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 1u, sizeof p0.slices,
               0, &p0) == S_OK);
      CHECK((unsigned)p0.d.ValidationFlags == D3D12_VIDEO_ENC_VALID_RC_CONFIG);
      CHECK((unsigned)p0.d.SupportFlags == 0u);
      CHECK(enc_support_same_answer(&p1, &p0));
      CHECK(sink_count("encode query not supported (gop)") == 0);
      CHECK(sink_contains("Type=45: encode query not supported (level-for-rate) "
                          "no level "
                          "up to 16 fits Resolution=4096x2304 FrameRate=60/1 "
                          "BitRate=0 DPB=1"));
      CHECK(d3d12_video_enc_rule_hevc_gop(1u, 0u, 0u, NULL));
      CHECK(d3d12_video_enc_rule_h264_gop(1u, 0u, 0u, 0u, 0u, NULL));
      CHECK(!d3d12_video_enc_rule_hevc_gop(0u, 0u, 0u, NULL));
      CHECK(!d3d12_video_enc_rule_hevc_gop(60u, 0u, 0u, NULL));
      /* 无限 GOP 的 PPicturePeriod 为 0：规范要求无限 GOP 的 PPicturePeriod 大于 0，
       * 置 GOP 位 0x800（找不到级别的 0x40 照旧），原因行写一次。 */
      CHECK(query_enc_support_h264_cqp(
               0u, 0u, 0u, 0u, 0u, 0u, 25u, 25u, 25u, 60u, 1u, 4096u, 2304u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 1u, sizeof p0.slices,
               1, &p0) == S_OK);
      CHECK((unsigned)p0.d.ValidationFlags ==
            (D3D12_VIDEO_ENC_VALID_GOP | D3D12_VIDEO_ENC_VALID_RC_CONFIG));
      CHECK((unsigned)p0.d.SupportFlags == 0u);
      CHECK(sink_contains("Type=45: encode query not supported (gop) GOP desc=1 "
                          "GOPLength=0 PPicturePeriod=0"));
      CHECK(sink_count("Type=45: encode query not supported (gop)") == 1);
   }

   /* 全帧内 GOP 的完整一例：开发板实测的探测输入换成 320×240（上游 MFT 设输出类型
    * 时的尺寸），H.264 的 45 与 41 都回支持位 0x343、验证位 0；同一组输入的
    * PPicturePeriod 改成 2（B 帧）仍置 0x800。 */
   {
      struct enc_support_h264 r;

      sink_reset();
      CHECK(query_enc_support_h264_cqp(
               0u, 1u, 0u, 0u, 0u, 0u, 25u, 25u, 25u, 60u, 1u, 320u, 240u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 1u, sizeof r.slices,
               1, &r) == S_OK);
      CHECK((unsigned)r.d.ValidationFlags == 0u);
      CHECK((unsigned)r.d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      CHECK(query_enc_support_h264_cqp(
               0u, 1u, 0u, 0u, 0u, 0u, 25u, 25u, 25u, 60u, 1u, 320u, 240u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 1u, sizeof r.slices,
               0, &r) == S_OK);
      CHECK((unsigned)r.d.ValidationFlags == 0u);
      CHECK((unsigned)r.d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      CHECK(query_enc_support_h264_cqp(
               0u, 1u, 2u, 0u, 0u, 0u, 25u, 25u, 25u, 60u, 1u, 320u, 240u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 1u, sizeof r.slices,
               1, &r) == S_OK);
      CHECK((unsigned)r.d.ValidationFlags == D3D12_VIDEO_ENC_VALID_GOP);
      CHECK((unsigned)r.d.SupportFlags == 0u);
      CHECK(sink_contains("Type=45: encode query not supported (gop) GOP desc=1 "
                          "GOPLength=1 PPicturePeriod=2"));
   }
   case_encode_support_hevc_all_intra();

   /* 致因组：DPB 16。DPB 不超过 MaxDPBCapacity 时不写说明行，摘要行带 dpb=1。 */
   {
      struct enc_support_h264 r;

      sink_reset();
      CHECK(query_enc_support_h264_cqp(
               0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 1u, 0u, 1, &r) == S_OK);
      CHECK((unsigned)r.d.ValidationFlags == 0u);
      CHECK((unsigned)r.lvl == (unsigned)VENC_D3D12_H264_LEVEL_13);
      CHECK(sink_count("is above MaxDPBCapacity") == 0);
      CHECK(sink_contains("answer=support1 flags=0x343 validation=0x0 dpb=1"));
   }

   /* DPB 0、1、2、16 的答复逐项相同，41 与 45 同答。 */
   {
      struct enc_support_h264 r16, r, r0;

      sink_reset();
      CHECK(query_enc_support_h264_cqp(
               0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 16u, 0u, 1, &r16) == S_OK);
      CHECK((unsigned)r16.d.ValidationFlags == 0u);
      CHECK((unsigned)r16.d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      CHECK((unsigned)r16.prof == VENC_D3D12_H264_PROFILE_MAIN);
      /* 开发板实测的综合查询：DPB 16 × 300 宏块 = 4800，超过 2.1 的 MaxDpbMbs
       * 4752，建议 2.2（枚举 7）。 */
      CHECK((unsigned)r16.lvl == (unsigned)VENC_D3D12_H264_LEVEL_22);
      CHECK(r16.lim.MaxSubregionsNumber == 1u);
      CHECK(r16.lim.MaxIntraRefreshFrameDuration == 0u);
      CHECK(r16.lim.SubregionBlockPixelsSize ==
            D3D12_VIDEO_ENC_SUBREGION_BLOCK_H264);
      CHECK(r16.lim.QPMapRegionPixelsSize ==
            D3D12_VIDEO_ENC_QPMAP_REGION_H264);
      /* 摘要行每类仅写第一次：45 号的第一次是 DPB 16。 */
      CHECK(sink_contains("answer=support1 flags=0x343 validation=0x0 dpb=16"));

      for (unsigned i = 0; i < sizeof(dpbs) / sizeof(dpbs[0]); ++i) {
         CHECK(query_enc_support_h264_cqp(
                  0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
                  (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, dpbs[i], 0u, 1,
                  &r) == S_OK);
         CHECK(enc_support_same_answer(&r, &r16));
         CHECK((unsigned)r.lvl == (unsigned)VENC_D3D12_H264_LEVEL_13);
         CHECK(query_enc_support_h264_cqp(
                  0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
                  (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, dpbs[i], 0u, 0,
                  &r0) == S_OK);
         CHECK(enc_support_same_answer(&r0, &r16));
         CHECK(r0.lvl == r.lvl);
      }
      CHECK(query_enc_support_h264_cqp(
               0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 16u, 0u, 0, &r0) == S_OK);
      CHECK(enc_support_same_answer(&r0, &r16));
      CHECK(r0.lvl == r16.lvl);

      /* 说明行：45 与 41 各一行，再查不再写；原来的拒绝行不再出现。 */
      CHECK(sink_contains(
         "Type=45: MaxReferenceFramesInDPB=16 is above MaxDPBCapacity=1"));
      CHECK(sink_contains(
         "Type=41: MaxReferenceFramesInDPB=16 is above MaxDPBCapacity=1"));
      CHECK(sink_count("MaxReferenceFramesInDPB=16 is above MaxDPBCapacity=1") == 2);
      CHECK(sink_count("dpb-capacity") == 0);

      /* 41 号的摘要行同式（它的第一次查询是 DPB 0，另开一个窗口核对 16）。 */
      sink_reset();
      CHECK(query_enc_support_h264_cqp(
               0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 16u, 0u, 0, &r0) == S_OK);
      CHECK(sink_contains("answer=support flags=0x343 validation=0x0 dpb=16"));
      CHECK(sink_count("MaxReferenceFramesInDPB=16 is above MaxDPBCapacity=1") == 1);
      /* 同一个输入再查一次：说明行与摘要行都不再写。 */
      CHECK(query_enc_support_h264_cqp(
               0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 16u, 0u, 0, &r0) == S_OK);
      CHECK(sink_count("MaxReferenceFramesInDPB=16 is above MaxDPBCapacity=1") == 1);
      CHECK(sink_count("answer=support flags=0x343 validation=0x0 dpb=16") == 1);
   }

   /* DPB 不掩盖别的判定：子区域方式 4（开发板实测的第 38 类输入）仍置 0x100；
    * 含 B 帧的 GOP 配 DPB 16 仍置 0x800（4096×2304、60 帧/秒另置 0x40）。 */
   {
      struct enc_support_h264 r;

      CHECK(query_enc_support_h264_cqp(
               0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
               4u, 16u, sizeof r.slices, 1, &r) == S_OK);
      CHECK((unsigned)r.d.ValidationFlags ==
            D3D12_VIDEO_ENC_VALID_SUBREGION_MODE);
      CHECK((unsigned)r.d.SupportFlags == 0u);
      CHECK(query_enc_support_h264_cqp(
               0u, 4u, 2u, 0u, 0u, 0u, 25u, 25u, 25u, 60u, 1u, 4096u, 2304u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 16u, sizeof r.slices,
               1, &r) == S_OK);
      CHECK((unsigned)r.d.ValidationFlags ==
            (D3D12_VIDEO_ENC_VALID_GOP | D3D12_VIDEO_ENC_VALID_RC_CONFIG));
      CHECK((unsigned)r.d.SupportFlags == 0u);
   }

   /* HEVC：上游在每一次综合查询里填 15（由上游源码推出），支持结论与填 1 相同；
    * 1920×1080 的建议级别 DPB 15 为 5（枚举 7，DPB 15 加当前帧需要 maxDpbSize
    * 16，样本数不超过 MaxLumaPs 的四分之一才行），DPB 1 为 4（枚举 5）。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 h15, h1;
      D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 lvl15;
      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 lim15;

      CHECK(query_enc_support_hevc_dpb(1920u, 1080u, 15u, &h15) == S_OK);
      lvl15 = *h15.SuggestedLevel.pHEVCLevelSetting;
      lim15 = *h15.pResolutionDependentSupport;
      CHECK(query_enc_support_hevc(1920u, 1080u, &h1) == S_OK);
      CHECK((unsigned)h15.ValidationFlags == 0u);
      CHECK((unsigned)h15.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      CHECK(h15.ValidationFlags == h1.ValidationFlags);
      CHECK(h15.SupportFlags == h1.SupportFlags);
      CHECK(*h15.SuggestedProfile.pHEVCProfile ==
            *h1.SuggestedProfile.pHEVCProfile);
      CHECK((unsigned)lvl15.Level == (unsigned)VENC_D3D12_HEVC_LEVEL_5);
      CHECK((unsigned)h1.SuggestedLevel.pHEVCLevelSetting->Level ==
            (unsigned)VENC_D3D12_HEVC_LEVEL_4);
      CHECK(lvl15.Tier == h1.SuggestedLevel.pHEVCLevelSetting->Tier);
      CHECK(memcmp(&lim15, h1.pResolutionDependentSupport, sizeof lim15) == 0);
      CHECK(sink_contains(
         "Type=41: MaxReferenceFramesInDPB=15 is above MaxDPBCapacity=1"));
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 8d. H.264 长期参考开关 VideoEncodeH264Ltr 对能力与 DPB 说明的影响 ------ */

static void
case_encode_h264_ltr(void)
{
   D3D12DDICAPS_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_DATA_0080_2 pcs;
   D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_H264_0080_2 pcs_h264;
   D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_HEVC_0080_2 pcs_hevc;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 h264p;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 hevcp;
   struct enc_support_h264 r;
   D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 hdpb;

   /* 纯规则函数核对：关时两标准皆 0/1；开时仅 H.264 为 1/2，HEVC 仍 0/1。 */
   CHECK(d3d12_video_enc_rule_max_ltr_refs(0, 0) == 0u);
   CHECK(d3d12_video_enc_rule_max_dpb_capacity(0, 0) == 1u);
   CHECK(d3d12_video_enc_rule_max_ltr_refs(0, 1) == 1u);
   CHECK(d3d12_video_enc_rule_max_dpb_capacity(0, 1) == 2u);
   CHECK(d3d12_video_enc_rule_max_ltr_refs(1, 0) == 0u);
   CHECK(d3d12_video_enc_rule_max_dpb_capacity(1, 0) == 1u);
   CHECK(d3d12_video_enc_rule_max_ltr_refs(1, 1) == 0u);
   CHECK(d3d12_video_enc_rule_max_dpb_capacity(1, 1) == 1u);

   /* 开关判定：缺省开，只有读到非 1 的 REG_DWORD 才关，读不到（没有这个值、类型
    * 不对、通道缺失、调用失败）都按开。 */
   CHECK(d3d12_video_h264_ltr_switch_on(D3D12_VIDEO_SWITCH_ON, 1u) == 1);
   CHECK(d3d12_video_h264_ltr_switch_on(D3D12_VIDEO_SWITCH_OFF_VALUE, 0u) == 0);
   CHECK(d3d12_video_h264_ltr_switch_on(D3D12_VIDEO_SWITCH_OFF_VALUE, 2u) == 0);
   CHECK(d3d12_video_h264_ltr_switch_on(D3D12_VIDEO_SWITCH_MISSING, 0u) == 1);
   CHECK(d3d12_video_h264_ltr_switch_on(D3D12_VIDEO_SWITCH_WRONG_TYPE, 0u) == 1);
   CHECK(d3d12_video_h264_ltr_switch_on(D3D12_VIDEO_SWITCH_NO_CALLBACK, 0u) == 1);
   CHECK(d3d12_video_h264_ltr_switch_on(D3D12_VIDEO_SWITCH_CALL_FAILED, 0u) == 1);

   d3d12_video_facts_set_test_video_caps_env("1");
   d3d12_video_caps_set_test_implemented(-1, -1, -1);

   /* 1. 开关未设：H.264 报 MaxLongTermReferences=1、MaxDPBCapacity=2（缺省开，Edge
    *    158 的初始化门槛）。 */
   open_case_adapter_ltr(&node_cases[0], &sw_combos[3], 0, 0, 0);
   memset(&pcs, 0, sizeof pcs);
   memset(&pcs_h264, 0, sizeof pcs_h264);
   pcs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&pcs.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   pcs.PictureSupport.DataSize = sizeof pcs_h264;
   pcs.PictureSupport.pH264Support = &pcs_h264;
   CHECK(query_type(
            D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
            &pcs, sizeof pcs) == S_OK);
   CHECK(pcs.IsSupported == TRUE);
   CHECK(pcs_h264.MaxL0ReferencesForP == 1u);
   CHECK(pcs_h264.MaxLongTermReferences == 1u);
   CHECK(pcs_h264.MaxDPBCapacity == 2u);
   CHECK(sink_contains("dpb=2 ltr=1"));

   /* 2. 开关显式设为 0、设为 2：H.264 报 MaxLongTermReferences=0、MaxDPBCapacity=1。 */
   for (int mode = 0; mode < 2; ++mode) {
      if (mode == 0)
         open_case_adapter_ltr(&node_cases[0], &sw_combos[3], 1, 1, 0);
      else
         open_case_adapter_ltr(&node_cases[0], &sw_combos[3], 1, 1, 2);

      memset(&pcs, 0, sizeof pcs);
      memset(&pcs_h264, 0, sizeof pcs_h264);
      pcs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&pcs.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
      pcs.PictureSupport.DataSize = sizeof pcs_h264;
      pcs.PictureSupport.pH264Support = &pcs_h264;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
               &pcs, sizeof pcs) == S_OK);
      CHECK(pcs.IsSupported == TRUE);
      CHECK(pcs_h264.MaxL0ReferencesForP == 1u);
      CHECK(pcs_h264.MaxLongTermReferences == 0u);
      CHECK(pcs_h264.MaxDPBCapacity == 1u);
      CHECK(sink_contains("dpb=1 ltr=0"));
   }

   /* 3. 开关为 1：仅 H.264 报 MaxLongTermReferences=1、MaxDPBCapacity=2；HEVC 不变。 */
   open_case_adapter_ltr(&node_cases[0], &sw_combos[3], 1, 1, 1);
   memset(&pcs, 0, sizeof pcs);
   memset(&pcs_h264, 0, sizeof pcs_h264);
   pcs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&pcs.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
   pcs.PictureSupport.DataSize = sizeof pcs_h264;
   pcs.PictureSupport.pH264Support = &pcs_h264;
   CHECK(query_type(
            D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
            &pcs, sizeof pcs) == S_OK);
   CHECK(pcs.IsSupported == TRUE);
   CHECK(pcs_h264.MaxL0ReferencesForP == 1u);
   CHECK(pcs_h264.MaxL0ReferencesForB == 0u);
   CHECK(pcs_h264.MaxL1ReferencesForB == 0u);
   CHECK(pcs_h264.MaxLongTermReferences == 1u);
   CHECK(pcs_h264.MaxDPBCapacity == 2u);
   CHECK(sink_contains("dpb=2 ltr=1"));

   /* HEVC 在 VideoEncodeH264Ltr=1 下仍报 ltr=0、dpb=1。 */
   memset(&pcs, 0, sizeof pcs);
   memset(&pcs_hevc, 0, sizeof pcs_hevc);
   pcs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   enc_profile_hevc(&pcs.Profile, &hevcp, VENC_D3D12_HEVC_PROFILE_MAIN);
   pcs.PictureSupport.DataSize = sizeof pcs_hevc;
   pcs.PictureSupport.pHEVCSupport = &pcs_hevc;
   CHECK(query_type(
            D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
            &pcs, sizeof pcs) == S_OK);
   CHECK(pcs.IsSupported == TRUE);
   CHECK(pcs_hevc.MaxLongTermReferences == 0u);
   CHECK(pcs_hevc.MaxDPBCapacity == 1u);

   /* 4. DPB 说明行与 Edge 158 综合查询：
    *    H.264 DPB=2（Edge 158 典型请求：GOP 3000/1、POC2、log2_fn=8、log2_poc=0、
    *    1280×720、30/1）通过且不写 is above MaxDPBCapacity；DPB=3 写 MaxDPBCapacity=2；
    *    HEVC DPB=2 仍写 MaxDPBCapacity=1。 */
   sink_reset();
   CHECK(query_enc_support_h264_cqp(
            0u, 3000u, 1u, 2u, 8u, 0u, 26u, 26u, 26u, 30u, 1u, 1280u, 720u,
            (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 2u, 0u, 1, &r) == S_OK);
   CHECK((unsigned)r.d.ValidationFlags == 0u);
   CHECK((unsigned)r.d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
   CHECK(sink_count("is above MaxDPBCapacity") == 0);

   CHECK(query_enc_support_h264_cqp(
            0u, 3000u, 1u, 2u, 8u, 0u, 26u, 26u, 26u, 30u, 1u, 1280u, 720u,
            (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 3u, 0u, 1, &r) == S_OK);
   CHECK((unsigned)r.d.ValidationFlags == 0u);
   CHECK(sink_contains(
      "Type=45: MaxReferenceFramesInDPB=3 is above MaxDPBCapacity=2"));

   CHECK(query_enc_support_hevc_dpb(1280u, 720u, 2u, &hdpb) == S_OK);
   CHECK((unsigned)hdpb.ValidationFlags == 0u);
   CHECK(sink_contains(
      "Type=41: MaxReferenceFramesInDPB=2 is above MaxDPBCapacity=1"));

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 8c. 建议级别：DPB、分辨率清单逐项、找不到级别、旧版的目标不符位 ------ */

/* 旧版（_0080_2）H.264 综合查询：1920×1080、CQP 30、30/1、配置标志由调用方给，
 * TargetProfile 与 TargetLevel 由调用方给。建议档与建议级别写进 *sug_prof 与
 * *sug_lvl。 */
static HRESULT
query_enc_support_0080_h264(unsigned target_profile, unsigned target_level,
                            unsigned cfg_flags,
                            D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2 *d,
                            D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 *sug_prof,
                            D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 *sug_lvl)
{
   static D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 tprof;
   static D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 tlvl;
   static D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0080_2 cfg;
   static D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 cqp;
   static D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
   static D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 lim;

   memset(d, 0, sizeof *d);
   memset(&cfg, 0, sizeof cfg);
   memset(&cqp, 0, sizeof cqp);
   memset(&lim, 0, sizeof lim);
   d->Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   enc_profile_h264(&d->TargetProfile, &tprof, target_profile);
   enc_level_h264(&d->TargetLevel, &tlvl, target_level);
   d->InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   cfg.ConfigurationFlags =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAGS_0080)cfg_flags;
   d->CodecConfiguration.DataSize = sizeof cfg;
   d->CodecConfiguration.pH264Config = &cfg;
   cqp.ConstantQP_FullIntracodedFrame = 30u;
   cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = 30u;
   cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = 30u;
   d->RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
   d->RateControl.ConfigParams.DataSize = sizeof cqp;
   d->RateControl.ConfigParams.pConfiguration_CQP = &cqp;
   d->RateControl.TargetFrameRate.Numerator = 30u;
   d->RateControl.TargetFrameRate.Denominator = 1u;
   d->IntraRefresh = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   d->SubregionFrameEncoding =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
   res.Width = 1920u;
   res.Height = 1080u;
   d->ResolutionsListCount = 1u;
   d->pResolutionList = &res;
   *sug_prof = (D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080)0x7Fu;
   *sug_lvl = (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)0x7Fu;
   d->SuggestedProfile.DataSize = sizeof *sug_prof;
   d->SuggestedProfile.pH264Profile = sug_prof;
   d->SuggestedLevel.DataSize = sizeof *sug_lvl;
   d->SuggestedLevel.pH264LevelSetting = sug_lvl;
   d->pResolutionDependentSupport = &lim;
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, d,
                     sizeof *d);
}

/* 建议级别。期望值按 ITU-T H.264 表 A-1 与 A.3.1、H.265 表 A.8 与 A.4.2 算出，
 * 枚举值按 d3d12video.h 的 D3D12_VIDEO_ENCODER_LEVELS_H264 / _HEVC：
 *  - 级别函数本身：开发板实测的 320×240、30 帧/秒、DPB 16 为 2.2（枚举 7），
 *    DPB 0 为 1.3（枚举 4）；1920×1080、30 帧/秒、DPB 16 为 5.1（枚举 15）；HEVC
 *    1920×1080、30 帧/秒、DPB 15 为 5（枚举 7）；4096×2304、30 帧/秒最低 5.2
 *    （枚举 16），60 帧/秒在本驱动的最高级别 5.2 之内找不到（2,211,840 宏块/秒
 *    超过 2,073,600）；不按帧率限制时 4096×2304 最低 5.1（枚举 15）；1b 只在
 *    level_fits 里可判，min_level 不选它；两张级别表覆盖到 6.2。
 *  - 分辨率清单 {128×720, 64×1080}、30 帧/秒、DPB 0：单独时分别是 1.3 与 2.1，
 *    清单建议取最高需求 2.1（枚举 6）；pResolutionDependentSupport 两项都写，预填
 *    0xCD 不残留。
 *  - 找不到级别：4096×2304、60 帧/秒的 41 号与 45 号都置 0x40、不置
 *    GENERAL_SUPPORT_OK，写一行带尺寸、帧率、码率与 DPB 的原因；30 帧/秒对照支持、
 *    建议 5.2。DPB 17 在任何级别都超过 H.264 的 16 帧上限，DPB 不否决支持，建议
 *    最高级别 5.2。
 *  - 旧版 41 号（_0080_2）：1920×1080、30 帧/秒，TargetLevel 1.0 时建议 4（枚举
 *    11）并置 0x400、不置 GENERAL_SUPPORT_OK；TargetLevel 4 与 5.2 时建议值就是
 *    TargetLevel，没有 0x400；TargetProfile MAIN 却请求自适应 8×8 变换时建议 HIGH，
 *    置 0x10 与 0x400。 */
static void
case_encode_level(void)
{
   d3d12_video_facts_set_test_video_caps_env("1");
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   open_case_adapter(&node_cases[0], &sw_combos[3]);

   /* 级别函数本身。 */
   {
      const unsigned h264 = D3D12_VIDEO_ENC_CODEC_H264;
      const unsigned hevc = D3D12_VIDEO_ENC_CODEC_HEVC;
      const unsigned main264 = (unsigned)VENC_D3D12_H264_PROFILE_MAIN;
      const unsigned main265 = (unsigned)VENC_D3D12_HEVC_PROFILE_MAIN;
      struct d3d12_video_enc_level_need n;
      unsigned lvl;

      memset(&n, 0, sizeof n);
      n.width = 320u;
      n.height = 240u;
      n.fps_num = 30u;
      n.fps_den = 1u;
      n.dpb_frames = 16u;
      CHECK(d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_H264_LEVEL_22);
      n.dpb_frames = 0u;
      CHECK(d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_H264_LEVEL_13);

      n.width = 1920u;
      n.height = 1080u;
      n.dpb_frames = 16u;
      CHECK(d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_H264_LEVEL_51);
      n.dpb_frames = 15u;
      CHECK(d3d12_video_enc_rule_min_level(hevc, main265, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_HEVC_LEVEL_5);

      /* 4096×2304：30 帧/秒最低 5.2；1.0 容纳不下、5.2 容纳得下。 */
      n.width = 4096u;
      n.height = 2304u;
      n.dpb_frames = 0u;
      CHECK(d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_H264_LEVEL_52);
      CHECK(!d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_1, &n));
      CHECK(d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_52, &n));
      /* 60 帧/秒：找不到，不写出参。 */
      n.fps_num = 60u;
      lvl = 0xABu;
      CHECK(!d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl));
      CHECK(lvl == 0xABu);
      /* 不按帧率限制：只核帧大小与边长，5.1 的 MaxFS 已够。 */
      n.fps_num = 0u;
      n.fps_den = 0u;
      CHECK(d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_H264_LEVEL_51);

      /* 1b：176×144、15 帧/秒、100 kbit/s。1.0 的码率上限 64 kbit/s 不够，1b 的
       * 128 kbit/s 够；min_level 跳过 1b，选 1.1。 */
      n.width = 176u;
      n.height = 144u;
      n.fps_num = 15u;
      n.fps_den = 1u;
      n.bit_rate = 100000u;
      CHECK(!d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_1, &n));
      CHECK(d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_1B, &n));
      CHECK(d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_H264_LEVEL_11);

      /* DPB 17 超过 H.264 的 16 帧上限，任何级别都不行。 */
      n.bit_rate = 0u;
      n.dpb_frames = 17u;
      CHECK(!d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl));

      /* 两张表覆盖到 6.2：H.264 枚举 19、HEVC 枚举 12 可判，再往上不容纳。 */
      memset(&n, 0, sizeof n);
      n.width = 1920u;
      n.height = 1080u;
      CHECK(d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_62, &n));
      CHECK(!d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_62 + 1u, &n));
      CHECK(d3d12_video_enc_rule_level_fits(
         hevc, main265, (unsigned)VENC_D3D12_HEVC_LEVEL_62, &n));
      CHECK(!d3d12_video_enc_rule_level_fits(
         hevc, main265, (unsigned)VENC_D3D12_HEVC_LEVEL_62 + 1u, &n));
      /* 尺寸为 0 与未知编码标准不容纳。 */
      n.width = 0u;
      CHECK(!d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_52, &n));
      n.width = 1920u;
      CHECK(!d3d12_video_enc_rule_level_fits(2u, 0u, 0u, &n));
      CHECK(!d3d12_video_enc_rule_min_level(2u, 0u, &n, &lvl));
   }

   /* 分辨率清单 {128×720, 64×1080}：逐项求级别取最高，两项限制都写。 */
   {
      static const D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080
         list[2] = { { 128u, 720u }, { 64u, 1080u } };
      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 lim[2];
      struct enc_support_h264 b;
      int support1;

      for (support1 = 0; support1 <= 1; ++support1) {
         unsigned i;

         /* 单独查 128×720：1.3。 */
         CHECK(query_enc_support_h264_cqp(
                  0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 128u, 720u,
                  (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 0u, 0u, support1,
                  &b) == S_OK);
         CHECK((unsigned)b.lvl == (unsigned)VENC_D3D12_H264_LEVEL_13);
         /* 两项清单：同一个结构直接再查（回答不改入参），只换清单与输出数组，
          * 输出数组预填 0xCD。 */
         memset(lim, 0xCD, sizeof lim);
         b.d.ResolutionsListCount = 2u;
         b.d.pResolutionList = list;
         b.d.pResolutionDependentSupport = lim;
         b.lvl = (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)0x7Fu;
         CHECK(send_enc_support_h264(&b, 0u, support1) == S_OK);
         CHECK((unsigned)b.d.ValidationFlags == 0u);
         CHECK((unsigned)b.d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
         CHECK((unsigned)b.lvl == (unsigned)VENC_D3D12_H264_LEVEL_21);
         CHECK(b.d.pResolutionDependentSupport == lim);
         for (i = 0; i < 2u; ++i) {
            CHECK(lim[i].MaxSubregionsNumber == 1u);
            CHECK(lim[i].MaxIntraRefreshFrameDuration == 0u);
            CHECK(lim[i].SubregionBlockPixelsSize ==
                  D3D12_VIDEO_ENC_SUBREGION_BLOCK_H264);
            CHECK(lim[i].QPMapRegionPixelsSize ==
                  D3D12_VIDEO_ENC_QPMAP_REGION_H264);
         }
      }
   }

   /* 找不到级别：4096×2304、60 帧/秒；30 帧/秒对照；DPB 17 不否决支持。 */
   {
      struct enc_support_h264 b;
      int support1;

      sink_reset();
      for (support1 = 0; support1 <= 1; ++support1) {
         CHECK(query_enc_support_h264_cqp(
                  0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 60u, 1u, 4096u, 2304u,
                  (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 0u, 0u, support1,
                  &b) == S_OK);
         CHECK((unsigned)b.d.ValidationFlags == D3D12_VIDEO_ENC_VALID_RC_CONFIG);
         CHECK((unsigned)b.d.SupportFlags == 0u);

         CHECK(query_enc_support_h264_cqp(
                  0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 4096u, 2304u,
                  (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 0u, 0u, support1,
                  &b) == S_OK);
         CHECK((unsigned)b.d.ValidationFlags == 0u);
         CHECK((unsigned)b.d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
         CHECK((unsigned)b.lvl == (unsigned)VENC_D3D12_H264_LEVEL_52);

         CHECK(query_enc_support_h264_cqp(
                  0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u, 320u, 240u,
                  (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 17u, 0u, support1,
                  &b) == S_OK);
         CHECK((unsigned)b.d.ValidationFlags == 0u);
         CHECK((unsigned)b.d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
         CHECK((unsigned)b.lvl == (unsigned)VENC_D3D12_H264_LEVEL_52);
      }
      CHECK(sink_contains("Type=41: encode query not supported (level-for-rate) "
                          "no level "
                          "up to 16 fits Resolution=4096x2304 FrameRate=60/1 "
                          "BitRate=0 DPB=0"));
      CHECK(sink_contains("Type=45: encode query not supported (level-for-rate) "
                          "no level "
                          "up to 16 fits Resolution=4096x2304 FrameRate=60/1 "
                          "BitRate=0 DPB=0"));
      CHECK(sink_count("encode query not supported (level-for-rate)") == 2);
   }

   /* 旧版 41 号的目标不符位 0x400。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2 d;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 sp;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 sl;
      const unsigned main264 = (unsigned)VENC_D3D12_H264_PROFILE_MAIN;

      sink_reset();
      CHECK(query_enc_support_0080_h264(main264,
                                        (unsigned)VENC_D3D12_H264_LEVEL_1, 0u,
                                        &d, &sp, &sl) == S_OK);
      CHECK((unsigned)sl == (unsigned)VENC_D3D12_H264_LEVEL_4);
      CHECK((unsigned)sp == main264);
      CHECK((unsigned)d.ValidationFlags ==
            (unsigned)D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAG_0080_SUGGESTED_TARGET_PROFILE_OR_LEVEL_MISMATCH);
      CHECK((unsigned)d.SupportFlags == 0u);
      CHECK(sink_contains("Type=41: encode query not supported "
                          "(target-profile-or-level) TargetProfile=0 "
                          "SuggestedProfile=0 TargetLevel=0 SuggestedLevel=11"));

      CHECK(query_enc_support_0080_h264(main264,
                                        (unsigned)VENC_D3D12_H264_LEVEL_4, 0u,
                                        &d, &sp, &sl) == S_OK);
      CHECK((unsigned)sl == (unsigned)VENC_D3D12_H264_LEVEL_4);
      CHECK((unsigned)d.ValidationFlags == 0u);
      CHECK((unsigned)d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0080);

      CHECK(query_enc_support_0080_h264(main264, ENC_LVL_TEST_H264_MAX, 0u,
                                        &d, &sp, &sl) == S_OK);
      CHECK((unsigned)sl == (unsigned)ENC_LVL_TEST_H264_MAX);
      CHECK((unsigned)d.ValidationFlags == 0u);
      CHECK((unsigned)d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0080);

      CHECK(query_enc_support_0080_h264(
               main264, (unsigned)VENC_D3D12_H264_LEVEL_4,
               (unsigned)(VENC_D3D12_H264_FLAG_CABAC_ENCODING |
                          VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM),
               &d, &sp, &sl) == S_OK);
      CHECK((unsigned)sp == (unsigned)VENC_D3D12_H264_PROFILE_HIGH);
      CHECK((unsigned)d.ValidationFlags ==
            (D3D12_VIDEO_ENC_VALID_CONFIG |
             D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH));
      CHECK((unsigned)d.SupportFlags == 0u);
   }

   /* 旧版 41 号的 TargetLevel 1b：176×144、15 帧/秒、CBR 100 kbit/s。1.0 的码率
    * 上限 64 kbit/s 不够，1b 的 128 kbit/s 够；最低级别（跳过 1b）是 1.1，但 1b
    * 本身容纳得下，按级别逐项判定，不按枚举序号比大小：不置 0x400、报支持、
    * 建议级别就是 1b。TargetLevel 1.0 对照：置 0x400，建议 1.1。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2 d;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 sp;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 sl;
      static D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 qcif;
      static D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 cbr;
      static const unsigned targets[2] = {
         (unsigned)VENC_D3D12_H264_LEVEL_1B, (unsigned)VENC_D3D12_H264_LEVEL_1
      };
      unsigned t;

      for (t = 0; t < 2u; ++t) {
         CHECK(query_enc_support_0080_h264(
                  (unsigned)VENC_D3D12_H264_PROFILE_MAIN, targets[t], 0u, &d,
                  &sp, &sl) == S_OK);
         qcif.Width = 176u;
         qcif.Height = 144u;
         memset(&cbr, 0, sizeof cbr);
         cbr.TargetBitRate = 100000u;
         d.pResolutionList = &qcif;
         d.RateControl.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
         d.RateControl.ConfigParams.DataSize = sizeof cbr;
         d.RateControl.ConfigParams.pConfiguration_CBR = &cbr;
         d.RateControl.TargetFrameRate.Numerator = 15u;
         d.RateControl.TargetFrameRate.Denominator = 1u;
         sl = (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)0x7Fu;
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, &d,
                          sizeof d) == S_OK);
         if (t == 0u) {
            CHECK((unsigned)d.ValidationFlags == 0u);
            CHECK((unsigned)d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0080);
            CHECK((unsigned)sl == (unsigned)VENC_D3D12_H264_LEVEL_1B);
         } else {
            CHECK((unsigned)d.ValidationFlags ==
                  D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH);
            CHECK((unsigned)d.SupportFlags == 0u);
            CHECK((unsigned)sl == (unsigned)VENC_D3D12_H264_LEVEL_11);
         }
      }
   }

   /* 帧率上限 fR（H.264 附录 A.3：5.2 及以下的帧为 1/172 秒，6～6.2 为 1/300 秒；
    * HEVC Main tier 为 1/300 秒）：
    *  - H.264 320×240：172 帧/秒最低 3.1（300 宏块 × 172 = 51,600 宏块/秒，3 的
    *    40,500 不够）；173 帧/秒在 5.2 及以下都不容纳，6 容纳；240 帧/秒同样只有
    *    6～6.2 容纳，本驱动最高 5.2，求不出；综合查询置 0x40、写 level-for-rate。
    *  - HEVC 320×240：300 帧/秒最低 3.1（76,800 × 300 = 23,040,000 样本/秒，3 的
    *    16,588,800 不够）；301 帧/秒任何级别都不容纳。
    *  - TargetLevel 不合法（0x4，原因 level）与求不出级别（0x40，原因
    *    level-for-rate）短词不同，先后两次查询的两行都写出。 */
   {
      const unsigned h264 = D3D12_VIDEO_ENC_CODEC_H264;
      const unsigned hevc = D3D12_VIDEO_ENC_CODEC_HEVC;
      const unsigned main264 = (unsigned)VENC_D3D12_H264_PROFILE_MAIN;
      const unsigned main265 = (unsigned)VENC_D3D12_HEVC_PROFILE_MAIN;
      struct d3d12_video_enc_level_need n;
      struct enc_support_h264 b;
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2 d;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 sp;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 sl;
      unsigned lvl = 0u;

      memset(&n, 0, sizeof n);
      n.width = 320u;
      n.height = 240u;
      n.fps_num = 172u;
      n.fps_den = 1u;
      CHECK(d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_H264_LEVEL_31);
      n.fps_num = 173u;
      CHECK(!d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_52, &n));
      CHECK(d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_6, &n));
      n.fps_num = 240u;
      lvl = 0xABu;
      CHECK(!d3d12_video_enc_rule_min_level(h264, main264, &n, &lvl));
      CHECK(lvl == 0xABu);
      CHECK(d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_6, &n));
      /* 分数帧率：344/2 = 172 帧/秒容纳，345/2 不容纳。 */
      n.fps_num = 344u;
      n.fps_den = 2u;
      CHECK(d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_52, &n));
      n.fps_num = 345u;
      CHECK(!d3d12_video_enc_rule_level_fits(
         h264, main264, (unsigned)VENC_D3D12_H264_LEVEL_52, &n));

      n.fps_num = 300u;
      n.fps_den = 1u;
      CHECK(d3d12_video_enc_rule_min_level(hevc, main265, &n, &lvl) &&
            lvl == (unsigned)VENC_D3D12_HEVC_LEVEL_31);
      n.fps_num = 301u;
      CHECK(!d3d12_video_enc_rule_level_fits(
         hevc, main265, (unsigned)VENC_D3D12_HEVC_LEVEL_62, &n));
      CHECK(!d3d12_video_enc_rule_min_level(hevc, main265, &n, &lvl));

      /* 综合查询：H.264 320×240、CQP、240 帧/秒，41 与 45 号都置 0x40。 */
      sink_reset();
      for (int support1 = 0; support1 <= 1; ++support1) {
         CHECK(query_enc_support_h264_cqp(
                  0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 240u, 1u, 320u, 240u,
                  (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 0u, 0u, support1,
                  &b) == S_OK);
         CHECK((unsigned)b.d.ValidationFlags == D3D12_VIDEO_ENC_VALID_RC_CONFIG);
         CHECK((unsigned)b.d.SupportFlags == 0u);
      }
      CHECK(sink_contains("Type=41: encode query not supported (level-for-rate) "
                          "no level up to 16 fits Resolution=320x240 "
                          "FrameRate=240/1 BitRate=0 DPB=0"));

      /* 两种原因先后出现：TargetLevel 6.0（枚举 17）超出第 32 类范围置 0x4；
       * 再查 4096×2304、60 帧/秒求不出级别。两行都在。 */
      sink_reset();
      CHECK(query_enc_support_0080_h264(main264, 17u, 0u, &d, &sp, &sl) ==
            S_OK);
      CHECK(((unsigned)d.ValidationFlags & D3D12_VIDEO_ENC_VALID_LEVEL) != 0u);
      CHECK(query_enc_support_h264_cqp(
               0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 60u, 1u, 4096u, 2304u,
               (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 0u, 0u, 0, &b) ==
            S_OK);
      CHECK((unsigned)b.d.ValidationFlags == D3D12_VIDEO_ENC_VALID_RC_CONFIG);
      CHECK(sink_contains("Type=41: encode query not supported (level) Codec=0 "
                          "Level=17 Tier=0"));
      CHECK(sink_contains("Type=41: encode query not supported (level-for-rate) "
                          "no level up to 16 fits Resolution=4096x2304"));
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 8d. 查询结构的入参：Level 核对、比例项数、回答只写出参 ---------------- */

/* 一类结构的入参与出参分界（WDK 头 d3d12umddi.h 的 input / output 标注）：从
 * first_out 字节起到结构末尾是出参，之前都是入参。 */
struct caps_inout_case {
   D3D12DDICAPS_TYPE_VIDEO_0020 type;
   UINT size;
   size_t first_out;
};

#define INOUT(t, s, f) { t, (UINT)sizeof(s), offsetof(s, f) }

/* 回答不解引用指针的 23 种结构（入参里带指针、回答要经指针读写的类在
 * case_encode_query_inputs 里逐类核对；第 9 类 _0072 的 pInputStreams 是入参
 * 指针，回答不解引用，填 0x5A 也仍然回答）。 */
static const struct caps_inout_case inout_cases[] = {
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_SUPPORT,
         D3D12DDI_VIDEO_DECODE_SUPPORT_DATA_0020, SupportFlags),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0020_DECODE_CONVERSION_SUPPORT,
         D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_DATA_0032, SupportFlags),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0032_DECODER_HEAP_SIZE,
         D3D12DDI_VIDEO_DECODER_HEAP_SIZE_DATA_0072, MemoryPoolL0Size),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_PROFILE_COUNT,
         D3D12DDI_VIDEO_DECODE_PROFILE_COUNT_DATA_0032, ProfileCount),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_FORMAT_COUNT,
         D3D12DDI_VIDEO_DECODE_FORMAT_COUNT_DATA_0032, FormatCount),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0032_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT,
         D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_SCHEME_COUNT_DATA_0032,
         BitstreamEncryptionSchemeCount),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0040_DECODE_HISTOGRAM,
         D3D12DDI_VIDEO_DECODE_HISTOGRAM_DATA_0041, Components),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0072_DECODE_PROTECTED_RESOURCES,
         D3D12DDI_VIDEO_DECODE_PROTECTED_RESOURCES_DATA_0072, SupportFlags),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_SUPPORT,
         D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032, SupportFlags),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_MAX_INPUT_STREAMS,
         D3D12DDI_VIDEO_PROCESS_MAX_INPUT_STREAMS_DATA_0020, MaxInputStreams),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO,
         D3D12DDI_VIDEO_PROCESS_REFERENCE_INFO_DATA_0020, PastFrames),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE,
         D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072, MemoryPoolL0Size),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0072_PROCESS_PROTECTED_RESOURCES,
         D3D12DDI_VIDEO_PROCESS_PROTECTED_RESOURCES_DATA_0072, SupportFlags),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR,
         D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0053, BlockSizeFlags),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR,
         D3D12DDI_VIDEO_MOTION_ESTIMATOR_DATA_0060, BlockSizeFlags),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR_SIZE,
         D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0053,
         MotionEstimatorMemoryPoolL0Size),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0053_MOTION_ESTIMATOR_SIZE,
         D3D12DDI_VIDEO_MOTION_ESTIMATOR_SIZE_DATA_0060,
         MotionEstimatorMemoryPoolL0Size),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0072_MOTION_ESTIMATOR_PROTECTED_RESOURCES,
         D3D12DDI_VIDEO_MOTION_ESTIMATOR_PROTECTED_RESOURCES_DATA_0072,
         SupportFlags),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0063_EXTENSION_COMMAND_COUNT,
         D3D12DDI_VIDEO_EXTENSION_COMMAND_COUNT_DATA_0063, CommandCount),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0053_FEATURE_AREA_SUPPORT,
         D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053, VideoDecodeSupport),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC,
         D3D12DDICAPS_VIDEO_ENCODER_CODEC_DATA_0080, IsSupported),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT,
         D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT_DATA_0080_2,
         ResolutionRatiosCount),
   INOUT(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RATE_CONTROL_MODE,
         D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_MODE_DATA_0080, IsSupported),
};

/* 一类回答只写出参：入参填 0x5A（第一个 UINT 是 NodeIndex 或 NodeMask，置 0），
 * 查询后入参逐字节不变；出参区逐个 4 字节字核对都被写过：出参区先预填 0x5A 查
 * 一次、再预填 0xA5 查一次，两次同一个字取值相同才算写过（没写的字分别留着两种
 * 预填值）。这 23 种结构的出参都是 4 或 8 字节的字段，出参区从 first_out 起连续、
 * 没有补齐字节，长度是 4 的倍数。同一结构直接再查一次，回答逐字节相同。 */
static void
check_inputs_kept(const struct caps_inout_case *c)
{
   static unsigned char buf[1024], before[1024], first[1024];
   size_t off;

   CHECK(c->size <= sizeof buf && c->first_out < c->size);
   CHECK(c->first_out % 4u == 0u && (c->size - c->first_out) % 4u == 0u);
   memset(buf, 0x5A, c->size);
   memset(buf, 0, sizeof(UINT));
   memcpy(before, buf, c->size);
   CHECK(query_type(c->type, buf, c->size) == S_OK);
   if (memcmp(buf, before, c->first_out) != 0) {
      fprintf(stderr, "FAIL Type=%u DataSize=%u: an input field changed\n",
              (unsigned)c->type, (unsigned)c->size);
      fails++;
   }
   memcpy(first, buf, c->size);
   memset(buf + c->first_out, 0xA5, c->size - c->first_out);
   CHECK(query_type(c->type, buf, c->size) == S_OK);
   for (off = c->first_out; off < c->size; off += 4u) {
      if (memcmp(buf + off, first + off, 4u) != 0) {
         fprintf(stderr,
                 "FAIL Type=%u DataSize=%u: output bytes %u..%u not written\n",
                 (unsigned)c->type, (unsigned)c->size, (unsigned)off,
                 (unsigned)off + 3u);
         fails++;
      }
   }
   memcpy(first, buf, c->size);
   CHECK(query_type(c->type, buf, c->size) == S_OK);
   if (memcmp(buf, first, c->size) != 0) {
      fprintf(stderr, "FAIL Type=%u DataSize=%u: a repeated query differs\n",
              (unsigned)c->type, (unsigned)c->size);
      fails++;
   }
}

/* 查询结构的入参与出参：
 *  - 第 34 类核比例项数：第 33 类答 0 项，第 34 类收到 ResolutionRatiosCount=1 时回
 *    E_INVALIDARG，结构与预填 0xCD 的比例数组都不变；开发板实测的输入（项数 0、
 *    指针为空）仍然支持。
 *  - 第 37、38 类读取并核对 Level：H.264 级别枚举 17（6.0）与 HEVC 枚举 11（6.1）
 *    超出第 32 类回答的范围，NONE 与 FULL_FRAME 都不支持；H.264 枚举 14（5.0）与
 *    HEVC 枚举 7（5）照旧支持；Level 描述的 DataSize 不符时不支持。
 *  - 回答只写出参：入参里没有指针的各类按 check_inputs_kept 核对；第 32、37、38、
 *    40～45 类各用同一结构直接再查，第二次仍按原 Profile 与 Level 判定，描述的
 *    指针与 DataSize 不变。第 38 类按开发板实测的次序（SubregionMode 4、3、2、1，
 *    日志 "Type=38 ... SubregionMode=4" 之后连查四次；Level 取第 32 类回答的最高
 *    级别，与上游 mesa 的 d3d12_video_encode_supported_slice_structures 相同）连
 *    查后回退 FULL_FRAME；HEVC 第 40 类按上游 mesa 的六组配置连试同一结构，再试
 *    编码库收的一组得到支持。 */
static void
case_encode_query_inputs(void)
{
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 h264p;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 hevcp;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 h264l;
   D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 hevcl;
   unsigned i;

   d3d12_video_facts_set_test_video_caps_env("1");
   d3d12_video_caps_set_test_implemented(-1, -1, -1);

   /* 入参里没有指针的各类：编码两种都开与解码两种都开各一遍。 */
   open_case_adapter(&node_cases[0], &sw_dec_both);
   for (i = 0; i < sizeof(inout_cases) / sizeof(inout_cases[0]); ++i)
      check_inputs_kept(&inout_cases[i]);
   open_case_adapter(&node_cases[0], &sw_combos[3]);
   for (i = 0; i < sizeof(inout_cases) / sizeof(inout_cases[0]); ++i)
      check_inputs_kept(&inout_cases[i]);

   /* 第 34 类的比例项数。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT_DATA_0080_2 rc;
      D3D12DDICAPS_VIDEO_ENCODER_OUTPUT_RESOLUTION_DATA_0080_2 ores, before;
      D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_RATIO_DESC_0080 ratios[2];
      unsigned char cd[sizeof ratios];

      memset(&rc, 0, sizeof rc);
      rc.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION_RATIOS_COUNT,
               &rc, sizeof rc) == S_OK);
      CHECK(rc.ResolutionRatiosCount == 0u);

      sink_reset();
      memset(ratios, 0xCD, sizeof ratios);
      memset(cd, 0xCD, sizeof cd);
      memset(&ores, 0xCD, sizeof ores);
      ores.NodeIndex = 0;
      ores.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      ores.ResolutionRatiosCount = 1u;
      ores.pResolutionRatios = ratios;
      memcpy(&before, &ores, sizeof ores);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION,
                       &ores, sizeof ores) == E_INVALIDARG);
      CHECK(memcmp(&ores, &before, sizeof ores) == 0);
      CHECK(memcmp(ratios, cd, sizeof ratios) == 0);
      CHECK(sink_contains("Type=34 Codec=0 ResolutionRatiosCount=1, Type 33 "
                          "answers 0 ratios and the two counts must match, "
                          "return E_INVALIDARG"));

      /* 开发板实测：项数 0、指针为空。同一结构直接再查，回答相同、入参不变。 */
      memset(&ores, 0, sizeof ores);
      ores.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION,
                       &ores, sizeof ores) == S_OK);
      CHECK(ores.IsSupported == TRUE);
      CHECK(ores.MaxResolutionSupported.Width == VENC_H264_MAX_WIDTH);
      memcpy(&before, &ores, sizeof ores);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_OUTPUT_RESOLUTION,
                       &ores, sizeof ores) == S_OK);
      CHECK(memcmp(&ores, &before, sizeof ores) == 0);
   }

   /* 第 37、38 类的 Level。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_INTRA_REFRESH_MODE_DATA_0080_2 irm;
      D3D12DDICAPS_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_DATA_0080_2 srm;

      sink_reset();
      memset(&irm, 0, sizeof irm);
      irm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&irm.Profile, &h264p, VENC_D3D12_H264_PROFILE_MAIN);
      enc_level_h264(&irm.Level, &h264l, 17u /* 6.0 */);
      irm.IntraRefreshMode = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
      memset(&srm, 0, sizeof srm);
      srm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      srm.Profile = irm.Profile;
      srm.Level = irm.Level;
      srm.SubregionMode =
         D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                       &irm, sizeof irm) == S_OK);
      CHECK(irm.IsSupported == FALSE);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
               &srm, sizeof srm) == S_OK);
      CHECK(srm.IsSupported == FALSE);
      CHECK(sink_contains("Type=37: encode query not supported (level) Codec=0 "
                          "Level=17 Tier=0, the supported range is 0..16 "
                          "(Type 32)"));
      CHECK(sink_contains("Type=38: encode query not supported (level) Codec=0 "
                          "Level=17 Tier=0"));
      /* 同一结构只改 level 的取值：5.0（枚举 14）照旧支持。 */
      h264l = (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)14u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                       &irm, sizeof irm) == S_OK);
      CHECK(irm.IsSupported == TRUE);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
               &srm, sizeof srm) == S_OK);
      CHECK(srm.IsSupported == TRUE);
      /* 最高级别 5.2（枚举 16）支持，模式不支持时仍按模式拒绝。 */
      h264l = ENC_LVL_TEST_H264_MAX;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                       &irm, sizeof irm) == S_OK);
      CHECK(irm.IsSupported == TRUE);
      irm.IntraRefreshMode =
         D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_ROW_BASED_0080;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                       &irm, sizeof irm) == S_OK);
      CHECK(irm.IsSupported == FALSE);
      irm.IntraRefreshMode = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
      /* Level 描述的 DataSize 不符：不支持，原因行写出描述。 */
      irm.Level.DataSize = 0u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                       &irm, sizeof irm) == S_OK);
      CHECK(irm.IsSupported == FALSE);
      srm.Level.pH264LevelSetting = NULL;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
               &srm, sizeof srm) == S_OK);
      CHECK(srm.IsSupported == FALSE);
      /* 描述读不出与取值超出范围是两种原因，短词分开，前面 Level=17 的行不吞
       * 这两行。 */
      CHECK(sink_contains("Type=37: encode query not supported (level-desc) "
                          "Codec=0 Level desc invalid (DataSize=0 "
                          "pointer=non-NULL)"));
      CHECK(sink_contains("Type=38: encode query not supported (level-desc) "
                          "Codec=0 Level desc invalid (DataSize=4 "
                          "pointer=NULL)"));

      /* HEVC：枚举 11（6.1）不支持，枚举 7（5）支持。 */
      sink_reset();
      memset(&irm, 0, sizeof irm);
      irm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
      enc_profile_hevc(&irm.Profile, &hevcp, VENC_D3D12_HEVC_PROFILE_MAIN);
      enc_level_hevc(&irm.Level, &hevcl, 11u,
                     (unsigned)D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN);
      irm.IntraRefreshMode = D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
      memset(&srm, 0, sizeof srm);
      srm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
      srm.Profile = irm.Profile;
      srm.Level = irm.Level;
      srm.SubregionMode =
         D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                       &irm, sizeof irm) == S_OK);
      CHECK(irm.IsSupported == FALSE);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
               &srm, sizeof srm) == S_OK);
      CHECK(srm.IsSupported == FALSE);
      CHECK(sink_contains("Type=37: encode query not supported (level) Codec=1 "
                          "Level=11 Tier=0, the supported range is 0..10 "
                          "(Type 32)"));
      hevcl.Level = (D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080)7u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                       &irm, sizeof irm) == S_OK);
      CHECK(irm.IsSupported == TRUE);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
               &srm, sizeof srm) == S_OK);
      CHECK(srm.IsSupported == TRUE);
   }

   /* 第 38 类按开发板实测与上游 mesa 的次序连查同一结构。 */
   {
      static const unsigned modes[4] = { 4u, 3u, 2u, 1u };
      D3D12DDICAPS_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_DATA_0080_2 srm;

      memset(&srm, 0, sizeof srm);
      srm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&srm.Profile, &h264p, VENC_D3D12_H264_PROFILE_MAIN);
      enc_level_h264(&srm.Level, &h264l, ENC_LVL_TEST_H264_MAX);
      for (i = 0; i < 4u; ++i) {
         srm.SubregionMode =
            (D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080)modes[i];
         CHECK(query_type(
                  D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
                  &srm, sizeof srm) == S_OK);
         CHECK(srm.IsSupported == FALSE);
         CHECK(srm.NodeIndex == 0u);
         CHECK(srm.Codec == D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264);
         CHECK(srm.Profile.pH264Profile == &h264p &&
               srm.Profile.DataSize == sizeof h264p);
         CHECK(srm.Level.pH264LevelSetting == &h264l &&
               srm.Level.DataSize == sizeof h264l);
         CHECK((unsigned)srm.SubregionMode == modes[i]);
      }
      srm.SubregionMode =
         D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
               &srm, sizeof srm) == S_OK);
      CHECK(srm.IsSupported == TRUE);
   }

   /* 第 32 类：同一结构连查两次，第二次仍按原 profile 判定。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_PROFILE_LEVEL_DATA_0080_2 pl;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lmin, lmax;

      memset(&pl, 0, sizeof pl);
      pl.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&pl.Profile, &h264p, VENC_D3D12_H264_PROFILE_HIGH);
      enc_level_h264(&pl.MinSupportedLevel, &lmin, 0x7Fu);
      enc_level_h264(&pl.MaxSupportedLevel, &lmax, 0x7Fu);
      for (i = 0; i < 2u; ++i) {
         CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_PROFILE_LEVEL,
                          &pl, sizeof pl) == S_OK);
         CHECK(pl.IsSupported == TRUE);
         CHECK(pl.Profile.pH264Profile == &h264p &&
               pl.Profile.DataSize == sizeof h264p);
         CHECK(pl.MaxSupportedLevel.pH264LevelSetting == &lmax);
         CHECK(lmin == (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)
                          VENC_D3D12_H264_LEVEL_1);
         CHECK(lmax == ENC_LVL_TEST_H264_MAX);
      }
   }

   /* 第 40 类 HEVC：上游 mesa 的六组配置连试同一结构，再试编码库收的一组。 */
   {
      static const struct {
         unsigned min_cu, max_cu, min_tu, max_tu, dinter, dintra;
      } mesa_groups[7] = {
         { 1u, 2u, 0u, 3u, 3u, 3u },
         { 0u, 2u, 0u, 3u, 3u, 3u },
         { 0u, 2u, 0u, 3u, 0u, 0u },
         { 0u, 2u, 0u, 3u, 2u, 2u },
         { 0u, 3u, 0u, 3u, 2u, 2u },
         { 0u, 3u, 0u, 3u, 4u, 4u },
         /* 编码库收的组合：CU 8×8～64×64、TU 4×4～32×32、深度 0/0。 */
         { 0u, 3u, 0u, 3u, 0u, 0u },
      };
      D3D12DDICAPS_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_DATA_0082_0 cfgs;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_SUPPORT_HEVC_0082_0 req;

      memset(&cfgs, 0, sizeof cfgs);
      cfgs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
      enc_profile_hevc(&cfgs.Profile, &hevcp, VENC_D3D12_HEVC_PROFILE_MAIN);
      cfgs.CodecSupportLimits.DataSize = sizeof req;
      cfgs.CodecSupportLimits.pHEVCSupport = &req;
      for (i = 0; i < 7u; ++i) {
         memset(&req, 0, sizeof req);
         req.MinLumaCodingUnitSize =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_CUSIZE_0080)
               mesa_groups[i].min_cu;
         req.MaxLumaCodingUnitSize =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_CUSIZE_0080)
               mesa_groups[i].max_cu;
         req.MinLumaTransformUnitSize =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0)
               mesa_groups[i].min_tu;
         req.MaxLumaTransformUnitSize =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0)
               mesa_groups[i].max_tu;
         req.max_transform_hierarchy_depth_inter = (UCHAR)mesa_groups[i].dinter;
         req.max_transform_hierarchy_depth_intra = (UCHAR)mesa_groups[i].dintra;
         CHECK(query_type(
                  D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_CONFIGURATION_SUPPORT,
                  &cfgs, sizeof cfgs) == S_OK);
         CHECK(cfgs.IsSupported == (i == 6u ? TRUE : FALSE));
         CHECK(cfgs.Codec == D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC);
         CHECK(cfgs.Profile.pHEVCProfile == &hevcp &&
               cfgs.Profile.DataSize == sizeof hevcp);
         CHECK(cfgs.CodecSupportLimits.pHEVCSupport == &req &&
               cfgs.CodecSupportLimits.DataSize == sizeof req);
      }
      CHECK(req.SupportFlags == 0x98u);
   }

   /* 第 41 类（_0083_0 与 _0080_2）、第 45 类：同一结构连查两次，入参与各描述
    * 不变，两次回答相同。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0083_0 d, keep;
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT_DATA_0080_2 d0, keep0;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 sp;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 sl;
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 s1, keep1;
      struct enc_support_h264 b;

      CHECK(query_enc_support_h264((unsigned)VENC_D3D12_RC_CBR, 1920u, 1080u,
                                   2u, &d) == S_OK);
      CHECK((unsigned)d.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      memcpy(&keep, &d, sizeof d);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, &d,
                       sizeof d) == S_OK);
      CHECK(memcmp(&d, &keep, sizeof d) == 0);

      CHECK(query_enc_support_0080_h264((unsigned)VENC_D3D12_H264_PROFILE_MAIN,
                                        (unsigned)VENC_D3D12_H264_LEVEL_1, 0u,
                                        &d0, &sp, &sl) == S_OK);
      CHECK((unsigned)d0.ValidationFlags ==
            D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH);
      memcpy(&keep0, &d0, sizeof d0);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_SUPPORT, &d0,
                       sizeof d0) == S_OK);
      CHECK(memcmp(&d0, &keep0, sizeof d0) == 0);
      CHECK((unsigned)sl == (unsigned)VENC_D3D12_H264_LEVEL_4);

      /* 45：开发板实测的综合查询（DPB 16、320×240、CQP、GOP 30/1、POC 类型 2），
       * 子区域布局数据带一份切片描述。 */
      fill_enc_support_h264_cqp(0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u,
                                320u, 240u,
                                (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 16u,
                                &b);
      memset(&s1, 0, sizeof s1);
      memcpy(&s1, &b.d, sizeof b.d);
      s1.SubregionFrameEncodingData.DataSize = sizeof b.slices;
      s1.SubregionFrameEncodingData.pSlicesPartition_H264 = &b.slices;
      s1.MaxQualityVsSpeed = 0xCDu;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK((unsigned)s1.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);
      CHECK((unsigned)b.lvl == (unsigned)VENC_D3D12_H264_LEVEL_22);
      CHECK(s1.MaxQualityVsSpeed == 0u);
      CHECK(s1.SubregionFrameEncodingData.DataSize == sizeof b.slices);
      CHECK(s1.SubregionFrameEncodingData.pSlicesPartition_H264 == &b.slices);
      CHECK(memcmp(&s1, &b.d,
                   offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096,
                            ValidationFlags)) == 0);
      memcpy(&keep1, &s1, sizeof s1);
      b.lvl = (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)0x7Fu;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);
      CHECK(memcmp(&s1, &keep1, sizeof s1) == 0);
      CHECK((unsigned)b.lvl == (unsigned)VENC_D3D12_H264_LEVEL_22);
   }

   /* 第 42、43、44 类：同一结构连查两次，入参与描述不变。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_DATA_0080_2 pcs,
         pcs_keep;
      D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_H264_0080_2 pic;
      D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2 rr, rr_keep;
      D3D12DDI_FEATURE_DATA_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG_0095 sc,
         sc_keep;

      memset(&pcs, 0, sizeof pcs);
      pcs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&pcs.Profile, &h264p, VENC_D3D12_H264_PROFILE_MAIN);
      pcs.PictureSupport.DataSize = sizeof pic;
      pcs.PictureSupport.pH264Support = &pic;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
               &pcs, sizeof pcs) == S_OK);
      CHECK(pcs.IsSupported == TRUE);
      memcpy(&pcs_keep, &pcs, sizeof pcs);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
               &pcs, sizeof pcs) == S_OK);
      CHECK(memcmp(&pcs, &pcs_keep, sizeof pcs) == 0);

      memset(&rr, 0, sizeof rr);
      rr.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&rr.Profile, &h264p, VENC_D3D12_H264_PROFILE_MAIN);
      rr.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      rr.PictureTargetResolution.Width = 320u;
      rr.PictureTargetResolution.Height = 240u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RESOURCE_REQUIREMENTS,
                       &rr, sizeof rr) == S_OK);
      CHECK(rr.IsSupported == TRUE);
      memcpy(&rr_keep, &rr, sizeof rr);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RESOURCE_REQUIREMENTS,
                       &rr, sizeof rr) == S_OK);
      CHECK(memcmp(&rr, &rr_keep, sizeof rr) == 0);

      memset(&sc, 0, sizeof sc);
      sc.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&sc.Profile, &h264p, VENC_D3D12_H264_PROFILE_MAIN);
      enc_level_h264(&sc.Level, &h264l, 14u);
      sc.SubregionMode =
         D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
      sc.FrameResolution.Width = 320u;
      sc.FrameResolution.Height = 240u;
      sc.CodecSupport.DataSize = 4u;
      sc.CodecSupport.pAV1Support =
         (D3D12DDI_VIDEO_ENCODER_AV1_FRAME_SUBREGION_LAYOUT_CONFIG_SUPPORT_0095 *)
            &pic;
      sc.IsSupported = TRUE;
      memcpy(&sc_keep, &sc, sizeof sc);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0095_ENCODER_FRAME_SUBREGION_LAYOUT_CONFIG,
               &sc, sizeof sc) == S_OK);
      CHECK(sc.IsSupported == FALSE);
      sc_keep.IsSupported = FALSE;
      CHECK(memcmp(&sc, &sc_keep, sizeof sc) == 0);
   }

   /* 第 37、38、42、43 类走不支持的一支：出参预填 0xCD，回答 IsSupported = FALSE，
    * 其余出参都被写（不残留 0xCD）。第 37 类 ROW_BASED、第 38 类 SubregionMode 4
    * 只有 IsSupported 一项出参；第 42 类 profile 不在表里（枚举 0x7F），
    * PictureSupport 指着的五个上限清零；第 43 类输入格式 0 不支持，三个对齐与大小
    * 仍然写出。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_INTRA_REFRESH_MODE_DATA_0080_2 irm;
      D3D12DDICAPS_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_DATA_0080_2 srm;
      D3D12DDICAPS_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_DATA_0080_2 pcs;
      D3D12DDI_VIDEO_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT_H264_0080_2 pic,
         zero;
      D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2 rr;

      memset(&irm, 0, sizeof irm);
      irm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&irm.Profile, &h264p, VENC_D3D12_H264_PROFILE_MAIN);
      enc_level_h264(&irm.Level, &h264l, 14u);
      irm.IntraRefreshMode =
         D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_ROW_BASED_0080;
      memset(&irm.IsSupported, 0xCD, sizeof irm.IsSupported);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_INTRA_REFRESH_MODE,
                       &irm, sizeof irm) == S_OK);
      CHECK(irm.IsSupported == FALSE);

      memset(&srm, 0, sizeof srm);
      srm.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      srm.Profile = irm.Profile;
      srm.Level = irm.Level;
      srm.SubregionMode =
         (D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080)4u;
      memset(&srm.IsSupported, 0xCD, sizeof srm.IsSupported);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_FRAME_SUBREGION_LAYOUT_MODE,
               &srm, sizeof srm) == S_OK);
      CHECK(srm.IsSupported == FALSE);

      memset(&pcs, 0, sizeof pcs);
      pcs.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&pcs.Profile, &h264p, 0x7Fu);
      memset(&pic, 0xCD, sizeof pic);
      memset(&zero, 0, sizeof zero);
      pcs.PictureSupport.DataSize = sizeof pic;
      pcs.PictureSupport.pH264Support = &pic;
      memset(&pcs.IsSupported, 0xCD, sizeof pcs.IsSupported);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_CODEC_PICTURE_CONTROL_SUPPORT,
               &pcs, sizeof pcs) == S_OK);
      CHECK(pcs.IsSupported == FALSE);
      CHECK(memcmp(&pic, &zero, sizeof pic) == 0);
      CHECK(pcs.PictureSupport.pH264Support == &pic &&
            pcs.PictureSupport.DataSize == sizeof pic);

      memset(&rr, 0xCD, sizeof rr);
      rr.NodeIndex = 0u;
      rr.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&rr.Profile, &h264p, VENC_D3D12_H264_PROFILE_MAIN);
      rr.InputFormat = (DXGI_FORMAT)0;
      rr.PictureTargetResolution.Width = 320u;
      rr.PictureTargetResolution.Height = 240u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RESOURCE_REQUIREMENTS,
                       &rr, sizeof rr) == S_OK);
      CHECK(rr.IsSupported == FALSE);
      CHECK(rr.CompressedBitstreamBufferAccessAlignment ==
            (UINT)D3D12_VIDEO_ENC_BITSTREAM_ALIGN);
      CHECK(rr.EncoderMetadataBufferAccessAlignment ==
            (UINT)D3D12_VIDEO_ENC_METADATA_ALIGN);
      CHECK(rr.MaxEncoderOutputMetadataBufferSize ==
            (UINT)sizeof(struct d3d12_video_enc_metadata));
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 8c. 视频特性版本 44 新增的十类（47～56） ------------------------------ */

/* 47、54、55 与旧类 43、45、39 对同一输入的回答对照；52 的旧字段与旧类 5 对照、
 * CUSTOM 输入另按查找表的配置回答；53 与旧类 9 对照并核每路的查找表配置；
 * 48、49、50、51、56 回答不支持、各写一行原因，DataSize 少 1 字节拒绝一次。
 * 输入取开发板实测与上游 mesa 的同一组（H.264 320×240 的 43 类查询、45 类的
 * 综合查询、39 类的 1920×1080 堆、处理的 NV12→B8G8R8A8、处理器大小）。 */
static void
case_caps_47_56(void)
{
   /* 47：前九个字段与 43 逐字节相同，OptionalMetadata 与六个新出参为 0。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS_DATA_0080_2 rr43, rr43_bad;
      D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102 rr47;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;

      d3d12_video_caps_set_test_implemented(-1, -1, -1);
      d3d12_video_facts_set_test_video_caps_env("1");
      open_case_adapter(&node_cases[0], &sw_combos[3]);

      memset(&rr43, 0, sizeof rr43);
      rr43.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&rr43.Profile, &prof, VENC_D3D12_H264_PROFILE_HIGH);
      rr43.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      rr43.PictureTargetResolution.Width = 1920u;
      rr43.PictureTargetResolution.Height = 1080u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RESOURCE_REQUIREMENTS,
                       &rr43, sizeof rr43) == S_OK);
      CHECK(rr43.IsSupported == TRUE);

      memset(&rr47, 0, sizeof rr47);
      rr47.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&rr47.Profile, &prof, VENC_D3D12_H264_PROFILE_HIGH);
      rr47.InputFormat = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      rr47.PictureTargetResolution.Width = 1920u;
      rr47.PictureTargetResolution.Height = 1080u;
      rr47.OptionalMetadata =
         D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0102_ENCODER_RESOURCE_REQUIREMENTS1, &rr47,
               sizeof rr47) == S_OK);
      CHECK(rr47.IsSupported == TRUE);
      CHECK(memcmp(&rr43, &rr47,
                   offsetof(
                      D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102,
                      OptionalMetadata)) == 0);
      CHECK(rr47.OptionalMetadata ==
            D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE);
      CHECK(rr47.CodecConfiguration.DataSize == 0u);
      CHECK(rr47.EncoderOutputMetadataQPMapTextureDimensions.Width == 0u);
      CHECK(rr47.EncoderOutputMetadataQPMapTextureDimensions.Height == 0u);
      CHECK(rr47.EncoderOutputMetadataSATDMapTextureDimensions.Width == 0u);
      CHECK(rr47.EncoderOutputMetadataBitAllocationMapTextureDimensions.Width ==
            0u);
      CHECK(rr47.EncoderOutputMetadataFramePSNRComponentsNumber == 0u);
      CHECK(rr47.EncoderOutputMetadataSubregionsPSNRComponentsNumber == 0u);
      CHECK(rr47.EncoderOutputMetadataSubregionsPSNRResolvedMetadataBufferSize ==
            0u);

      /* 统计元数据请求不是 NONE：本驱动只产出不带可选元数据的布局，回答
       * IsSupported=FALSE 并写原因；入参的请求值不改。 */
      sink_reset();
      rr47.OptionalMetadata =
         D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_QP_MAP;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0102_ENCODER_RESOURCE_REQUIREMENTS1, &rr47,
               sizeof rr47) == S_OK);
      CHECK(rr47.IsSupported == FALSE);
      CHECK(rr47.OptionalMetadata ==
            D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_QP_MAP);
      CHECK(sink_contains("encode query not supported (optional-metadata) "
                          "OptionalMetadata=0x1"));
      CHECK(rr47.EncoderOutputMetadataQPMapTextureDimensions.Width == 0u);
      CHECK(rr47.EncoderOutputMetadataSATDMapTextureDimensions.Width == 0u);
      CHECK(rr47.EncoderOutputMetadataBitAllocationMapTextureDimensions.Width ==
            0u);
      CHECK(rr47.EncoderOutputMetadataFramePSNRComponentsNumber == 0u);
      CHECK(rr47.EncoderOutputMetadataSubregionsPSNRComponentsNumber == 0u);
      CHECK(rr47.EncoderOutputMetadataSubregionsPSNRResolvedMetadataBufferSize ==
            0u);
      rr47.OptionalMetadata =
         D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE;

      /* 不支持的输入（现有 43 类单测里格式 0 的一例）：47 也回 IsSupported=FALSE，
       * 前九个字段与 43 对同一输入的回答相同。 */
      memset(&rr43_bad, 0, sizeof rr43_bad);
      rr43_bad.Codec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&rr43_bad.Profile, &prof, VENC_D3D12_H264_PROFILE_HIGH);
      rr43_bad.PictureTargetResolution.Width = 1920u;
      rr43_bad.PictureTargetResolution.Height = 1080u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_RESOURCE_REQUIREMENTS,
                       &rr43_bad, sizeof rr43_bad) == S_OK);
      rr47.InputFormat = (DXGI_FORMAT)0;
      sink_reset();
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0102_ENCODER_RESOURCE_REQUIREMENTS1, &rr47,
               sizeof rr47) == S_OK);
      CHECK(rr47.IsSupported == FALSE);
      CHECK(sink_contains("encode query not supported (format)"));
      CHECK(memcmp(&rr43_bad, &rr47,
                   offsetof(
                      D3D12DDICAPS_VIDEO_ENCODER_RESOURCE_REQUIREMENTS1_DATA_0102,
                      OptionalMetadata)) == 0);
   }

   /* 54：与 45 对同一输入（开发板实测的综合查询）的结论相同，新加的每分辨率
    * 限制字段为 0；四项新输入任一 Enable 时 SupportFlags 回 NONE。 */
   {
      struct enc_support_h264 b;
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 s1;
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107 s2;
      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0107 lim107;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof2;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lvl2;
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_SUBREGIONS_LAYOUT_DATA_SLICES_0080
         slices2;
      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0107 zero107;

      fill_enc_support_h264_cqp(0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u,
                                320u, 240u,
                                (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 16u,
                                &b);
      memset(&slices2, 0, sizeof slices2);
      memset(&s1, 0, sizeof s1);
      memcpy(&s1, &b.d, sizeof b.d);
      s1.SubregionFrameEncodingData.DataSize = sizeof b.slices;
      s1.SubregionFrameEncodingData.pSlicesPartition_H264 = &b.slices;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &s1,
                       sizeof s1) == S_OK);

      memset(&s2, 0, sizeof s2);
      memcpy(&s2, &s1, offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107,
                                QPMap));
      memset(&lim107, 0, sizeof lim107);
      memset(&lvl2, 0, sizeof lvl2);
      memset(&prof2, 0, sizeof prof2);
      s2.pResolutionDependentSupport = &lim107;
      s2.SuggestedProfile.DataSize = sizeof prof2;
      s2.SuggestedProfile.pH264Profile = &prof2;
      s2.SuggestedLevel.DataSize = sizeof lvl2;
      s2.SuggestedLevel.pH264LevelSetting = &lvl2;
      s2.SubregionFrameEncodingData.DataSize = sizeof slices2;
      s2.SubregionFrameEncodingData.pSlicesPartition_H264 = &slices2;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, &s2,
                       sizeof s2) == S_OK);
      CHECK(s2.ValidationFlags == s1.ValidationFlags);
      CHECK(s2.SupportFlags == s1.SupportFlags);
      CHECK(s2.MaxQualityVsSpeed == 0u);
      CHECK(prof2 == b.prof);
      CHECK(lvl2 == b.lvl);
      CHECK(lim107.MaxSubregionsNumber == b.lim.MaxSubregionsNumber);
      CHECK(lim107.MaxIntraRefreshFrameDuration ==
            b.lim.MaxIntraRefreshFrameDuration);
      CHECK(lim107.SubregionBlockPixelsSize == b.lim.SubregionBlockPixelsSize);
      CHECK(lim107.QPMapRegionPixelsSize == b.lim.QPMapRegionPixelsSize);
      memset(&zero107, 0, sizeof zero107);
      CHECK(memcmp(&lim107.QPMap, &zero107.QPMap,
                   sizeof lim107 - offsetof(
                      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0107,
                      QPMap)) == 0);
      CHECK(s2.SubregionFrameEncodingData.DataSize == sizeof slices2);
      CHECK(s2.SubregionFrameEncodingData.pSlicesPartition_H264 == &slices2);

      /* QP 图取 CPU 缓冲（pRateControlQPMap）：不论 Enabled 都与 45 的回答相同
       * （规范 SUPPORT2 一节的 Remarks），块边长 16。 */
      sink_reset();
      s2.QPMap.Enabled = TRUE;
      s2.QPMap.MapSource =
         D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_CPU_BUFFER;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, &s2,
                       sizeof s2) == S_OK);
      CHECK(s2.SupportFlags == s1.SupportFlags);
      CHECK(s2.ValidationFlags == s1.ValidationFlags);
      CHECK(lim107.QPMapRegionPixelsSize == 16u);
      CHECK(!sink_contains("(input-map)"));

      /* QP 图取 GPU 纹理：本驱动不支持，SupportFlags 回 NONE，验证位置
       * QPMAP_NOT_SUPPORTED（0x2000）。 */
      s2.QPMap.MapSource =
         D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_GPU_TEXTURE;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, &s2,
                       sizeof s2) == S_OK);
      CHECK(s2.SupportFlags == 0u);
      CHECK(s2.ValidationFlags == 0x2000u);
      CHECK(sink_contains("encode query not supported (input-map) "
                          "QPMap.Enabled=1 QPMap.MapSource=1"));

      /* 脏区域、运动搜索与帧分析各自 Enabled：验证位 0x4000、0x8000、0x10000。 */
      s2.QPMap.Enabled = FALSE;
      s2.DirtyRegions.Enabled = TRUE;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, &s2,
                       sizeof s2) == S_OK);
      CHECK(s2.SupportFlags == 0u);
      CHECK(s2.ValidationFlags == 0x4000u);
      s2.DirtyRegions.Enabled = FALSE;
      s2.MotionSearch.Enabled = TRUE;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, &s2,
                       sizeof s2) == S_OK);
      CHECK(s2.ValidationFlags == 0x8000u);
      s2.MotionSearch.Enabled = FALSE;
      s2.FrameAnalysis.Enabled = TRUE;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, &s2,
                       sizeof s2) == S_OK);
      CHECK(s2.SupportFlags == 0u);
      CHECK(s2.ValidationFlags == 0x10000u);
      s2.FrameAnalysis.Enabled = FALSE;
   }

   /* 54 的每分辨率限制按 _0107 的元素步长写：两份分辨率的清单再与 45 逐项对照。
    * 共同四个字段的期望是 1（一帧一片）、0（不做帧内刷新）、16（H.264 宏块）与
    * 16（QP 图块像素）；新加的四项出参全 0。 */
   {
      struct enc_support_h264 b4;
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT1_DATA_0096 m1;
      D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107 m2;
      D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 mres[2];
      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0080_2 m45[2];
      D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0107 m107[2], zero107;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 mprof;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 mlvl;
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_SUBREGIONS_LAYOUT_DATA_SLICES_0080
         mslices;
      unsigned k;

      fill_enc_support_h264_cqp(0u, 30u, 1u, 2u, 4u, 5u, 26u, 0u, 0u, 30u, 1u,
                                320u, 240u,
                                (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME, 16u,
                                &b4);
      mres[0].Width = 320u;
      mres[0].Height = 240u;
      mres[1].Width = 640u;
      mres[1].Height = 480u;
      memset(m45, 0, sizeof m45);
      b4.d.ResolutionsListCount = 2u;
      b4.d.pResolutionList = mres;
      b4.d.pResolutionDependentSupport = m45;
      memset(&m1, 0, sizeof m1);
      memcpy(&m1, &b4.d, sizeof b4.d);
      m1.SubregionFrameEncodingData.DataSize = sizeof b4.slices;
      m1.SubregionFrameEncodingData.pSlicesPartition_H264 = &b4.slices;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0096_ENCODER_SUPPORT1, &m1,
                       sizeof m1) == S_OK);
      CHECK(m1.SupportFlags == D3D12_VIDEO_ENC_SUPPORT_OK_0082);

      memset(&mslices, 0, sizeof mslices);
      memset(&m2, 0, sizeof m2);
      memcpy(&m2, &m1, offsetof(D3D12DDICAPS_VIDEO_ENCODER_SUPPORT2_DATA_0107,
                                QPMap));
      memset(m107, 0, sizeof m107);
      memset(&mprof, 0, sizeof mprof);
      memset(&mlvl, 0, sizeof mlvl);
      m2.pResolutionDependentSupport = m107;
      m2.SuggestedProfile.DataSize = sizeof mprof;
      m2.SuggestedProfile.pH264Profile = &mprof;
      m2.SuggestedLevel.DataSize = sizeof mlvl;
      m2.SuggestedLevel.pH264LevelSetting = &mlvl;
      m2.SubregionFrameEncodingData.DataSize = sizeof mslices;
      m2.SubregionFrameEncodingData.pSlicesPartition_H264 = &mslices;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_SUPPORT2, &m2,
                       sizeof m2) == S_OK);
      CHECK(m2.SupportFlags == m1.SupportFlags);
      CHECK(m2.ValidationFlags == m1.ValidationFlags);
      memset(&zero107, 0, sizeof zero107);
      for (k = 0; k < 2u; ++k) {
         CHECK(m107[k].MaxSubregionsNumber == m45[k].MaxSubregionsNumber);
         CHECK(m107[k].MaxSubregionsNumber == 1u);
         CHECK(m107[k].MaxIntraRefreshFrameDuration ==
               m45[k].MaxIntraRefreshFrameDuration);
         CHECK(m107[k].MaxIntraRefreshFrameDuration == 0u);
         CHECK(m107[k].SubregionBlockPixelsSize ==
               m45[k].SubregionBlockPixelsSize);
         CHECK(m107[k].SubregionBlockPixelsSize == 16u);
         CHECK(m107[k].QPMapRegionPixelsSize == m45[k].QPMapRegionPixelsSize);
         CHECK(m107[k].QPMapRegionPixelsSize == 16u);
         CHECK(memcmp(&m107[k].QPMap, &zero107.QPMap,
                      sizeof m107[k] - offsetof(
                         D3D12DDI_VIDEO_ENCODER_RESOLUTION_SUPPORT_LIMITS_0107,
                         QPMap)) == 0);
      }
   }

   /* 55：与 39 对同一输入（H.264 1920×1080 的堆）的结论相同；降采样倍数不是 0
    * 时不支持并写原因。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0080_2 h39;
      D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0110_0 h55;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 hprof;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 hlvl;
      D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 hres;

      memset(&h39, 0, sizeof h39);
      h39.HeapDesc.NodeMask = 1u;
      h39.HeapDesc.EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&h39.HeapDesc.EncodeProfile, &hprof,
                       VENC_D3D12_H264_PROFILE_HIGH);
      enc_level_h264(&h39.HeapDesc.EncodeLevel, &hlvl, ENC_LVL_TEST_H264_MAX);
      hres.Width = 1920u;
      hres.Height = 1080u;
      h39.HeapDesc.ResolutionsListCount = 1u;
      h39.HeapDesc.pResolutionList = &hres;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE, &h39,
                       sizeof h39) == S_OK);

      memset(&h55, 0, sizeof h55);
      h55.HeapDesc.NodeMask = 1u;
      h55.HeapDesc.EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      enc_profile_h264(&h55.HeapDesc.EncodeProfile, &hprof,
                       VENC_D3D12_H264_PROFILE_HIGH);
      enc_level_h264(&h55.HeapDesc.EncodeLevel, &hlvl, ENC_LVL_TEST_H264_MAX);
      h55.HeapDesc.ResolutionsListCount = 1u;
      h55.HeapDesc.pResolutionList = &hres;
      h55.HeapDesc.Pow2DownscaleFactor = 0u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_HEAP_SIZE1, &h55,
                       sizeof h55) == S_OK);
      CHECK(h55.IsSupported == h39.IsSupported);
      CHECK(h55.MemoryPoolL0Size == h39.MemoryPoolL0Size);
      CHECK(h55.MemoryPoolL1Size == h39.MemoryPoolL1Size);

      sink_reset();
      h55.HeapDesc.Pow2DownscaleFactor = 1u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_HEAP_SIZE1, &h55,
                       sizeof h55) == S_OK);
      CHECK(h55.IsSupported == FALSE);
      CHECK(h55.MemoryPoolL0Size == 0u);
      CHECK(h55.MemoryPoolL1Size == 0u);
      CHECK(sink_contains("encode query not supported (frame-analysis) "
                          "Pow2DownscaleFactor=1"));
   }

   /* 52：与 5 对同一输入的旧字段相同，查找表的四个出参为 0（Flags 为 NONE），
    * 三个入参不改。 */
   {
      D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 p5;
      D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106 p52;

      d3d12_video_caps_set_test_implemented(0, 1, 0);
      d3d12_video_facts_set_test_video_caps_env("");
      open_case_adapter(&node_cases[0], &sw_combos[0]);

      memset(&p5, 0, sizeof p5);
      p5.InputSample.Width = 1920u;
      p5.InputSample.Height = 1080u;
      p5.InputSample.Format.Format = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      p5.InputSample.Format.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709;
      p5.InputFrameRate.Numerator = 30;
      p5.InputFrameRate.Denominator = 1;
      p5.OutputFormat.Format = (DXGI_FORMAT)DXGI_FMT_TEST_B8G8R8A8_UNORM;
      p5.OutputFormat.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
      p5.OutputFrameRate.Numerator = 30;
      p5.OutputFrameRate.Denominator = 1;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_SUPPORT, &p5,
                       sizeof p5) == S_OK);
      check_process_support_answer(&p5);

      memset(&p52, 0, sizeof p52);
      p52.InputSample.Width = 1920u;
      p52.InputSample.Height = 1080u;
      p52.InputSample.Format.Format = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      p52.InputSample.Format.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709;
      p52.InputFrameRate.Numerator = 30;
      p52.InputFrameRate.Denominator = 1;
      p52.OutputFormat.Format = (DXGI_FORMAT)DXGI_FMT_TEST_B8G8R8A8_UNORM;
      p52.OutputFormat.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
      p52.OutputFrameRate.Numerator = 30;
      p52.OutputFrameRate.Denominator = 1;
      p52.SupportLUT.Format1DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      p52.SupportLUT.Format3DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      p52.SupportLUT.ColorSpace3DLUTOutput =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, &p52,
                       sizeof p52) == S_OK);
      CHECK(p52.SupportFlags == p5.SupportFlags);
      CHECK(memcmp(&p52.ScaleSupport, &p5.ScaleSupport,
                   sizeof p5.ScaleSupport) == 0);
      CHECK(p52.FeatureSupport == p5.FeatureSupport);
      CHECK(p52.DeinterlaceSupport == p5.DeinterlaceSupport);
      CHECK(p52.FilterSupport == p5.FilterSupport);
      CHECK(memcmp(p52.FilterRangeSupport, p5.FilterRangeSupport,
                   sizeof p5.FilterRangeSupport) == 0);
      CHECK(p52.SupportLUT.Flags ==
            D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0111_0_NONE);
      CHECK(p52.SupportLUT.Native1DLUTSize == 0u);
      CHECK(p52.SupportLUT.Interpolation3DLUTFlags == 0u);
      CHECK(p52.SupportLUT.Dimension3DLUTFlags == 0u);
      CHECK(p52.SupportLUT.Format1DLUT ==
            (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM);
      CHECK(p52.SupportLUT.Format3DLUT ==
            (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM);
      CHECK(p52.SupportLUT.ColorSpace3DLUTOutput ==
            (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   }

   /* 52 的 CUSTOM 输入：复合级按查找表的配置回答（查找表规范的 Custom to
    * sRGB：输入 R10G10B10A2、两张表 R10G10B10A2、3DLUT 输出全范围 BT.709、输出
    * R8G8B8A8）。 */
   sink_reset();
   {
      D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106 p52;

      memset(&p52, 0, sizeof p52);
      p52.InputSample.Width = 1920u;
      p52.InputSample.Height = 1080u;
      p52.InputSample.Format.Format = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      p52.InputSample.Format.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_CUSTOM;
      p52.InputFrameRate.Numerator = 30;
      p52.InputFrameRate.Denominator = 1;
      p52.OutputFormat.Format = (DXGI_FORMAT)DXGI_FMT_TEST_R8G8B8A8_UNORM;
      p52.OutputFormat.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
      p52.OutputFrameRate.Numerator = 30;
      p52.OutputFrameRate.Denominator = 1;
      p52.SupportLUT.Format1DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      p52.SupportLUT.Format3DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      p52.SupportLUT.ColorSpace3DLUTOutput =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, &p52,
                       sizeof p52) == S_OK);
      CHECK(p52.SupportFlags ==
            D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
      CHECK(p52.SupportLUT.Flags ==
            (D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAGS_0111_0)0x7);
      CHECK(p52.SupportLUT.Native1DLUTSize == 1024u);
      CHECK(p52.SupportLUT.Interpolation3DLUTFlags ==
            (D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_SUPPORT_FLAGS_0106)
               0x3);
      CHECK(p52.SupportLUT.Dimension3DLUTFlags ==
            (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_SUPPORT_FLAGS_0106)
               0xF);
      CHECK(p52.SupportLUT.Format1DLUT ==
            (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM);
      CHECK(p52.SupportLUT.Format3DLUT ==
            (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM);
      CHECK(p52.SupportLUT.ColorSpace3DLUTOutput ==
            (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
      CHECK(p52.InputSample.Format.ColorSpace ==
            (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_CUSTOM);
      CHECK(sink_contains("lut=0x7/1024/0x3/0xf"));

      /* 输入 P010、输出 R10G10B10A2 全范围 G2084 BT.2020（12）、两张表
       * R8G8B8A8、3DLUT 输出同是全范围 G2084 BT.2020（12，查找表规范的
       * HDR10 (YUV) to HDR10 的输入语义）：共用判定按三维表的格式（R8G8B8A8）
       * 与 3DLUT 的输出空间判，两侧都是 RGB，格式对成立；输入流的 P010 不参与。
       */
      sink_reset();
      memset(&p52, 0, sizeof p52);
      p52.InputSample.Width = 1920u;
      p52.InputSample.Height = 1080u;
      p52.InputSample.Format.Format = (DXGI_FORMAT)DXGI_FMT_TEST_P010;
      p52.InputSample.Format.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_CUSTOM;
      p52.InputFrameRate.Numerator = 30;
      p52.InputFrameRate.Denominator = 1;
      p52.OutputFormat.Format = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      p52.OutputFormat.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G2084_NONE_P2020;
      p52.OutputFrameRate.Numerator = 30;
      p52.OutputFrameRate.Denominator = 1;
      p52.SupportLUT.Format1DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R8G8B8A8_UNORM;
      p52.SupportLUT.Format3DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R8G8B8A8_UNORM;
      p52.SupportLUT.ColorSpace3DLUTOutput =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G2084_NONE_P2020;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, &p52,
                       sizeof p52) == S_OK);
      CHECK(p52.SupportFlags ==
            D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
      CHECK(p52.SupportLUT.Flags ==
            (D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAGS_0111_0)0x7);
      CHECK(p52.SupportLUT.Native1DLUTSize == 1024u);
      CHECK(p52.SupportLUT.Interpolation3DLUTFlags ==
            (D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_SUPPORT_FLAGS_0106)
               0x3);
      CHECK(p52.SupportLUT.Dimension3DLUTFlags ==
            (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_SUPPORT_FLAGS_0106)
               0xF);
      CHECK(sink_contains("lut=0x7/1024/0x3/0xf"));

      /* 3DLUT 的输出空间取 YCbCr（13）：共用判定里输入格式换成 AYUV 与这个空间
       * 配对（Format3DLUT 是 RGB 格式，直接配 YCbCr 空间会被判成类型不符）。 */
      sink_reset();
      p52.SupportLUT.ColorSpace3DLUTOutput =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_YCBCR_STUDIO_G2084_LEFT_P2020;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, &p52,
                       sizeof p52) == S_OK);
      CHECK(p52.SupportFlags ==
            D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
      CHECK(p52.SupportLUT.Flags ==
            (D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAGS_0111_0)0x7);

      /* Format3DLUT 不是五种之一（NV12）：整组不支持，LUT 出参 0，原因行
       * 写 lut-format-3d 与取值。 */
      sink_reset();
      p52.SupportLUT.Format3DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, &p52,
                       sizeof p52) == S_OK);
      CHECK(p52.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_NONE);
      CHECK(p52.SupportLUT.Flags ==
            D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0111_0_NONE);
      CHECK(p52.SupportLUT.Native1DLUTSize == 0u);
      CHECK(p52.SupportLUT.Interpolation3DLUTFlags == 0u);
      CHECK(p52.SupportLUT.Dimension3DLUTFlags == 0u);
      CHECK(sink_contains("field=lut-format-3d value=103"));

      /* 3DLUT 的输出空间取 CUSTOM：共用判定里输入颜色空间就是 CUSTOM，按
       * color-space 拒绝；原因行同时写出原值 CUSTOM 与代入的值。 */
      sink_reset();
      p52.SupportLUT.Format3DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R8G8B8A8_UNORM;
      p52.SupportLUT.ColorSpace3DLUTOutput =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_CUSTOM;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, &p52,
                       sizeof p52) == S_OK);
      CHECK(p52.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_NONE);
      CHECK(p52.SupportLUT.Flags ==
            D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0111_0_NONE);
      CHECK(p52.SupportLUT.Native1DLUTSize == 0u);
      CHECK(sink_contains("(color-space) InputColorSpace=CUSTOM(0xFFFFFFFF) "
                          "InputColorSpace3DLUTOutput=4294967295"));
      CHECK(sink_contains("OutputColorSpace=12"));

      /* 3DLUT 的输出空间取未定义的保留值 4（未定一类的取值）：同样按
       * color-space 拒绝，代入值写 4。 */
      sink_reset();
      p52.SupportLUT.ColorSpace3DLUTOutput = (DXGI_COLOR_SPACE_TYPE)4;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, &p52,
                       sizeof p52) == S_OK);
      CHECK(p52.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_NONE);
      CHECK(p52.SupportLUT.Flags ==
            D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0111_0_NONE);
      CHECK(sink_contains("(color-space) InputColorSpace=CUSTOM(0xFFFFFFFF) "
                          "InputColorSpace3DLUTOutput=4"));
   }

   /* 53 的每路查找表配置：与建立入口同一个核对。CUSTOM 的流必须开 ENABLE 且
    * 配置有效（维度 4 不是 0～3），已定义颜色空间的流必须不带任何位。 */
   sink_reset();
   {
      D3D12DDI_VIDEO_PROCESSOR_SIZE2_DATA_0106 p53;
      D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 s53;

      memset(&s53, 0, sizeof s53);
      s53.Format = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      s53.ColorSpace = (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_CUSTOM;
      s53.ConfigurationLUT.ConfigFlags =
         D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
      s53.ConfigurationLUT.Format1DLUT =
         (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      s53.ConfigurationLUT.Format3DLUT =
         (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      s53.ConfigurationLUT.ColorSpace3DLUTOutput =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
      s53.ConfigurationLUT.Interpolation3DLUT =
         D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TRILINEAR;
      s53.ConfigurationLUT.Dimension3DLUT =
         D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17;

      memset(&p53, 0, sizeof p53);
      p53.NodeMask = 1u;
      p53.pInputStreams = &s53;
      p53.NumInputStreams = 1u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, &p53,
                       sizeof p53) == S_OK);

      /* 维度 4 不在 0～3：E_INVALIDARG 与 lut-dimension。 */
      sink_reset();
      s53.ConfigurationLUT.Dimension3DLUT =
         (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106)4;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, &p53,
                       sizeof p53) == E_INVALIDARG);
      CHECK(sink_contains("field=lut-dimension value=4"));

      /* 颜色空间已定义而配置开了 ENABLE：E_INVALIDARG 与 lut-flags。 */
      sink_reset();
      s53.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709;
      s53.Format = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      s53.ConfigurationLUT.Dimension3DLUT =
         D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, &p53,
                       sizeof p53) == E_INVALIDARG);
      CHECK(sink_contains("field=lut-flags value=0x1"));

      /* ConfigFlags 的未定义位 0x2：同样 lut-flags，取值 0x2。 */
      sink_reset();
      s53.ConfigurationLUT.ConfigFlags =
         (D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAGS_0111_0)0x2;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, &p53,
                       sizeof p53) == E_INVALIDARG);
      CHECK(sink_contains("field=lut-flags value=0x2"));

      /* 同一类的两种字段各写一行：拒绝行的 key 含字段，前一行不吞后一行。 */
      sink_reset();
      s53.ColorSpace = (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_CUSTOM;
      s53.Format = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      s53.ConfigurationLUT.ConfigFlags =
         D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
      s53.ConfigurationLUT.Format1DLUT =
         (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      s53.ConfigurationLUT.Dimension3DLUT =
         (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106)4;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, &p53,
                       sizeof p53) == E_INVALIDARG);
      s53.ConfigurationLUT.Dimension3DLUT =
         D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17;
      s53.ConfigurationLUT.Format1DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, &p53,
                       sizeof p53) == E_INVALIDARG);
      CHECK(sink_contains("field=lut-dimension value=4"));
      CHECK(sink_contains("field=lut-format-1d value=103"));
   }

   /* 53：与 9 的 _0072 对同一输入的回答相同（两个池容量取常量，受保护的处理器
    * 写原因后仍为 0）。 */
   {
      D3D12DDI_VIDEO_PROCESSOR_SIZE_DATA_0072 p9;
      D3D12DDI_VIDEO_PROCESSOR_SIZE2_DATA_0106 p53;

      memset(&p9, 0, sizeof p9);
      p9.NodeMask = 1u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0032_PROCESSOR_SIZE, &p9,
                       sizeof p9) == S_OK);
      memset(&p53, 0, sizeof p53);
      p53.NodeMask = 1u;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, &p53,
                       sizeof p53) == S_OK);
      CHECK(p53.MemoryPoolL0Size == p9.MemoryPoolL0Size);
      CHECK(p53.MemoryPoolL1Size == p9.MemoryPoolL1Size);

      sink_reset();
      p53.Protected = TRUE;
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESSOR_SIZE2, &p53,
                       sizeof p53) == S_OK);
      CHECK(p53.MemoryPoolL0Size == p9.MemoryPoolL0Size);
      CHECK(p53.MemoryPoolL1Size == p9.MemoryPoolL1Size);
      CHECK(sink_contains("protected video processor not supported"));
   }

   /* 48、49、50、51、56：回答不支持，出参全 0；原因行每类只写第一次；DataSize
    * 少 1 字节各回 E_INVALIDARG。 */
   {
      D3D12DDICAPS_VIDEO_ENCODER_QPMAP_INPUT_0103 qm;
      D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103 dr;
      D3D12DDICAPS_VIDEO_ENCODER_MOTION_SEARCH_0107 ms;
      D3D12DDICAPS_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_0103 rl;
      D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_DATA_0110_0 fa;
      unsigned char small[sizeof(D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_DATA_0110_0)];

      sink_reset();
      memset(&qm, 0, sizeof qm);
      memset(&qm.IsSupported, 0xCD, sizeof qm - offsetof(
         D3D12DDICAPS_VIDEO_ENCODER_QPMAP_INPUT_0103, IsSupported));
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_QPMAP_INPUT, &qm,
                       sizeof qm) == S_OK);
      CHECK(qm.IsSupported == FALSE);
      CHECK(qm.MapSourcePreferenceRanking == 0u);
      CHECK(qm.BlockSize == 0u);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_QPMAP_INPUT, &qm,
                       sizeof qm) == S_OK);
      CHECK(sink_count("Type=48: not supported by this driver") == 1);

      memset(&dr, 0, sizeof dr);
      memset(&dr.SupportFlags, 0xCD,
             sizeof dr - offsetof(D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103,
                                  SupportFlags));
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_DIRTY_REGIONS, &dr,
                       sizeof dr) == S_OK);
      CHECK(dr.SupportFlags ==
            D3D12DDI_VIDEO_ENCODER_DIRTY_REGIONS_SUPPORT_FLAG_0104_NONE);
      CHECK(dr.MapSourcePreferenceRanking == 0u);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_DIRTY_REGIONS, &dr,
                       sizeof dr) == S_OK);
      CHECK(sink_count("Type=49: not supported by this driver") == 1);

      memset(&ms, 0, sizeof ms);
      memset(&ms.SupportFlags, 0xCD,
             sizeof ms - offsetof(D3D12DDICAPS_VIDEO_ENCODER_MOTION_SEARCH_0107,
                                  SupportFlags));
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_MOTION_SEARCH, &ms,
                       sizeof ms) == S_OK);
      CHECK(ms.SupportFlags ==
            D3D12DDI_VIDEO_ENCODER_MOTION_SEARCH_SUPPORT_FLAG_0107_NONE);
      CHECK(ms.MaxMotionHints == 0u);
      CHECK(ms.MinDeviation == 0u);
      CHECK(ms.MaxDeviation == 0u);
      CHECK(ms.MapSourcePreferenceRanking == 0u);
      CHECK((unsigned)ms.MotionUnitPrecisionSupport == 0u);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_MOTION_SEARCH, &ms,
                       sizeof ms) == S_OK);
      CHECK(sink_count("Type=50: not supported by this driver") == 1);

      memset(&rl, 0, sizeof rl);
      memset(&rl.IsSupported, 0xCD,
             sizeof rl - offsetof(
                D3D12DDICAPS_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_0103,
                IsSupported));
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT,
               &rl, sizeof rl) == S_OK);
      CHECK(rl.IsSupported == FALSE);
      CHECK(rl.MaxResolvedBufferAllocationSize == 0u);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT,
               &rl, sizeof rl) == S_OK);
      CHECK(sink_count("Type=51: not supported by this driver") == 1);

      memset(&fa, 0, sizeof fa);
      fa.SupportFlags =
         (D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_SUPPORT_FLAGS_0110_0)
            0xCD;
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_RATE_CONTROL_FRAME_ANALYSIS,
               &fa, sizeof fa) == S_OK);
      CHECK(fa.SupportFlags ==
            D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_SUPPORT_FLAG_0110_0_NONE);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_RATE_CONTROL_FRAME_ANALYSIS,
               &fa, sizeof fa) == S_OK);
      CHECK(sink_count("Type=56: not supported by this driver") == 1);

      /* DataSize 少 1 字节：48、49、50、51、56 各拒绝一次。 */
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_QPMAP_INPUT, small,
                       (UINT)sizeof(D3D12DDICAPS_VIDEO_ENCODER_QPMAP_INPUT_0103) -
                          1u) == E_INVALIDARG);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_DIRTY_REGIONS, small,
                       (UINT)sizeof(D3D12DDICAPS_ENCODER_DIRTY_REGIONS_0103) - 1u) ==
            E_INVALIDARG);
      CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0107_ENCODER_MOTION_SEARCH, small,
                       (UINT)sizeof(D3D12DDICAPS_VIDEO_ENCODER_MOTION_SEARCH_0107) -
                          1u) == E_INVALIDARG);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0103_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT,
               small,
               (UINT)sizeof(D3D12DDICAPS_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_0103) -
                  1u) == E_INVALIDARG);
      CHECK(query_type(
               D3D12DDICAPS_TYPE_VIDEO_0110_ENCODER_RATE_CONTROL_FRAME_ANALYSIS,
               small, (UINT)sizeof(
                  D3D12DDICAPS_VIDEO_ENCODER_RATE_CONTROL_FRAME_ANALYSIS_DATA_0110_0) -
                  1u) == E_INVALIDARG);
   }

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 9. 三类判定经 d3d12_video_caps_classes 交出 ---------------------------- */

/* 四种开关都开的一组：解码、编码各两位都开。节点表取节点映射表的 C1（解码与
 * 编码单元的节点都在）与 C3（没有编码单元的节点）。三个"已实现"常量都置 1，
 * 三类判定都报出，因此 classes 的报出位等于同一设备的 FEATURE_AREA 三个布尔。 */
static const struct sw_combo sw_all = { "all", 1, 1, 1, 1 };

static void
case_caps_classes(void)
{
   static const unsigned picks[] = { 0, 2 };

   d3d12_video_caps_set_test_implemented(1, 1, 1);
   d3d12_video_facts_set_test_video_caps_env("");
   for (unsigned i = 0; i < sizeof(picks) / sizeof(picks[0]); ++i) {
      struct d3d12_video_classes classes;
      D3D12DDI_VIDEO_FEATURE_AREA_SUPPORT_DATA_0053 data;

      open_case_adapter(&node_cases[picks[i]], &sw_all);

      /* 先经 FEATURE_AREA 回答一次，再取 classes：两份是同一份判定。 */
      memset(&data, 0, sizeof data);
      CHECK(query_feature_area(&data) == S_OK);
      memset(&classes, 0xa5, sizeof classes);
      d3d12_video_caps_classes(&dev, &classes);
      CHECK((int)data.VideoDecodeSupport == classes.decode_reported);
      CHECK((int)data.VideoProcessSupport == classes.process_reported);
      CHECK((int)data.VideoEncodeSupport == classes.encode_reported);
      CHECK(classes.decode_capable == 1);
      CHECK(classes.process_capable == 1);
      /* C1 有 VEPU580 的节点、C3 没有：编码能力一位不同。 */
      CHECK(classes.encode_capable == (picks[i] == 0));
      CHECK(classes.video_feature ==
            (classes.decode_reported || classes.process_reported ||
             classes.encode_reported));
      /* C1 与 C3 都没有 VDPU121 与 RKJPEGD 的节点：计划里没有收 YUY2 的行。 */
      CHECK(classes.decode_yuy2_reported == 0);

      /* 取两次结果相同（没有算过时现算，算过的由事实的只读一次保证同一份）。 */
      {
         struct d3d12_video_classes again;

         memset(&again, 0xa5, sizeof again);
         d3d12_video_caps_classes(&dev, &again);
         CHECK(memcmp(&classes, &again, sizeof classes) == 0);
      }
   }

   /* 配置 A 的节点映射（VDPU381 = 1、VDPU981 = 2、无编码单元的节点、VDPU121 = 3、
    * RKJPEGD = 4，四个开关都开）下解码计划报出十七行，其中有收 YUY2 的 JPEG
    * 4:2:2 两行：三类判定的这一位为 1（格式能力的 YUY2 解码输出位跟它走）。 */
   {
      static const struct node_case case_a = { "A", { 1, 2, 0, 3, 4 }, 1, 1 };
      struct d3d12_video_classes classes;

      open_case_adapter(&case_a, &sw_all);
      memset(&classes, 0xa5, sizeof classes);
      d3d12_video_caps_classes(&dev, &classes);
      CHECK(classes.decode_reported == 1);
      CHECK(classes.decode_yuy2_reported == 1);
   }

   /* 设备为空：写一行原因，出参全零。 */
   {
      struct d3d12_video_classes classes;
      unsigned char *bytes = (unsigned char *)&classes;

      memset(&classes, 0xa5, sizeof classes);
      d3d12_video_caps_classes(NULL, &classes);
      CHECK(sink_contains("caps classes: no device"));
      for (unsigned i = 0; i < sizeof classes; i++)
         CHECK(bytes[i] == 0);
   }

   /* 出参为空：不写。 */
   d3d12_video_caps_classes(&dev, NULL);

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- IEP2 自定义去隔行能力（第 5 类、PROCESS_SUPPORT1 与第 7 类） -------- */

static int iep2_vp_hw_present;
static uint32_t iep2_vp_hw_dword;

static NTSTATUS APIENTRY
iep2_query_adapter_info(CONST D3DKMT_QUERYADAPTERINFO *q)
{
   if (q != NULL && q->Type == KMTQAITYPE_QUERYREGISTRY &&
       q->pPrivateDriverData != NULL) {
      D3DDDI_QUERYREGISTRY_INFO *info =
         (D3DDDI_QUERYREGISTRY_INFO *)q->pPrivateDriverData;

      if (fake_adapter_of(q->hAdapter) != NULL &&
          info->QueryType == (D3DDDI_QUERYREGISTRY_TYPE)1u &&
          info->ValueType == REG_DWORD &&
          wcscmp(info->ValueName, L"VideoVpHw") == 0) {
         if (!iep2_vp_hw_present)
            return (NTSTATUS)0xC0000034L;
         info->Status = 0;
         info->OutputValueSize = 4;
         info->OutputDword = (UINT)iep2_vp_hw_dword;
         return 0;
      }
   }
   return fake_query_adapter_info(q);
}

static void
open_iep2_adapter(int has_iep2, int vp_hw_present, uint32_t vp_hw_dword)
{
   struct fake_adapter *a;

   fake_reset();
   d3d12_fake_rt_reset_records(&rt);
   a = &g_adapters[g_adapter_count++];
   a->ours = 1;
   a->luid_low = g_adapter_count;
   a->sources = 1;
   a->nodes[0].name = L"Mali-G610 CSF";
   a->nodes[0].engine_type = DXGK_ENGINE_TYPE_3D;
   a->nodes[1].name = L"VDPU381";
   a->nodes[1].engine_type = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   a->nodes[2].name = L"VDPU981";
   a->nodes[2].engine_type = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   a->nodes[3].name = L"VEPU580";
   a->nodes[3].engine_type = DXGK_ENGINE_TYPE_VIDEO_ENCODE;
   if (has_iep2) {
      a->nodes[4].name = L"IEP2";
      a->nodes[4].engine_type = DXGK_ENGINE_TYPE_VIDEO_PROCESSING;
      a->node_count = 5;
   } else {
      a->node_count = 4;
   }
   a->e08_present = 1;
   a->e08_size = 104;
   a->e08_version = 2;
   a->e08_nodes = a->node_count - 1u;
   a->e08_video_enable = 1;
   a->e08_running = 1;
   a->e08_backfill = 104;
   iep2_vp_hw_present = vp_hw_present;
   iep2_vp_hw_dword = vp_hw_dword;

   sink_reset();
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   memset(&dev, 0, sizeof dev);
   dev.adapter = open_args.hAdapter.pDrvPrivate;
}

static HRESULT
query_process_support1_case(unsigned width, unsigned height, unsigned in_fmt,
                            unsigned in_cs, unsigned out_fmt, unsigned out_cs,
                            D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106 *d)
{
   memset(d, 0, sizeof *d);
   d->InputSample.Width = width;
   d->InputSample.Height = height;
   d->InputSample.Format.Format = (DXGI_FORMAT)in_fmt;
   d->InputSample.Format.ColorSpace = (DXGI_COLOR_SPACE_TYPE)in_cs;
   d->InputFrameRate.Numerator = 30;
   d->InputFrameRate.Denominator = 1;
   d->OutputFormat.Format = (DXGI_FORMAT)out_fmt;
   d->OutputFormat.ColorSpace = (DXGI_COLOR_SPACE_TYPE)out_cs;
   d->OutputFrameRate.Numerator = 30;
   d->OutputFrameRate.Denominator = 1;
   d->SupportLUT.Format1DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   d->SupportLUT.Format3DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   d->SupportLUT.ColorSpace3DLUTOutput =
      (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
   return query_type(D3D12DDICAPS_TYPE_VIDEO_0106_PROCESS_SUPPORT1, d,
                     sizeof *d);
}

static void
case_process_iep2_custom(void)
{
   struct d3d12_video_facts_kmt orig_kmt;
   struct d3d12_video_facts_kmt iep2_kmt;
   D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 ps_base;
   D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 ps;
   D3D12DDI_VIDEO_PROCESS_SUPPORT1_DATA_0106 ps1;
   D3D12DDI_VIDEO_PROCESS_REFERENCE_INFO_DATA_0020 ri;
   const UINT deint_bob = (UINT)D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   const UINT deint_bob_custom =
      (UINT)(D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB |
             D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM);

   orig_kmt.enum_adapters2 = (void *)&fake_enum_adapters2;
   orig_kmt.query_adapter_info = (void *)&fake_query_adapter_info;
   orig_kmt.escape = (void *)&fake_escape;
   orig_kmt.close_adapter = (void *)&fake_close_adapter;
   iep2_kmt = orig_kmt;
   iep2_kmt.query_adapter_info = (void *)&iep2_query_adapter_info;
   d3d12_video_facts_set_test_kmt(&iep2_kmt);
   d3d12_video_caps_set_test_implemented(0, 1, 0);
   d3d12_video_facts_set_test_video_caps_env("");

   /* 1. 第 5 类不变：无 IEP2 节点及 IEP2 节点但 VideoVpHw=0 时均只答 BOB，
    * 逐字段与起点相同。 */
   open_iep2_adapter(0, 0, 0);
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps_base) == S_OK);
   check_process_support_answer(&ps_base);
   CHECK((UINT)ps_base.DeinterlaceSupport == deint_bob);

   open_iep2_adapter(1, 1, 0u);
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   CHECK(memcmp(&ps, &ps_base, sizeof ps_base) == 0);
   CHECK(query_process_support1_case(1920u, 1080u, DXGI_FMT_TEST_NV12,
                                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                                     &ps1) == S_OK);
   CHECK((UINT)ps1.DeinterlaceSupport == deint_bob);

   /* 第 7 类在 IEP2 不可用（无节点与 VideoVpHw=0）时查 CUSTOM 写一行原因并答 0/0。 */
   sink_reset();
   memset(&ri, 0, sizeof ri);
   ri.DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM;
   ri.InputFrameRate.Numerator = 30;
   ri.InputFrameRate.Denominator = 1;
   ri.OutputFrameRate.Numerator = 30;
   ri.OutputFrameRate.Denominator = 1;
   ri.PastFrames = 9u;
   ri.FutureFrames = 9u;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO, &ri,
                    sizeof ri) == S_OK);
   CHECK(ri.PastFrames == 0u && ri.FutureFrames == 0u);
   CHECK(ri.DeinterlaceMode ==
         D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM);
   CHECK(sink_contains("Type=7") && sink_contains("IEP2 is unavailable"));
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO, &ri,
                    sizeof ri) == S_OK);
   CHECK(ri.PastFrames == 0u && ri.FutureFrames == 0u);
   CHECK(sink_count("IEP2 is unavailable") == 1);

   open_iep2_adapter(0, 0, 0);
   sink_reset();
   ri.DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM;
   ri.PastFrames = 7u;
   ri.FutureFrames = 7u;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO, &ri,
                    sizeof ri) == S_OK);
   CHECK(ri.PastFrames == 0u && ri.FutureFrames == 0u);
   CHECK(sink_contains("IEP2 is unavailable"));

   /* 2. IEP2 可用：NV12 1920x1080 与 1920x1088 答 BOB | CUSTOM，其它出参不变。 */
   open_iep2_adapter(1, 0, 0u);
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
   CHECK((UINT)ps.DeinterlaceSupport == deint_bob_custom);
   CHECK(ps.FeatureSupport == ps_base.FeatureSupport);
   CHECK(ps.FilterSupport == ps_base.FilterSupport);
   CHECK(ps.AutoProcessingSupport == 0u);
   CHECK(memcmp(&ps.ScaleSupport, &ps_base.ScaleSupport,
                sizeof ps.ScaleSupport) == 0);
   CHECK(memcmp(ps.FilterRangeSupport, ps_base.FilterRangeSupport,
                sizeof ps.FilterRangeSupport) == 0);

   open_iep2_adapter(1, 1, 1u);
   CHECK(query_process_support(1920u, 1088u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
   CHECK((UINT)ps.DeinterlaceSupport == deint_bob_custom);

   /* 3. IEP2 可用但不满足格式或尺寸（P010、1920x1090、1921x1080、YUY2）仅答 BOB。 */
   CHECK(query_process_support(1920u, 1080u, DXGI_FMT_TEST_P010,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
   CHECK((UINT)ps.DeinterlaceSupport == deint_bob);

   CHECK(query_process_support(1920u, 1090u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
   CHECK((UINT)ps.DeinterlaceSupport == deint_bob);

   CHECK(query_process_support(1921u, 1080u, DXGI_FMT_TEST_NV12,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_B8G8R8A8_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
   CHECK((UINT)ps.DeinterlaceSupport == deint_bob);

   CHECK(query_process_support(720u, 480u, DXGI_FMT_TEST_YUY2,
                               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                               DXGI_FMT_TEST_R10G10B10A2_UNORM,
                               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                               &ps) == S_OK);
   CHECK(ps.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
   CHECK((UINT)ps.DeinterlaceSupport == deint_bob);

   /* 4. PROCESS_SUPPORT1（输入颜色空间非 CUSTOM）与第 5 类逐项一致；LUT
    * CUSTOM 复合流按替换格式判定，因此不报 CUSTOM。 */
   CHECK(query_process_support1_case(1920u, 1080u, DXGI_FMT_TEST_NV12,
                                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                                     &ps1) == S_OK);
   CHECK((UINT)ps1.DeinterlaceSupport == deint_bob_custom);
   CHECK(ps1.SupportLUT.Flags ==
         D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0111_0_NONE);

   CHECK(query_process_support1_case(1920u, 1088u, DXGI_FMT_TEST_NV12,
                                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                                     &ps1) == S_OK);
   CHECK((UINT)ps1.DeinterlaceSupport == deint_bob_custom);

   CHECK(query_process_support1_case(1920u, 1080u, DXGI_FMT_TEST_P010,
                                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                     DXGI_FMT_TEST_NV12,
                                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                     &ps1) == S_OK);
   CHECK((UINT)ps1.DeinterlaceSupport == deint_bob);

   CHECK(query_process_support1_case(1920u, 1090u, DXGI_FMT_TEST_NV12,
                                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                                     &ps1) == S_OK);
   CHECK((UINT)ps1.DeinterlaceSupport == deint_bob);

   CHECK(query_process_support1_case(720u, 480u, DXGI_FMT_TEST_YUY2,
                                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                                     DXGI_FMT_TEST_R10G10B10A2_UNORM,
                                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                                     &ps1) == S_OK);
   CHECK((UINT)ps1.DeinterlaceSupport == deint_bob);

   CHECK(query_process_support1_case(1920u, 1080u, DXGI_FMT_TEST_NV12,
                                     DXGI_CS_TEST_CUSTOM,
                                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                                     &ps1) == S_OK);
   CHECK(ps1.SupportFlags == D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED);
   CHECK((UINT)ps1.DeinterlaceSupport == deint_bob);

   /* 5. 第 7 类在 IEP2 可用时对 CUSTOM 与 BOB | CUSTOM 答 1/1，BOB 与 NONE 答 0/0。 */
   memset(&ri, 0, sizeof ri);
   ri.InputFrameRate.Numerator = 30;
   ri.InputFrameRate.Denominator = 1;
   ri.OutputFrameRate.Numerator = 30;
   ri.OutputFrameRate.Denominator = 1;

   ri.DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO, &ri,
                    sizeof ri) == S_OK);
   CHECK(ri.PastFrames == 1u && ri.FutureFrames == 1u);
   CHECK(ri.DeinterlaceMode ==
         D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM);

   ri.DeinterlaceMode = (D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAGS_0020)
      deint_bob_custom;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO, &ri,
                    sizeof ri) == S_OK);
   CHECK(ri.PastFrames == 1u && ri.FutureFrames == 1u);

   ri.DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO, &ri,
                    sizeof ri) == S_OK);
   CHECK(ri.PastFrames == 0u && ri.FutureFrames == 0u);

   ri.DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_NONE;
   CHECK(query_type(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_REFERENCE_INFO, &ri,
                    sizeof ri) == S_OK);
   CHECK(ri.PastFrames == 0u && ri.FutureFrames == 0u);

   d3d12_video_facts_set_test_kmt(&orig_kmt);
}

int
main(void)
{   static const struct d3d12_policy_input accept_input = {
      "d3d12capsvideotest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };
   struct d3d12_video_facts_kmt kmt;

   kmt.enum_adapters2 = (void *)&fake_enum_adapters2;
   kmt.query_adapter_info = (void *)&fake_query_adapter_info;
   kmt.escape = (void *)&fake_escape;
   kmt.close_adapter = (void *)&fake_close_adapter;

   /* 日志全程走输出钩子；放行门与能力开关装测试输入，gdi32 与实验开关用假表。 */
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   d3d12_fake_rt_init(&rt);
   d3d12_video_facts_set_test_kmt(&kmt);
   d3d12_video_facts_set_test_video_caps_env("");

   /* 设备视频表：填桩之后由视频区装 pfnGetCaps（与填表入口同一写法）。 */
   memset(&video_table, 0, sizeof video_table);
   d3d12_ddi_stubs_video_device(&video_table);
   {
      struct d3d12_ddi_tables tables;

      memset(&tables, 0, sizeof tables);
      tables.video_device = &video_table;
      d3d12_ddi_area_video(&tables);
   }
   CHECK(video_table.pfnGetCaps == d3d12_video_caps_getcaps);
   d3d12_ext_features_install(&ext);

   case_truth_table();
   case_node_index();
   case_wrong_sizes();
   case_out_of_table();
   case_null_pdata();
   case_read_once();
   case_dispatch();
   case_decode_lists();
   case_decode_no_mpeg1();
   case_decode_support();
   case_decode_conversion();
   case_decode_histogram();
   case_decode_protected();
   case_decoder_heap_size();
   case_process_and_rest();
   case_process_repeat_board();
   case_encode();
   case_encode_qpmap();
   case_encode_qpmap_video_version();
   case_encode_board_consistency();
   case_encode_support_dpb();
   case_encode_h264_ltr();
   case_encode_level();
   case_encode_query_inputs();
   case_caps_47_56();
   case_caps_classes();
   case_process_iep2_custom();

   d3d12_ext_features_set_rows_for_test(NULL, 0);
   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_video_caps_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
