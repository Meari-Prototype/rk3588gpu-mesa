/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码器与解码器堆两个对象的用例（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/）：设备视频表的 6 项经视频区装进一张表后逐个
 * 调用。视频事实经 d3d12_video_facts.h 的注入钩子传入假的 gdi32：节点表取开发板
 * 实测的节点映射（Mali-G610 在节点 0，VDPU381 在 1、VDPU981 在 2、VEPU580 在
 * 3），0xE08 取开发板实测的版本 2 与 104 字节出参，四个开关按用例的需要全开或
 * 全缺。日志走输出钩子（d3d12_log_set_sink），不写日志文件。
 *
 * 用例按八条组织：成功的一对、输出格式、尺寸、profile、四个单字段、DPB
 * 个数、同一原因只写一行、建堆后立即拆。
 *
 * 另有一组是解码列表的 pfnDecodeFrame：经 pfnFillDDITable 装出解码列表表，用假
 * 后端建一整台设备与命令池、录制器，再建一张解码列表。帧参数取
 * src/rockchip/vcodec/vcodec_h264_vectors_data.h 第一段（pcm-176x144）的第 0
 * 帧，片控制把同一片拷三份；每条拒绝核对原因短词与取值，并核对出错之后不再
 * 记录。这一组的末尾另开一台配了 RKJPEGD 节点的设备，用 testorig.jpg 的
 * MJPEG 227×149 一帧核对霍夫曼表的副本（原件改写后副本不变、同一原因连录三次
 * 只写一行）与不带量化矩阵、霍夫曼表的一帧。
 *
 * 最后一组执行整帧：经解码队列表的 pfnExecuteCommandLists 运行延后段，工作线程绑定
 * 堆、建块、拷码流、提交并等到完成。输出与参考纹理各建一块真实的堆（地址由视频
 * 资源的 32 位映射与布局算），码流与帧参数取 vcodec 的向量数据（H.264 的 pcm 段、
 * HEVC 的 320×240 段与 VP9 的 352×240 段）。假后端的缓冲拷贝只记调用、不搬字节，
 * 用例经只供单测的入口把这一帧的真实码流写进作业槽的码流块。核对码流拷贝的源偏移
 * 与长度、提交到单元 1 的影子上下文、每帧一次完成栅栏、结果码、同一张表两次执行的
 * 写表来源、参考改记的地址、码流越过码流块与拷码流时设备丢失。
 *
 * AV1 一组：av1-1-b8-01 的 66×66 段两帧提交到单元 2 的影子上下文、接力紧跟提交、
 * 第二帧之前取回上一帧的 CDF；av1-1-b10-00 的 640×360 段的输出目标取输出资源自己的
 * 两个 P010 平面；适配器不配 VDPU981 的节点时一条 AV1 帧不进公共层（一行原因、结果
 * 记失败、没有提交）。这一组用的解码器与解码器堆在能力层不报 AV1 时按建参之后的字段
 * 直接填。
 *
 * 10 位一组：HEVC Main10 的 320×240 段一帧的输出目标是堆里 CurrPic 号的紧凑参考面
 * （行距 512、对齐高 256），提交之后 W 专用队列两次派发 b10_convert（亮度 2×240、
 * 色度 2×120）；转换的等待失败时公共层把这一帧报失败，紧凑面与表面号表仍然写回，
 * 下一帧仍以它为参考。另有拆包算式在 CPU 上的参照（样本的解包算式）。
 *
 * 最后一组是结果一层：VP9 的参考带另一个解码器堆时从那个堆的表导入一次（结果
 * OK）、AV1 的同一情形一行原因并按"可继续、不显示"记、提交时设备丢失置设备的
 * 移除标记且状态记 NONE、队列上的"最近一帧"在两帧之后是第二帧的结果。
 *
 * 旧格式与 JPEG 一组：MPEG-2 的堆按格式绑到 SHADOW_LEG，两帧（I、P）各提交一次，
 * 参考不按应用的纹理改记、跨堆参考按 ref-heap 拒绝、VDPU121 的计数判出复位窗口时
 * 原位补提、后端没有计数项时仍然解，解过三个表面号之后拆堆、keep_va 时驱动自有的堆
 * 一块都不拆；MJPEG 4:2:0 一帧提交到 SHADOW_JPG。
 *
 * 旧格式的拷贝一组：提交之后在 W 专用队列上用内部计算着色器 video_copy_rows 把原生
 * 布局按行拷进应用的 NV12（亮度与色度各一趟，派发的推常量与组数按算式逐值
 * 核：1920×1080、175×143、720×576、352×288、48×48）；源装不下最后一行时报
 * source-size、状态按"可继续"记且表面号表仍然写回；MPEG-4 的 N-VOP 先整块拷贝前向
 * 参考的原生块再拷进表面（一次 cmd_copy_buffer、没有视频提交）；拷贝的提交注入设备
 * 丢失时报 lost 并置设备的移除标记。
 *
 * JPEG 的输出一组：4:2:2 的输出直接写 YUY2 的唯一平面（目标的色度地址为 0、行距
 * 3,840）；4:0:0 灰度图在视频作业之前用 clear_buffer 把 NV12 的平面 1 整段填成
 * 0x80808080（227×149 是 6,144 字，4096×4096 是 2,097,152 字），填充的提交失败时
 * 这一帧记 FAILED、阶段 chroma-fill、状态"可继续、不显示"且不提交视频作业。
 * 文档：VID-D12V
 */

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_internal_shader.h"
#include "d3d12_internal_spirv.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_dec.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_list.h"
#include "d3d12_video_res.h"
#include "d3d12_video_vp.h"

#include "rockchip/vcore/vcore_c.h"
#include "rockchip/vcodec/vcodec_av1_vectors_data.h"
#include "rockchip/vcodec/vcodec_h264_vectors_data.h"
#include "rockchip/vcodec/vcodec_hevc_vectors_data.h"
#include "rockchip/vcodec/vcodec_vp9_vectors_data.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* d3dkmthk.h 的 D3DKMT 枚举、查询与转义（假的 gdi32 按同一组原型）。 */
#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif
#include <d3dkmthk.h>

/* 0xE08 的信封与出参（rkgpu_esc_hdr、rkgpu_video_state）。 */
#include "rk3588gpu_wddm.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志钩子（写法同 d3d12_video_caps_test.c） ----------------------------- */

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

/* 子串 sub 在日志里出现的行数。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int count = 0;

   while ((p = strstr(p, sub)) != NULL) {
      ++count;
      p += strlen(sub);
   }
   return count;
}

/* ---- 假 gdi32 --------------------------------------------------------------- */

struct fake_node {
   const wchar_t *name;
   unsigned engine_type;
};

struct fake_adapter {
   int ours;
   unsigned luid_low;
   unsigned node_count;
   struct fake_node nodes[8];
   int switches_on; /* 四个开关都存在且为 1；0 表示键里都没有 */
   int escape_fail;
};

static struct fake_adapter g_adapters[4];
static unsigned g_adapter_count;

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

static const WCHAR *const kmt_switch_names[4] = {
   L"VideoDecodeH264", L"VideoDecodeHevc",
   L"VideoEncodeH264", L"VideoEncodeHevc",
};

static NTSTATUS APIENTRY
fake_enum_adapters2(CONST D3DKMT_ENUMADAPTERS2 *e)
{
   D3DKMT_ENUMADAPTERS2 *m = (D3DKMT_ENUMADAPTERS2 *)e;
   unsigned i;

   if (m->pAdapters == NULL) {
      m->NumAdapters = (ULONG)g_adapter_count;
      return (NTSTATUS)0xC0000023L;
   }
   if (m->NumAdapters < (ULONG)g_adapter_count)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   for (i = 0; i < g_adapter_count; ++i) {
      m->pAdapters[i].hAdapter = (D3DKMT_HANDLE)(i + 1);
      m->pAdapters[i].AdapterLuid.HighPart = 0;
      m->pAdapters[i].AdapterLuid.LowPart = (LONG)g_adapters[i].luid_low;
      m->pAdapters[i].NumOfSources = 1;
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
      for (i = 0; i < 4; ++i)
         if (wcscmp(info->ValueName, kmt_switch_names[i]) == 0)
            break;
      if (i == 4)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      if (!ad->switches_on)
         return (NTSTATUS)0xC0000034L;
      info->Status = 0;
      info->OutputValueSize = 4;
      info->OutputDword = 1;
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

   if (!ad || !ad->ours || esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE ||
       esc->hDevice != 0 || esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   if (ad->escape_fail)
      return (NTSTATUS)0xC0000001L;
   {
      rkgpu_esc_hdr *h = (rkgpu_esc_hdr *)esc->pPrivateDriverData;
      rkgpu_video_state *vs = (rkgpu_video_state *)
         ((unsigned char *)esc->pPrivateDriverData + RKGPU_ESC_ARGS_OFFSET);

      /* 开发板实测：版本 2、出参 104 字节、3 个节点、视频开、在运行。 */
      vs->Size = 104;
      vs->Version = 2;
      vs->Nodes = 3;
      vs->VideoEnable = 1;
      vs->Running = 1;
      h->args_size = 104;
      h->status = 0;
      return 0;
   }
}

static NTSTATUS APIENTRY
fake_close_adapter(CONST D3DKMT_CLOSEADAPTER *c)
{
   (void)c;
   return 0;
}

static void
fake_reset(void)
{
   memset(g_adapters, 0, sizeof g_adapters);
   g_adapter_count = 0;
}

/* ---- 设备与视频表 ----------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static D3D12DDIARG_OPENADAPTER open_args;
static struct d3d12_device dev;
static D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 video_table;

/* 开发板实测的节点名与引擎类型（内核 driver/ddi.c 的取值）。 */
static const wchar_t *const unit_names[3] = { L"VDPU381", L"VDPU981",
                                              L"VEPU580" };
static const unsigned unit_engine[3] = {
   DXGK_ENGINE_TYPE_VIDEO_DECODE, DXGK_ENGINE_TYPE_VIDEO_DECODE,
   DXGK_ENGINE_TYPE_VIDEO_ENCODE,
};

/* 配一台本驱动的适配器并打开，设备对象指到它；节点映射 VDPU381=1、
 * VDPU981=2、VEPU580=3，Mali-G610 在节点 0。switches_on 为 0 时四个开关都
 * 不在键里（解码计划因此一行都不报）。 */
static void
open_case(int switches_on)
{
   struct fake_adapter *a;
   unsigned u;

   fake_reset();
   d3d12_fake_rt_reset_records(&rt);
   a = &g_adapters[g_adapter_count++];
   a->ours = 1;
   a->luid_low = g_adapter_count;
   a->nodes[0].name = L"Mali-G610 CSF";
   a->nodes[0].engine_type = DXGK_ENGINE_TYPE_3D;
   for (u = 0; u < 3; ++u) {
      a->nodes[u + 1].name = unit_names[u];
      a->nodes[u + 1].engine_type = unit_engine[u];
   }
   a->node_count = 4;
   a->switches_on = switches_on;

   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   memset(&dev, 0, sizeof dev);
   dev.adapter = open_args.hAdapter.pDrvPrivate;
   sink_reset();
}

static D3D12DDI_HDEVICE
hdevice(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = &dev;
   return h;
}

/* ---- 各样 profile 与加密的 GUID（WDK 头的 DEFINE_GUID 原值） ----------------- */

static const GUID guid_h264 = {
   0x1b81be68, 0xa0c7, 0x11d3,
   { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 },
};
static const GUID guid_hevc_main = {
   0x5b11d51b, 0x2f4c, 0x4452,
   { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 },
};
static const GUID guid_vp9_p0 = {
   0x463707f8, 0xa1d0, 0x4585,
   { 0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e },
};
static const GUID guid_hevc_main10 = {
   0x107af0e0, 0xef1a, 0x4d19,
   { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 },
};
static const GUID guid_av1 = {
   0xb8be4ccb, 0xcf53, 0x46ba,
   { 0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a },
};
/* MJPEG 4:2:0（D3D11_DECODER_PROFILE_MJPEG_VLD_420 的原值）。 */
static const GUID guid_mjpeg_420 = {
   0x725cb506, 0x0c29, 0x43c4,
   { 0x94, 0x40, 0x8e, 0x93, 0x97, 0x90, 0x3a, 0x04 },
};
/* MJPEG 4:2:2（D3D11_DECODER_PROFILE_MJPEG_VLD_422 的原值）：这一行另收 YUY2 作
 * 解码输出，用例以 YUY2 建堆与输出纹理。 */
static const GUID guid_mjpeg_422 = {
   0x5b77b9cd, 0x1a35, 0x4c30,
   { 0x9f, 0xd8, 0xef, 0x4b, 0x60, 0xc0, 0x35, 0xdd },
};
/* MPEG-2（D3D11_DECODER_PROFILE_MPEG2_MOCOMP、IDCT 与 VLD 三个 GUID 的 VLD 一项）。 */
static const GUID guid_mpeg2 = {
   0xee27417f, 0x5e28, 0x4e65,
   { 0xbe, 0xea, 0x1d, 0x26, 0xb5, 0x08, 0xad, 0xc9 },
};
/* MPEG-1（D3D11_DECODER_PROFILE_MPEG1_VLD；D3D12 没有定义它，本驱动不报）与
 * D3D12_VIDEO_DECODE_PROFILE_MPEG1_AND_MPEG2。 */
static const GUID guid_mpeg1 = {
   0x6f3ec719, 0x3735, 0x42cc,
   { 0x80, 0x63, 0x65, 0xcc, 0x3c, 0xb3, 0x66, 0x16 },
};
static const GUID guid_mpeg2and1 = {
   0x86695f12, 0x340e, 0x4f04,
   { 0x9f, 0xd3, 0x92, 0x53, 0xdd, 0x32, 0x74, 0x60 },
};
/* MPEG-4 Part 2 Simple（D3D12_VIDEO_DECODE_PROFILE_MPEG4PT2_SIMPLE 的原值）。 */
static const GUID guid_mpeg4_sp = {
   0xefd64d74, 0xc9e8, 0x41d7,
   { 0xa5, 0xe9, 0xe9, 0xb0, 0xe3, 0x9f, 0xa3, 0x19 },
};
static const GUID guid_none = {
   0x1b81bed0, 0xa0c7, 0x11d3,
   { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 },
};
static const GUID guid_cenc = {
   0x89d6ac4f, 0x09f2, 0x4229,
   { 0xb2, 0xcd, 0x37, 0x74, 0x0a, 0x6d, 0xfd, 0x81 },
};

/* ---- 6 项的调用 ------------------------------------------------------------- */

static SIZE_T
calc_decoder_size(void)
{
   D3D12DDIARG_CREATE_VIDEO_DECODER_0072 args;

   memset(&args, 0, sizeof args);
   return video_table.pfnCalcPrivateVideoDecoderSize(hdevice(), &args);
}

static HRESULT
create_decoder(const GUID *profile, const GUID *encryption, UINT interlace,
               UINT node_mask,
               D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session, void *mem)
{
   D3D12DDIARG_CREATE_VIDEO_DECODER_0072 args;
   D3D12DDI_HVIDEODECODER_0020 h;

   memset(&args, 0, sizeof args);
   args.NodeMask = node_mask;
   args.Configuration.DecodeProfile = *profile;
   args.Configuration.BitstreamEncryption = *encryption;
   args.Configuration.InterlaceType =
      (D3D12DDI_VIDEO_CODED_INTERLACE_TYPE_0020)interlace;
   args.hDrvProtectedResourceSession = session;
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem;
   return video_table.pfnCreateVideoDecoder(hdevice(), &args, h);
}

static void
destroy_decoder(void *mem)
{
   D3D12DDI_HVIDEODECODER_0020 h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem;
   video_table.pfnDestroyVideoDecoder(hdevice(), h);
}

static SIZE_T
calc_heap_size(const GUID *profile, const GUID *encryption, UINT width,
               UINT height, DXGI_FORMAT format, UINT dpb)
{
   D3D12DDIARG_CREATE_VIDEO_DECODER_HEAP_0072 args;

   memset(&args, 0, sizeof args);
   args.Configuration.DecodeProfile = *profile;
   args.Configuration.BitstreamEncryption = *encryption;
   args.DecodeWidth = width;
   args.DecodeHeight = height;
   args.Format = format;
   args.MaxDecodePictureBufferCount = dpb;
   return video_table.pfnCalcPrivateVideoDecoderHeapSize(hdevice(), &args);
}

static HRESULT
create_heap(const GUID *profile, const GUID *encryption, UINT interlace,
            UINT node_mask, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
            UINT width, UINT height, DXGI_FORMAT format, UINT dpb, void *mem)
{
   D3D12DDIARG_CREATE_VIDEO_DECODER_HEAP_0072 args;
   D3D12DDI_HVIDEODECODERHEAP_0032 h;

   memset(&args, 0, sizeof args);
   args.NodeMask = node_mask;
   args.Configuration.DecodeProfile = *profile;
   args.Configuration.BitstreamEncryption = *encryption;
   args.Configuration.InterlaceType =
      (D3D12DDI_VIDEO_CODED_INTERLACE_TYPE_0020)interlace;
   args.DecodeWidth = width;
   args.DecodeHeight = height;
   args.Format = format;
   args.MaxDecodePictureBufferCount = dpb;
   args.hDrvProtectedResourceSession = session;
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem;
   return video_table.pfnCreateVideoDecoderHeap(hdevice(), &args, h);
}

static void
destroy_heap(void *mem)
{
   D3D12DDI_HVIDEODECODERHEAP_0032 h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem;
   video_table.pfnDestroyVideoDecoderHeap(hdevice(), h);
}

static size_t
align8(size_t bytes)
{
   return (bytes + 7u) & ~(size_t)7u;
}

/* 解码器堆的私有区缓冲区：运行时给的私有内存不清零，用例按非零字节填满，核对
 * 建堆把整段私有区（对象头、VideoCoreDecoder 存放区与紧凑参考面表）清零，而不是
 * 只清对象头。 */
static void
heap_mem_dirty(void *mem, size_t bytes)
{
   memset(mem, 0xCD, bytes);
}

static void *
heap_mem_alloc(size_t bytes)
{
   void *mem = malloc(bytes);

   if (mem != NULL)
      heap_mem_dirty(mem, bytes);
   return mem;
}

/* ---- 1. H.264 的一对对象 ---------------------------------------------------- */

static void
case_pair(void)
{
   SIZE_T dsize, hsize;
   void *dmem, *hmem;
   struct d3d12_video_decoder *decoder;
   struct d3d12_video_decoder_heap *heap;

   open_case(1);
   dsize = calc_decoder_size();
   CHECK(dsize == sizeof(struct d3d12_video_decoder));
   dmem = calloc(1, dsize);
   CHECK(dmem != NULL);
   CHECK(create_decoder(&guid_h264, &guid_none, 0, 0, (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, dmem) == S_OK);
   decoder = (struct d3d12_video_decoder *)dmem;
   CHECK(decoder->magic == D3D12_VIDEO_DECODER_MAGIC);
   CHECK(decoder->codec == VCORE_C_CODEC_H264);
   CHECK(decoder->interlace == 0);
   CHECK(decoder->frames == 0);
   CHECK(memcmp(decoder->profile, &guid_h264, 16) == 0);
   destroy_decoder(dmem);
   CHECK(decoder->magic == 0);
   free(dmem);

   /* 1920×1088 NV12、DPB 17：三个 0033/0072 结构版本无关，大小与三段的和
    * 相同。 */
   hsize = calc_heap_size(&guid_h264, &guid_none, 1920, 1088,
                          DXGI_FORMAT_NV12, 17);
   CHECK(hsize != 0);
   CHECK(hsize == align8(sizeof(struct d3d12_video_decoder_heap)) +
                     align8(vcore_c_dec_size()) +
                     (size_t)D3D12_VIDEO_DEC_SURFACE_COUNT *
                        sizeof(struct d3d12_video_dec_block));
   hmem = heap_mem_alloc(hsize);
   CHECK(hmem != NULL);
   CHECK(d3d12_video_dec_heap_registry_count() == 0);
   CHECK(create_heap(&guid_h264, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 17, hmem) == S_OK);
   CHECK(d3d12_video_dec_heap_registry_count() == 1);
   heap = (struct d3d12_video_decoder_heap *)hmem;
   CHECK(heap->magic == D3D12_VIDEO_DECODER_HEAP_MAGIC);
   CHECK(heap->codec == VCORE_C_CODEC_H264);
   CHECK(heap->width == 1920 && heap->height == 1088);
   CHECK(heap->format == (uint32_t)DXGI_FORMAT_NV12);
   CHECK(heap->dpb_count == 17);
   CHECK(heap->core_bytes == vcore_c_dec_size());
   CHECK(heap->built == 0);
   CHECK(heap->queue == NULL);
   CHECK(memcmp(heap->profile, &guid_h264, 16) == 0);

   /* 存放区紧跟对象头，面表紧跟存放区，两者都在私有区之内、按 8 字节对齐。 */
   CHECK((unsigned char *)d3d12_video_dec_heap_core(heap) ==
         (unsigned char *)heap + align8(sizeof *heap));
   CHECK((unsigned char *)d3d12_video_dec_heap_surfaces(heap) ==
         (unsigned char *)d3d12_video_dec_heap_core(heap) +
            align8(heap->core_bytes));
   CHECK(((uintptr_t)d3d12_video_dec_heap_core(heap) & 7u) == 0);
   CHECK((unsigned char *)d3d12_video_dec_heap_surfaces(heap) +
            (size_t)D3D12_VIDEO_DEC_SURFACE_COUNT *
               sizeof(struct d3d12_video_dec_block) ==
         (unsigned char *)hmem + hsize);

   /* 第 8 条：建堆后立即拆。没有建块，接点表一次都没调（built 仍 0），登记链
    * 为空，面表一项都没建。 */
   {
      unsigned i;
      int all_zero = 1;

      for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i)
         if (d3d12_video_dec_heap_surfaces(heap)[i].heap != NULL)
            all_zero = 0;
      CHECK(all_zero);
   }
   destroy_heap(hmem);
   CHECK(heap->magic == 0);
   CHECK(d3d12_video_dec_heap_registry_count() == 0);
   free(hmem);
}

/* ---- 2. 输出格式 ------------------------------------------------------------ */

static void
case_format(void)
{
   void *mem;

   open_case(1);
   mem = heap_mem_alloc(calc_heap_size(&guid_hevc_main10, &guid_none, 3840,
                                       2160, DXGI_FORMAT_P010, 17));
   CHECK(mem != NULL);

   /* HEVC Main10 报 P010：P010 收。 */
   CHECK(create_heap(&guid_hevc_main10, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 3840, 2160,
                     DXGI_FORMAT_P010, 17, mem) == S_OK);
   destroy_heap(mem);

   /* 同一 profile 报 NV12：拒绝，短词 format。解码器不看格式，照建。 */
   sink_reset();
   heap_mem_dirty(mem, calc_heap_size(&guid_hevc_main10, &guid_none, 3840, 2160,
                                      DXGI_FORMAT_P010, 17));
   CHECK(create_heap(&guid_hevc_main10, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 3840, 2160,
                     DXGI_FORMAT_NV12, 17, mem) == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateVideoDecoderHeap: reject field=format "
                       "value=103"));
   CHECK(sink_contains("profile=HEVC Main10"));
   CHECK(sink_contains("3840x2160 fmt=103"));
   {
      unsigned char *dmem = calloc(1, sizeof(struct d3d12_video_decoder));

      CHECK(dmem != NULL);
      CHECK(create_decoder(&guid_hevc_main10, &guid_none, 0, 0,
                           (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 },
                           dmem) == S_OK);
      destroy_decoder(dmem);
      free(dmem);
   }
   free(mem);
}

/* ---- 3. 尺寸 ---------------------------------------------------------------- */

static void
case_size(void)
{
   void *mem;

   open_case(1);
   mem = heap_mem_alloc(65536);
   CHECK(mem != NULL);

   /* AV1 的上界 4096×2304：两种输出格式都收。 */
   CHECK(create_heap(&guid_av1, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1080,
                     DXGI_FORMAT_NV12, 16, mem) == S_OK);
   destroy_heap(mem);
   heap_mem_dirty(mem, 65536);
   CHECK(create_heap(&guid_av1, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1080,
                     DXGI_FORMAT_P010, 16, mem) == S_OK);
   destroy_heap(mem);

   sink_reset();
   heap_mem_dirty(mem, 65536);
   CHECK(create_heap(&guid_av1, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 4097, 2304,
                     DXGI_FORMAT_NV12, 16, mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=size value=4097x2304"));
   free(mem);
}

/* ---- 4. 解码开关都关时 profile 不报 ---------------------------------------- */

static void
case_profile(void)
{
   void *mem;
   unsigned char *dmem;

   open_case(0);
   mem = heap_mem_alloc(65536);
   dmem = calloc(1, sizeof(struct d3d12_video_decoder));
   CHECK(mem != NULL && dmem != NULL);

   CHECK(create_decoder(&guid_h264, &guid_none, 0, 0,
                        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 },
                        dmem) == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateVideoDecoder: reject field=profile-not-reported"));

   sink_reset();
   CHECK(create_heap(&guid_h264, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 17, mem) == E_INVALIDARG);
   CHECK(sink_contains(
      "pfnCreateVideoDecoderHeap: reject field=profile-not-reported"));
   free(mem);
   free(dmem);
}

/* ---- 5. 四个单字段 ---------------------------------------------------------- */

static void
case_fields(void)
{
   void *mem;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;

   open_case(1);
   mem = heap_mem_alloc(65536);
   CHECK(mem != NULL);

   sink_reset();
   CHECK(create_heap(&guid_h264, &guid_cenc, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 17, mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=encryption value=89D6AC4F-09F2-4229"));

   sink_reset();
   CHECK(create_heap(&guid_h264, &guid_none, 1, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 17, mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=interlace value=1"));

   sink_reset();
   CHECK(create_heap(&guid_h264, &guid_none, 0, 2,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 17, mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=node-mask value=2"));

   sink_reset();
   session.pDrvPrivate = (void *)1;
   CHECK(create_heap(&guid_h264, &guid_none, 0, 0, session, 1920, 1088,
                     DXGI_FORMAT_NV12, 17, mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=protected-session value=1"));
   free(mem);
}

/* ---- 6. DPB 个数 ------------------------------------------------------------ */

static void
case_dpb(void)
{
   void *mem;

   open_case(1);
   mem = heap_mem_alloc(65536);
   CHECK(mem != NULL);

   /* 每次建堆之前把私有区重新填满非零字节：建堆必须自己把整段清零，不能靠上一次
    * 建堆留下的零值。 */
   sink_reset();
   CHECK(create_heap(&guid_h264, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 0, mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=dpb-count value=0"));
   heap_mem_dirty(mem, 65536);
   CHECK(create_heap(&guid_h264, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 1, mem) == S_OK);
   destroy_heap(mem);
   heap_mem_dirty(mem, 65536);
   CHECK(create_heap(&guid_h264, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 128, mem) == S_OK);
   destroy_heap(mem);
   heap_mem_dirty(mem, 65536);
   CHECK(create_heap(&guid_h264, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 129, mem) == E_INVALIDARG);
   /* 同一原因只写第一次：两次拒绝只有一行。 */
   CHECK(sink_count("reject field=dpb-count") == 1);
   free(mem);
}

/* ---- 7. 同一原因连调三次只写一行 ------------------------------------------- */

static void
case_once(void)
{
   void *mem;
   int i;

   open_case(1);
   mem = heap_mem_alloc(65536);
   CHECK(mem != NULL);
   sink_reset();

   for (i = 0; i < 3; ++i) {
      heap_mem_dirty(mem, 65536);
      CHECK(create_heap(&guid_h264, &guid_cenc, 0, 0,
                        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920,
                        1088, DXGI_FORMAT_NV12, 17, mem) == E_INVALIDARG);
   }
   CHECK(sink_count("reject field=encryption") == 1);
   free(mem);
}

/* ---- 8. 解码列表的 DecodeFrame ---------------------------------------------- */

/* 这一组要一整台设备：命令池、录制器与解码列表都经设备核心表与适配器的选表回调
 * 建，假后端照 d3d12_video_list_test.c 装上。出错态的列表仍然执行已有的记录，
 * 所以每一处拒绝之后换一张新列表。 */

#define RECORD_3D_TABLE ((void *)0x3D3D0000u)
#define RECORD_DECODE_TABLE ((void *)0xD0DE0000u)

static D3D12DDI_DEVICE_FUNCS_CORE_0109 record_core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 record_cmd_list_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 record_queue_table;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 record_decode_table;

static _Alignas(16) unsigned char record_pool_mem[1024];
static _Alignas(16) unsigned char record_recorder_mem[256];
static _Alignas(16) unsigned char record_list_mem[4096];

static void *record_decoder_mem;
static void *record_heap_mem;

/* 一帧录制的输入与假资源。图像参数、量化矩阵与片控制取 vcodec 的 H.264 向量数据
 * 第一段第 0 帧；片控制 3 片，把同一片的结构拷三份。参考数组按 7 位表面号给足
 * 这么多项，每一项都指向同一张假纹理。 */
struct record_frame {
   D3D12DDI_VIDEO_DECODE_OUTPUT_STREAM_ARGUMENTS_0041_1 out;
   D3D12DDI_VIDEO_DECODE_INPUT_STREAM_ARGUMENTS_0032 in;
   D3D12DDI_HRESOURCE ref_texture[D3D12_VIDEO_DEC_SURFACE_COUNT];
   UINT ref_subresource[D3D12_VIDEO_DEC_SURFACE_COUNT];
   D3D12DDI_HVIDEODECODERHEAP_0032 ref_heap[D3D12_VIDEO_DEC_SURFACE_COUNT];
   struct d3d12_resource output_res;
   struct d3d12_resource bitstream_res;
   struct d3d12_resource ref_res;
   struct d3d12_resource hist_res;
   struct d3d12_resource conv_ref_res;
   uint8_t pic[sizeof(DXVA_PicParams_H264)];
   uint8_t qm[sizeof(DXVA_Qmatrix_H264)];
   uint8_t slices[3 * sizeof(DXVA_Slice_H264_Short)];
   uint8_t huff[sizeof(DXVA_HuffmanTable_MJPEG)];
   /* JPEG 的量化矩阵（512 字节）比 H.264 的那份（224）大，单列一块。 */
   uint8_t jpeg_qm[sizeof(DXVA_QMatrix_MJPEG)];
};

static struct record_frame frame;

/* 假纹理与假缓冲：只填录制核对读的字段。纹理靠 texture.image 非空算已建出
 * （d3d12_resource_is_created），缓冲靠 buffer。 */
static void
fake_texture(struct d3d12_resource *res, DXGI_FORMAT format, uint32_t mips,
             uint32_t layers)
{
   memset(res, 0, sizeof *res);
   res->type = D3D12DDI_RT_TEXTURE2D;
   res->texture.image = (void *)(uintptr_t)1;
   res->desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   res->desc.Format = format;
   res->desc.MipLevels = (UINT16)mips;
   res->desc.DepthOrArraySize = (UINT16)layers;
   res->size = 1u << 20;
}

static void
fake_buffer(struct d3d12_resource *res, uint64_t size)
{
   memset(res, 0, sizeof *res);
   res->type = D3D12DDI_RT_BUFFER;
   res->buffer = (void *)(uintptr_t)1;
   res->desc.ResourceType = D3D12DDI_RT_BUFFER;
   res->size = size;
}

/* 带像素宽高的假纹理：转换的核对要按参考纹理与目的资源的宽高比解码尺寸与输出
 * 尺寸。 */
static void
fake_texture_size(struct d3d12_resource *res, DXGI_FORMAT format, uint32_t mips,
                  uint32_t layers, uint64_t width, uint32_t height)
{
   fake_texture(res, format, mips, layers);
   res->desc.Width = width;
   res->desc.Height = height;
}

static D3D12DDI_HDEVICE
record_hdevice(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = &dev;
   return h;
}

/* 假 gdi32 与假后端：本驱动的适配器打开、三张命令列表表与队列表、一整台设备。
 * with_aux 为 0 时不配 VDPU981 的节点：解码队列的视频上下文组里因此没有单元 2 的
 * 影子上下文（AV1 的作业无处提交）。with_legacy 为 1 时配 VDPU121 的节点、with_jpeg
 * 为 1 时配 RKJPEGD 的节点：能力回答因此报出旧格式或 JPEG 的六项、解码队列的组里
 * 有 SHADOW_LEG 或 SHADOW_JPG。其余节点与开关相同。 */
static void
open_record_device_ex(int with_aux, int with_jpeg, int with_legacy)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HRTTABLE hrt_table;
   struct d3d12_ddi_tables tables;
   struct fake_adapter *a;
   unsigned u, node;

   fake_reset();
   d3d12_fake_rt_reset_records(&rt);
   a = &g_adapters[g_adapter_count++];
   a->ours = 1;
   a->luid_low = g_adapter_count;
   a->nodes[0].name = L"Mali-G610 CSF";
   a->nodes[0].engine_type = DXGK_ENGINE_TYPE_3D;
   node = 1;
   for (u = 0; u < 3; ++u) {
      if (!with_aux && u == 1)
         continue;
      a->nodes[node].name = unit_names[u];
      a->nodes[node].engine_type = unit_engine[u];
      ++node;
   }
   if (with_legacy) {
      a->nodes[node].name = L"VDPU121";
      a->nodes[node].engine_type = DXGK_ENGINE_TYPE_VIDEO_DECODE;
      ++node;
   }
   if (with_jpeg) {
      a->nodes[node].name = L"RKJPEGD";
      a->nodes[node].engine_type = DXGK_ENGINE_TYPE_VIDEO_DECODE;
      ++node;
   }
   a->node_count = node;
   a->switches_on = 1;
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   d3d12_fake_backend_install();

   memset(&record_cmd_list_table, 0, sizeof record_cmd_list_table);
   hrt_table.handle = RECORD_3D_TABLE;
   CHECK(SUCCEEDED(rt.funcs.pfnFillDDITable(
      open_args.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
      &record_cmd_list_table, sizeof record_cmd_list_table, 0, hrt_table)));
   memset(&record_decode_table, 0, sizeof record_decode_table);
   hrt_table.handle = RECORD_DECODE_TABLE;
   CHECK(SUCCEEDED(rt.funcs.pfnFillDDITable(
      open_args.hAdapter, D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE,
      &record_decode_table, sizeof record_decode_table, 0, hrt_table)));

   memset(&record_core_table, 0, sizeof record_core_table);
   memset(&record_queue_table, 0, sizeof record_queue_table);
   memset(&tables, 0, sizeof tables);
   tables.device_core = &record_core_table;
   tables.command_list = &record_cmd_list_table;
   tables.command_queue = &record_queue_table;
   d3d12_ddi_area_command_lists(&tables);
   d3d12_ddi_area_queues(&tables);

   memset(&dev, 0, sizeof dev);
   memset(&args, 0, sizeof args);
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version（与 d3d12_video_list_test.c 同值）。 */
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(SUCCEEDED(d3d12_device_create(open_args.hAdapter, &args)));
   sink_reset();
}

static void
open_record_device(void)
{
   open_record_device_ex(1, 0, 0);
}

/* 配了 RKJPEGD 节点的设备：用于 JPEG 的录制用例。 */
static void
open_record_device_jpeg(void)
{
   open_record_device_ex(1, 1, 0);
}

/* 配了 VDPU121 与 RKJPEGD 两个节点（开发板配置 A 的解码单元形状）：旧格式与 JPEG
 * 的堆都能建，解码队列的组里有 SHADOW_LEG 与 SHADOW_JPG。 */
static void
open_record_device_legacy(void)
{
   open_record_device_ex(1, 1, 1);
}

static void
close_record_device(void)
{
   d3d12_device_destroy(record_hdevice());
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
   memset(&dev, 0, sizeof dev);
}

/* VDPU121 有节点时，MPEG-1 的解码器与堆仍按"没报出"拒绝（与能力回答同一份计划）；
 * MPEG1_AND_MPEG2 照旧建得出来。 */
static void
case_mpeg1_not_reported(void)
{
   const D3D12DDI_HPROTECTEDRESOURCESESSION_0030 none = { 0 };
   void *mem;
   unsigned char *dmem;
   HRESULT hr;

   open_record_device_legacy();
   mem = heap_mem_alloc(65536);
   dmem = calloc(1, sizeof(struct d3d12_video_decoder));
   CHECK(mem != NULL && dmem != NULL);

   sink_reset();
   CHECK(create_decoder(&guid_mpeg1, &guid_none, 0, 0, none, dmem) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreateVideoDecoder: reject field=profile-not-reported"));
   sink_reset();
   hr = create_heap(&guid_mpeg1, &guid_none, 0, 0, none, 352, 288,
                    DXGI_FORMAT_NV12, 4, mem);
   CHECK(hr == E_INVALIDARG);
   if (SUCCEEDED(hr)) /* 堆在登记链上，不拆就释放内存会让后面的用例走坏链 */
      destroy_heap(mem);
   CHECK(sink_contains(
      "pfnCreateVideoDecoderHeap: reject field=profile-not-reported"));

   CHECK(create_decoder(&guid_mpeg2and1, &guid_none, 0, 0, none, dmem) == S_OK);
   destroy_decoder(dmem);
   free(mem);
   free(dmem);
   close_record_device();
}

static HRESULT
record_pool_create(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   CHECK(d3d12_cmd_pool_private_size() <= sizeof record_pool_mem);
   memset(&args, 0, sizeof args);
   memset(&hPool, 0, sizeof hPool);
   hPool.pDrvPrivate = record_pool_mem;
   return record_core_table.pfnCreateCommandPool(record_hdevice(), &args,
                                                hPool);
}

static void
record_pool_destroy(void)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hPool, 0, sizeof hPool);
   hPool.pDrvPrivate = record_pool_mem;
   record_core_table.pfnDestroyCommandPool(record_hdevice(), hPool);
}

static HRESULT
record_recorder_create(void)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   CHECK(d3d12_cmd_recorder_private_size() <= sizeof record_recorder_mem);
   memset(&args, 0, sizeof args);
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE;
   memset(&hRecorder, 0, sizeof hRecorder);
   hRecorder.pDrvPrivate = record_recorder_mem;
   return record_core_table.pfnCreateCommandRecorder(record_hdevice(), &args,
                                                     hRecorder);
}

static void
record_recorder_set_target(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hRecorder, 0, sizeof hRecorder);
   hRecorder.pDrvPrivate = record_recorder_mem;
   memset(&hPool, 0, sizeof hPool);
   hPool.pDrvPrivate = record_pool_mem;
   record_core_table.pfnCommandRecorderSetCommandPoolAsTarget(
      record_hdevice(), hRecorder, hPool);
}

static void
record_recorder_destroy(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(&hRecorder, 0, sizeof hRecorder);
   hRecorder.pDrvPrivate = record_recorder_mem;
   record_core_table.pfnDestroyCommandRecorder(record_hdevice(), hRecorder);
}

static D3D12DDI_HCOMMANDLIST
record_list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = record_list_mem;
   return h;
}

static struct d3d12_video_list *
record_list(void)
{
   return (struct d3d12_video_list *)record_list_mem;
}

static HRESULT
record_list_create(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   CHECK(d3d12_video_list_private_size() <= sizeof record_list_mem);
   memset(&args, 0, sizeof args);
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE;
   memset(&hList, 0, sizeof hList);
   hList.pDrvPrivate = record_list_mem;
   memset(&hRTList, 0, sizeof hRTList);
   hRTList.handle = &rt;
   return record_core_table.pfnCreateCommandList(record_hdevice(), &args, hList,
                                                 hRTList);
}

static void
record_list_reset(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof args);
   args.hDrvCommandRecorder.pDrvPrivate = record_recorder_mem;
   record_cmd_list_table.pfnResetCommandList(record_list_handle(), &args);
}

static void
record_list_close(void)
{
   record_cmd_list_table.pfnCloseCommandList(record_list_handle());
}

static void
record_list_destroy(void)
{
   record_core_table.pfnDestroyCommandList(record_hdevice(),
                                           record_list_handle());
}

/* 一份完整的帧输入：H.264、输出 NV12 的层 5、码流偏移 13 大小 1000、参考 1 项。 */
static void
record_frame_init(void)
{
   unsigned i;

   memset(&frame, 0, sizeof frame);
   memcpy(frame.pic, k_dump_pcm_176x144_pic[0], sizeof frame.pic);
   memcpy(frame.qm, k_dump_pcm_176x144_qm[0], sizeof frame.qm);
   for (i = 0; i < 3; ++i)
      memcpy(frame.slices + i * sizeof(DXVA_Slice_H264_Short),
             k_dump_pcm_176x144_slices[0][0], sizeof(DXVA_Slice_H264_Short));

   fake_texture(&frame.output_res, DXGI_FORMAT_NV12, 1, 17);
   frame.out.hDrvOutputTexture2D.pDrvPrivate = &frame.output_res;
   frame.out.OutputSubresource = 5;

   fake_buffer(&frame.bitstream_res, 65536);
   frame.in.CompressedBitstream.hDrvBuffer.pDrvPrivate = &frame.bitstream_res;
   frame.in.CompressedBitstream.Offset = 13;
   frame.in.CompressedBitstream.Size = 1000;

   frame.in.NumFrameArguments = 3;
   frame.in.FrameArguments[0].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
   frame.in.FrameArguments[0].pData = frame.pic;
   frame.in.FrameArguments[0].Size = (UINT)sizeof frame.pic;
   frame.in.FrameArguments[1].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_INVERSE_QUANTIZATION_MATRIX;
   frame.in.FrameArguments[1].pData = frame.qm;
   frame.in.FrameArguments[1].Size = (UINT)sizeof frame.qm;
   frame.in.FrameArguments[2].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
   frame.in.FrameArguments[2].pData = frame.slices;
   frame.in.FrameArguments[2].Size = (UINT)sizeof frame.slices;

   fake_texture(&frame.ref_res, DXGI_FORMAT_NV12, 1, 17);
   for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i) {
      frame.ref_texture[i].pDrvPrivate = &frame.ref_res;
      frame.ref_subresource[i] = 0;
      memset(&frame.ref_heap[i], 0, sizeof frame.ref_heap[i]);
   }
   frame.in.ReferenceFrames.hDrvTexture2Ds = frame.ref_texture;
   frame.in.ReferenceFrames.pSubresources = frame.ref_subresource;
   frame.in.ReferenceFrames.hDrvVideoDecoderHeaps = frame.ref_heap;
   frame.in.ReferenceFrames.NumTexture2Ds = 1;
   frame.in.hDrvVideoDecoderHeap.pDrvPrivate = record_heap_mem;
}

/* 一次转换的一套通过取值：参考纹理 NV12 1920×1088 的层 5（子资源 5），目的资源
 * NV12 960×544 的子资源 0，输出 960×540，两侧 BT.709 限范围（8）。各用例只改
 * 自己要核对的那一项。 */
static void
record_conv_init(void)
{
   record_frame_init();
   fake_texture_size(&frame.output_res, DXGI_FORMAT_NV12, 1, 1, 960u, 544u);
   frame.out.OutputSubresource = 0;
   fake_texture_size(&frame.conv_ref_res, DXGI_FORMAT_NV12, 1, 17, 1920u, 1088u);
   frame.out.ConversionArguments.Enable = TRUE;
   frame.out.ConversionArguments.hDrvReferenceTexture2D.pDrvPrivate =
      &frame.conv_ref_res;
   frame.out.ConversionArguments.ReferenceSubresource = 5;
   frame.out.ConversionArguments.OutputWidth = 960;
   frame.out.ConversionArguments.OutputHeight = 540;
   frame.out.ConversionArguments.DecodeColorSpace =
      DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
   frame.out.ConversionArguments.OutputColorSpace =
      DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
}

/* testorig.jpg 的两张量化表（与公共层 VideoJpegState_test.cpp 的 jpg_testorig_q0、
 * jpg_testorig_q1 同一份值）。 */
static const uint16_t jpeg_qmatrix[2][64] = {
   {
      8, 6, 6, 7, 6, 5, 8, 7, 7, 7, 9, 9, 8, 10, 12, 20,
      13, 12, 11, 11, 12, 25, 18, 19, 15, 20, 29, 26, 31, 30, 29, 26,
      28, 28, 32, 36, 46, 39, 32, 34, 44, 35, 28, 28, 40, 55, 41, 44,
      48, 49, 52, 52, 52, 31, 39, 57, 61, 56, 50, 60, 46, 51, 52, 50,
   },
   {
      9, 9, 9, 12, 11, 12, 24, 13, 13, 24, 50, 33, 28, 33, 50, 50,
      50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50,
      50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50,
      50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50,
   },
};

/* 一帧 testorig.jpg 的输入：227×149、三分量 8 位，两张量化表与一张霍夫曼表
 * （与公共层 VideoJpegState_test.cpp 的 setup_testorig 同一份值；那份用例不交
 * 霍夫曼表，这里交一张全 0 的表——录制只核结构大小与副本，表的内容由库判）。输出
 * 是 NV12 的一层一平面，码流偏移 0。 */
static void
record_frame_init_jpeg(void)
{
   DXVA_PicParams_MJPEG pic;
   DXVA_QMatrix_MJPEG qm;

   CHECK(sizeof(DXVA_PicParams_H264) >= sizeof pic);

   memset(&frame, 0, sizeof frame);

   memset(&pic, 0, sizeof pic);
   pic.width = 227;
   pic.height = 149;
   pic.numComponents = 3;
   pic.bitDepth = 8;
   pic.quantizationTableSelector[0] = 0;
   pic.quantizationTableSelector[1] = 1;
   pic.quantizationTableSelector[2] = 1;
   pic.scanOffset[0] = 609; /* 段头之后第一个 SOS 的起点 */
   pic.scanSize[0] = 5770 - 609;
   pic.componentIdentifier[0] = 1;
   pic.componentIdentifier[1] = 2;
   pic.componentIdentifier[2] = 3;
   memcpy(frame.pic, &pic, sizeof pic);

   memset(&qm, 0, sizeof qm);
   memcpy(qm.quantvals[0], jpeg_qmatrix[0], sizeof jpeg_qmatrix[0]);
   memcpy(qm.quantvals[1], jpeg_qmatrix[1], sizeof jpeg_qmatrix[1]);
   memcpy(frame.jpeg_qm, &qm, sizeof qm);

   memset(frame.huff, 0, sizeof frame.huff);

   fake_texture(&frame.output_res, DXGI_FORMAT_NV12, 1, 1);
   frame.out.hDrvOutputTexture2D.pDrvPrivate = &frame.output_res;
   frame.out.OutputSubresource = 0;

   fake_buffer(&frame.bitstream_res, 65536);
   frame.in.CompressedBitstream.hDrvBuffer.pDrvPrivate = &frame.bitstream_res;
   frame.in.CompressedBitstream.Offset = 0;
   frame.in.CompressedBitstream.Size = 5770;

   frame.in.NumFrameArguments = 3;
   frame.in.FrameArguments[0].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
   frame.in.FrameArguments[0].pData = frame.pic;
   frame.in.FrameArguments[0].Size = (UINT)sizeof pic;
   frame.in.FrameArguments[1].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_INVERSE_QUANTIZATION_MATRIX;
   frame.in.FrameArguments[1].pData = frame.jpeg_qm;
   frame.in.FrameArguments[1].Size = (UINT)sizeof qm;
   frame.in.FrameArguments[2].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0097_HUFFMAN_TABLE;
   frame.in.FrameArguments[2].pData = frame.huff;
   frame.in.FrameArguments[2].Size = (UINT)sizeof frame.huff;

   fake_texture(&frame.ref_res, DXGI_FORMAT_NV12, 1, 1);
   frame.in.ReferenceFrames.hDrvTexture2Ds = frame.ref_texture;
   frame.in.ReferenceFrames.pSubresources = frame.ref_subresource;
   frame.in.ReferenceFrames.hDrvVideoDecoderHeaps = frame.ref_heap;
   frame.in.ReferenceFrames.NumTexture2Ds = 0;
   frame.in.hDrvVideoDecoderHeap.pDrvPrivate = record_heap_mem;
}

/* 新建一张列表并复位进入录制态。 */
static void
record_begin(void)
{
   memset(record_list_mem, 0, sizeof record_list_mem);
   CHECK(record_list_create() == S_OK);
   record_list_reset();
   CHECK(d3d12_video_list_state(record_list()) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

/* 调一次录制入口。 */
static void
record_call(void)
{
   D3D12DDI_HVIDEODECODER_0020 hDecoder;

   memset(&hDecoder, 0, sizeof hDecoder);
   hDecoder.pDrvPrivate = record_decoder_mem;
   record_decode_table.pfnDecodeFrame(record_list_handle(), hDecoder, &frame.out,
                                      &frame.in);
}

/* 一次被拒绝的录制：一行原因（含短词）、列表进入出错态、没有记录。 */
static void
record_reject(const char *expect)
{
   sink_reset();
   record_call();
   if (!sink_contains(expect))
      fprintf(stderr, "expected log text: %s\n", expect);
   CHECK(sink_contains(expect));
   CHECK(d3d12_video_list_record_count(record_list()) == 0);
   CHECK(d3d12_video_list_state(record_list()) == D3D12_CMD_LIST_STATE_ERROR);
}

static void
case_record(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_dec_cmd *cmd;
   uint64_t heap_bytes;
   unsigned i;

   open_record_device();

   /* 表与执行器表：解码列表表的 pfnDecodeFrame 是录制入口，执行器表 DECODE_FRAME
    * 那一行是执行函数（本单元是占位实现）。 */
   CHECK(record_decode_table.pfnDecodeFrame == d3d12_video_dec_decode_frame);
   CHECK(d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute ==
         d3d12_video_dec_exec_execute);
   CHECK(strcmp(d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].name,
                "DECODE_FRAME") == 0);

   record_decoder_mem = calloc(1, sizeof(struct d3d12_video_decoder));
   CHECK(record_decoder_mem != NULL);
   CHECK(create_decoder(&guid_h264, &guid_none, 0, 0,
                        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 },
                        record_decoder_mem) == S_OK);
   heap_bytes = calc_heap_size(&guid_h264, &guid_none, 1920, 1088,
                               DXGI_FORMAT_NV12, 17);
   record_heap_mem = heap_mem_alloc(heap_bytes);
   CHECK(record_heap_mem != NULL);
   CHECK(create_heap(&guid_h264, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                     DXGI_FORMAT_NV12, 17, record_heap_mem) == S_OK);
   CHECK(record_pool_create() == S_OK);
   CHECK(record_recorder_create() == S_OK);
   record_recorder_set_target();

   /* 1. H.264 一帧：图像参数、量化矩阵、片控制 3 片，码流偏移 13、大小 1000，
    * 输出数组层 5。记一条，副本与原件逐字节相同。 */
   record_frame_init();
   record_begin();
   sink_reset();
   record_call();
   CHECK(sink_count("reject field=") == 0);
   CHECK(d3d12_video_list_record_count(record_list()) == 1);
   record = d3d12_video_list_first_record(record_list());
   CHECK(record != NULL);
   CHECK(record->kind == D3D12_VIDEO_CMD_DECODE_FRAME);
   CHECK(record->bytes == sizeof(struct d3d12_video_dec_cmd));
   cmd = d3d12_video_cmd_payload(record);
   CHECK(cmd->decoder == (struct d3d12_video_decoder *)record_decoder_mem);
   CHECK(cmd->heap == (struct d3d12_video_decoder_heap *)record_heap_mem);
   CHECK(cmd->codec == VCORE_C_CODEC_H264);
   CHECK(cmd->frame == 1);
   CHECK(cmd->output == &frame.output_res);
   CHECK(cmd->output_subresource == 5);
   CHECK(cmd->output_plane == 0);
   CHECK(cmd->bitstream == &frame.bitstream_res);
   CHECK(cmd->bitstream_offset == 13);
   CHECK(cmd->bitstream_size == 1000);
   CHECK(cmd->pic != NULL && cmd->pic != frame.pic);
   CHECK(memcmp(cmd->pic, frame.pic, sizeof frame.pic) == 0);
   CHECK(cmd->qm != NULL && cmd->qm != frame.qm);
   CHECK(memcmp(cmd->qm, frame.qm, sizeof frame.qm) == 0);
   CHECK(cmd->slices != NULL && cmd->slices != frame.slices);
   CHECK(memcmp(cmd->slices, frame.slices, sizeof frame.slices) == 0);
   CHECK(cmd->slice_size == sizeof(DXVA_Slice_H264_Short));
   CHECK(cmd->slice_count == 3);
   CHECK(cmd->ref_count == 1);
   CHECK(cmd->refs != NULL);
   CHECK(cmd->refs[0].resource == &frame.ref_res);
   CHECK(cmd->refs[0].subresource == 0);
   CHECK(cmd->refs[0].heap == NULL);
   CHECK(((struct d3d12_video_decoder *)record_decoder_mem)->frames == 1);
   record_list_close();
   CHECK(d3d12_video_list_state(record_list()) == D3D12_CMD_LIST_STATE_CLOSED);
   record_list_destroy();

   /* 2. 直方图：Y、U、V 各一项，三段紧挨着排在一份 3072 字节的缓冲里（偏移 0、
    * 1024、2048），收下并逐项记进命令记录；A 分量不给。 */
   record_frame_init();
   fake_buffer(&frame.hist_res, 3072u);
   for (i = 0; i < 3; ++i) {
      frame.out.Histograms[i].hDrvBuffer.pDrvPrivate = &frame.hist_res;
      frame.out.Histograms[i].Offset = 1024u * i;
   }
   record_begin();
   sink_reset();
   record_call();
   CHECK(sink_count("reject field=") == 0);
   CHECK(d3d12_video_list_record_count(record_list()) == 1);
   record = d3d12_video_list_first_record(record_list());
   CHECK(record != NULL);
   cmd = d3d12_video_cmd_payload(record);
   for (i = 0; i < 3; ++i) {
      CHECK(cmd->hist[i].resource == &frame.hist_res);
      CHECK(cmd->hist[i].offset == 1024u * i);
   }
   CHECK(cmd->hist[3].resource == NULL);
   CHECK(cmd->conv.enable == 0);
   CHECK(cmd->conv.native_internal == 0);
   record_list_close();
   record_list_destroy();

   /* 3. 直方图的四处拒绝：偏移没有按 256 对齐、末尾越过缓冲、A 分量给了缓冲、
    * 没有给缓冲却带了偏移。 */
   record_frame_init();
   fake_buffer(&frame.hist_res, 3072u);
   frame.out.Histograms[0].hDrvBuffer.pDrvPrivate = &frame.hist_res;
   frame.out.Histograms[0].Offset = 1000u;
   record_begin();
   record_reject("reject field=hist-align value=1000");
   record_list_destroy();

   record_frame_init();
   fake_buffer(&frame.hist_res, 3072u);
   frame.out.Histograms[0].hDrvBuffer.pDrvPrivate = &frame.hist_res;
   frame.out.Histograms[0].Offset = 2304u;
   record_begin();
   record_reject("reject field=hist-size value=3328");
   record_list_destroy();

   record_frame_init();
   fake_buffer(&frame.hist_res, 1024u);
   frame.out.Histograms[3].hDrvBuffer.pDrvPrivate = &frame.hist_res;
   record_begin();
   record_reject("reject field=hist-component value=3");
   record_list_destroy();

   record_frame_init();
   fake_buffer(&frame.hist_res, 1024u);
   frame.out.Histograms[0].Offset = 256u;
   record_begin();
   record_reject("reject field=hist-offset value=256");
   record_list_destroy();

   /* 4. 转换：参考纹理 NV12 1920×1088 的层 5（子资源 5），目的资源 NV12
    * 960×544 的子资源 0，输出 960×540，两侧 BT.709 限范围（8）。收下；解码写
    * 参考纹理，转换的目的另记在 conv。 */
   record_conv_init();
   record_begin();
   sink_reset();
   record_call();
   CHECK(sink_count("reject field=") == 0);
   CHECK(d3d12_video_list_record_count(record_list()) == 1);
   record = d3d12_video_list_first_record(record_list());
   CHECK(record != NULL);
   cmd = d3d12_video_cmd_payload(record);
   CHECK(cmd->output == &frame.conv_ref_res);
   CHECK(cmd->output_subresource == 5);
   CHECK(cmd->conv.enable == 1);
   CHECK(cmd->conv.reference == &frame.conv_ref_res);
   CHECK(cmd->conv.reference_subresource == 5);
   CHECK(cmd->conv.output == &frame.output_res);
   CHECK(cmd->conv.output_subresource == 0);
   CHECK(cmd->conv.output_width == 960);
   CHECK(cmd->conv.output_height == 540);
   CHECK(cmd->conv.decode_color_space == 8);
   CHECK(cmd->conv.output_color_space == 8);
   CHECK(cmd->conv.native_internal == 0);
   record_list_close();
   record_list_destroy();

   /* 5. 参考纹理为空：收下，解码写进堆内原生面（native_internal 为 1），记录里
    * 的输出为空。 */
   record_conv_init();
   frame.out.ConversionArguments.hDrvReferenceTexture2D.pDrvPrivate = NULL;
   record_begin();
   sink_reset();
   record_call();
   CHECK(sink_count("reject field=") == 0);
   CHECK(d3d12_video_list_record_count(record_list()) == 1);
   record = d3d12_video_list_first_record(record_list());
   CHECK(record != NULL);
   cmd = d3d12_video_cmd_payload(record);
   CHECK(cmd->output == NULL);
   CHECK(cmd->output_subresource == 0);
   CHECK(cmd->conv.reference == NULL);
   CHECK(cmd->conv.reference_subresource == 0);
   CHECK(cmd->conv.output == &frame.output_res);
   CHECK(cmd->conv.native_internal == 1);
   record_list_close();
   record_list_destroy();

   /* 6. 转换的拒绝（期望取 d3d12_video_dec_post_rules.h 的判定）：输出宽 961、
    * 目的资源小于输出宽、参考纹理的格式与堆不同、参考纹理小于解码尺寸、参考
    * 纹理的子资源是平面 1、解码一侧的颜色空间与格式的类型不符、输出 P010 只作
    * 输入。 */
   record_conv_init();
   frame.out.ConversionArguments.OutputWidth = 961;
   record_begin();
   record_reject("reject field=output-size value=961");
   record_list_destroy();

   record_conv_init();
   fake_texture_size(&frame.output_res, DXGI_FORMAT_NV12, 1, 1, 900u, 544u);
   record_begin();
   record_reject("reject field=conv-output-size value=900");
   record_list_destroy();

   record_conv_init();
   fake_texture_size(&frame.conv_ref_res, DXGI_FORMAT_P010, 1, 1, 1920u, 1088u);
   frame.out.ConversionArguments.ReferenceSubresource = 0;
   record_begin();
   record_reject("reject field=conv-reference-format value=104");
   record_list_destroy();

   record_conv_init();
   fake_texture_size(&frame.conv_ref_res, DXGI_FORMAT_NV12, 1, 1, 1280u, 720u);
   frame.out.ConversionArguments.ReferenceSubresource = 0;
   record_begin();
   record_reject("reject field=conv-reference-size value=1280");
   record_list_destroy();

   record_conv_init();
   frame.out.ConversionArguments.ReferenceSubresource = 22;
   record_begin();
   record_reject("reject field=conv-reference-subresource value=22");
   record_list_destroy();

   /* 解码一侧的颜色空间取 17（RGB 全范围 BT.2020，与 NV12 的类型不符）：共用
    * 判定的 reason 是 color-space。 */
   record_conv_init();
   frame.out.ConversionArguments.DecodeColorSpace =
      DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020;
   record_begin();
   record_reject("reject field=color-space value=17");
   record_list_destroy();

   /* 未定与自定义的取值各输入一遍：DecodeColorSpace 取 4（RESERVED）、
    * 0xFFFFFFFF（CUSTOM），OutputColorSpace 取 4（RESERVED）。同一处拒绝，补
    * 充文字带两侧的取值。 */
   record_conv_init();
   frame.out.ConversionArguments.DecodeColorSpace = DXGI_COLOR_SPACE_RESERVED;
   record_begin();
   record_reject("reject field=color-space value=4 decode-cs=4 out-cs=8");
   record_list_destroy();

   record_conv_init();
   frame.out.ConversionArguments.DecodeColorSpace =
      (DXGI_COLOR_SPACE_TYPE)0xFFFFFFFFu;
   record_begin();
   record_reject("reject field=color-space value=4294967295");
   record_list_destroy();

   record_conv_init();
   frame.out.ConversionArguments.OutputColorSpace = DXGI_COLOR_SPACE_RESERVED;
   record_begin();
   record_reject("reject field=color-space value=8 decode-cs=8 out-cs=4");
   record_list_destroy();

   /* 输出 P010：规则头只核 NV12、P010 两种，共用判定按方向位拒绝（P010 只作
    * 视频处理的输入）。 */
   record_conv_init();
   fake_texture_size(&frame.output_res, DXGI_FORMAT_P010, 1, 1, 960u, 544u);
   record_begin();
   record_reject("reject field=output-format value=104");
   record_list_destroy();

   /* 7. 片控制的字节数不是结构大小的倍数；图像参数两份；没有片控制。 */
   record_frame_init();
   frame.in.FrameArguments[2].Size = (UINT)sizeof(DXVA_Slice_H264_Short) + 1u;
   record_begin();
   record_reject("reject field=slice-size value=11");
   record_list_destroy();

   record_frame_init();
   frame.in.FrameArguments[1].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
   frame.in.FrameArguments[1].pData = frame.pic;
   frame.in.FrameArguments[1].Size = (UINT)sizeof frame.pic;
   record_begin();
   record_reject("reject field=pic-count value=2");
   record_list_destroy();

   record_frame_init();
   frame.in.NumFrameArguments = 2;
   record_begin();
   record_reject("reject field=slice-count value=0");
   record_list_destroy();

   /* 8. 码流越过缓冲 1 字节；大小 0。 */
   record_frame_init();
   frame.in.CompressedBitstream.Offset = 65536u - 1000u + 1u;
   record_begin();
   record_reject("reject field=bitstream-range value=65537");
   record_list_destroy();

   record_frame_init();
   frame.in.CompressedBitstream.Size = 0;
   record_begin();
   record_reject("reject field=bitstream-range value=13");
   record_list_destroy();

   /* 9. 输出子资源 22（17 层 1 级，平面 1）；输出格式与堆不同。 */
   record_frame_init();
   frame.out.OutputSubresource = 22;
   record_begin();
   record_reject("reject field=output-plane value=22");
   record_list_destroy();

   record_frame_init();
   fake_texture(&frame.output_res, DXGI_FORMAT_P010, 1, 17);
   record_begin();
   record_reject("reject field=output-format value=104");
   record_list_destroy();

   /* 10. 参考个数 18，堆的 DPB 17。 */
   record_frame_init();
   frame.in.ReferenceFrames.NumTexture2Ds = 18;
   record_begin();
   record_reject("reject field=ref-count value=18");
   record_list_destroy();

   /* 11. 转换开而输出宽高为 0：按规则头拒绝（原"转换未启用"一行改成逐项核对）。 */
   record_conv_init();
   frame.out.ConversionArguments.OutputWidth = 0;
   frame.out.ConversionArguments.OutputHeight = 0;
   record_begin();
   record_reject("reject field=output-size value=0");
   record_list_destroy();

   /* 12. 帧参数的种类 3 与 7：同一个短词，取值各写一行。 */
   record_frame_init();
   frame.in.FrameArguments[2].Type =
      (D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020)3;
   record_begin();
   record_reject("reject field=arg-type value=3");
   record_list_destroy();

   record_frame_init();
   frame.in.FrameArguments[2].Type =
      (D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020)7;
   record_begin();
   record_reject("reject field=arg-type value=7");
   record_list_destroy();

   /* 13. 出错之后再录一帧：列表保持出错态，录制先导按转换表"忽略"，不再记录、
    * 不再写行。 */
   record_frame_init();
   frame.in.CompressedBitstream.Size = 0;
   record_begin();
   record_reject("reject field=bitstream-range value=13");
   record_frame_init();
   sink_reset();
   record_call();
   CHECK(sink_count("reject field=") == 0);
   CHECK(d3d12_video_list_record_count(record_list()) == 0);
   record_list_destroy();

   /* 14. VP9 一帧带一份 Type=1、Size=0 的帧参数：没有量化矩阵的格式不接受这一
    * 项（0 == 0 若判过，录制一侧对 0 字节的副本回空、不置错，这一帧会既不记录
    * 也不写原因）。列表出错、短词 qm-size、不记录。 */
   {
      uint8_t vp9_pic[sizeof(DXVA_PicParams_VP9)];
      uint8_t vp9_slice[sizeof(DXVA_Slice_VPx_Short)];
      D3D12DDI_HVIDEODECODER_0020 hDecoder;
      void *vdec = calloc(1, sizeof(struct d3d12_video_decoder));
      void *vheap;

      CHECK(vdec != NULL);
      CHECK(create_decoder(&guid_vp9_p0, &guid_none, 0, 0,
                           (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 },
                           vdec) == S_OK);
      vheap = heap_mem_alloc(calc_heap_size(&guid_vp9_p0, &guid_none, 1920,
                                            1088, DXGI_FORMAT_NV12, 17));
      CHECK(vheap != NULL);
      CHECK(create_heap(&guid_vp9_p0, &guid_none, 0, 0,
                        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920,
                        1088, DXGI_FORMAT_NV12, 17, vheap) == S_OK);

      memset(vp9_pic, 0, sizeof vp9_pic);
      memset(vp9_slice, 0, sizeof vp9_slice);
      record_frame_init();
      frame.in.hDrvVideoDecoderHeap.pDrvPrivate = vheap;
      frame.in.FrameArguments[0].pData = vp9_pic;
      frame.in.FrameArguments[0].Size = (UINT)sizeof vp9_pic;
      frame.in.FrameArguments[1].Type =
         (D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020)1;
      frame.in.FrameArguments[1].pData = vp9_pic;
      frame.in.FrameArguments[1].Size = 0;
      frame.in.FrameArguments[2].pData = vp9_slice;
      frame.in.FrameArguments[2].Size = (UINT)sizeof vp9_slice;

      record_begin();
      sink_reset();
      memset(&hDecoder, 0, sizeof hDecoder);
      hDecoder.pDrvPrivate = vdec;
      record_decode_table.pfnDecodeFrame(record_list_handle(), hDecoder,
                                         &frame.out, &frame.in);
      CHECK(sink_contains("reject field=qm-size value=0 codec=VP9 Profile 0"));
      CHECK(d3d12_video_list_record_count(record_list()) == 0);
      CHECK(d3d12_video_list_state(record_list()) ==
            D3D12_CMD_LIST_STATE_ERROR);
      record_list_destroy();

      destroy_heap(vheap);
      free(vheap);
      destroy_decoder(vdec);
      free(vdec);
   }

   /* 整组的收尾：帧号只在成功录制时加一（本组收下的四帧是首帧、直方图一帧、
    * 参考纹理一帧与堆内原生面一帧），登记链与堆都要拆干净。 */
   CHECK(((struct d3d12_video_decoder *)record_decoder_mem)->frames == 4);
   record_pool_destroy();
   destroy_heap(record_heap_mem);
   free(record_heap_mem);
   destroy_decoder(record_decoder_mem);
   free(record_decoder_mem);
   close_record_device();

   /* 10. JPEG 一帧的霍夫曼表副本。第二台设备：RKJPEGD 有节点（4），能力回答因此
    * 报出 JPEG 的六项，解码器与解码器堆按 MJPEG 4:2:0 建。 */
   open_record_device_jpeg();
   record_decoder_mem = calloc(1, sizeof(struct d3d12_video_decoder));
   CHECK(record_decoder_mem != NULL);
   CHECK(create_decoder(&guid_mjpeg_420, &guid_none, 0, 0,
                        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 },
                        record_decoder_mem) == S_OK);
   heap_bytes = calc_heap_size(&guid_mjpeg_420, &guid_none, 227, 149,
                               DXGI_FORMAT_NV12, 2);
   record_heap_mem = heap_mem_alloc(heap_bytes);
   CHECK(record_heap_mem != NULL);
   CHECK(create_heap(&guid_mjpeg_420, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 227, 149,
                     DXGI_FORMAT_NV12, 2, record_heap_mem) == S_OK);
   CHECK(record_pool_create() == S_OK);
   CHECK(record_recorder_create() == S_OK);
   record_recorder_set_target();

   /* 图像参数、量化矩阵与霍夫曼表各拷一份，片控制 0 份。 */
   record_frame_init_jpeg();
   record_begin();
   sink_reset();
   record_call();
   CHECK(sink_count("reject field=") == 0);
   CHECK(d3d12_video_list_record_count(record_list()) == 1);
   record = d3d12_video_list_first_record(record_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_DECODE_FRAME);
   cmd = d3d12_video_cmd_payload(record);
   CHECK(cmd->codec == VCORE_C_CODEC_MJPEG_420);
   CHECK(cmd->pic != NULL && cmd->pic != frame.pic);
   CHECK(memcmp(cmd->pic, frame.pic, sizeof(DXVA_PicParams_MJPEG)) == 0);
   CHECK(cmd->qm != NULL && cmd->qm != frame.jpeg_qm);
   CHECK(memcmp(cmd->qm, frame.jpeg_qm, sizeof(DXVA_QMatrix_MJPEG)) == 0);
   CHECK(cmd->huff != NULL && cmd->huff != frame.huff);
   CHECK(cmd->huff_size == sizeof(DXVA_HuffmanTable_MJPEG));
   CHECK(memcmp(cmd->huff, frame.huff, cmd->huff_size) == 0);
   CHECK(cmd->slice_count == 0 && cmd->slice_size == 0);
   /* 原件在录制返回之后改写：副本不变。 */
   memset(frame.huff, 0x5A, sizeof frame.huff);
   CHECK(memcmp(cmd->huff, frame.huff, cmd->huff_size) != 0);
   CHECK(((const uint8_t *)cmd->huff)[0] == 0);
   record_list_close();
   record_list_destroy();

   /* 霍夫曼表大小差 1：同一原因连录三次只写一行（同一张列表的内存地址，三次新
    * 建的列表写出的原因句相同）。 */
   record_frame_init_jpeg();
   frame.in.FrameArguments[2].Size = (UINT)sizeof(DXVA_HuffmanTable_MJPEG) - 1u;
   sink_reset();
   record_begin();
   record_call();
   CHECK(d3d12_video_list_record_count(record_list()) == 0);
   CHECK(d3d12_video_list_state(record_list()) == D3D12_CMD_LIST_STATE_ERROR);
   record_list_destroy();
   record_begin();
   record_call();
   CHECK(d3d12_video_list_state(record_list()) == D3D12_CMD_LIST_STATE_ERROR);
   record_list_destroy();
   record_begin();
   record_call();
   CHECK(sink_count("reject field=huff-size value=2175") == 1);
   CHECK(d3d12_video_list_state(record_list()) == D3D12_CMD_LIST_STATE_ERROR);
   record_list_destroy();

   /* 不带量化矩阵与霍夫曼表：只交图像参数也记一条。 */
   record_frame_init_jpeg();
   frame.in.NumFrameArguments = 1;
   record_begin();
   sink_reset();
   record_call();
   CHECK(sink_count("reject field=") == 0);
   CHECK(d3d12_video_list_record_count(record_list()) == 1);
   record = d3d12_video_list_first_record(record_list());
   cmd = d3d12_video_cmd_payload(record);
   CHECK(cmd->huff == NULL && cmd->huff_size == 0);
   CHECK(cmd->qm == NULL && cmd->qm_size == 0);
   record_list_close();
   record_list_destroy();

   record_pool_destroy();
   destroy_heap(record_heap_mem);
   free(record_heap_mem);
   destroy_decoder(record_decoder_mem);
   free(record_decoder_mem);
   close_record_device();
}

/* ---- 接点表：绑定、换队列、解绑与建块重试 ---------------------------------- */

/* 两条解码队列的私有内存；假后端由 open_record_device 装好。 */
static _Alignas(16) unsigned char bind_queue_mem[2][8192];

static HRESULT
bind_queue_create(void *mem)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;

   CHECK(d3d12_queue_private_size() <= sizeof bind_queue_mem[0]);
   memset(&args, 0, sizeof args);
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE;
   memset(&hQueue, 0, sizeof hQueue);
   hQueue.pDrvPrivate = mem;
   memset(&hRTQueue, 0, sizeof hRTQueue);
   hRTQueue.handle = mem;
   return record_core_table.pfnCreateCommandQueue(record_hdevice(), &args, hQueue,
                                                 hRTQueue);
}

static void
bind_queue_destroy(void *mem)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof hQueue);
   hQueue.pDrvPrivate = mem;
   record_core_table.pfnDestroyCommandQueue(record_hdevice(), hQueue);
}

/* 建一个 H.264 解码器堆（1920×1088、NV12、DPB 17）并交出它的私有内存。 */
static void *
bind_heap_alloc(size_t *out_bytes)
{
   const size_t bytes =
      calc_heap_size(&guid_h264, &guid_none, 1920, 1088, DXGI_FORMAT_NV12, 17);
   void *mem = heap_mem_alloc(bytes);

   *out_bytes = bytes;
   CHECK(mem != NULL);
   if (mem != NULL) {
      CHECK(create_heap(&guid_h264, &guid_none, 0, 0,
                        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 1920, 1088,
                        DXGI_FORMAT_NV12, 17, mem) == S_OK);
   }
   return mem;
}

static void
case_bind(void)
{
   struct d3d12_video_dec_core_counts counts;
   struct d3d12_video_decoder_heap *heap;
   struct d3d12_queue *qa;
   struct d3d12_queue *qb;
   const char *why = NULL;
   size_t heap_bytes = 0;
   void *mem;

   open_record_device();
   /* 驱动自有的块要 CPU 可映射：假后端的可写映射打开之后导入的内存对象可写，
    * 映射交回一块按字节数清零的内存。 */
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_video_dec_core_counts_reset();

   CHECK(bind_queue_create(bind_queue_mem[0]) == S_OK);
   CHECK(bind_queue_create(bind_queue_mem[1]) == S_OK);
   qa = (struct d3d12_queue *)bind_queue_mem[0];
   qb = (struct d3d12_queue *)bind_queue_mem[1];

   /* 6. 堆在队列 A 第一次绑定：建块一次（每个块一块驱动自有的堆），登记链上有
    * 它，两个角色句柄都是单元 1 的影子上下文。 */
   mem = bind_heap_alloc(&heap_bytes);
   if (mem == NULL) {
      bind_queue_destroy(bind_queue_mem[1]);
      bind_queue_destroy(bind_queue_mem[0]);
      close_record_device();
      return;
   }
   heap = (struct d3d12_video_decoder_heap *)mem;
   CHECK(d3d12_video_dec_heap_registry_count() == 1u);
   sink_reset();
   CHECK(d3d12_video_dec_heap_bind(heap, qa, &why) == S_OK);
   CHECK(why == NULL);
   d3d12_video_dec_core_counts_get(&counts);
   CHECK(counts.build_calls == 1u);
   CHECK(counts.build_failures == 0u);
   CHECK(counts.blocks > 0u);
   CHECK(counts.heaps == counts.blocks);
   CHECK(counts.rebinds == 0u);
   CHECK(heap->built == 1);
   CHECK(heap->queue == qa);
   CHECK(heap->node_home == (void *)(uintptr_t)D3D12_VIDEO_ROLE_SHADOW_MAIN);
   CHECK(heap->node_job == heap->node_home);
   CHECK(heap->magic == D3D12_VIDEO_DECODER_HEAP_MAGIC);

   /* 接点表的 node_bindings 只填 kmod 那六项：公共层先填好 slot_count、slot[]、
    * ring、rowbuf_va 等字段，最后才调它；把这些字段清掉，帧在入口就被拒。 */
   CHECK(d3d12_video_dec_core_test_bindings(heap) == 0);

   /* 接力不回单元 2 的作业值：CPU 等到完成之后回 0，last_submitted 置 0（主上下文
    * 上这一帧没有作业）。等的这一步用注入的成功顶替，不进内核。 */
   {
      uint64_t last = 0xFFFFFFFFFFFFFFFFull;
      int lost = 1;

      d3d12_video_dec_core_test_fail_wait(1, S_OK);
      CHECK(d3d12_video_dec_core_test_chain(heap, 0x1234u, &last, &lost) == 0u);
      CHECK(last == 0u);
      CHECK(lost == 0);
   }

   /* 7. 同一个堆随后在队列 B 绑定：重绑一次，链上指向 B，块与驱动自有的堆都不动
    * （一台设备一份地址空间）。 */
   {
      const unsigned long blocks = counts.blocks;
      const unsigned long heaps = counts.heaps;
      sink_reset();
      CHECK(d3d12_video_dec_heap_bind(heap, qb, &why) == S_OK);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.rebinds == 1u);
      CHECK(counts.blocks == blocks);
      CHECK(counts.heaps == heaps);
      CHECK(heap->queue == qb);
      CHECK(heap->built == 1);
   }

   /* 8. 队列 B 销毁：解绑（不再指向任何队列、两个句柄为空）；随后拆堆不再等，块
    * 与驱动自有的堆按建的次数放掉。 */
   bind_queue_destroy(bind_queue_mem[1]);
   CHECK(heap->queue == NULL);
   CHECK(heap->node_home == NULL && heap->node_job == NULL);
   CHECK(heap->built == 1);
   {
      const unsigned long waits = counts.waits;
      sink_reset();
      destroy_heap(mem);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.waits == waits);
      CHECK(counts.releases == counts.blocks);
      CHECK(counts.heap_destroys == counts.heaps);
      CHECK(d3d12_video_dec_heap_registry_count() == 0u);
   }
   free(mem);
   bind_queue_destroy(bind_queue_mem[0]);

   /* 9. 建块失败一次、下一帧成功：32 位映射连续失败时每一帧都失败，原因只写第一
    * 行；恢复正常之后那一帧建成。 */
   d3d12_video_dec_core_counts_reset();
   CHECK(bind_queue_create(bind_queue_mem[0]) == S_OK);
   qa = (struct d3d12_queue *)bind_queue_mem[0];
   mem = bind_heap_alloc(&heap_bytes);
   if (mem == NULL) {
      bind_queue_destroy(bind_queue_mem[0]);
      close_record_device();
      return;
   }
   heap = (struct d3d12_video_decoder_heap *)mem;

   d3d12_fake_backend_fail_video_map32(-1, E_OUTOFMEMORY);
   sink_reset();
   CHECK(d3d12_video_dec_heap_bind(heap, qa, &why) == E_FAIL);
   CHECK(why != NULL && strcmp(why, "build") == 0);
   CHECK(heap->built == 0);
   CHECK(sink_count("field=build") == 1);
   why = NULL;
   CHECK(d3d12_video_dec_heap_bind(heap, qa, &why) == E_FAIL);
   CHECK(sink_count("field=build") == 1);
   d3d12_video_dec_core_counts_get(&counts);
   CHECK(counts.build_calls == 2u);
   CHECK(counts.build_failures == 2u);

   d3d12_fake_backend_fail_video_map32(0, 0);
   sink_reset();
   CHECK(d3d12_video_dec_heap_bind(heap, qa, &why) == S_OK);
   d3d12_video_dec_core_counts_get(&counts);
   CHECK(counts.build_calls == 3u);
   CHECK(counts.build_failures == 2u);
   CHECK(heap->built == 1);
   CHECK(heap->queue == qa);

   destroy_heap(mem);
   free(mem);
   bind_queue_destroy(bind_queue_mem[0]);
   d3d12_video_dec_core_counts_get(&counts);
   CHECK(counts.releases == counts.blocks);
   CHECK(counts.heap_destroys == counts.heaps);
   CHECK(d3d12_video_dec_heap_registry_count() == 0u);
   d3d12_fake_backend_set_writable_mapping(0);
   close_record_device();
}

/* 解绑时没有等到作业完成（非设备丢失）：堆被标成"保留地址"，随后的拆堆不解映射、
 * 不拆驱动自有的堆（假后端的视频调用次数不变），原因行写"kept"。 */
static void
case_unbind_keep(void)
{
   struct d3d12_video_dec_core_counts counts;
   struct d3d12_video_decoder_heap *heap;
   struct d3d12_queue *qa;
   const char *why = NULL;
   size_t heap_bytes = 0;
   void *mem;

   open_record_device();
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_video_dec_core_counts_reset();

   CHECK(bind_queue_create(bind_queue_mem[0]) == S_OK);
   qa = (struct d3d12_queue *)bind_queue_mem[0];
   mem = bind_heap_alloc(&heap_bytes);
   if (mem == NULL) {
      bind_queue_destroy(bind_queue_mem[0]);
      close_record_device();
      return;
   }
   heap = (struct d3d12_video_decoder_heap *)mem;
   CHECK(d3d12_video_dec_heap_bind(heap, qa, &why) == S_OK);
   CHECK(heap->built == 1);
   d3d12_video_dec_core_counts_get(&counts);
   CHECK(counts.blocks == counts.heaps);
   if (counts.blocks == 0u || counts.blocks != counts.heaps) {
      destroy_heap(mem);
      free(mem);
      bind_queue_destroy(bind_queue_mem[0]);
      close_record_device();
      return;
   }

   /* 环里有一个在途作业；解绑的等待回一个非设备丢失的失败码。 */
   d3d12_video_dec_core_test_mark_job(heap, 0u, 0x1234u);
   d3d12_video_dec_core_test_fail_wait(1, E_FAIL);
   {
      const unsigned long blocks = counts.blocks;
      const unsigned long heaps = counts.heaps;
      const int calls = d3d12_fake_backend_video_call_count();

      sink_reset();
      bind_queue_destroy(bind_queue_mem[0]);

      /* 解绑：堆标成保留地址、不再指向任何队列；原因行写 kept 并说明拆堆时不释放。 */
      CHECK(heap->keep_va == 1);
      CHECK(heap->queue == NULL);
      CHECK(heap->node_home == NULL && heap->node_job == NULL);
      CHECK(sink_contains("field=unbind value=kept"));
      CHECK(sink_contains("the 32-bit addresses are kept"));

      /* 拆堆：不调放块之外的任何事——不解映射、不拆驱动自有的堆，块数不变。 */
      sink_reset();
      destroy_heap(mem);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.kept == blocks);
      CHECK(counts.heap_destroys == 0u);
      CHECK(counts.heaps == heaps);
      CHECK(d3d12_fake_backend_video_call_count() == calls);
      CHECK(d3d12_video_dec_heap_registry_count() == 0u);
   }
   free(mem);
   d3d12_fake_backend_set_writable_mapping(0);
   close_record_device();
}

/* ---- 执行一帧：拷码流、提交、参考改记与结果 ---------------------------------- */

/* 解码队列的函数表（执行整帧经它，与运行时走同一条路）与队列的私有内存。 */
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 exec_queue_table;
static _Alignas(16) unsigned char exec_queue_mem[8192];

/* 解码器与解码器堆的私有内存；输出纹理与两条参考纹理各自的堆（真实的分配，32 位
 * 地址由视频资源的映射算）。 */
static void *exec_decoder_mem;
static void *exec_heap_mem;
static void *exec_out_heap_mem;
static void *exec_ref_heap_mem;
static void *exec_ref2_heap_mem;
static struct d3d12_heap *exec_out_heap;
static struct d3d12_heap *exec_ref_heap;
static struct d3d12_heap *exec_ref2_heap;
static struct d3d12_resource exec_out_res;
static struct d3d12_resource exec_ref_res;
static struct d3d12_resource exec_ref2_res;
/* 一帧的直方图缓冲：Y、U、V 三段各 1024 字节，紧挨着排在一份缓冲里。 */
static struct d3d12_resource exec_hist_res;

/* 一帧的输入：帧参数的缓冲比向量数据大一号，四种格式共用。 */
struct exec_frame {
   D3D12DDI_VIDEO_DECODE_OUTPUT_STREAM_ARGUMENTS_0041_1 out;
   D3D12DDI_VIDEO_DECODE_INPUT_STREAM_ARGUMENTS_0032 in;
   D3D12DDI_HRESOURCE ref_texture[D3D12_VIDEO_DEC_SURFACE_COUNT];
   UINT ref_subresource[D3D12_VIDEO_DEC_SURFACE_COUNT];
   D3D12DDI_HVIDEODECODERHEAP_0032 ref_heap[D3D12_VIDEO_DEC_SURFACE_COUNT];
   struct d3d12_resource bitstream_res;
   uint8_t pic[1024];
   uint8_t qm[1024];
   uint8_t slices[1024];
};

static struct exec_frame xf;

/* 一块纹理堆（只给地址与布局用，不建图像）。 */
static struct d3d12_heap *
exec_heap_open(void **io_mem, uint64_t bytes)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE h_rt;
   void *mem = calloc(1, d3d12_heap_private_size());

   CHECK(mem != NULL);
   if (mem == NULL)
      return NULL;
   memset(&desc, 0, sizeof desc);
   desc.ByteSize = bytes;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   memset(&hHeap, 0, sizeof hHeap);
   hHeap.pDrvPrivate = mem;
   memset(&h_rt, 0, sizeof h_rt);
   if (FAILED(d3d12_heap_create(record_hdevice(), hHeap, h_rt, &desc))) {
      free(mem);
      return NULL;
   }
   *io_mem = mem;
   return (struct d3d12_heap *)mem;
}

static void
exec_heap_close(void **io_mem)
{
   D3D12DDI_HHEAP hHeap;

   if (io_mem == NULL || *io_mem == NULL)
      return;
   memset(&hHeap, 0, sizeof hHeap);
   hHeap.pDrvPrivate = *io_mem;
   d3d12_heap_destroy(record_hdevice(), hHeap);
   free(*io_mem);
   *io_mem = NULL;
}

/* 一块视频纹理的对象：描述、建纹理时同一份布局（d3d12_video_res_layout_fill）与
 * 所在的堆。不建图像：本用例只用到资源起点、层距与平面偏移。 */
static void
exec_video_texture(struct d3d12_resource *res, struct d3d12_heap *heap,
                   DXGI_FORMAT format, uint32_t width, uint32_t height,
                   uint32_t layers)
{
   struct d3d12_video_res_layout layout;

   fake_texture(res, format, 1, layers);
   res->desc.Width = width;
   res->desc.Height = height;
   res->heap = heap;
   res->offset = 0;
   CHECK(d3d12_video_res_layout_fill(format, width, height, layers,
                                     D3D12_VIDEO_RES_KIND_PLAIN, &layout));
   d3d12_video_res_cache_set(&res->texture.video, &layout);
   res->size = layout.total_size;
}

/* 一帧执行的环境：解码器、解码器堆（heap_w×heap_h 的样本、17 个 DPB）、输出纹理
 * （tex_w×tex_h、1 级 layers 层）与两条参考纹理、命令池与录制器、一张解码列表与一条
 * 解码队列。返回假：环境没建成，调用方直接返回。 */
static int
exec_env_open_at(const GUID *profile, DXGI_FORMAT format, uint32_t heap_w,
                 uint32_t heap_h, uint32_t tex_w, uint32_t tex_h, uint32_t layers)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_video_dec_core_counts_reset();
   sink_reset();

   exec_decoder_mem = calloc(1, sizeof(struct d3d12_video_decoder));
   if (exec_decoder_mem == NULL)
      return 0;
   if (create_decoder(profile, &guid_none, 0, 0,
                      (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 },
                      exec_decoder_mem) != S_OK)
      return 0;
   exec_heap_mem = heap_mem_alloc(calc_heap_size(profile, &guid_none, heap_w,
                                                 heap_h, format, 17));
   if (exec_heap_mem == NULL)
      return 0;
   if (create_heap(profile, &guid_none, 0, 0,
                   (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, heap_w, heap_h,
                   format, 17, exec_heap_mem) != S_OK)
      return 0;

   exec_out_heap = exec_heap_open(&exec_out_heap_mem, 16u << 20);
   exec_ref_heap = exec_heap_open(&exec_ref_heap_mem, 16u << 20);
   exec_ref2_heap = exec_heap_open(&exec_ref2_heap_mem, 16u << 20);
   if (exec_out_heap == NULL || exec_ref_heap == NULL || exec_ref2_heap == NULL)
      return 0;
   exec_video_texture(&exec_out_res, exec_out_heap, format, tex_w, tex_h, layers);
   exec_video_texture(&exec_ref_res, exec_ref_heap, format, tex_w, tex_h, layers);
   exec_video_texture(&exec_ref2_res, exec_ref2_heap, format, tex_w, tex_h, layers);
   /* 三个面各自一段 GPU 地址：后处理把平面起点、行距与缓冲地址写进推常量，用例
    * 按这几段核对取值。 */
   exec_out_res.address = 0x10000000ull;
   exec_ref_res.address = 0x20000000ull;
   exec_ref2_res.address = 0x40000000ull;

   if (record_pool_create() != S_OK)
      return 0;
   if (record_recorder_create() != S_OK)
      return 0;
   record_recorder_set_target();
   if (bind_queue_create(exec_queue_mem) != S_OK)
      return 0;
   /* 先把堆绑到这条队列并建块：块的 CPU 映射要给用例写码流（假后端的缓冲拷贝不搬
    * 字节），工作线程的第一帧因此复用已建好的块。 */
   {
      const char *why = NULL;

      if (d3d12_video_dec_heap_bind(
             (struct d3d12_video_decoder_heap *)exec_heap_mem,
             (struct d3d12_queue *)exec_queue_mem, &why) != S_OK)
         return 0;
   }
   record_begin();
   return 1;
}

/* 1920×1088 样本、1920×1080 的输出纹理（17 层）的常用环境。 */
static int
exec_env_open(const GUID *profile, uint32_t codec, DXGI_FORMAT format)
{
   (void)codec;
   return exec_env_open_at(profile, format, 1920, 1088, 1920, 1080, 17);
}

/* 关掉一个执行环境：列表、池、解码器堆、解码器、队列与三块纹理堆。 */
static void
exec_env_close(void)
{
   if (d3d12_video_list_state(record_list()) == D3D12_CMD_LIST_STATE_RECORDING)
      record_list_close();
   record_list_destroy();
   record_recorder_destroy();
   record_pool_destroy();
   destroy_heap(exec_heap_mem);
   free(exec_heap_mem);
   exec_heap_mem = NULL;
   destroy_decoder(exec_decoder_mem);
   free(exec_decoder_mem);
   exec_decoder_mem = NULL;
   bind_queue_destroy(exec_queue_mem);
   exec_heap_close(&exec_ref2_heap_mem);
   exec_heap_close(&exec_ref_heap_mem);
   exec_heap_close(&exec_out_heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 一帧的输入：编码格式决定帧参数的种类与大小。码流偏移 13，大小取向量数据首帧的
 * 字节数（片表的偏移因此都在码流之内）；输出是输出纹理的层 0；一个参考指向第一条
 * 参考纹理的层 0。 */
static void
exec_frame_init(uint32_t codec, uint32_t frame, uint64_t bitstream_size)
{
   unsigned i;

   memset(&xf, 0, sizeof xf);
   fake_buffer(&xf.bitstream_res, 65536);
   xf.in.CompressedBitstream.hDrvBuffer.pDrvPrivate = &xf.bitstream_res;
   xf.in.CompressedBitstream.Offset = 13;
   xf.in.CompressedBitstream.Size = bitstream_size;
   xf.out.hDrvOutputTexture2D.pDrvPrivate = &exec_out_res;
   xf.out.OutputSubresource = 0;

   switch (codec) {
   case (uint32_t)VCORE_C_CODEC_H264:
      memcpy(xf.pic, k_dump_pcm_176x144_pic[frame], sizeof(DXVA_PicParams_H264));
      memcpy(xf.qm, k_dump_pcm_176x144_qm[frame], sizeof(DXVA_Qmatrix_H264));
      memcpy(xf.slices, k_dump_pcm_176x144_slices[frame][0],
             sizeof(DXVA_Slice_H264_Short));
      xf.in.NumFrameArguments = 3;
      xf.in.FrameArguments[0].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
      xf.in.FrameArguments[0].Size = (UINT)sizeof(DXVA_PicParams_H264);
      xf.in.FrameArguments[1].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_INVERSE_QUANTIZATION_MATRIX;
      xf.in.FrameArguments[1].Size = (UINT)sizeof(DXVA_Qmatrix_H264);
      xf.in.FrameArguments[2].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
      xf.in.FrameArguments[2].Size = (UINT)sizeof(DXVA_Slice_H264_Short);
      break;
   case (uint32_t)VCORE_C_CODEC_HEVC_MAIN:
      memcpy(xf.pic, k_dump_hevc_main_320x240_pic[frame],
             sizeof(DXVA_PicParams_HEVC));
      memcpy(xf.slices, k_dump_hevc_main_320x240_slices[frame][0],
             sizeof(DXVA_Slice_HEVC_Short));
      xf.in.NumFrameArguments = 2;
      xf.in.FrameArguments[0].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
      xf.in.FrameArguments[0].Size = (UINT)sizeof(DXVA_PicParams_HEVC);
      xf.in.FrameArguments[1].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
      xf.in.FrameArguments[1].Size = (UINT)sizeof(DXVA_Slice_HEVC_Short);
      break;
   case (uint32_t)VCORE_C_CODEC_HEVC_MAIN10:
      memcpy(xf.pic, k_dump_hevc_main10_320x240_pic[frame],
             sizeof(DXVA_PicParams_HEVC));
      memcpy(xf.slices, k_dump_hevc_main10_320x240_slices[frame][0],
             sizeof(DXVA_Slice_HEVC_Short));
      xf.in.NumFrameArguments = 2;
      xf.in.FrameArguments[0].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
      xf.in.FrameArguments[0].Size = (UINT)sizeof(DXVA_PicParams_HEVC);
      xf.in.FrameArguments[1].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
      xf.in.FrameArguments[1].Size = (UINT)sizeof(DXVA_Slice_HEVC_Short);
      break;
   default:
      memcpy(xf.pic, k_dump_vp9_conf_lf_deltas_pic[frame],
             sizeof(DXVA_PicParams_VP9));
      memcpy(xf.slices, k_dump_vp9_conf_lf_deltas_slice[frame],
             sizeof(DXVA_Slice_VPx_Short));
      xf.in.NumFrameArguments = 2;
      xf.in.FrameArguments[0].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
      xf.in.FrameArguments[0].Size = (UINT)sizeof(DXVA_PicParams_VP9);
      xf.in.FrameArguments[1].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
      xf.in.FrameArguments[1].Size = (UINT)sizeof(DXVA_Slice_VPx_Short);
      break;
   }
   for (i = 0; i < xf.in.NumFrameArguments; ++i)
      xf.in.FrameArguments[i].pData = i == 0 ? xf.pic
                                   : (i == 1 && xf.in.NumFrameArguments == 3)
                                      ? (void *)xf.qm
                                      : (void *)xf.slices;

   for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i) {
      xf.ref_texture[i].pDrvPrivate = &exec_ref_res;
      xf.ref_subresource[i] = 0;
      memset(&xf.ref_heap[i], 0, sizeof xf.ref_heap[i]);
   }
   xf.in.ReferenceFrames.hDrvTexture2Ds = xf.ref_texture;
   xf.in.ReferenceFrames.pSubresources = xf.ref_subresource;
   xf.in.ReferenceFrames.hDrvVideoDecoderHeaps = xf.ref_heap;
   xf.in.ReferenceFrames.NumTexture2Ds = 1;
   xf.in.hDrvVideoDecoderHeap.pDrvPrivate = exec_heap_mem;
}

/* 给一帧绑定直方图缓冲：components 的第 i 位为 1 时第 i 个分量给缓冲，三段各
 * 1024 字节、偏移 1024 × 分量号（录制核对要求 256 字节对齐与 1024 字节的范围）。
 * 取 T31 的录制核对与后处理的地址口径，资源是一份 4096 字节的假缓冲。 */
static void
exec_hist_bind(uint32_t components)
{
   uint32_t i;

   fake_buffer(&exec_hist_res, 4096u);
   exec_hist_res.address = 0x30000000ull;
   for (i = 0; i < 4u; ++i) {
      if ((components & (1u << i)) == 0u)
         continue;
      xf.out.Histograms[i].hDrvBuffer.pDrvPrivate = &exec_hist_res;
      xf.out.Histograms[i].Offset = 1024u * i;
   }
}

/* 录一帧：调解码列表表的 pfnDecodeFrame，用执行用的解码器与输入。 */
static void
exec_record_frame(void)
{
   D3D12DDI_HVIDEODECODER_0020 hDecoder;

   memset(&hDecoder, 0, sizeof hDecoder);
   hDecoder.pDrvPrivate = exec_decoder_mem;
   record_decode_table.pfnDecodeFrame(record_list_handle(), hDecoder, &xf.out,
                                      &xf.in);
}

/* 把一段字节写进四个作业槽的码流块：选槽在执行一侧做，用例在录制之后、执行之前
 * 还不知道用哪一槽，因此四个槽都写同一段。 */
static void
exec_write_stream(const void *data, size_t bytes)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)exec_heap_mem;
   uint32_t slot;

   for (slot = 0; slot < 4u; ++slot)
      CHECK(d3d12_video_dec_core_test_write_stream(heap, slot, 0u, data,
                                                   bytes) == 0);
}

/* 假后端的缓冲拷贝只记调用、不搬字节：把这一帧真实的码流放进码流块。HEVC 与 VP9
 * 用向量数据的码流（解码库核对片的起始码、解析帧头）；H.264 的向量数据只有片表，
 * 按片表在片起点写起始码与 NAL 头（首片 IDR），其余字节为 0。 */
static void
exec_fill_stream(uint32_t codec, uint32_t frame)
{
   if (codec == (uint32_t)VCORE_C_CODEC_HEVC_MAIN) {
      exec_write_stream(
         k_dump_hevc_main_320x240_stream_data +
            k_dump_hevc_main_320x240_stream_off[frame],
         k_dump_hevc_main_320x240_stream_bytes[frame]);
   } else if (codec == (uint32_t)VCORE_C_CODEC_HEVC_MAIN10) {
      exec_write_stream(
         k_dump_hevc_main10_320x240_stream_data +
            k_dump_hevc_main10_320x240_stream_off[frame],
         k_dump_hevc_main10_320x240_stream_bytes[frame]);
   } else if (codec == (uint32_t)VCORE_C_CODEC_VP9_PROFILE0) {
      exec_write_stream(
         k_dump_vp9_conf_lf_deltas_stream_data +
            k_dump_vp9_conf_lf_deltas_stream_off[frame],
         k_dump_vp9_conf_lf_deltas_stream_bytes[frame]);
   } else {
      const uint32_t bytes = k_dump_pcm_176x144_stream_bytes[frame];
      const uint32_t slices = k_dump_pcm_176x144_slice_count[frame];
      const DXVA_Slice_H264_Short *table =
         (const DXVA_Slice_H264_Short *)k_dump_pcm_176x144_slices[frame];
      uint8_t *stream = calloc(1, bytes);
      uint32_t i;

      CHECK(stream != NULL);
      if (stream == NULL)
         return;
      for (i = 0; i < slices; ++i) {
         const uint32_t off = table[i].BSNALunitDataLocation;

         if (off + 4u > bytes)
            continue;
         stream[off] = 0u;
         stream[off + 1u] = 0u;
         stream[off + 2u] = 1u;
         stream[off + 3u] = i == 0u ? 0x65u : 0x41u;
      }
      exec_write_stream(stream, bytes);
      free(stream);
   }
}

/* 执行一张（或几张）表：经解码队列表的 pfnExecuteCommandLists，与运行时同一条路。 */
static void
exec_batch(UINT count, const D3D12DDI_HCOMMANDLIST *lists)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof hQueue);
   hQueue.pDrvPrivate = exec_queue_mem;
   exec_queue_table.pfnExecuteCommandLists(hQueue, count, lists);
}

/* 执行当前这张解码列表。 */
static void
exec_batch_one(void)
{
   D3D12DDI_HCOMMANDLIST list = record_list_handle();

   exec_batch(1, &list);
}

/* 关闭当前这张列表（运行时只执行已关闭的表）并执行它。 */
static void
exec_close_and_batch(void)
{
   if (d3d12_video_list_state(record_list()) == D3D12_CMD_LIST_STATE_RECORDING)
      record_list_close();
   exec_batch_one();
}

/* 假后端记的某条视频操作串出现的次数。 */
static int
exec_op_count(const char *text)
{
   int i, found = 0;
   const int count = d3d12_fake_backend_video_op_count();

   for (i = 0; i < count; ++i) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op != NULL && strcmp(op, text) == 0)
         ++found;
   }
   return found;
}

/* 假后端记的第 i 次视频调用是 map32 时回它的字节数，否则回 0。 */
static uint64_t
exec_map32_bytes(int i)
{
   const struct d3d12_fake_backend_video_call *call =
      d3d12_fake_backend_video_call(i);

   if (call == NULL || strcmp(call->name, "video:map32") != 0)
      return 0;
   return call->bytes;
}

/* 假后端按名字记的命令项条数。 */
static int
exec_cmd_count(const char *name)
{
   int i, found = 0;
   const int count = d3d12_fake_backend_cmd_call_count();

   for (i = 0; i < count; ++i) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         ++found;
   }
   return found;
}

/* 最后一条按名字记的命令项。 */
static const struct d3d12_fake_backend_cmd_call *
exec_last_cmd(const char *name)
{
   const struct d3d12_fake_backend_cmd_call *last = NULL;
   int i;
   const int count = d3d12_fake_backend_cmd_call_count();

   for (i = 0; i < count; ++i) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         last = call;
   }
   return last;
}

/* 等到某一段的完成栅栏 X 被工作线程信号（毫秒）。多线程用例靠它等，不睡固定时长。 */
static int
exec_wait_x(uint32_t segment, int timeout_ms)
{
   char text[32];
   DWORD start = GetTickCount();

   snprintf(text, sizeof text, "cpu signal X=%u", segment);
   for (;;) {
      /* 先取假后端的变化计数再查，再等计数变化：信号一到即醒，不按毫秒轮询。 */
      unsigned seen = d3d12_fake_backend_video_changes();
      int waited;

      if (exec_op_count(text) > 0)
         return 1;
      waited = (int)(GetTickCount() - start);
      if (waited >= timeout_ms)
         return 0;
      d3d12_fake_backend_video_wait_change(seen, (unsigned)(timeout_ms - waited));
   }
}

/* 一帧的结果：命令分配器里那条记录的 result（工作线程写回的就是它）。 */
static const struct d3d12_video_cmd_record *
exec_record_at(int index)
{
   const struct d3d12_video_cmd_record *rec = d3d12_video_list_first_record(
      record_list());

   while (index-- > 0 && rec != NULL)
      rec = rec->next;
   return rec;
}

/* 按表面号表读一号的亮度地址（只供单测的入口）。 */
static int
exec_surface_luma(uint32_t index, uint64_t *out)
{
   return d3d12_video_dec_core_test_surface_luma(
      (struct d3d12_video_decoder_heap *)exec_heap_mem, index, out);
}

/* 9. 一帧的执行（H.264 两帧、同一张表执行两次、参考改记、HEVC 与 VP9 各两帧、
 * 码流大于码流块、设备在拷码流时丢失）。 */
static void
case_exec(void)
{
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_dec_cmd *cmd;

   open_record_device();
   {
      D3D12DDI_HRTTABLE hrt_table;

      memset(&exec_queue_table, 0, sizeof exec_queue_table);
      memset(&hrt_table, 0, sizeof hrt_table);
      hrt_table.handle = (void *)0x0D0DEC0DEu;
      CHECK(SUCCEEDED(rt.funcs.pfnFillDDITable(
         open_args.hAdapter,
         D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE, &exec_queue_table,
         sizeof exec_queue_table, 0, hrt_table)));
      CHECK(exec_queue_table.pfnExecuteCommandLists == d3d12_video_exec_execute);
   }

   /* 4. H.264 两帧：每帧一次码流拷贝（源偏移 13、长度是这一帧的字节数、目标偏移
    * 0）、一次提交到单元 1 的影子上下文、一次 X，结果 0。 */
   {
      const uint64_t bytes = k_dump_pcm_176x144_stream_bytes[0];

      if (!exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                         DXGI_FORMAT_NV12)) {
         close_record_device();
         return;
      }
      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, bytes);
      exec_record_frame();
      exec_record_frame();
      CHECK(d3d12_video_list_record_count(record_list()) == 2);
      exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
      sink_reset();
      exec_close_and_batch();

      CHECK(exec_wait_x(2, 10000));
      CHECK(exec_cmd_count("cmd:copy_buffer") == 2);
      {
         const struct d3d12_fake_backend_cmd_call *copy =
            exec_last_cmd("cmd:copy_buffer");

         CHECK(copy != NULL);
         if (copy != NULL) {
            CHECK(copy->src_offset == 13);
            CHECK(copy->size == bytes);
            CHECK(copy->dst_offset == 0);
         }
      }
      CHECK(exec_op_count("SHADOW_MAIN submit") == 2);
      CHECK(exec_op_count("cpu signal X=1") == 1);
      CHECK(exec_op_count("cpu signal X=2") == 1);
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.fence != 0);
         CHECK(cmd->exec_count == 1u);
      }
      CHECK(sink_contains("video: DecodeFrame exec codec=H.264 frame="));
      CHECK(((struct d3d12_video_decoder_heap *)exec_heap_mem)->built == 1);
      exec_env_close();
   }

   /* 5. 同一张列表执行两次：片控制每次从记录原件取，记录里的字节不变，两次都
    * 提交成功。 */
   {
      const uint64_t bytes = k_dump_pcm_176x144_stream_bytes[0];
      uint8_t snapshot[1024];

      if (!exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                         DXGI_FORMAT_NV12)) {
         close_record_device();
         return;
      }
      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, bytes);
      exec_record_frame();
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec == NULL) {
         exec_env_close();
         close_record_device();
         return;
      }
      cmd = d3d12_video_cmd_payload(rec);
      memcpy(snapshot, cmd->slices, (size_t)cmd->slice_count * cmd->slice_size);

      exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      exec_batch_one();
      CHECK(exec_wait_x(2, 10000));

      CHECK(exec_op_count("SHADOW_MAIN submit") == 2);
      CHECK(memcmp(snapshot, cmd->slices,
                   (size_t)cmd->slice_count * cmd->slice_size) == 0);
      CHECK(cmd->exec_count == 2u);
      CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
      exec_env_close();
   }

   /* 9. 参考改记：第二帧的参考 0 换成另一条纹理的层 4，表面号表里那一号的亮度地址
    * 在第二帧之前换成新纹理的地址（资源起点加层号乘层距加亮度平面偏移）。 */
   {
      const uint64_t bytes = k_dump_pcm_176x144_stream_bytes[0];
      DXVA_PicParams_H264 *pic;
      uint32_t idx0;
      uint64_t base = 0;
      uint64_t luma = 0;
      struct d3d12_video_res_layout layout;

      CHECK(exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                          DXGI_FORMAT_NV12));
      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, bytes);
      pic = (DXVA_PicParams_H264 *)xf.pic;
      idx0 = (uint32_t)(pic->CurrPic.bPicEntry & 0x7Fu);
      exec_record_frame();

      /* 第二帧：当前帧换成别的号，参考 0 指向第一帧的号、资源换成第二条纹理的层
       * 4。两帧在同一张表里，按次序执行。 */
      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, bytes);
      pic = (DXVA_PicParams_H264 *)xf.pic;
      pic->CurrPic.bPicEntry = (uint8_t)((idx0 + 1u) & 0x7Fu);
      memset(pic->RefFrameList, 0xFF, sizeof pic->RefFrameList);
      pic->RefFrameList[0].bPicEntry = (uint8_t)(idx0 & 0x7Fu);
      xf.ref_texture[0].pDrvPrivate = &exec_ref2_res;
      xf.ref_subresource[0] = 4;
      exec_record_frame();
      CHECK(d3d12_video_list_record_count(record_list()) == 2);
      exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(2, 10000));
      CHECK(exec_op_count("SHADOW_MAIN submit") == 2);

      CHECK(d3d12_video_res_va32(&dev, &exec_ref2_res, &base) == S_OK);
      CHECK(d3d12_video_res_layout_get(&exec_ref2_res, &layout));
      luma = base + 4u * layout.array_stride + layout.plane_offset[0];
      {
         uint64_t got = 0;

         CHECK(exec_surface_luma(idx0, &got) == 0);
         CHECK(got == luma);
      }
      rec = exec_record_at(1);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
      }
      exec_env_close();
   }

   /* 8. HEVC 与 VP9 各两帧：提交次数与帧数相同。VP9 的输出对齐高度取输出纹理的
    * 1088（内容 1080）：建纹理与 target 取的是同一个布局函数。 */
   {
      static const GUID *const profiles[2] = { &guid_hevc_main, &guid_vp9_p0 };
      static const uint32_t codecs[2] = { (uint32_t)VCORE_C_CODEC_HEVC_MAIN,
                                          (uint32_t)VCORE_C_CODEC_VP9_PROFILE0 };
      unsigned i;

      for (i = 0; i < 2; ++i) {
         unsigned f;

         CHECK(exec_env_open(profiles[i], codecs[i], DXGI_FORMAT_NV12));
         /* 每帧一张表：两帧的码流不同，执行之前把这一帧的码流写进四个槽。 */
         for (f = 0; f < 2; ++f) {
            const uint64_t bytes =
               i == 0 ? (uint64_t)k_dump_hevc_main_320x240_stream_bytes[f]
                      : (uint64_t)k_dump_vp9_conf_lf_deltas_stream_bytes[f];

            if (f != 0)
               record_begin();
            exec_frame_init(codecs[i], f, bytes);
            exec_record_frame();
            exec_fill_stream(codecs[i], f);
            if (f == 0)
               sink_reset();
            exec_close_and_batch();
            CHECK(exec_wait_x(f + 1u, 10000));
         }

         CHECK(exec_op_count("SHADOW_MAIN submit") == 2);
         CHECK(exec_cmd_count("cmd:copy_buffer") == 2);
         rec = exec_record_at(0);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         }
         exec_env_close();
      }

      {
         struct d3d12_video_res_layout layout;

         CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 1920, 1080, 17,
                                           D3D12_VIDEO_RES_KIND_PLAIN, &layout));
         CHECK(layout.aligned_height == 1088);
      }
   }

   /* 7. 码流大于码流块：不提交、一行原因、X 一次，结果按拒绝记。 */
   if (exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                     DXGI_FORMAT_NV12)) {
      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, 0);
      fake_buffer(&xf.bitstream_res, 8u << 20);
      xf.in.CompressedBitstream.Offset = 0;
      xf.in.CompressedBitstream.Size = 8u << 20;
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_MAIN submit") == 0);
      CHECK(exec_cmd_count("cmd:copy_buffer") == 0);
      CHECK(sink_contains("field=bitstreamSize"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_REJECTED);
      }
      exec_env_close();
   } else {
      CHECK(0);
   }

   /* 6. 拷码流时设备丢失：不提交、结果记设备丢失、X 仍然一次。 */
   if (exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                     DXGI_FORMAT_NV12)) {
      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u,
                      k_dump_pcm_176x144_stream_bytes[0]);
      exec_record_frame();
      d3d12_fake_backend_fail_video_worker_submit(1, E_FAIL);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_MAIN submit") == 0);
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_DEVICE_LOST);
      }
      d3d12_device_clear_removed_for_test(&dev);
      exec_env_close();
   } else {
      CHECK(0);
   }

   /* 10. 谓词：本列表的 SetPredication 录一条设谓词记录，快照把它后面的工作命令
    * 标成受管。值 0、EQUAL_ZERO 时第一帧跳过（不提交、不拷码流、结果 skipped=1、
    * Status 为 NONE），清除之后的第二帧仍然提交；值 1 时提交；NOT_EQUAL_ZERO 值 0
    * 提交、值 5 跳过。 */
   if (exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                     DXGI_FORMAT_NV12)) {
      static struct d3d12_resource pred_res;
      D3D12DDI_HRESOURCE pred_handle;
      const uint64_t bytes = k_dump_pcm_176x144_stream_bytes[0];

      memset(&pred_res, 0, sizeof pred_res);
      fake_buffer(&pred_res, 16u);
      pred_res.desc.Width = 16u;
      memset(&pred_handle, 0, sizeof pred_handle);
      pred_handle.pDrvPrivate = &pred_res;

      /* 值 0、EQUAL_ZERO：第一帧跳过，清除之后第二帧仍然提交。 */
      {
         static const uint64_t values[1] = { 0u };

         d3d12_video_aux_set_test_predicate_value(values, 1u);
         exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, bytes);
         exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
         record_decode_table.pfnSetPredication(
            record_list_handle(), pred_handle, 0u,
            D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
         exec_record_frame();
         record_decode_table.pfnSetPredication(
            record_list_handle(), (D3D12DDI_HRESOURCE){ 0 }, 0u,
            D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
         exec_record_frame();
         CHECK(d3d12_video_list_record_count(record_list()) == 4);
         sink_reset();
         exec_close_and_batch();
         /* 设谓词占一段伴随段（k=1），两帧各一段延后段（k=2、3）。 */
         CHECK(exec_wait_x(3, 10000));
         CHECK(exec_op_count("SHADOW_MAIN submit") == 1);
         /* 两次拷贝：设谓词的 8 字节快照一次、未跳过那一帧的码流一次（源偏移 13）。 */
         CHECK(exec_cmd_count("cmd:copy_buffer") == 2);
         {
            int i, stream_copies = 0;

            for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
               const struct d3d12_fake_backend_cmd_call *call =
                  d3d12_fake_backend_cmd_call(i);

               if (call != NULL && strcmp(call->name, "cmd:copy_buffer") == 0 &&
                   call->src_offset == 13u)
                  stream_copies++;
            }
            CHECK(stream_copies == 1);
         }

         rec = exec_record_at(2);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->predicate.active == 1u);
            CHECK(cmd->result.skipped == 1u);
            CHECK(cmd->result.status == (uint32_t)D3D12_VIDEO_DEC_STATUS_NONE);
            CHECK(cmd->result.seq == 0u);
         }
         rec = exec_record_at(3);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->predicate.active == 0u);
            CHECK(cmd->result.skipped == 0u);
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         }
         d3d12_video_aux_set_test_predicate_value(NULL, 0u);
         exec_env_close();
      }

      /* 值 1、EQUAL_ZERO：提交一次。 */
      if (exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                        DXGI_FORMAT_NV12)) {
         static const uint64_t values[1] = { 1u };

         d3d12_video_aux_set_test_predicate_value(values, 1u);
         exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, bytes);
         exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
         record_decode_table.pfnSetPredication(
            record_list_handle(), pred_handle, 0u,
            D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
         exec_record_frame();
         record_decode_table.pfnSetPredication(
            record_list_handle(), (D3D12DDI_HRESOURCE){ 0 }, 0u,
            D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
         sink_reset();
         exec_close_and_batch();
         /* 设谓词占一段伴随段（k=1），这一帧是 k=2。 */
         CHECK(exec_wait_x(2, 10000));
         CHECK(exec_op_count("SHADOW_MAIN submit") == 1);
         rec = exec_record_at(2);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->predicate.active == 1u);
            CHECK(cmd->result.skipped == 0u);
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         }
         d3d12_video_aux_set_test_predicate_value(NULL, 0u);
         exec_env_close();
      }

      /* NOT_EQUAL_ZERO：值 0 提交、值 5 跳过。 */
      if (exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                        DXGI_FORMAT_NV12)) {
         static const uint64_t values[2] = { 0u, 5u };

         d3d12_video_aux_set_test_predicate_value(values, 1u);
         exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, bytes);
         exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
         record_decode_table.pfnSetPredication(
            record_list_handle(), pred_handle, 0u,
            D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
         exec_record_frame();
         sink_reset();
         exec_close_and_batch();
         CHECK(exec_wait_x(2, 10000));
         CHECK(exec_op_count("SHADOW_MAIN submit") == 1);
         rec = exec_record_at(2);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->predicate.active == 1u);
            CHECK(cmd->result.skipped == 0u);
         }

         exec_env_close();
         /* 值 5：跳过，不提交。 */
         CHECK(exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                             DXGI_FORMAT_NV12));
         d3d12_video_aux_set_test_predicate_value(values + 1, 1u);
         exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u, bytes);
         exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
         record_decode_table.pfnSetPredication(
            record_list_handle(), pred_handle, 0u,
            D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
         exec_record_frame();
         sink_reset();
         exec_close_and_batch();
         CHECK(exec_wait_x(2, 10000));
         CHECK(exec_op_count("SHADOW_MAIN submit") == 0);
         CHECK(exec_cmd_count("cmd:copy_buffer") == 1);
         rec = exec_record_at(2);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->predicate.active == 1u);
            CHECK(cmd->result.skipped == 1u);
         }
         d3d12_video_aux_set_test_predicate_value(NULL, 0u);
         exec_env_close();
      }
   } else {
      CHECK(0);
   }

   close_record_device();
}

/* ---- AV1：单元 2 的影子上下文、接力与直写输出目标 --------------------------- */

/* 只供单测的输出目标入口（实现在 d3d12_video_dec_core.cpp；声明写在这里：只有本
 * 文件用得到它，头里那份清单给驱动一侧的用例共用）。 */
int
d3d12_video_dec_core_test_target(struct d3d12_video_decoder_heap *heap,
                                 const struct d3d12_video_dec_cmd *cmd, int direct,
                                 uint32_t *out_luma, uint32_t *out_chroma,
                                 uint32_t *out_stride, uint32_t *out_aligned,
                                 int *out_compact, uint32_t *out_dxgi);

/* 只供单测的紧凑面表入口（实现在 d3d12_video_dec_core.cpp）：表面号 index 的紧凑
 * 参考面建出时回 1 并写它的 32 位地址与字节数，没有建时回 0。 */
int
d3d12_video_dec_core_test_compact(struct d3d12_video_decoder_heap *heap,
                                  uint32_t index, uint64_t *out_va32,
                                  uint64_t *out_bytes);

/* AV1 一帧的输入：图像参数与 tile 表两项（没有量化矩阵），输出是表面号 layer 那一
 * 层，码流偏移 0。图像参数与 tile 表按向量数据的原样拷进帧参数的缓冲。 */
static void
exec_av1_frame_init(const uint8_t *pic, const void *tiles, uint32_t tile_count,
                    uint32_t layer, uint64_t bitstream_size)
{
   unsigned i;

   memset(&xf, 0, sizeof xf);
   fake_buffer(&xf.bitstream_res, 65536);
   xf.in.CompressedBitstream.hDrvBuffer.pDrvPrivate = &xf.bitstream_res;
   xf.in.CompressedBitstream.Offset = 0;
   xf.in.CompressedBitstream.Size = bitstream_size;
   xf.out.hDrvOutputTexture2D.pDrvPrivate = &exec_out_res;
   xf.out.OutputSubresource = layer;

   memcpy(xf.pic, pic, sizeof(DXVA_PicParams_AV1));
   memcpy(xf.slices, tiles, (size_t)tile_count * sizeof(DXVA_Tile_AV1));
   xf.in.NumFrameArguments = 2;
   xf.in.FrameArguments[0].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
   xf.in.FrameArguments[0].pData = xf.pic;
   xf.in.FrameArguments[0].Size = (UINT)sizeof(DXVA_PicParams_AV1);
   xf.in.FrameArguments[1].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
   xf.in.FrameArguments[1].pData = xf.slices;
   xf.in.FrameArguments[1].Size = tile_count * (UINT)sizeof(DXVA_Tile_AV1);

   /* 参考数组按 D3D12 的形态给一项：AV1 的参考读堆里的内部参考面，这一项不参与。 */
   for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i) {
      xf.ref_texture[i].pDrvPrivate = &exec_ref_res;
      xf.ref_subresource[i] = 0;
      memset(&xf.ref_heap[i], 0, sizeof xf.ref_heap[i]);
   }
   xf.in.ReferenceFrames.hDrvTexture2Ds = xf.ref_texture;
   xf.in.ReferenceFrames.pSubresources = xf.ref_subresource;
   xf.in.ReferenceFrames.hDrvVideoDecoderHeaps = xf.ref_heap;
   xf.in.ReferenceFrames.NumTexture2Ds = 1;
   xf.in.hDrvVideoDecoderHeap.pDrvPrivate = exec_heap_mem;
}

/* 解码器与解码器堆按建参之后的字段直接填、再建出其余部分的执行环境。能力层没有报
 * 这个 profile 时（解码队列没有单元 2 的影子上下文，AV1 的 profile 因此不报）两个建
 * 参入口都会拒绝，而用例要验证的是执行一侧对这条队列的回答。填出的对象与建参之后的
 * 完全一样；堆不入登记链（本用例不拆队列）。 */
static int
exec_env_open_manual(const GUID *profile, uint32_t codec, DXGI_FORMAT format,
                     uint32_t width, uint32_t height, uint32_t layers)
{
   struct d3d12_video_decoder *decoder;
   struct d3d12_video_decoder_heap *heap;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_video_dec_core_counts_reset();
   sink_reset();

   exec_decoder_mem = calloc(1, sizeof(struct d3d12_video_decoder));
   exec_heap_mem = calloc(1, calc_heap_size(profile, &guid_none, width, height,
                                            format, 17));
   if (exec_decoder_mem == NULL || exec_heap_mem == NULL)
      return 0;
   decoder = (struct d3d12_video_decoder *)exec_decoder_mem;
   decoder->magic = D3D12_VIDEO_DECODER_MAGIC;
   memcpy(decoder->profile, profile, 16);
   decoder->codec = codec;
   heap = (struct d3d12_video_decoder_heap *)exec_heap_mem;
   InitializeSRWLock(&heap->lock);
   heap->dev = &dev;
   memcpy(heap->profile, profile, 16);
   heap->codec = codec;
   heap->width = width;
   heap->height = height;
   heap->format = (uint32_t)format;
   heap->dpb_count = 17u;
   heap->core_bytes = vcore_c_dec_size();
   heap->magic = D3D12_VIDEO_DECODER_HEAP_MAGIC;

   exec_out_heap = exec_heap_open(&exec_out_heap_mem, 16u << 20);
   exec_ref_heap = exec_heap_open(&exec_ref_heap_mem, 16u << 20);
   exec_ref2_heap = exec_heap_open(&exec_ref2_heap_mem, 16u << 20);
   if (exec_out_heap == NULL || exec_ref_heap == NULL || exec_ref2_heap == NULL)
      return 0;
   exec_video_texture(&exec_out_res, exec_out_heap, format, width, height, layers);
   exec_video_texture(&exec_ref_res, exec_ref_heap, format, width, height, layers);
   exec_video_texture(&exec_ref2_res, exec_ref2_heap, format, width, height, layers);

   if (record_pool_create() != S_OK || record_recorder_create() != S_OK ||
       bind_queue_create(exec_queue_mem) != S_OK)
      return 0;
   record_recorder_set_target();
   record_begin();
   return 1;
}

/* 1. AV1 8 位两帧（av1-1-b8-01 的 66×66 段，输出 NV12）：每帧的作业提交到单元 2
 * 的影子上下文，接力紧跟提交、等的值是该作业的栅栏；第二帧开始前 CPU 等第一帧
 * （取回 CDF）。2. AV1 10 位一帧（av1-1-b10-00 的 640×360 段，输出 P010）：输出
 * 目标是输出资源自己的两个 P010 平面、compact 0、dxgi 为 P010。3. 单元 2 的影子
 * 上下文为空：这一帧不进公共层，一行原因、结果记失败、没有提交、X 仍然一次。 */
static void
case_av1(void)
{
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_dec_cmd *cmd;

   /* 1. */
   open_record_device();
   if (!exec_env_open_at(&guid_av1, DXGI_FORMAT_NV12, 66, 66, 66, 66, 2)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      uint32_t f;

      CHECK(((struct d3d12_video_decoder_heap *)exec_heap_mem)->node_job ==
            (void *)(uintptr_t)D3D12_VIDEO_ROLE_SHADOW_AUX);
      for (f = 0; f < k_dump_av1_1_b8_01_size_66x66_item_count; ++f) {
         if (f != 0u)
            record_begin();
         exec_av1_frame_init(k_dump_av1_1_b8_01_size_66x66_pic[f],
                             k_dump_av1_1_b8_01_size_66x66_tiles[f],
                             k_dump_av1_1_b8_01_size_66x66_tile_count[f],
                             k_dump_av1_1_b8_01_size_66x66_surface[f],
                             k_dump_av1_1_b8_01_size_66x66_stream_bytes[f]);
         exec_record_frame();
         exec_write_stream(k_dump_av1_1_b8_01_size_66x66_stream_data +
                              k_dump_av1_1_b8_01_size_66x66_stream_off[f],
                           k_dump_av1_1_b8_01_size_66x66_stream_bytes[f]);
         if (f == 0u)
            sink_reset();
         exec_close_and_batch();
         CHECK(exec_wait_x(f + 1u, 10000));
         rec = exec_record_at(0);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         }
      }
      CHECK(exec_op_count("SHADOW_AUX submit") == 2);
      CHECK(exec_op_count("SHADOW_MAIN submit") == 0);

      /* 接力：每条提交之后的第一条操作是 CPU 等单元 2 的作业值到该帧的值（假后端的
       * 作业值 100）；第二帧开始前多一次等（取回上一帧的 CDF），因此第二帧提交之前
       * 共有三次等。 */
      {
         int waits = 0, submits = 0, i;
         const int ops = d3d12_fake_backend_video_op_count();

         for (i = 0; i < ops; ++i) {
            const char *op = d3d12_fake_backend_video_op(i);

            if (op == NULL)
               continue;
            if (strcmp(op, "SHADOW_AUX submit") == 0) {
               const char *next = d3d12_fake_backend_video_op(i + 1);

               ++submits;
               CHECK(next != NULL &&
                     strcmp(next, "cpu wait SHADOW_AUX>=100") == 0);
            } else if (submits < 2 &&
                       strcmp(op, "cpu wait SHADOW_AUX>=100") == 0) {
               ++waits;
            }
         }
         CHECK(submits == 2);
         CHECK(waits == 3);
      }
      exec_env_close();
   }
   close_record_device();

   /* 2. */
   open_record_device();
   if (!exec_env_open_at(&guid_av1, DXGI_FORMAT_P010, 640, 360, 640, 360, 2)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      uint64_t base = 0;
      uint32_t luma = 0, chroma = 0, stride = 0, aligned = 0, dxgi = 0;
      int compact = 1;
      struct d3d12_video_res_layout layout;

      exec_av1_frame_init(k_dump_av1_1_b10_00_quantizer_40_pic[0],
                          k_dump_av1_1_b10_00_quantizer_40_tiles[0],
                          k_dump_av1_1_b10_00_quantizer_40_tile_count[0],
                          k_dump_av1_1_b10_00_quantizer_40_surface[0],
                          k_dump_av1_1_b10_00_quantizer_40_stream_bytes[0]);
      exec_record_frame();
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(d3d12_video_dec_core_test_target(
                  (struct d3d12_video_decoder_heap *)exec_heap_mem, cmd, 1,
                  &luma, &chroma, &stride, &aligned, &compact, &dxgi) == 0);
      }
      CHECK(d3d12_video_res_va32(&dev, &exec_out_res, &base) == S_OK);
      CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
      CHECK(luma == (uint32_t)(base + layout.plane_offset[0]));
      CHECK(chroma == (uint32_t)(base + layout.plane_offset[1]));
      CHECK(stride == (uint32_t)layout.row_pitch);
      CHECK(aligned == layout.aligned_height);
      CHECK(layout.row_pitch == 1280u);
      CHECK(layout.aligned_height == 384u);
      CHECK(compact == 0);
      CHECK(dxgi == (uint32_t)DXGI_FORMAT_P010);

      /* 这一帧按 P010 运行完：输出目标就是资源的两个平面，不经过紧凑面与转换。 */
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_AUX submit") == 1);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
      }
      exec_env_close();
   }
   close_record_device();

   /* 3. */
   open_record_device_ex(0, 0, 0);
   if (!exec_env_open_manual(&guid_av1, (uint32_t)VCORE_C_CODEC_AV1_MAIN,
                             DXGI_FORMAT_NV12, 66, 66, 2)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      /* 这一帧在绑定之前就被拒，堆没有绑到队列、也没有建块：码流不进任何作业槽。 */
      exec_av1_frame_init(k_dump_av1_1_b8_01_size_66x66_pic[0],
                          k_dump_av1_1_b8_01_size_66x66_tiles[0],
                          k_dump_av1_1_b8_01_size_66x66_tile_count[0],
                          k_dump_av1_1_b8_01_size_66x66_surface[0],
                          k_dump_av1_1_b8_01_size_66x66_stream_bytes[0]);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_AUX submit") == 0);
      CHECK(exec_op_count("SHADOW_MAIN submit") == 0);
      CHECK(exec_cmd_count("cmd:copy_buffer") == 0);
      CHECK(sink_count("field=role value=SHADOW_AUX") == 1);
      CHECK(sink_contains("the decode queue has no context on that unit"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
      }
      CHECK(((struct d3d12_video_decoder_heap *)exec_heap_mem)->built == 0);
      CHECK(((struct d3d12_video_decoder_heap *)exec_heap_mem)->queue == NULL);
      exec_env_close();
   }
   close_record_device();
}

/* ---- 旧格式与 JPEG：角色、参考、计数、拷贝与填充的入口 ---------------------- */

/* MPEG-2 的 tcela-6 第一个序列头的两张矩阵（码流次序 = Z 字形次序）：与公共层
 * vcore_decode_legacy_test.cpp 的 tcela6_intra_zz 与 tcela6_inter_zz 同一份值。 */
static const uint16_t legacy_mpeg2_intra_zz[64] = {
   8, 16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27,
   27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29,
   29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34,
   35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83,
};
static const uint16_t legacy_mpeg2_inter_zz[64] = {
   16, 17, 17, 19, 18, 19, 20, 20, 20, 20, 22, 21, 22, 21, 22, 23,
   23, 24, 23, 24, 23, 25, 25, 26, 25, 26, 24, 25, 26, 26, 26, 27,
   27, 28, 27, 27, 26, 28, 29, 29, 30, 29, 29, 28, 31, 31, 32, 31,
   32, 30, 33, 34, 33, 34, 33, 36, 35, 36, 35, 38, 39, 38, 41, 40,
};

/* testorig.jpg 的前 623 字节（SOI 到 SOS 段末，熵编码段之前）：与公共层
 * VideoJpegState_test.cpp 的 jpg_testorig_head 同一份值。 */
static const uint8_t legacy_jpeg_head[623] = {
   0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
   0x00, 0x01, 0x00, 0x00, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x08, 0x06, 0x06, 0x07, 0x06, 0x05, 0x08,
   0x07, 0x07, 0x07, 0x09, 0x09, 0x08, 0x0A, 0x0C, 0x14, 0x0D, 0x0C, 0x0B, 0x0B, 0x0C, 0x19, 0x12,
   0x13, 0x0F, 0x14, 0x1D, 0x1A, 0x1F, 0x1E, 0x1D, 0x1A, 0x1C, 0x1C, 0x20, 0x24, 0x2E, 0x27, 0x20,
   0x22, 0x2C, 0x23, 0x1C, 0x1C, 0x28, 0x37, 0x29, 0x2C, 0x30, 0x31, 0x34, 0x34, 0x34, 0x1F, 0x27,
   0x39, 0x3D, 0x38, 0x32, 0x3C, 0x2E, 0x33, 0x34, 0x32, 0xFF, 0xDB, 0x00, 0x43, 0x01, 0x09, 0x09,
   0x09, 0x0C, 0x0B, 0x0C, 0x18, 0x0D, 0x0D, 0x18, 0x32, 0x21, 0x1C, 0x21, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0xFF, 0xC0,
   0x00, 0x11, 0x08, 0x00, 0x95, 0x00, 0xE3, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11,
   0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
   0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05,
   0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
   0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23,
   0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17,
   0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A,
   0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A,
   0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
   0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
   0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
   0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5,
   0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1,
   0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xC4, 0x00, 0x1F, 0x01, 0x00, 0x03,
   0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
   0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00,
   0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00,
   0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13,
   0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15,
   0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27,
   0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
   0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
   0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
   0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,
   0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4,
   0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2,
   0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
   0xFA, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00,
};

enum {
   LEGACY_JPEG_LEN = 5770u,
   LEGACY_JPEG_SOS = 609u,
   LEGACY_JPEG_CAP = 5800u,
};

/* testorig.jpg 的码流：段头原样，其余补 0，末尾两字节写 EOI（公共层的
 * make_testorig_stream 同一份）。 */
static void
legacy_jpeg_stream(uint8_t *buf)
{
   memset(buf, 0, LEGACY_JPEG_CAP);
   memcpy(buf, legacy_jpeg_head, sizeof legacy_jpeg_head);
   buf[LEGACY_JPEG_LEN - 2u] = 0xFFu;
   buf[LEGACY_JPEG_LEN - 1u] = 0xD9u;
}

/* 从段头里的 DHT 段拼出 DXVA 的霍夫曼表：Tc 0 是 DC、1 是 AC，Th 是表号，段头里
 * 有 DC 0/1 与 AC 0/1 四张。回填出的表数（这张图是 4）；段头读不下去时回已经填的
 * 张数，库按空表拒，这一帧的失败原因就落在表上。 */
static int
legacy_jpeg_huffman(DXVA_HuffmanTable_MJPEG *h)
{
   const uint8_t *p = legacy_jpeg_head;
   const uint8_t *end = legacy_jpeg_head + sizeof legacy_jpeg_head;
   int tables = 0;

   memset(h, 0, sizeof *h);
   while (p + 2 <= end && p[0] == 0xFFu) {
      const uint8_t marker = p[1];
      const uint8_t *seg, *seg_end;

      if (marker == 0xD8u || marker == 0xD9u) {
         p += 2;
         continue;
      }
      if (marker == 0xDAu || p + 4 > end)
         break;
      seg = p + 4;
      seg_end = p + 2u + (((uint32_t)p[2] << 8) | (uint32_t)p[3]);
      if (seg_end > end)
         break;
      if (marker == 0xC4u) {
         while (seg + 17 <= seg_end) {
            const uint32_t tc = (uint32_t)seg[0] >> 4;
            const uint32_t th = (uint32_t)seg[0] & 15u;
            uint32_t count = 0, i;

            for (i = 0; i < 16u; ++i)
               count += seg[1u + i];
            if (tc > 1u || th >= 4u || seg + 17u + count > seg_end)
               break;
            if (tc == 0u) {
               memcpy(h->bits_dc[th], seg + 1, 16u);
               memcpy(h->table_dc[th], seg + 17, count);
            } else {
               memcpy(h->bits_ac[th], seg + 1, 16u);
               memcpy(h->table_ac[th], seg + 17, count);
            }
            ++tables;
            seg += 17u + count;
         }
      }
      p = seg_end;
   }
   return tables;
}

/* MPEG-2 一帧的输入：720×480 的帧（堆按 720×576 建），tcela-6 的 P 帧值与三片片
 * 表（与公共层 vcore_decode_legacy_test.cpp 的 mpeg2_frame_a_input 同源）；intra 为真时
 * 是 I 帧（bPicIntra 1、两个参考号 0xFFFF）。with_qm 为假时本帧不交量化矩阵。
 * 输出是输出纹理的 layer 层；参考数组一项（旧格式的参考按表面号，这一项不参与）。 */
static void
exec_mpeg2_frame_init(int intra, uint32_t cur, uint32_t fwd, int with_qm,
                      uint32_t layer)
{
   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   DXVA_QmatrixData qm;
   static const struct {
      uint32_t loc, bits;
   } k_slices[3] = {
      { 13u, 8000u }, { 1013u, 7200u }, { 1913u, 9600u },
   };
   unsigned i;

   memset(&xf, 0, sizeof xf);
   memset(&pp, 0, sizeof pp);
   pp.wDecodedPictureIndex = (WORD)cur;
   /* D3D12 运行时只放行不带后处理的帧参数：去块输出号须为 0xFFFF，bPicDeblocked
    * 的 0x2C 三位、bPicOBMC、bPicBinPB 须为 0（D3D12Core.dll 的
    * ContainsPostProcessingOptions）。这里按运行时放行的取值给，驱动不读这几项。 */
   pp.wDeblockedPictureIndex = 0xFFFFu;
   pp.wForwardRefPictureIndex = (WORD)(intra != 0 ? 0xFFFFu : fwd);
   pp.wBackwardRefPictureIndex = 0xFFFFu;
   pp.wPicWidthInMBminus1 = 44u;
   pp.wPicHeightInMBminus1 = 29u;
   pp.bPicStructure = 3u;
   pp.bChromaFormat = 1u;
   pp.bPicIntra = (BYTE)(intra != 0 ? 1u : 0u);
   pp.wBitstreamFcodes = 0x22FFu;
   pp.wBitstreamPCEelements = 0x7D90u;
   memcpy(xf.pic, &pp, sizeof pp);

   for (i = 0; i < 3u; ++i) {
      memset(&slices[i], 0, sizeof slices[i]);
      slices[i].dwSliceDataLocation = k_slices[i].loc;
      slices[i].dwSliceBitsInBuffer = k_slices[i].bits;
   }
   memcpy(xf.slices, slices, sizeof slices);

   memset(&qm, 0, sizeof qm);
   qm.bNewQmatrix[0] = 1u;
   qm.bNewQmatrix[1] = 1u;
   memcpy(qm.Qmatrix[0], legacy_mpeg2_intra_zz, sizeof legacy_mpeg2_intra_zz);
   memcpy(qm.Qmatrix[1], legacy_mpeg2_inter_zz, sizeof legacy_mpeg2_inter_zz);
   memcpy(xf.qm, &qm, sizeof qm);

   fake_buffer(&xf.bitstream_res, 65536);
   xf.in.CompressedBitstream.hDrvBuffer.pDrvPrivate = &xf.bitstream_res;
   xf.in.CompressedBitstream.Offset = 0;
   xf.in.CompressedBitstream.Size = 3113u;
   xf.out.hDrvOutputTexture2D.pDrvPrivate = &exec_out_res;
   xf.out.OutputSubresource = layer;

   xf.in.NumFrameArguments = with_qm != 0 ? 3u : 2u;
   xf.in.FrameArguments[0].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
   xf.in.FrameArguments[0].pData = xf.pic;
   xf.in.FrameArguments[0].Size = (UINT)sizeof pp;
   xf.in.FrameArguments[1].Type =
      with_qm != 0
         ? D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_INVERSE_QUANTIZATION_MATRIX
         : D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
   xf.in.FrameArguments[1].pData =
      with_qm != 0 ? (void *)xf.qm : (void *)xf.slices;
   xf.in.FrameArguments[1].Size =
      with_qm != 0 ? (UINT)sizeof qm : (UINT)sizeof slices;
   if (with_qm != 0) {
      xf.in.FrameArguments[2].Type =
         D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
      xf.in.FrameArguments[2].pData = xf.slices;
      xf.in.FrameArguments[2].Size = (UINT)sizeof slices;
   }

   for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i) {
      xf.ref_texture[i].pDrvPrivate = &exec_ref_res;
      xf.ref_subresource[i] = 0;
      memset(&xf.ref_heap[i], 0, sizeof xf.ref_heap[i]);
   }
   xf.in.ReferenceFrames.hDrvTexture2Ds = xf.ref_texture;
   xf.in.ReferenceFrames.pSubresources = xf.ref_subresource;
   xf.in.ReferenceFrames.hDrvVideoDecoderHeaps = xf.ref_heap;
   xf.in.ReferenceFrames.NumTexture2Ds = 1;
   xf.in.hDrvVideoDecoderHeap.pDrvPrivate = exec_heap_mem;
}

/* 一帧 testorig.jpg 的输入：227×149、三分量 8 位，量化矩阵与霍夫曼表各一份（表从
 * 段头的 DHT 段取），片控制 0 份。输出是 NV12 的一层一平面。 */
static uint8_t legacy_jpeg_huff[sizeof(DXVA_HuffmanTable_MJPEG)];
static uint8_t legacy_jpeg_bits[LEGACY_JPEG_CAP];

static void
exec_jpeg_frame_init(void)
{
   DXVA_PicParams_MJPEG pic;
   DXVA_QMatrix_MJPEG qm;
   unsigned i;

   CHECK(sizeof(DXVA_PicParams_H264) >= sizeof pic);
   memset(&xf, 0, sizeof xf);
   legacy_jpeg_stream(legacy_jpeg_bits);

   memset(&pic, 0, sizeof pic);
   pic.width = 227;
   pic.height = 149;
   pic.numComponents = 3;
   pic.bitDepth = 8;
   pic.quantizationTableSelector[0] = 0;
   pic.quantizationTableSelector[1] = 1;
   pic.quantizationTableSelector[2] = 1;
   pic.scanOffset[0] = LEGACY_JPEG_SOS;
   pic.scanSize[0] = LEGACY_JPEG_LEN - LEGACY_JPEG_SOS;
   pic.componentIdentifier[0] = 1;
   pic.componentIdentifier[1] = 2;
   pic.componentIdentifier[2] = 3;
   memcpy(xf.pic, &pic, sizeof pic);

   memset(&qm, 0, sizeof qm);
   memcpy(qm.quantvals[0], jpeg_qmatrix[0], sizeof jpeg_qmatrix[0]);
   memcpy(qm.quantvals[1], jpeg_qmatrix[1], sizeof jpeg_qmatrix[1]);
   memcpy(xf.qm, &qm, sizeof qm);

   memset(legacy_jpeg_huff, 0, sizeof legacy_jpeg_huff);
   CHECK(legacy_jpeg_huffman((DXVA_HuffmanTable_MJPEG *)legacy_jpeg_huff) == 4);

   fake_buffer(&xf.bitstream_res, 65536);
   xf.in.CompressedBitstream.hDrvBuffer.pDrvPrivate = &xf.bitstream_res;
   xf.in.CompressedBitstream.Offset = 0;
   xf.in.CompressedBitstream.Size = LEGACY_JPEG_LEN;
   xf.out.hDrvOutputTexture2D.pDrvPrivate = &exec_out_res;
   xf.out.OutputSubresource = 0;

   xf.in.NumFrameArguments = 3;
   xf.in.FrameArguments[0].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
   xf.in.FrameArguments[0].pData = xf.pic;
   xf.in.FrameArguments[0].Size = (UINT)sizeof pic;
   xf.in.FrameArguments[1].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_INVERSE_QUANTIZATION_MATRIX;
   xf.in.FrameArguments[1].pData = xf.qm;
   xf.in.FrameArguments[1].Size = (UINT)sizeof qm;
   xf.in.FrameArguments[2].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0097_HUFFMAN_TABLE;
   xf.in.FrameArguments[2].pData = legacy_jpeg_huff;
   xf.in.FrameArguments[2].Size = (UINT)sizeof legacy_jpeg_huff;

   for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i) {
      xf.ref_texture[i].pDrvPrivate = &exec_ref_res;
      xf.ref_subresource[i] = 0;
      memset(&xf.ref_heap[i], 0, sizeof xf.ref_heap[i]);
   }
   xf.in.ReferenceFrames.hDrvTexture2Ds = xf.ref_texture;
   xf.in.ReferenceFrames.pSubresources = xf.ref_subresource;
   xf.in.ReferenceFrames.hDrvVideoDecoderHeaps = xf.ref_heap;
   xf.in.ReferenceFrames.NumTexture2Ds = 1;
   xf.in.hDrvVideoDecoderHeap.pDrvPrivate = exec_heap_mem;
}

/* 合成的一帧 JPEG 码流：SOI、SOS 与熵编码段，SOS 在偏移 2，逐段走读不到 SOF（库
 * 因此不核采样因子）。本机没有 4:0:0 与 4:2:2 的样本文件，这一份与公共层
 * vcore_decode_jpeg_test.cpp 的 test_jpeg_gray、test_jpeg_yuy2 同一做法。灰度图的 SOS
 * 分量数为 1（4:0:0），三分量的为 3（4:2:2 交给 YUY2）。 */
#define JPEG_PLAIN_LEN 96u
static uint8_t jpeg_plain_stream[JPEG_PLAIN_LEN];

static void
exec_jpeg_plain_frame_init(uint32_t width, uint32_t height,
                           uint32_t num_components)
{
   DXVA_PicParams_MJPEG pic;
   unsigned i;

   memset(&xf, 0, sizeof xf);
   memset(jpeg_plain_stream, 0, sizeof jpeg_plain_stream);
   jpeg_plain_stream[0] = 0xFFu; /* SOI */
   jpeg_plain_stream[1] = 0xD8u;
   jpeg_plain_stream[2] = 0xFFu; /* SOS：段长 = 6 + 2 × 分量数 */
   jpeg_plain_stream[3] = 0xDAu;
   jpeg_plain_stream[4] = 0x00u;
   jpeg_plain_stream[5] = (uint8_t)(6u + 2u * num_components);
   jpeg_plain_stream[6] = (uint8_t)num_components;
   for (i = 0; i < num_components; ++i) {
      jpeg_plain_stream[7u + 2u * i] = (uint8_t)(i + 1u); /* Cs */
      jpeg_plain_stream[8u + 2u * i] = 0x00u;            /* Td/Ta */
   }
   jpeg_plain_stream[7u + 2u * num_components] = 0x00u; /* Ss */
   jpeg_plain_stream[8u + 2u * num_components] = 0x3Fu; /* Se */
   jpeg_plain_stream[9u + 2u * num_components] = 0x00u; /* Ah/Al */
   jpeg_plain_stream[JPEG_PLAIN_LEN - 2u] = 0xFFu;      /* EOI */
   jpeg_plain_stream[JPEG_PLAIN_LEN - 1u] = 0xD9u;

   memset(&pic, 0, sizeof pic);
   pic.width = width;
   pic.height = height;
   pic.numComponents = (UCHAR)num_components;
   pic.bitDepth = 8;
   pic.quantizationTableSelector[0] = 0;
   pic.quantizationTableSelector[1] = 1;
   pic.quantizationTableSelector[2] = 1;
   pic.scanOffset[0] = 2;
   pic.scanSize[0] = JPEG_PLAIN_LEN - 2u;
   for (i = 0; i < num_components; ++i)
      pic.componentIdentifier[i] = (UCHAR)(i + 1u);
   memcpy(xf.pic, &pic, sizeof pic);

   /* 量化矩阵与霍夫曼表都可缺：本帧只交图像参数，库用 T.81 附录 K 的缺省表。 */
   fake_buffer(&xf.bitstream_res, 65536);
   xf.in.CompressedBitstream.hDrvBuffer.pDrvPrivate = &xf.bitstream_res;
   xf.in.CompressedBitstream.Offset = 0;
   xf.in.CompressedBitstream.Size = JPEG_PLAIN_LEN;
   xf.out.hDrvOutputTexture2D.pDrvPrivate = &exec_out_res;
   xf.out.OutputSubresource = 0;

   xf.in.NumFrameArguments = 1;
   xf.in.FrameArguments[0].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
   xf.in.FrameArguments[0].pData = xf.pic;
   xf.in.FrameArguments[0].Size = (UINT)sizeof pic;

   for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i) {
      xf.ref_texture[i].pDrvPrivate = &exec_ref_res;
      xf.ref_subresource[i] = 0;
      memset(&xf.ref_heap[i], 0, sizeof xf.ref_heap[i]);
   }
   xf.in.ReferenceFrames.hDrvTexture2Ds = xf.ref_texture;
   xf.in.ReferenceFrames.pSubresources = xf.ref_subresource;
   xf.in.ReferenceFrames.hDrvVideoDecoderHeaps = xf.ref_heap;
   xf.in.ReferenceFrames.NumTexture2Ds = 1;
   xf.in.hDrvVideoDecoderHeap.pDrvPrivate = exec_heap_mem;
}

/* 另一个解码器堆的对象（定义在结果一节的用例里）：只建对象、不建块。 */
static void *exec_extra_heap_alloc(const GUID *profile, DXGI_FORMAT format,
                                   uint32_t width, uint32_t height,
                                   uint32_t dpb);

/* 只供单测的入口（实现在 d3d12_video_dec_core.cpp；声明写在这里，头里那份清单给
 * 驱动一侧的用例共用）：最近一块经 block_alloc 建出的驱动自有块、参考改记改表面
 * 号表的调用次数，以及作业槽环的一槽。 */
void
d3d12_video_dec_core_test_last_block(uint64_t *out_va, uint64_t *out_bytes);

void
d3d12_video_dec_core_test_surface_set_luma_reset(void);

unsigned
d3d12_video_dec_core_test_surface_set_luma_calls(void);

int
d3d12_video_dec_core_test_ring_slot(struct d3d12_video_decoder_heap *heap,
                                    uint32_t slot, uint64_t *out_fence);

/* 资源起点的 Mali GPU 地址（d3d12_resource.c 实现；d3d12_video_dec_core.cpp 同样在
 * 本文件之外声明它）。拷贝的推常量里目的是 64 位地址。 */
D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_resource_address(const struct d3d12_resource *resource);

/* 最近一块经 block_alloc 建出的原生缓冲的记录（实现在 d3d12_video_dec_core.cpp）：
 * 用例据它核对拷贝的源地址（gpu_va）、真实大小与 32 位地址，也用它注入一个偏小的
 * size。拆堆之后不再用它。 */
struct d3d12_video_dec_block *
d3d12_video_dec_core_test_last_block_record(void);

/* 最近一次交出的输出目标（实现在 d3d12_video_dec_core.cpp）：两个平面的地址、行距、
 * 对齐高度与格式。YUY2 的色度地址在公共层不可见（输出描述只看亮度与行距），用例用
 * 这一份核对单平面格式的输出目标。出参为空的项不写。 */
void
d3d12_video_dec_core_test_last_target(uint32_t *out_luma, uint32_t *out_chroma,
                                      uint32_t *out_stride, uint32_t *out_aligned,
                                      uint32_t *out_dxgi);

/* 假后端记的第 index 条 cmd:dispatch（从 0 起；定义在 10 位一组之前）。 */
static const struct d3d12_fake_backend_cmd_call *exec_dispatch_at(int index);

/* ---- 拷贝与填充的派发记录 ---------------------------------------------------- */

/* 假后端只记推常量的双字个数、不记取值：用例把设备后端的 cmd_push_root 换成这里
 * 记下每次的最长一块推常量（clear_buffer 的 48 字节是各内部着色器里最长的一份），
 * 与随后的 cmd:dispatch 按次序配对。 */
#define TEST_PUSH_DWORDS 12
#define TEST_PUSH_CALLS 8

static struct {
   uint32_t dwords[TEST_PUSH_DWORDS];
   uint32_t count;
} test_pushes[TEST_PUSH_CALLS];
static unsigned test_push_count;
static struct d3d12_device_backend test_backend;
static struct d3d12_cmd_backend test_cmd;

static HRESULT
test_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
               const uint32_t *push, uint32_t dwords)
{
   unsigned i;

   (void)dev;
   (void)cmdbuf;
   (void)stages;
   if (test_push_count < TEST_PUSH_CALLS) {
      test_pushes[test_push_count].count =
         dwords < TEST_PUSH_DWORDS ? dwords : (uint32_t)TEST_PUSH_DWORDS;
      for (i = 0; i < TEST_PUSH_DWORDS; ++i)
         test_pushes[test_push_count].dwords[i] = i < dwords ? push[i] : 0u;
   }
   ++test_push_count;
   return S_OK;
}

/* 换上记录推常量的后端表（其余各项照假后端的表）并清零记录。 */
static void
exec_push_hook_install(void)
{
   test_backend = *dev.backend;
   test_cmd = *test_backend.cmd;
   test_cmd.cmd_push_root = test_push_root;
   test_backend.cmd = &test_cmd;
   dev.backend = &test_backend;
   test_push_count = 0;
}

/* 第 index 次推常量（应为 struct d3d12_internal_video_copy_rows_push 的 8 个字）。 */
static struct d3d12_internal_video_copy_rows_push
exec_copy_rows_push(unsigned index)
{
   struct d3d12_internal_video_copy_rows_push push;

   memset(&push, 0, sizeof push);
   if (index < test_push_count && index < TEST_PUSH_CALLS)
      memcpy(&push, test_pushes[index].dwords, sizeof push);
   return push;
}

/* 一趟拷贝与算式逐值核对：推常量的六个字段与派发的三维组数。index 是这一帧
 * 的第几趟（0 = 亮度、1 = 色度），推常量与 cmd:dispatch 的记录按次序一一对应。 */
static void
exec_check_copy_trip(unsigned index, uint64_t src, uint64_t dst,
                     uint32_t src_pitch, uint32_t dst_pitch, uint32_t row_words,
                     uint32_t rows)
{
   const struct d3d12_internal_video_copy_rows_push push =
      exec_copy_rows_push(index);
   const struct d3d12_fake_backend_cmd_call *dispatch =
      exec_dispatch_at((int)index);

   CHECK(index < test_push_count && index < TEST_PUSH_CALLS &&
         test_pushes[index].count ==
            (uint32_t)(sizeof(struct d3d12_internal_video_copy_rows_push) / 4u));
   CHECK(push.src == src);
   CHECK(push.dst == dst);
   CHECK(push.src_pitch == src_pitch);
   CHECK(push.dst_pitch == dst_pitch);
   CHECK(push.row_words == row_words);
   CHECK(push.rows == rows);
   CHECK(dispatch != NULL);
   if (dispatch != NULL) {
      CHECK(dispatch->group[0] == (row_words + 63u) / 64u);
      CHECK(dispatch->group[1] == rows);
      CHECK(dispatch->group[2] == 1u);
   }
}

/* 第 index 次推常量（应为 struct d3d12_internal_clear_push 的 12 个字）。 */
static struct d3d12_internal_clear_push
exec_clear_push(unsigned index)
{
   struct d3d12_internal_clear_push push;

   memset(&push, 0, sizeof push);
   if (index < test_push_count && index < TEST_PUSH_CALLS)
      memcpy(&push, test_pushes[index].dwords, sizeof push);
   return push;
}

/* JPEG 的色度填充与算式逐值核对：推常量的图案、字数与目的地址，以及派发的
 * 组数（线程数 = 字数，x 维排满后再进 y 维）。index 是这一帧的第几次推常量（填充是
 * 唯一一次）；推常量与 cmd:dispatch 的记录按次序一一对应。 */
static void
exec_check_fill(unsigned index, uint32_t words, uint64_t dst)
{
   const struct d3d12_internal_clear_push push = exec_clear_push(index);
   const struct d3d12_fake_backend_cmd_call *dispatch =
      exec_dispatch_at((int)index);
   uint32_t groups_x = (words + 63u) / 64u;
   uint32_t groups_y = 1u;

   if (groups_x > 65535u) {
      groups_x = 65535u;
      groups_y = (words + groups_x * 64u - 1u) / (groups_x * 64u);
   }
   CHECK(index < test_push_count && index < TEST_PUSH_CALLS &&
         test_pushes[index].count ==
            (uint32_t)(sizeof(struct d3d12_internal_clear_push) / 4u));
   CHECK(push.word_unit[0] == 0x80808080u);
   CHECK(push.pattern_words == 1u);
   CHECK(push.phase0 == 0u);
   CHECK(push.word_count == words);
   CHECK(push.head_bytes == 0u);
   CHECK(push.tail_bytes == 0u);
   CHECK(push.dst == dst);
   CHECK(dispatch != NULL);
   if (dispatch != NULL) {
      CHECK(dispatch->group[0] == groups_x);
      CHECK(dispatch->group[1] == groups_y);
      CHECK(dispatch->group[2] == 1u);
   }
}

/* 着色器编译记录里有没有这份码流与推常量字节数的一次编译。码流按字节比较：生成
 * 的头在每个编译单元里各有一份静态数组，指针不同。 */
static int
exec_shader_compiled(const void *spirv, size_t spirv_size, uint32_t push_bytes)
{
   int i;
   const int count = d3d12_fake_backend_shader_call_count();

   for (i = 0; i < count; ++i) {
      const struct d3d12_fake_backend_shader_call *call =
         d3d12_fake_backend_shader_call(i);

      if (call != NULL && call->name != NULL &&
          strcmp(call->name, "shader:compile") == 0 &&
          call->spirv != NULL && call->spirv_size == spirv_size &&
          call->push_constant_size == push_bytes &&
          memcmp(call->spirv, spirv, spirv_size) == 0)
         return 1;
   }
   return 0;
}

/* 着色器编译记录里 shader:compile 的条数（不含销毁）。 */
static int
exec_shader_compile_count(void)
{
   int i, n = 0;
   const int count = d3d12_fake_backend_shader_call_count();

   for (i = 0; i < count; ++i) {
      const struct d3d12_fake_backend_shader_call *call =
         d3d12_fake_backend_shader_call(i);

      if (call != NULL && call->name != NULL &&
          strcmp(call->name, "shader:compile") == 0)
         ++n;
   }
   return n;
}

/* MPEG-4 Part 2 一帧的输入：图像参数与一片片表，字段取公共层
 * vcore_decode_legacy_test.cpp 的 P-VOP 与 N-VOP 用例（片位置 0、位偏移 45，码流
 * 2048 字节）。nvop 为真时是 N-VOP（vop_coded 0：不调库、不提交，前向参考的原生
 * 块整块拷到当前号）；否则 fwd 为 0xFFFF 的是 I-VOP。width 与 height 是本帧的像素
 * 宽高（MPEG-4 的 vop 尺寸不必是 16 的倍数）；layer 是输出纹理的层。 */
static void
exec_mpeg4_frame_init(int nvop, uint32_t cur, uint32_t fwd, uint32_t width,
                      uint32_t height, uint32_t layer)
{
   DXVA_PicParams_MPEG4_PART2 pp;
   DXVA_SliceInfo slice;
   unsigned i;

   memset(&xf, 0, sizeof xf);
   memset(&pp, 0, sizeof pp);
   pp.vop_coded = nvop != 0 ? 0u : 1u;
   pp.vop_coding_type = fwd == 0xFFFFu ? 0u : 1u;
   pp.vop_width = width;
   pp.vop_height = height;
   pp.vop_quant = 6u;
   pp.vop_time_increment_resolution = 5u;
   pp.wDecodedPictureIndex = (WORD)cur;
   /* 运行时只放行去块输出号 0xFFFF、unPicPostProc 0 的帧参数（同 MPEG-2 一侧的
    * 说明）；unPicPostProc 由上面的清零给出。 */
   pp.wDeblockedPictureIndex = 0xFFFFu;
   pp.wForwardRefPictureIndex = (WORD)fwd;
   pp.wBackwardRefPictureIndex = 0xFFFFu;
   pp.vop_fcode_forward = 2u;
   memcpy(xf.pic, &pp, sizeof pp);

   memset(&slice, 0, sizeof slice);
   slice.dwSliceDataLocation = 0u;
   slice.wMBbitOffset = 45u;
   memcpy(xf.slices, &slice, sizeof slice);

   fake_buffer(&xf.bitstream_res, 65536);
   xf.in.CompressedBitstream.hDrvBuffer.pDrvPrivate = &xf.bitstream_res;
   xf.in.CompressedBitstream.Offset = 0;
   xf.in.CompressedBitstream.Size = 2048u;
   xf.out.hDrvOutputTexture2D.pDrvPrivate = &exec_out_res;
   xf.out.OutputSubresource = layer;

   xf.in.NumFrameArguments = 2;
   xf.in.FrameArguments[0].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_PICTURE_PARAMETERS;
   xf.in.FrameArguments[0].pData = xf.pic;
   xf.in.FrameArguments[0].Size = (UINT)sizeof pp;
   xf.in.FrameArguments[1].Type =
      D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0020_SLICE_CONTROL;
   xf.in.FrameArguments[1].pData = xf.slices;
   xf.in.FrameArguments[1].Size = (UINT)sizeof slice;

   for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i) {
      xf.ref_texture[i].pDrvPrivate = &exec_ref_res;
      xf.ref_subresource[i] = 0;
      memset(&xf.ref_heap[i], 0, sizeof xf.ref_heap[i]);
   }
   xf.in.ReferenceFrames.hDrvTexture2Ds = xf.ref_texture;
   xf.in.ReferenceFrames.pSubresources = xf.ref_subresource;
   xf.in.ReferenceFrames.hDrvVideoDecoderHeaps = xf.ref_heap;
   /* 旧格式的参考按表面号，纹理本身不参与：项数取到当前号与前向号里较大的那个。 */
   xf.in.ReferenceFrames.NumTexture2Ds =
      (fwd != 0xFFFFu && fwd + 1u > cur ? fwd : cur) + 1u;
   xf.in.hDrvVideoDecoderHeap.pDrvPrivate = exec_heap_mem;
}

/* 1、2、4～8. 旧格式的执行：堆按格式取 SHADOW_LEG、参考不读应用的纹理、跨堆参考
 * 拒绝、VDPU121 的计数补提、没有计数时仍然解、拆堆与解绑之后拆堆。拷贝在提交之后
 * 的两趟派发里做（1920×1080 等尺寸的逐值核对在 case_legacy_copy 里）。 */
static void
case_legacy(void)
{
   const struct d3d12_video_cmd_record *rec;

   /* 1. MPEG-2 720×576 的堆上两帧（I、P）：提交到 SHADOW_LEG，两个角色都是它，
    * 原生缓冲两块（两个表面号），两个作业值，X 两次。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg2, DXGI_FORMAT_NV12, 720, 576, 720, 576, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_decoder_heap *heap =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      struct d3d12_video_dec_core_counts counts;
      uint64_t seq0, seq1;

      CHECK(heap->node_home == (void *)(uintptr_t)D3D12_VIDEO_ROLE_SHADOW_LEG);
      CHECK(heap->node_job == (void *)(uintptr_t)D3D12_VIDEO_ROLE_SHADOW_LEG);
      d3d12_video_dec_core_counts_reset();

      exec_mpeg2_frame_init(1, 1u, 0u, 1, 0u);
      exec_record_frame();
      exec_mpeg2_frame_init(0, 2u, 1u, 0, 1u);
      exec_record_frame();
      CHECK(d3d12_video_list_record_count(record_list()) == 2);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(2, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 2);
      CHECK(exec_op_count("SHADOW_MAIN submit") == 0);
      /* 作业槽环记了两个作业值：两个槽忙，各记提交时那一角色的栅栏值（假后端 100）。 */
      {
         uint32_t busy = 0, slot;

         for (slot = 0; slot < 4u; ++slot) {
            uint64_t value = 0;

            if (d3d12_video_dec_core_test_ring_slot(heap, slot, &value)) {
               ++busy;
               CHECK(value == D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE);
            }
         }
         CHECK(busy == 2u);
      }
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.blocks == 2u); /* 两个表面号各一块原生缓冲 */
      CHECK(counts.heaps == 2u);

      rec = exec_record_at(0);
      CHECK(rec != NULL);
      seq0 = 0;
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         seq0 = cmd->result.seq;
         CHECK(seq0 != 0u);
         CHECK(cmd->result.role == (uint32_t)D3D12_VIDEO_ROLE_SHADOW_LEG);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      rec = exec_record_at(1);
      CHECK(rec != NULL);
      seq1 = 0;
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         seq1 = cmd->result.seq;
         CHECK(seq1 != 0u);
         CHECK(seq1 != seq0);
         CHECK(cmd->result.role == (uint32_t)D3D12_VIDEO_ROLE_SHADOW_LEG);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      CHECK(sink_contains("video: DecodeFrame exec codec=MPEG-2 frame="));
      CHECK(sink_contains("video: DecodeFrame native copy luma=180x480 "
                          "chroma=180x240"));
      CHECK(!sink_contains("field=native-copy"));
      CHECK(exec_cmd_count("cmd:dispatch") == 4);
      CHECK(exec_cmd_count("cmd:bind_compute_shader") == 4);
      exec_env_close();
   }
   close_record_device();

   /* 2. 同一个格式的堆在没有 SHADOW_LEG 的队列上执行：不进公共层、不绑定、一行
    * 原因（field=role value=SHADOW_LEG），X 一次。 */
   open_record_device_ex(1, 1, 0);
   if (!exec_env_open_manual(&guid_mpeg2, (uint32_t)VCORE_C_CODEC_MPEG2,
                             DXGI_FORMAT_NV12, 720, 576, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_decoder_heap *heap =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;

      exec_mpeg2_frame_init(1, 1u, 0u, 0, 0u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 0);
      CHECK(exec_op_count("SHADOW_MAIN submit") == 0);
      CHECK(exec_cmd_count("cmd:copy_buffer") == 0);
      CHECK(sink_count("field=role value=SHADOW_LEG") == 1);
      CHECK(sink_contains("codec=MPEG-2"));
      CHECK(sink_contains("the decode queue has no context on that unit"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
      }
      CHECK(heap->built == 0);
      CHECK(heap->queue == NULL);
      exec_env_close();
   }
   close_record_device();

   /* 4. 参考改记：第二帧的参考数组换成另一张纹理的层 4。旧格式的参考读按表面号的
    * 原生缓冲，不改记——执行这一帧不按应用的纹理算地址（假后端的视频调用不增），
    * 帧仍然提交。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg2, DXGI_FORMAT_NV12, 720, 576, 720, 576, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      int calls, i, texture_maps = 0;
      uint64_t native_va = 0, native_bytes = 0;
      uint64_t base = 0, app_luma;
      uint32_t ref_reg;
      struct d3d12_video_res_layout layout;
      const struct d3d12_video_dec_cmd *cmd;

      /* 第一帧 I：当前表面号 1 的原生缓冲在结束帧建出，它的地址就是第二帧的参考。 */
      exec_mpeg2_frame_init(1, 1u, 0u, 0, 0u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 1);
      d3d12_video_dec_core_test_last_block(&native_va, &native_bytes);
      CHECK(native_va != 0u);
      CHECK(native_bytes == 622592u); /* 720×576 的原生布局按 4096 取整 */

      /* 第二帧 P：参考 0 指向 1 号、资源换成另一张纹理的层 4。旧格式的参考读按表面
       * 号的原生缓冲、不改记：改表面号表的调用为 0，应用纹理没有被映射，提交的写表里
       * 前向参考（寄存器 131）仍是那块原生缓冲的地址。 */
      record_begin();
      exec_mpeg2_frame_init(0, 2u, 1u, 0, 1u);
      xf.ref_texture[1].pDrvPrivate = &exec_ref2_res;
      xf.ref_subresource[1] = 4u;
      xf.in.ReferenceFrames.NumTexture2Ds = 2u;
      exec_record_frame();
      calls = d3d12_fake_backend_video_call_count();
      d3d12_video_dec_core_test_surface_set_luma_reset();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(2, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 2);
      CHECK(d3d12_video_dec_core_test_surface_set_luma_calls() == 0u);
      for (i = calls; i < d3d12_fake_backend_video_call_count(); ++i)
         if (exec_map32_bytes(i) >= (16u << 20))
            ++texture_maps;
      CHECK(texture_maps == 0u);
      ref_reg = d3d12_fake_backend_video_submit_reg(131u);
      CHECK(ref_reg == (uint32_t)native_va);
      CHECK(d3d12_video_res_va32(&dev, &exec_ref2_res, &base) == S_OK);
      CHECK(d3d12_video_res_layout_get(&exec_ref2_res, &layout));
      app_luma = base + 4u * layout.array_stride + layout.plane_offset[0];
      CHECK(ref_reg != (uint32_t)app_luma);
      CHECK(!sink_contains("field=ref-heap"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      exec_env_close();
   }
   close_record_device();

   /* 5. 参考项带另一个解码器堆：按 ref-heap 拒绝，不提交。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg2, DXGI_FORMAT_NV12, 720, 576, 720, 576, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      void *heap2_mem = exec_extra_heap_alloc(&guid_h264, DXGI_FORMAT_NV12, 1920,
                                              1088, 17);

      CHECK(heap2_mem != NULL);
      if (heap2_mem == NULL) {
         exec_env_close();
         close_record_device();
         return;
      }
      exec_mpeg2_frame_init(0, 2u, 1u, 0, 0u);
      xf.ref_heap[0].pDrvPrivate = heap2_mem;
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 0);
      CHECK(sink_count("field=ref-heap") == 1);
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
         CHECK(cmd->result.status ==
               D3D12_VIDEO_DEC_STATUS_CONTINUE_SKIP_DISPLAY);
      }
      destroy_heap(heap2_mem);
      free(heap2_mem);
      exec_env_close();
   }
   close_record_device();

   /* 6. 提交前后三项计数都不涨（复位窗口内不执行）：公共层原位补提一次。注入的
    * 快照按调用次序取：前三次是 A（第一次提交前后判出延迟完成），第四次是 B（补提
    * 之后正常执行）。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg2, DXGI_FORMAT_NV12, 720, 576, 720, 576, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_v121_counts snap[4];

      memset(snap, 0, sizeof snap);
      snap[0].ok = snap[1].ok = snap[2].ok = 5u;
      snap[0].start = snap[1].start = snap[2].start = 5u;
      snap[3].ok = 6u;
      snap[3].start = 6u;
      d3d12_fake_backend_set_video_v121_counts(snap, 4u);

      exec_mpeg2_frame_init(1, 1u, 0u, 0, 0u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(d3d12_fake_backend_video_v121_count_calls() == 4u);
      CHECK(exec_op_count("SHADOW_LEG submit") == 2);
      CHECK(sink_contains("legacy resubmits after engine reset"));
      CHECK(!sink_contains("stayed in engine reset"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      d3d12_fake_backend_set_video_v121_counts(NULL, 0u);
      exec_env_close();
   }
   close_record_device();

   /* 7. 后端没有 v121_counts：旧格式仍然解（两帧都提交），原因一行只写一次。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg2, DXGI_FORMAT_NV12, 720, 576, 720, 576, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      d3d12_fake_backend_set_video_v121_counts_present(false);
      exec_mpeg2_frame_init(1, 1u, 0u, 0, 0u);
      exec_record_frame();
      exec_mpeg2_frame_init(0, 2u, 1u, 0, 1u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(2, 10000));
      CHECK(d3d12_fake_backend_video_v121_count_calls() == 0u);
      CHECK(exec_op_count("SHADOW_LEG submit") == 2);
      CHECK(sink_count("field=v121Counts") == 1);
      CHECK(sink_contains("value=no-backend"));
      CHECK(sink_contains("are not available"));
      d3d12_fake_backend_set_video_v121_counts_present(true);
      exec_env_close();
   }
   close_record_device();

   /* 8. 解过三个表面号之后拆堆：拆堆前等到环里最后一个作业，驱动自有的堆全部
    * 拆掉（块的放数与建数相等）。keep_va 的一支在 case_legacy_keep 里（它留下的块
    * 占着假后端的可写映射，排在最后）。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg2, DXGI_FORMAT_NV12, 720, 576, 720, 576, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_decoder_heap *heap =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      struct d3d12_video_dec_core_counts counts;
      unsigned long waits;

      exec_mpeg2_frame_init(1, 1u, 0u, 0, 0u);
      exec_record_frame();
      exec_mpeg2_frame_init(0, 2u, 1u, 0, 1u);
      exec_record_frame();
      exec_mpeg2_frame_init(0, 3u, 2u, 0, 2u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(3, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 3);
      d3d12_video_dec_core_counts_get(&counts);
      /* 建块时的八块（四个作业槽各两块）加三个表面号的原生缓冲。 */
      CHECK(counts.blocks == 11u);
      waits = counts.waits;
      /* 环里记一个已到点的作业值（假后端的作业值 100）：拆堆前的等待照做、立即返回。 */
      d3d12_video_dec_core_test_mark_job(heap, 0u, 100u);
      exec_env_close();
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.waits > waits);
      CHECK(counts.releases == counts.blocks);
      CHECK(counts.heaps == counts.heap_destroys);
      CHECK(counts.kept == 0u);
   }
   close_record_device();

   /* 8b. 解一帧（有原生缓冲）之后解绑、再拆堆：解绑等环里最后一个作业并清环，
    * 随后拆堆把驱动自有的堆（含那块原生缓冲）全部放掉。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg2, DXGI_FORMAT_NV12, 720, 576, 720, 576, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_decoder_heap *heap =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      struct d3d12_video_dec_core_counts counts;
      unsigned long waits;

      exec_mpeg2_frame_init(1, 1u, 0u, 0, 0u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 1);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.blocks == 9u); /* 八块建块加一块原生缓冲 */
      waits = counts.waits;
      {
         const int wait_ops = exec_op_count("cpu wait SHADOW_LEG>=100");

         /* 先拆队列：工作线程排空之后解绑，等环里最后一个作业（假后端 100）。 */
         bind_queue_destroy(exec_queue_mem);
         CHECK(heap->queue == NULL);
         CHECK(heap->node_home == NULL && heap->node_job == NULL);
         CHECK(heap->keep_va == 0);
         d3d12_video_dec_core_counts_get(&counts);
         CHECK(counts.waits > waits);
         CHECK(exec_op_count("cpu wait SHADOW_LEG>=100") > wait_ops);
      }

      /* 拆堆与其余对象：解绑已清环，这里逐块放掉（含原生缓冲）。 */
      if (d3d12_video_list_state(record_list()) == D3D12_CMD_LIST_STATE_RECORDING)
         record_list_close();
      record_list_destroy();
      record_recorder_destroy();
      record_pool_destroy();
      destroy_heap(exec_heap_mem);
      free(exec_heap_mem);
      exec_heap_mem = NULL;
      destroy_decoder(exec_decoder_mem);
      free(exec_decoder_mem);
      exec_decoder_mem = NULL;
      exec_heap_close(&exec_ref2_heap_mem);
      exec_heap_close(&exec_ref_heap_mem);
      exec_heap_close(&exec_out_heap_mem);
      d3d12_fake_backend_set_writable_mapping(0);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.releases == counts.blocks);
      CHECK(counts.heaps == counts.heap_destroys);
      CHECK(counts.kept == 0u);
   }
   close_record_device();
}

/* 3. MJPEG 4:2:0 227×149 一帧：提交到 SHADOW_JPG，帧输入片控制 0 份、霍夫曼表 1
 * 份，输出直接写应用的 NV12（非灰度图不调色度填充），结果 OK。 */
static void
case_legacy_jpeg(void)
{
   const struct d3d12_video_cmd_record *rec;

   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mjpeg_420, DXGI_FORMAT_NV12, 227, 149, 227, 149,
                         2)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_decoder_heap *heap =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;

      CHECK(heap->node_home == (void *)(uintptr_t)D3D12_VIDEO_ROLE_SHADOW_JPG);
      CHECK(heap->node_job == (void *)(uintptr_t)D3D12_VIDEO_ROLE_SHADOW_JPG);
      exec_jpeg_frame_init();
      exec_record_frame();
      exec_write_stream(legacy_jpeg_bits, LEGACY_JPEG_LEN);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_JPG submit") == 1);
      CHECK(exec_op_count("SHADOW_LEG submit") == 0);
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->huff != NULL);
         CHECK(cmd->huff_size == (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG));
         CHECK(cmd->slice_count == 0u && cmd->slice_size == 0u);
         CHECK(cmd->result.role == (uint32_t)D3D12_VIDEO_ROLE_SHADOW_JPG);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      CHECK(sink_contains("video: DecodeFrame exec codec=MJPEG 4:2:0 frame="));
      CHECK(!sink_contains("field=chroma-fill"));
      exec_env_close();
   }
   close_record_device();
}

/* 1. MJPEG 4:2:2 输出 YUY2：单平面打包，输出目标的色度地址写 0、行距是像素宽两倍
 * 对齐到 256（1920 → 3,840）；三分量图不调色度填充；视频作业提交一次。 */
static void
case_jpeg_yuy2(void)
{
   struct d3d12_video_res_layout layout;
   const struct d3d12_video_cmd_record *rec;
   uint64_t base = 0;
   uint32_t luma = 0, chroma = 1, stride = 0, aligned = 0, dxgi = 0;

   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mjpeg_422, DXGI_FORMAT_YUY2, 1920, 1080, 1920,
                         1080, 1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      exec_jpeg_plain_frame_init(1920, 1080, 3);
      exec_record_frame();
      exec_write_stream(jpeg_plain_stream, JPEG_PLAIN_LEN);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_JPG submit") == 1);
      CHECK(exec_op_count("SHADOW_LEG submit") == 0);
      /* 填充一次都没有：三分量图的色度由硬件写，YUY2 也没有单独的色度平面。 */
      CHECK(exec_cmd_count("cmd:dispatch") == 0);
      CHECK(!sink_contains("field=chroma-fill"));
      CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
      CHECK(layout.row_pitch == 3840u);
      CHECK(layout.plane_offset[1] == 0u);
      d3d12_video_dec_core_test_last_target(&luma, &chroma, &stride, &aligned,
                                            &dxgi);
      /* 亮度是视频 32 位地址（堆的映射，不是 Mali 地址）。 */
      CHECK(d3d12_video_res_va32(&dev, &exec_out_res, &base) == S_OK);
      CHECK(luma == (uint32_t)base);
      CHECK(chroma == 0u);
      CHECK(stride == 3840u);
      CHECK(aligned == 1088u); /* align(1080, 64) */
      CHECK(dxgi == (uint32_t)DXGI_FORMAT_YUY2);
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.role == (uint32_t)D3D12_VIDEO_ROLE_SHADOW_JPG);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      CHECK(sink_contains("video: DecodeFrame exec codec=MJPEG 4:2:2 frame="));
      exec_env_close();
   }
   close_record_device();
}

/* 2、3. 灰度图（4:0:0）的色度填充：NV12 的平面 1 整段填 0x80808080，填充之后提交
 * 视频作业。
 *   2. 227×149：6,144 字，目的 = 资源地址 + 49,152（平面 1 的偏移）；
 *   3. 4096×4096：2,097,152 字；
 *   3a. 开发板实测的单分量 JPEG（jpeg-gray，227×149，SOS 一个分量，MJPEG 4:2:0
 *       profile 输出到 NV12）：堆 228×150，输出纹理 228×160（宽高取偶、高按 32 行
 *       对齐），驱动日志 "chroma fill words=6144"。 */
static void
case_jpeg_chroma_fill(void)
{
   static const struct {
      uint32_t pic_w, pic_h;
      uint32_t heap_w, heap_h;
      uint32_t tex_w, tex_h;
      uint32_t words;
   } sizes[] = {
      { 227u, 149u, 227u, 149u, 227u, 149u, 6144u },
      { 4096u, 4096u, 4096u, 4096u, 4096u, 4096u, 2097152u },
      { 227u, 149u, 228u, 150u, 228u, 160u, 6144u },
   };
   unsigned i;

   for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
      struct d3d12_video_res_layout layout;
      const struct d3d12_video_cmd_record *rec;

      open_record_device_legacy();
      if (!exec_env_open_at(&guid_mjpeg_420, DXGI_FORMAT_NV12, sizes[i].heap_w,
                            sizes[i].heap_h, sizes[i].tex_w, sizes[i].tex_h,
                            1)) {
         CHECK(0);
         close_record_device();
         return;
      }
      exec_push_hook_install();
      exec_jpeg_plain_frame_init(sizes[i].pic_w, sizes[i].pic_h, 1);
      exec_record_frame();
      exec_write_stream(jpeg_plain_stream, JPEG_PLAIN_LEN);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(test_push_count == 1u);
      CHECK(exec_cmd_count("cmd:dispatch") == 1);
      CHECK(exec_op_count("SHADOW_JPG submit") == 1);
      CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
      exec_check_fill(0u, sizes[i].words,
                      d3d12_resource_address(&exec_out_res) +
                         layout.plane_offset[1]);
      CHECK(sink_contains("video: DecodeFrame chroma fill words="));
      CHECK(!sink_contains("field=chroma-fill"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      exec_env_close();
      close_record_device();
   }
}

/* 4. 填充的 W 提交注入设备丢失：帧 FAILED、阶段 chroma-fill、状态"可继续、不
 * 显示"，没有视频作业提交（第 2 次 W 提交是填充，第 1 次是拷码流），设备的移除标记
 * 置上。 */
static void
case_jpeg_chroma_fill_fail(void)
{
   const struct d3d12_video_cmd_record *rec;

   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mjpeg_420, DXGI_FORMAT_NV12, 227, 149, 227, 149,
                         1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      exec_jpeg_plain_frame_init(227, 149, 1);
      exec_record_frame();
      exec_write_stream(jpeg_plain_stream, JPEG_PLAIN_LEN);
      sink_reset();
      d3d12_fake_backend_fail_video_worker_submit(2,
                                                  DXGI_ERROR_DEVICE_REMOVED);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(d3d12_device_is_removed(&dev));
      CHECK(exec_cmd_count("cmd:dispatch") == 1);
      CHECK(exec_op_count("SHADOW_JPG submit") == 0);
      CHECK(sink_contains("field=chroma-fill value=lost"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
         CHECK(cmd->result.status ==
               D3D12_VIDEO_DEC_STATUS_CONTINUE_SKIP_DISPLAY);
      }
      d3d12_device_clear_removed_for_test(&dev);
      exec_env_close();
   }
   close_record_device();
}

/* 旧格式的拷贝（video_copy_rows）：推常量与派发组数按算式逐值核对。
 *   1. MPEG-4 1920×1080 的一帧输出到 17 层纹理的第 5 层；
 *   2. MPEG-4 175×143（奇数宽高）一帧；
 *   3. 原生块的大小改成 38,015 字节之后同一表面号再解一帧：source-size 拒绝、状态
 *      按"可继续"记，此后以它为前向参考的一帧仍拿到原生地址；
 *   6. 720×576、352×288、48×48 三个尺寸的字数、行数与组数。 */
static void
case_legacy_copy(void)
{
   struct d3d12_video_res_layout layout;
   struct d3d12_video_dec_block *block;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_dec_cmd *cmd;

   /* 1. 1920×1080（堆 1920×1088、输出纹理 1920×1080 的 17 层）到第 5 层：亮度
    * 480 字 × 1080 行、组数 (8,1080)，色度 480 字 × 540 行、组数 (8,540)；源的
    * 色度从 2,088,960 起，目的的平面 1 在层起点加 2,228,224。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 1920, 1088, 1920, 1080,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   {
      exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 1920u, 1080u, 5u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 1);
      CHECK(test_push_count == 2u);
      CHECK(exec_cmd_count("cmd:dispatch") == 2);
      CHECK(exec_cmd_count("cmd:bind_compute_shader") == 2);
      CHECK(exec_shader_compiled(
         d3d12_internal_spirv_video_copy_rows,
         D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE,
         (uint32_t)sizeof(struct d3d12_internal_video_copy_rows_push)));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
      CHECK(layout.row_pitch == 2048u);
      CHECK(layout.plane_offset[1] == 2228224u);
      block = d3d12_video_dec_core_test_last_block_record();
      CHECK(block != NULL);
      if (block != NULL) {
         const uint64_t dst = d3d12_resource_address(&exec_out_res) +
                              5u * layout.array_stride;

         CHECK(block->size == 3133440u);
         exec_check_copy_trip(0, block->gpu_va, dst + layout.plane_offset[0],
                              1920u, 2048u, 480u, 1080u);
         exec_check_copy_trip(1, block->gpu_va + 2088960u,
                              dst + layout.plane_offset[1], 1920u, 2048u, 480u,
                              540u);
      }
      CHECK(sink_contains("video: DecodeFrame native copy luma=480x1080 "
                          "chroma=480x540 words"));
      CHECK(sink_contains("layer=5"));
      CHECK(!sink_contains("field=native-copy"));
      exec_env_close();
   }
   close_record_device();

   /* 2、3. 175×143（堆 176×144）：亮度 44 字 × 143 行、色度 44 字 × 72 行；源的
    * 最大字节号 38,015 小于块的 40,960。同一表面号再解一帧之前把块的大小改成
    * 38,015：源装不下最后一行（source-size），状态按"可继续"记。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 176, 144, 175, 143, 1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   {
      uint64_t native_va = 0;

      exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 175u, 143u, 0u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(test_push_count == 2u);
      CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
      CHECK(layout.row_pitch == 256u);
      CHECK(layout.plane_offset[1] == 49152u);
      block = d3d12_video_dec_core_test_last_block_record();
      CHECK(block != NULL);
      CHECK(25344u + 71u * 176u + 44u * 4u - 1u == 38015u);
      if (block != NULL) {
         const uint64_t dst = d3d12_resource_address(&exec_out_res);

         CHECK(block->size == 40960u);
         CHECK(38015u < block->size);
         exec_check_copy_trip(0, block->gpu_va, dst + layout.plane_offset[0],
                              176u, 256u, 44u, 143u);
         exec_check_copy_trip(1, block->gpu_va + 25344u,
                              dst + layout.plane_offset[1], 176u, 256u, 44u,
                              72u);
         rec = exec_record_at(0);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         }

         /* 块的真实大小收小到 38,015：同一表面号再解一帧时源装不下最后一行。 */
         native_va = block->va32;
         block->size = 38015u;
         record_begin();
         exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 175u, 143u, 0u);
         exec_record_frame();
         sink_reset();
         exec_close_and_batch();
         CHECK(exec_wait_x(2, 10000));
         CHECK(test_push_count == 2u); /* 这一帧没有派发：校验在取命令缓冲之前 */
         rec = exec_record_at(0);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
            CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_CONTINUE);
         }
         CHECK(sink_contains("field=native-copy value=source-size"));
         CHECK(!sink_contains("video: DecodeFrame native copy"));

         /* 表面号表仍然写回：下一帧以 1 号为前向参考，写表的寄存器 131 仍是那块
          * 原生缓冲的地址（不是应用的纹理）。 */
         record_begin();
         exec_mpeg4_frame_init(0, 2u, 1u, 175u, 143u, 0u);
         exec_record_frame();
         sink_reset();
         exec_close_and_batch();
         CHECK(exec_wait_x(3, 10000));
         rec = exec_record_at(0);
         CHECK(rec != NULL);
         if (rec != NULL) {
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         }
         CHECK(d3d12_fake_backend_video_submit_reg(131u) == (uint32_t)native_va);
      }
      exec_env_close();
   }
   close_record_device();

   /* 6. 720×576、352×288、48×48：字数、行数与组数。 */
   {
      static const struct {
         uint32_t width;
         uint32_t height;
         uint32_t src_pitch;
         uint32_t chroma_offset;
         uint64_t frame_size;
         uint32_t row_words;
         uint32_t dst_pitch;
         uint32_t dst_chroma;
      } sizes[] = {
         { 720u, 576u, 720u, 414720u, 622592u, 180u, 768u, 442368u },
         { 352u, 288u, 352u, 101376u, 155648u, 88u, 512u, 163840u },
         { 48u, 48u, 48u, 2304u, 4096u, 12u, 256u, 16384u },
      };
      unsigned i;

      for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
         open_record_device_legacy();
         if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, sizes[i].width,
                               sizes[i].height, sizes[i].width, sizes[i].height,
                               1)) {
            CHECK(0);
            close_record_device();
            return;
         }
         exec_push_hook_install();
         exec_mpeg4_frame_init(0, 1u, 0xFFFFu, sizes[i].width, sizes[i].height,
                               0u);
         exec_record_frame();
         sink_reset();
         exec_close_and_batch();
         CHECK(exec_wait_x(1, 10000));
         CHECK(test_push_count == 2u);
         CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
         CHECK(layout.row_pitch == sizes[i].dst_pitch);
         CHECK(layout.plane_offset[1] == sizes[i].dst_chroma);
         block = d3d12_video_dec_core_test_last_block_record();
         CHECK(block != NULL);
         if (block != NULL) {
            const uint64_t dst = d3d12_resource_address(&exec_out_res);

            CHECK(block->size == sizes[i].frame_size);
            exec_check_copy_trip(0, block->gpu_va, dst + layout.plane_offset[0],
                                 sizes[i].src_pitch, sizes[i].dst_pitch,
                                 sizes[i].row_words, sizes[i].height);
            exec_check_copy_trip(1, block->gpu_va + sizes[i].chroma_offset,
                                 dst + layout.plane_offset[1],
                                 sizes[i].src_pitch, sizes[i].dst_pitch,
                                 sizes[i].row_words,
                                 (sizes[i].height + 1u) / 2u);
         }
         exec_env_close();
         close_record_device();
      }
   }
}

/* 4、5. MPEG-4 的 N-VOP 与拷贝的提交失败：N-VOP 先整块拷贝前向参考的原生块（一次
 * cmd_copy_buffer、视频提交不增），随后两趟拷贝进表面；拷贝的提交注入设备丢失时
 * 报 lost、设备的移除标记置上，X 仍然一次。 */
static void
case_legacy_nvop(void)
{
   struct d3d12_video_dec_block *fwd_block;
   struct d3d12_video_dec_block *cur_block;
   const struct d3d12_video_cmd_record *rec;
   uint64_t fwd_va = 0, fwd_bytes = 0;

   /* 4. 352×288：先把一帧 I 解进 1 号（建出它的原生块），再解一帧 N-VOP 到 2 号、
    * 前向参考 1 号。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 352, 288, 352, 288, 1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   {
      struct d3d12_video_res_layout layout;
      const struct d3d12_fake_backend_cmd_call *copy;

      exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 352u, 288u, 0u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      d3d12_video_dec_core_test_last_block(&fwd_va, &fwd_bytes);
      CHECK(fwd_va != 0u && fwd_bytes == 155648u);
      fwd_block = d3d12_video_dec_core_test_last_block_record();
      CHECK(fwd_block != NULL);

      record_begin();
      exec_mpeg4_frame_init(1, 2u, 1u, 352u, 288u, 0u);
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(2, 10000));
      CHECK(exec_op_count("SHADOW_LEG submit") == 1); /* N-VOP 没有视频提交 */
      CHECK(test_push_count == 4u); /* 两帧各两趟 */
      /* 每次执行的作业都先拷码流（N-VOP 也照做），N-VOP 另加一次整块拷贝。 */
      CHECK(exec_cmd_count("cmd:copy_buffer") == 3);

      cur_block = d3d12_video_dec_core_test_last_block_record();
      copy = exec_last_cmd("cmd:copy_buffer");
      CHECK(cur_block != NULL && cur_block != fwd_block);
      CHECK(copy != NULL);
      if (copy != NULL && cur_block != NULL && fwd_block != NULL) {
         CHECK(copy->dst_buffer == cur_block->buffer);
         CHECK(copy->src_buffer == fwd_block->buffer);
         CHECK(copy->dst_offset == 0u && copy->src_offset == 0u);
         CHECK(copy->size == 155648u);
         CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
         {
            const uint64_t dst = d3d12_resource_address(&exec_out_res);

            exec_check_copy_trip(2, cur_block->gpu_va,
                                 dst + layout.plane_offset[0], 352u, 512u, 88u,
                                 288u);
            exec_check_copy_trip(3, cur_block->gpu_va + 101376u,
                                 dst + layout.plane_offset[1], 352u, 512u, 88u,
                                 144u);
         }
      }
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      CHECK(sink_contains("video: DecodeFrame block copy bytes=155648"));
      exec_env_close();
   }
   close_record_device();

   /* 5. 一帧 I 的拷贝这一步注入设备丢失（第 2 次 W 专用队列的提交是拷贝，第 1 次
    * 是码流）：帧报失败、阶段 native-copy、状态按"可继续"记，设备的移除标记置上。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 352, 288, 352, 288, 1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 352u, 288u, 0u);
      exec_record_frame();
      sink_reset();
      d3d12_fake_backend_fail_video_worker_submit(2, DXGI_ERROR_DEVICE_REMOVED);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(d3d12_device_is_removed(&dev));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_CONTINUE);
      }
      CHECK(sink_contains("field=native-copy value=lost"));
      d3d12_device_clear_removed_for_test(&dev);
      exec_env_close();
   }
   close_record_device();
}

/* 8 的 keep_va 一支：旧格式解过一帧（当前表面号的原生缓冲已经建出）之后置 keep_va
 * 为 1，拆堆时驱动自有的堆（含那块原生缓冲）一块都不拆、写一行原因。只建输出纹理
 * 一块堆（参考指它、旧格式不读参考的纹理）。排在 case_result 之后、解绑的 H.264
 * 用例之前：留下的块占着假后端的可写映射槽位，那一组要 9 格，本组峰值 10 格。 */
static void
case_legacy_keep(void)
{
   struct d3d12_video_decoder_heap *heap;
   struct d3d12_video_dec_core_counts counts;
   const char *why = NULL;
   unsigned i;

   open_record_device_legacy();
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_video_dec_core_counts_reset();
   sink_reset();

   exec_decoder_mem = calloc(1, sizeof(struct d3d12_video_decoder));
   CHECK(exec_decoder_mem != NULL);
   if (exec_decoder_mem == NULL) {
      close_record_device();
      return;
   }
   CHECK(create_decoder(&guid_mpeg2, &guid_none, 0, 0,
                        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 },
                        exec_decoder_mem) == S_OK);
   exec_heap_mem = heap_mem_alloc(calc_heap_size(&guid_mpeg2, &guid_none, 720, 576,
                                                 DXGI_FORMAT_NV12, 17));
   CHECK(exec_heap_mem != NULL);
   if (exec_heap_mem == NULL) {
      destroy_decoder(exec_decoder_mem);
      free(exec_decoder_mem);
      exec_decoder_mem = NULL;
      close_record_device();
      return;
   }
   CHECK(create_heap(&guid_mpeg2, &guid_none, 0, 0,
                     (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, 720, 576,
                     DXGI_FORMAT_NV12, 17, exec_heap_mem) == S_OK);
   exec_out_heap = exec_heap_open(&exec_out_heap_mem, 16u << 20);
   CHECK(exec_out_heap != NULL);
   if (exec_out_heap == NULL) {
      destroy_heap(exec_heap_mem);
      free(exec_heap_mem);
      exec_heap_mem = NULL;
      destroy_decoder(exec_decoder_mem);
      free(exec_decoder_mem);
      exec_decoder_mem = NULL;
      close_record_device();
      return;
   }
   exec_video_texture(&exec_out_res, exec_out_heap, DXGI_FORMAT_NV12, 720, 576, 17);

   CHECK(record_pool_create() == S_OK);
   CHECK(record_recorder_create() == S_OK);
   record_recorder_set_target();
   CHECK(bind_queue_create(exec_queue_mem) == S_OK);
   heap = (struct d3d12_video_decoder_heap *)exec_heap_mem;
   CHECK(d3d12_video_dec_heap_bind(heap, (struct d3d12_queue *)exec_queue_mem,
                                   &why) == S_OK);
   record_begin();
   d3d12_video_dec_core_counts_get(&counts);
   CHECK(counts.blocks == 8u); /* 四个作业槽各两块，MPEG-2 没有别的建块 */
   CHECK(counts.heaps == counts.blocks);

   /* 一帧 I：当前表面号 1 的原生缓冲在结束帧建出（这一帧只建这一块）。参考指输出
    * 纹理：旧格式的参考按表面号，录制只核那一项有资源。 */
   exec_mpeg2_frame_init(1, 1u, 0u, 0, 0u);
   for (i = 0; i < D3D12_VIDEO_DEC_SURFACE_COUNT; ++i)
      xf.ref_texture[i].pDrvPrivate = &exec_out_res;
   exec_record_frame();
   sink_reset();
   exec_close_and_batch();
   CHECK(exec_wait_x(1, 10000));
   CHECK(exec_op_count("SHADOW_LEG submit") == 1);
   d3d12_video_dec_core_counts_get(&counts);
   CHECK(counts.blocks == 9u); /* 建块的八块加一块原生缓冲 */

   /* keep_va 注入为 1：拆堆时这九块都不拆，写一行原因。 */
   heap->keep_va = 1;
   sink_reset();
   exec_env_close();
   d3d12_video_dec_core_counts_get(&counts);
   CHECK(counts.releases == counts.blocks);
   CHECK(counts.kept == counts.blocks);
   CHECK(counts.heap_destroys == 0u);
   CHECK(sink_count("field=32-bit address value=0x") == 1);
   CHECK(sink_contains("the address is not unmapped"));
   close_record_device();
}

/* ---- 10 位：紧凑参考面与 b10_convert 的派发 -------------------------------- */

/* 假后端记的第 index 条 cmd:dispatch（从 0 起）。 */
static const struct d3d12_fake_backend_cmd_call *
exec_dispatch_at(int index)
{
   int i, n = 0;
   const int count = d3d12_fake_backend_cmd_call_count();

   for (i = 0; i < count; ++i) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call == NULL || strcmp(call->name, "cmd:dispatch") != 0)
         continue;
      if (n == index)
         return call;
      ++n;
   }
   return NULL;
}

/* 第 nth 条 cmd:dispatch（从 0 起）之后的第一条 cmd:barrier。清零与累计两趟之间的
 * 那一条用它核对掩码。 */
static const struct d3d12_fake_backend_cmd_call *
exec_barrier_after_dispatch(int nth)
{
   int i, seen = 0, armed = 0;
   const int count = d3d12_fake_backend_cmd_call_count();

   for (i = 0; i < count; ++i) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call == NULL)
         continue;
      if (strcmp(call->name, "cmd:dispatch") == 0) {
         if (seen == nth)
            armed = 1;
         ++seen;
      } else if (armed && strcmp(call->name, "cmd:barrier") == 0) {
         return call;
      }
   }
   return NULL;
}

/* b10_convert 的拆包算式在 CPU 上的参照：与 GLSL 的算式逐位相同。10 位源按
 * "一行 4 个样本 5 字节、低位在前"的位串拆，8 位源一个样本一个字节；P010 值分别
 * 左移 6 与 8。count 个样本（1～4）写进 out。 */
static void
b10_cpu_row(const uint8_t *src, uint32_t src_bits, uint32_t count, uint16_t *out)
{
   uint32_t i;

   if (src_bits == 8u) {
      for (i = 0; i < count; ++i)
         out[i] = (uint16_t)((uint32_t)src[i] << 8u);
      return;
   }
   {
      uint64_t bits = 0;

      for (i = 0; i < 5u; ++i)
         bits |= (uint64_t)src[i] << (8u * i);
      for (i = 0; i < count; ++i)
         out[i] = (uint16_t)(((bits >> (10u * i)) & 0x3ffu) << 6u);
   }
}

/* 4～8. 10 位一组：拆包算式的 CPU 参照（样本的解包算式）、HEVC Main10 一帧的
 * 紧凑目标与两趟转换、转换的等待失败时公共层报这一帧失败而表面号表仍然写回。 */
static void
case_b10(void)
{
   /* 4. 一行 4 个样本 0、1、2、1023。 */
   {
      static const uint8_t row[5] = { 0x00, 0x04, 0x20, 0xc0, 0xff };
      uint16_t out[4] = { 0, 0, 0, 0 };

      b10_cpu_row(row, 10u, 4u, out);
      CHECK(out[0] == 0x0000 && out[1] == 0x0040 && out[2] == 0x0080 &&
            out[3] == 0xffc0);
   }

   /* 5. 一行 4 个样本 512、64、940、1。 */
   {
      static const uint8_t row[5] = { 0x00, 0x02, 0xc1, 0x7a, 0x00 };
      uint16_t out[4] = { 0, 0, 0, 0 };

      b10_cpu_row(row, 10u, 4u, out);
      CHECK(out[0] == 0x8000 && out[1] == 0x1000 && out[2] == 0xeb00 &&
            out[3] == 0x0040);
   }

   /* 6. 8 位源一行 16、128、235、255：值左移 8。 */
   {
      static const uint8_t row[4] = { 16u, 128u, 235u, 255u };
      uint16_t out[4] = { 0, 0, 0, 0 };

      b10_cpu_row(row, 8u, 4u, out);
      CHECK(out[0] == 0x1000 && out[1] == 0x8000 && out[2] == 0xeb00 &&
            out[3] == 0xff00);
   }

   /* 7. HEVC Main10 一帧（hevc-main10-320x240）：目标是堆里 CurrPic 号的紧凑面
    * （行距 512、对齐高 256），提交之后 W 专用队列两次派发 b10_convert（亮度
    * 2×240、色度 2×120）；紧凑面在第一帧建、拆堆时放。 */
   open_record_device();
   if (!exec_env_open_at(&guid_hevc_main10, DXGI_FORMAT_P010, 320, 240, 320, 240,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_HEVC_MAIN10;
      const struct d3d12_video_cmd_record *rec;
      const struct d3d12_video_dec_cmd *cmd;
      struct d3d12_video_decoder_heap *heap =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      const DXVA_PicParams_HEVC *pic;
      struct d3d12_video_dec_core_counts counts;
      uint32_t idx;
      uint64_t va32 = 0;
      uint64_t bytes = 0;
      uint32_t luma = 0, chroma = 0, stride = 0, aligned = 0, dxgi = 0;
      int compact = 0;

      exec_frame_init(codec, 0u, k_dump_hevc_main10_320x240_stream_bytes[0]);
      exec_record_frame();
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec == NULL) {
         exec_env_close();
         close_record_device();
         return;
      }
      cmd = d3d12_video_cmd_payload(rec);
      pic = (const DXVA_PicParams_HEVC *)cmd->pic;
      idx = (uint32_t)pic->CurrPic.Index7Bits;
      CHECK(d3d12_video_dec_core_test_compact(heap, idx, NULL, NULL) == 0);

      exec_fill_stream(codec, 0u);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_MAIN submit") == 1);
      CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);

      /* 转换在码流拷贝之后，同一个 W 专用队列上两次派发。 */
      CHECK(exec_cmd_count("cmd:copy_buffer") == 1);
      CHECK(exec_cmd_count("cmd:dispatch") == 2);
      {
         const struct d3d12_fake_backend_cmd_call *luma_dispatch =
            exec_dispatch_at(0);
         const struct d3d12_fake_backend_cmd_call *chroma_dispatch =
            exec_dispatch_at(1);

         CHECK(luma_dispatch != NULL && luma_dispatch->group[0] == 2 &&
               luma_dispatch->group[1] == 240 &&
               luma_dispatch->group[2] == 1);
         CHECK(chroma_dispatch != NULL && chroma_dispatch->group[0] == 2 &&
               chroma_dispatch->group[1] == 120 &&
               chroma_dispatch->group[2] == 1);
      }
      CHECK(exec_cmd_count("cmd:bind_compute_shader") == 2);
      CHECK(sink_contains("video: DecodeFrame exec codec=HEVC Main10"));

      CHECK(d3d12_video_dec_core_test_target(heap, cmd, 0, &luma, &chroma,
                                             &stride, &aligned, &compact,
                                             &dxgi) == 0);
      CHECK(compact == 1);
      CHECK(stride == 512u);
      CHECK(aligned == 256u);
      CHECK(dxgi == (uint32_t)DXGI_FORMAT_P010);
      CHECK(d3d12_video_dec_core_test_compact(heap, idx, &va32, &bytes) == 1);
      CHECK(luma == (uint32_t)va32);
      CHECK(chroma == (uint32_t)(va32 + 512u * 256u));
      CHECK(bytes >= 512u * 256u + 512u * 128u);

      /* 拆堆：公共层的块与本层的紧凑面各放一次（本帧只建了一块紧凑面），驱动自有的
       * 堆全部拆掉。 */
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.blocks >= 1u);
      exec_env_close();
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.releases == counts.blocks + 1u);
      CHECK(counts.heaps == counts.heap_destroys);
   }
   close_record_device();

   /* 8. 转换的提交失败：公共层把这一帧报失败，紧凑面与参考仍对，表面号表仍然
    * 写回——下一帧以它为参考仍然解得出。每帧两次 W 专用队列的提交（拷码流、
    * 转换），让第一帧的第二次失败（E_OUTOFMEMORY：命令缓冲不提交，设备不标记
    * 移除）。 */
   open_record_device();
   if (!exec_env_open_at(&guid_hevc_main10, DXGI_FORMAT_P010, 320, 240, 320, 240,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_HEVC_MAIN10;
      const struct d3d12_video_cmd_record *rec;

      exec_frame_init(codec, 0u, k_dump_hevc_main10_320x240_stream_bytes[0]);
      exec_record_frame();
      exec_fill_stream(codec, 0u);
      sink_reset();
      d3d12_fake_backend_fail_video_worker_submit(2, E_OUTOFMEMORY);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
      }
      CHECK(sink_contains("field=P010 convert"));
      CHECK(sink_contains("field=submit value="));

      /* 第二帧以第一帧为参考：表面号表写回了，这一帧仍然解出。当前帧仍用第一帧
       * 的表面号（不再建第二块紧凑面：用例环境的可写映射槽位有限，这一帧核对的是
       * 参考能不能取到，不是新表面号）。 */
      {
         const struct d3d12_video_cmd_record *first = exec_record_at(0);
         const struct d3d12_video_dec_cmd *first_cmd;
         uint32_t cur_index;

         CHECK(first != NULL);
         if (first == NULL) {
            exec_env_close();
            close_record_device();
            return;
         }
         first_cmd = d3d12_video_cmd_payload(first);
         cur_index = (uint32_t)(((const DXVA_PicParams_HEVC *)first_cmd->pic)
                                   ->CurrPic.Index7Bits);
         record_begin();
         exec_frame_init(codec, 1u, k_dump_hevc_main10_320x240_stream_bytes[1]);
         ((DXVA_PicParams_HEVC *)xf.pic)->CurrPic.Index7Bits = cur_index;
      }
      exec_record_frame();
      exec_fill_stream(codec, 1u);
      exec_close_and_batch();
      CHECK(exec_wait_x(2, 10000));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
      }
      exec_env_close();
   }
   close_record_device();
}

/* ---- 解码时转换的期望值 ---------------------------------------------------- */

/* 一个不建块、未绑定队列的解码器堆对象（定义在结果码一节；拆堆的用例用它只放本层
 * 的两块）。 */
static void *
exec_extra_heap_alloc(const GUID *profile, DXGI_FORMAT format, uint32_t width,
                      uint32_t height, uint32_t dpb);

/* 转换的目的地：环境输出堆上的一块假视频纹理（用例自己建与关）。 */
static struct d3d12_resource exec_conv_res;

/* 三块假纹理都挂到输出堆上，放掉另外两块资源堆：假后端的可写映射槽位只有 16 个，
 * 这个用例除了解码自身建出的块以外还要再建堆内原生面与后处理块，两块 16 MiB 的
 * 资源堆会让解码到当前帧的块无法创建。纹理只用地址与布局，不读所在堆的内存。 */
static void
exec_env_merge_texture_heaps(void)
{
   exec_ref_res.heap = exec_out_heap;
   exec_ref2_res.heap = exec_out_heap;
   exec_heap_close(&exec_ref2_heap_mem);
   exec_heap_close(&exec_ref_heap_mem);
   exec_ref2_heap = NULL;
   exec_ref_heap = NULL;
}

static int
exec_conv_output_open(DXGI_FORMAT format, uint32_t width, uint32_t height)
{
   /* 转换的目的地取环境里已有的输出堆：假后端的可写映射槽位只有 16 个，另建一块
    * 16 MiB 的堆会占掉一个，解码到当前帧的 colmv 块时就不够。 */
   if (exec_out_heap == NULL)
      return 0;
   exec_video_texture(&exec_conv_res, exec_out_heap, format, width, height, 1u);
   exec_conv_res.address = 0x50000000ull;
   return 1;
}

static void
exec_conv_output_close(void)
{
   memset(&exec_conv_res, 0, sizeof exec_conv_res);
}

/* 一个面的两个平面：与后处理入口的填法同式（视频布局、线性、有内容的行数取布局的
 * 高度）。 */
static void
post_conv_planes_fill(uint64_t base,
                      const struct d3d12_video_res_layout *layout,
                      struct d3d12_video_vp_planes *out)
{
   memset(out, 0, sizeof *out);
   out->plane[0].gpu_va = base + layout->plane_offset[0];
   out->plane[0].pitch = (uint32_t)layout->row_pitch;
   out->plane[0].width = layout->width;
   out->plane[0].height = layout->aligned_height;
   out->plane[0].rows = (float)layout->height;
   out->plane[0].linear = 1;

   out->plane[1].gpu_va = base + layout->plane_offset[1];
   out->plane[1].pitch = (uint32_t)layout->row_pitch;
   out->plane[1].width = layout->width / 2u;
   out->plane[1].height = layout->aligned_height / 2u;
   out->plane[1].rows = (float)(layout->height / 2u);
   out->plane[1].linear = 1;
}

/* 按后处理入口的同一份临时处理器描述与一帧参数调一次视频处理的换算，交出期望的
 * 层参数块与输出参数块。中间缓冲的两项（地址与行距）由换算函数留空，这里按后处理
 * 块的地址与输出宽补上。回 0 成功，-1 表示换算失败。 */
static int
post_conv_expected(uint32_t decode_format, uint32_t decode_cs,
                   uint32_t out_format, uint32_t out_cs, uint32_t decode_w,
                   uint32_t decode_h, uint32_t out_w, uint32_t out_h,
                   uint64_t in_base,
                   const struct d3d12_video_res_layout *in_layout,
                   uint64_t out_base,
                   const struct d3d12_video_res_layout *out_layout,
                   uint64_t inter_addr,
                   struct d3d12_video_vp_layer_params *layer,
                   struct d3d12_video_vp_output_params *params)
{
   struct d3d12_video_processor proc;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_plan plan;

   memset(&proc, 0, sizeof proc);
   proc.stream_count = 1u;
   proc.output.Format = (DXGI_FORMAT)out_format;
   proc.output.ColorSpace = (DXGI_COLOR_SPACE_TYPE)out_cs;
   proc.output.AlphaFillMode =
      D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_OPAQUE;
   proc.output.BackgroundColor[3] = 1.0f;
   proc.streams[0].Format = (DXGI_FORMAT)decode_format;
   proc.streams[0].ColorSpace = (DXGI_COLOR_SPACE_TYPE)decode_cs;
   proc.streams[0].SourceSizeRange.MinWidth = 1u;
   proc.streams[0].SourceSizeRange.MinHeight = 1u;
   proc.streams[0].SourceSizeRange.MaxWidth = decode_w;
   proc.streams[0].SourceSizeRange.MaxHeight = decode_h;
   proc.streams[0].DestinationSizeRange.MinWidth = 1u;
   proc.streams[0].DestinationSizeRange.MinHeight = 1u;
   proc.streams[0].DestinationSizeRange.MaxWidth = out_w;
   proc.streams[0].DestinationSizeRange.MaxHeight = out_h;
   proc.streams[0].StereoFormat = D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_MONO;
   proc.streams[0].EnableOrientation = FALSE;
   proc.streams[0].EnableAlphaBlending = FALSE;
   proc.streams[0].EnableAutoProcessing = FALSE;

   post_conv_planes_fill(in_base, in_layout, &planes[0]);
   post_conv_planes_fill(out_base, out_layout, &planes[1]);

   memset(&out_args, 0, sizeof out_args);
   out_args.TargetRectangle.left = 0;
   out_args.TargetRectangle.top = 0;
   out_args.TargetRectangle.right = (int32_t)out_w;
   out_args.TargetRectangle.bottom = (int32_t)out_h;

   memset(&in_args, 0, sizeof in_args);
   in_args.Transform.SourceRectangle.left = 0;
   in_args.Transform.SourceRectangle.top = 0;
   in_args.Transform.SourceRectangle.right = (int32_t)decode_w;
   in_args.Transform.SourceRectangle.bottom = (int32_t)decode_h;
   in_args.Transform.DestinationRectangle = out_args.TargetRectangle;
   in_args.Transform.Orientation =
      D3D12DDI_VIDEO_PROCESS_ORIENTATION_0020_DEFAULT;
   in_args.FieldType = D3D12DDI_VIDEO_FIELD_TYPE_0020_NONE;
   in_args.RateInfo.OutputIndex = 0u;

   if (!d3d12_video_vp_build_params(&proc, &out_args, &in_args, 1u, planes,
                                    layer, params, &plan) ||
       plan.status != D3D12_VIDEO_VP_BUILD_OK)
      return -1;
   layer->inter_addr = inter_addr;
   layer->inter_pitch = out_w * 8u;
   params->inter_addr = inter_addr;
   params->inter_pitch = out_w * 8u;
   return 0;
}

/* ---- 解码直方图的执行 ------------------------------------------------------ */

/* 直方图的后处理：录一帧（给了直方图缓冲）、执行、等到 X，再核对派发序列、推常量、
 * 结果与关键行。构图数的期望值取 d3d12_video_res_layout_fill 与本用例给的三段 GPU
 * 地址（输出面 0x10000000、参考面 0x20000000、直方图缓冲 0x30000000）。 */
static void
case_post(void)
{
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_dec_cmd *cmd;
   struct d3d12_video_res_layout layout;

   /* 1. NV12 1920×1080、三个分量都给：清零 ×3（组 (1,1)）、屏障、累计 Y (240,
    * 135)、U (120, 68)、V (120, 68)，提交一次。推常量的平面起点、行距、样本字节数
    * 与步长、右移位数逐项取规则头的几何函数。 */
   open_record_device();
   if (!exec_env_open_at(&guid_h264, DXGI_FORMAT_NV12, 1920, 1080, 1920, 1080,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_dec_post_test_hist h[6];
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_H264;
      const uint64_t bytes = k_dump_pcm_176x144_stream_bytes[0];
      uint32_t k;
      int compiles;

      CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 1920, 1080, 17,
                                        D3D12_VIDEO_RES_KIND_PLAIN, &layout));
      exec_frame_init(codec, 0u, bytes);
      exec_hist_bind(0x7u);
      compiles = exec_shader_compile_count();
      exec_record_frame();
      /* 只给直方图、不开转换：录制时只编直方图一份，执行时不再编译。 */
      CHECK(exec_shader_compile_count() == compiles + 1);
      CHECK(exec_shader_compiled(
         d3d12_internal_spirv_dec_histogram,
         D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE,
         (uint32_t)sizeof(struct d3d12_internal_dec_hist_push)));
      compiles = exec_shader_compile_count();
      exec_fill_stream(codec, 0u);
      sink_reset();
      d3d12_video_dec_post_test_capture(1);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_shader_compile_count() == compiles);
      CHECK(exec_op_count("SHADOW_MAIN submit") == 1);
      /* 两次 W 专用队列的提交：码流拷贝与后处理。 */
      CHECK(exec_op_count("WORKER submit 1") == 2);
      CHECK(exec_cmd_count("cmd:dispatch") == 6);
      /* 两段提交各录一条关闭前的全局屏障，加清零与累计之间的一条。 */
      CHECK(exec_cmd_count("cmd:barrier") == 3);
      {
         const struct d3d12_fake_backend_cmd_call *work =
            exec_barrier_after_dispatch(2);
         const struct d3d12_fake_backend_cmd_call *d3 = exec_dispatch_at(3);
         const struct d3d12_fake_backend_cmd_call *d4 = exec_dispatch_at(4);
         const struct d3d12_fake_backend_cmd_call *d5 = exec_dispatch_at(5);

         CHECK(work != NULL);
         if (work != NULL) {
            CHECK(work->src_stages == D3D12_CMD_STAGE_COMPUTE_SHADER);
            CHECK(work->src_access == D3D12_CMD_ACCESS_SHADER_WRITE);
            CHECK(work->dst_stages == D3D12_CMD_STAGE_COMPUTE_SHADER);
            CHECK(work->dst_access == (D3D12_CMD_ACCESS_SHADER_READ |
                                       D3D12_CMD_ACCESS_SHADER_WRITE));
         }
         for (k = 0; k < 3u; ++k)
            CHECK(exec_dispatch_at((int)k) != NULL &&
                  exec_dispatch_at((int)k)->group[0] == 1 &&
                  exec_dispatch_at((int)k)->group[1] == 1 &&
                  exec_dispatch_at((int)k)->group[2] == 1);
         CHECK(d3 != NULL && d3->group[0] == 240 && d3->group[1] == 135);
         CHECK(d4 != NULL && d4->group[0] == 120 && d4->group[1] == 68);
         CHECK(d5 != NULL && d5->group[0] == 120 && d5->group[1] == 68);
      }
      CHECK(d3d12_video_dec_post_test_hist_count() == 6u);
      for (k = 0; k < 6u; ++k)
         CHECK(d3d12_video_dec_post_test_hist_at(k, &h[k]) == 1);
      CHECK(h[0].component == 0u && h[0].mode == 0u);
      CHECK(h[1].component == 1u && h[1].mode == 0u);
      CHECK(h[2].component == 2u && h[2].mode == 0u);
      CHECK(h[3].component == 0u && h[3].mode == 1u);
      CHECK(h[3].src == 0x10000000ull + layout.plane_offset[0]);
      CHECK(h[3].pitch == (uint32_t)layout.row_pitch);
      CHECK(h[3].width == 1920u && h[3].height == 1080u);
      CHECK(h[3].sample_bytes == 1u && h[3].sample_stride == 1u &&
            h[3].shift == 0u && h[3].bins == 256u);
      CHECK(h[3].dst == 0x30000000ull);
      CHECK(h[4].component == 1u && h[4].mode == 1u);
      CHECK(h[4].src == 0x10000000ull + layout.plane_offset[1]);
      CHECK(h[4].width == 960u && h[4].height == 540u &&
            h[4].sample_stride == 2u && h[4].shift == 0u);
      CHECK(h[4].dst == 0x30000000ull + 1024u);
      CHECK(h[5].component == 2u && h[5].mode == 1u);
      CHECK(h[5].src == 0x10000000ull + layout.plane_offset[1] + 1u);
      CHECK(h[5].dst == 0x30000000ull + 2048u);

      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      CHECK(sink_contains("video: decode post conv=0 in=103 out=103 "
                          "size=1920x1080 hist=0x7 native=output"));
      exec_env_close();
   }
   close_record_device();

   /* 2. P010 320×240、只给 Y：b10_convert 两趟之后清零 ×1、屏障、累计 ×1；样本
    * 2 字节、右移 8（v10 >> 2）。 */
   open_record_device();
   if (!exec_env_open_at(&guid_hevc_main10, DXGI_FORMAT_P010, 320, 240, 320, 240,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_dec_post_test_hist h[2];
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_HEVC_MAIN10;
      const uint64_t bytes = k_dump_hevc_main10_320x240_stream_bytes[0];

      CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_P010, 320, 240, 17,
                                        D3D12_VIDEO_RES_KIND_PLAIN, &layout));
      exec_frame_init(codec, 0u, bytes);
      exec_hist_bind(0x1u);
      exec_record_frame();
      exec_fill_stream(codec, 0u);
      sink_reset();
      d3d12_video_dec_post_test_capture(1);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      /* b10_convert 的亮度、色度两趟，加直方图的清零与累计两趟。 */
      CHECK(exec_cmd_count("cmd:dispatch") == 4);
      /* 三段提交各录一条关闭前的全局屏障，加清零与累计之间的一条。 */
      CHECK(exec_cmd_count("cmd:barrier") == 4);
      {
         const struct d3d12_fake_backend_cmd_call *work =
            exec_barrier_after_dispatch(2);

         CHECK(work != NULL);
         if (work != NULL) {
            CHECK(work->src_stages == D3D12_CMD_STAGE_COMPUTE_SHADER);
            CHECK(work->src_access == D3D12_CMD_ACCESS_SHADER_WRITE);
            CHECK(work->dst_stages == D3D12_CMD_STAGE_COMPUTE_SHADER);
            CHECK(work->dst_access == (D3D12_CMD_ACCESS_SHADER_READ |
                                       D3D12_CMD_ACCESS_SHADER_WRITE));
         }
      }
      CHECK(exec_dispatch_at(2) != NULL && exec_dispatch_at(2)->group[0] == 1 &&
            exec_dispatch_at(2)->group[1] == 1);
      CHECK(exec_dispatch_at(3) != NULL && exec_dispatch_at(3)->group[0] == 40 &&
            exec_dispatch_at(3)->group[1] == 30);
      CHECK(d3d12_video_dec_post_test_hist_count() == 2u);
      CHECK(d3d12_video_dec_post_test_hist_at(0, &h[0]) == 1);
      CHECK(d3d12_video_dec_post_test_hist_at(1, &h[1]) == 1);
      CHECK(h[0].component == 0u && h[0].mode == 0u);
      CHECK(h[1].component == 0u && h[1].mode == 1u);
      CHECK(h[1].src == 0x10000000ull + layout.plane_offset[0]);
      CHECK(h[1].pitch == (uint32_t)layout.row_pitch);
      CHECK(h[1].width == 320u && h[1].height == 240u);
      CHECK(h[1].sample_bytes == 2u && h[1].sample_stride == 2u &&
            h[1].shift == 8u && h[1].bins == 256u);
      CHECK(h[1].dst == 0x30000000ull);
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      CHECK(sink_contains("video: decode post conv=0 in=104 out=104 "
                          "size=320x240 hist=0x1 native=output"));
      exec_env_close();
   }
   close_record_device();

   /* 3. 开转换、参考纹理为原数组层 5：转换与直方图在同一张命令缓冲里。转换派背景
    * （120, 68）、层（120, 68）、输出亮度（120, 68）、输出色度（60, 34）四趟，直方
    * 图再清零与累计两趟；两份参数块与直接调换算对同一份输入算出的逐项相等；直方图
    * 取参考纹理（解码写入的目标），源地址带层距，来源写 ref。 */
   open_record_device();
   if (!exec_env_open_at(&guid_h264, DXGI_FORMAT_NV12, 1920, 1080, 1920, 1080,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_dec_post_test_hist h[3];
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_H264;
      const uint64_t bytes = k_dump_pcm_176x144_stream_bytes[0];
      int compiles;

      CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 1920, 1080, 17,
                                        D3D12_VIDEO_RES_KIND_PLAIN, &layout));
      exec_frame_init(codec, 0u, bytes);
      exec_hist_bind(0x1u);
      xf.out.ConversionArguments.Enable = TRUE;
      xf.out.ConversionArguments.hDrvReferenceTexture2D.pDrvPrivate =
         &exec_ref_res;
      xf.out.ConversionArguments.ReferenceSubresource = 5;
      xf.out.ConversionArguments.OutputWidth = 960;
      xf.out.ConversionArguments.OutputHeight = 540;
      xf.out.ConversionArguments.DecodeColorSpace =
         DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
      xf.out.ConversionArguments.OutputColorSpace =
         DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
      compiles = exec_shader_compile_count();
      exec_record_frame();
      /* 录制时（应用线程、不持堆锁）已编好转换的背景、层、输出三份与直方图一份；
       * 工作线程执行这一帧时不再编译。 */
      CHECK(exec_shader_compile_count() == compiles + 4);
      CHECK(exec_shader_compiled(
         d3d12_internal_spirv_vp_background,
         D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE,
         (uint32_t)sizeof(struct d3d12_internal_vp_push)));
      CHECK(exec_shader_compiled(
         d3d12_internal_spirv_vp_layer, D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE,
         (uint32_t)sizeof(struct d3d12_internal_vp_push)));
      CHECK(exec_shader_compiled(
         d3d12_internal_spirv_vp_output, D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE,
         (uint32_t)sizeof(struct d3d12_internal_vp_push)));
      CHECK(exec_shader_compiled(
         d3d12_internal_spirv_dec_histogram,
         D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE,
         (uint32_t)sizeof(struct d3d12_internal_dec_hist_push)));
      compiles = exec_shader_compile_count();
      exec_fill_stream(codec, 0u);
      sink_reset();
      d3d12_video_dec_post_test_capture(1);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_shader_compile_count() == compiles);
      CHECK(exec_cmd_count("cmd:dispatch") == 6);
      /* 转换的背景、层、输出之后各一条，直方图清零与累计之间一条；两段提交的关闭
       * 屏障各一条。 */
      CHECK(exec_cmd_count("cmd:barrier") == 6);
      CHECK(exec_dispatch_at(0) != NULL && exec_dispatch_at(0)->group[0] == 120 &&
            exec_dispatch_at(0)->group[1] == 68);
      CHECK(exec_dispatch_at(1) != NULL && exec_dispatch_at(1)->group[0] == 120 &&
            exec_dispatch_at(1)->group[1] == 68);
      CHECK(exec_dispatch_at(2) != NULL && exec_dispatch_at(2)->group[0] == 120 &&
            exec_dispatch_at(2)->group[1] == 68);
      CHECK(exec_dispatch_at(3) != NULL && exec_dispatch_at(3)->group[0] == 60 &&
            exec_dispatch_at(3)->group[1] == 34);
      CHECK(d3d12_video_dec_post_test_hist_count() == 2u);
      CHECK(d3d12_video_dec_post_test_hist_at(1, &h[0]) == 1);
      CHECK(h[0].component == 0u && h[0].mode == 1u);
      CHECK(h[0].src == 0x20000000ull + 5u * layout.array_stride +
                        layout.plane_offset[0]);
      CHECK(sink_contains("video: decode post conv=1 in=103 out=103 "
                          "size=960x540 hist=0x1 native=ref"));
      {
         struct d3d12_video_decoder_heap *dh =
            (struct d3d12_video_decoder_heap *)exec_heap_mem;
         struct d3d12_video_vp_layer_params want_layer;
         struct d3d12_video_vp_output_params want_params;
         struct d3d12_video_res_layout in_layout, out_layout;
         uint64_t inter;

         CHECK(d3d12_video_res_layout_get(&exec_ref_res, &in_layout));
         CHECK(d3d12_video_res_layout_get(&exec_out_res, &out_layout));
         CHECK(dh->post_block != NULL);
         CHECK(dh->native_surface == NULL);
         if (dh->post_block != NULL) {
            inter = dh->post_block->va32 + D3D12_VIDEO_DEC_POST_INTER_OFFSET;
            CHECK(post_conv_expected(
                     (uint32_t)DXGI_FORMAT_NV12,
                     (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
                     (uint32_t)DXGI_FORMAT_NV12,
                     (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
                     1920, 1080, 960, 540,
                     0x20000000ull + 5u * layout.array_stride, &in_layout,
                     0x10000000ull, &out_layout, inter, &want_layer,
                     &want_params) == 0);
            CHECK(want_layer.format == (uint32_t)D3D12_VIDEO_VP_FMT_NV12);
            CHECK(want_params.format == (uint32_t)D3D12_VIDEO_VP_FMT_NV12);
            CHECK(memcmp((unsigned char *)dh->post_block->cpu, &want_layer,
                         sizeof want_layer) == 0);
            CHECK(memcmp((unsigned char *)dh->post_block->cpu +
                            D3D12_VIDEO_DEC_POST_OUTPUT_OFFSET,
                         &want_params, sizeof want_params) == 0);
            CHECK(dh->post_width == 960u && dh->post_height == 540u);
            CHECK(dh->post_bytes ==
                  (uint64_t)D3D12_VIDEO_DEC_POST_INTER_OFFSET +
                     (((uint64_t)960u * 540u * 8u + 4095u) & ~(uint64_t)4095u));
         }
      }
      exec_env_close();
   }
   close_record_device();

   /* 4. 结局不是 OK：不派发、结果与阶段不变，写一行原因。直方图缓冲给了，但本帧
    * 没有解出画面。直接调后处理入口（早期失败在码流拷贝一步就离开一帧的九步，
    * 到不了后处理）。 */
   open_record_device();
   if (!exec_env_open_at(&guid_h264, DXGI_FORMAT_NV12, 1920, 1080, 1920, 1080,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_dec_cmd ncmd;
      struct d3d12_video_dec_result nres;
      const char *stage;

      fake_buffer(&exec_hist_res, 4096u);
      exec_hist_res.address = 0x30000000ull;
      memset(&ncmd, 0, sizeof ncmd);
      ncmd.output = &exec_out_res;
      ncmd.output_subresource = 0;
      ncmd.hist[0].resource = &exec_hist_res;
      ncmd.hist[0].offset = 0;
      memset(&nres, 0, sizeof nres);
      nres.outcome = (uint32_t)VCORE_C_DEC_REJECTED;
      stage = "decode";
      sink_reset();
      d3d12_video_dec_post_test_capture(1);
      d3d12_video_dec_post_run(
         (struct d3d12_video_decoder_heap *)exec_heap_mem, &ncmd, &nres,
         &stage);
      CHECK(nres.outcome == (uint32_t)VCORE_C_DEC_REJECTED);
      CHECK(stage != NULL && strcmp(stage, "decode") == 0);
      CHECK(d3d12_video_dec_post_test_hist_count() == 0u);
      CHECK(exec_cmd_count("cmd:dispatch") == 0);
      CHECK(exec_cmd_count("cmd:barrier") == 0);
      CHECK(sink_contains("field=outcome value=1"));
      exec_env_close();
   }
   close_record_device();

   /* 6. 后处理的提交失败：结局 FAILED、阶段 post、状态 CONTINUE、X 仍然一次。 */
   open_record_device();
   if (!exec_env_open_at(&guid_h264, DXGI_FORMAT_NV12, 1920, 1080, 1920, 1080,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_H264;
      const uint64_t bytes = k_dump_pcm_176x144_stream_bytes[0];

      exec_frame_init(codec, 0u, bytes);
      exec_hist_bind(0x7u);
      exec_record_frame();
      exec_fill_stream(codec, 0u);
      sink_reset();
      /* 每帧两次 W 专用队列的提交：第一次是码流拷贝，第二次是后处理。
       * E_OUTOFMEMORY 只让命令缓冲不提交，设备不标记移除；E_FAIL 一类会被后端
       * 当作设备丢失。 */
      d3d12_fake_backend_fail_video_worker_submit(2, E_OUTOFMEMORY);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_MAIN submit") == 1);
      CHECK(exec_op_count("cpu signal X=1") == 1);
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_CONTINUE);
      }
      CHECK(sink_contains("video: decode post FAIL object=video decoder heap"));
      CHECK(sink_contains("field=submit value="));
      exec_env_close();
   }
   close_record_device();

   /* 7. 后处理的提交回设备已移除：结局 DEVICE_LOST、设备置已移除、状态 NONE。 */
   open_record_device();
   if (!exec_env_open_at(&guid_h264, DXGI_FORMAT_NV12, 1920, 1080, 1920, 1080,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_H264;
      const uint64_t bytes = k_dump_pcm_176x144_stream_bytes[0];

      exec_frame_init(codec, 0u, bytes);
      exec_hist_bind(0x7u);
      exec_record_frame();
      exec_fill_stream(codec, 0u);
      sink_reset();
      d3d12_fake_backend_fail_video_worker_submit(2, DXGI_ERROR_DEVICE_REMOVED);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_DEVICE_LOST);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_NONE);
      }
      CHECK(d3d12_device_is_removed(&dev));
      d3d12_device_clear_removed_for_test(&dev);
      exec_env_close();
   }
   close_record_device();

   d3d12_video_dec_post_test_capture(0);
}

/* ---- 解码时转换的执行：堆内原生面、P010 输入、后处理块与拆堆 ---------------- */

/* 1. 参考纹理为空（H.264 NV12、转换到 960×540）：解码写进堆内原生面，转换取原生面
 * 作输入、写输出纹理；直方图也取原生面。两帧之后原生面只建一次、驱动自有的堆数不变。
 * 2. AV1 8 位 66×66 的直写（direct 为 1）同样写原生面，两帧之后只建一次。3. HEVC
 * Main10 P010 参考为空、转换到 NV12：解码写紧凑面，b10_convert 写进原生面，转换的
 * 输入是原生面；层格式码 P010、输出格式码 NV12，两份参数块与换算对同一份输入算出的
 * 相等。4. 后处理块：输出宽高变大时先等最后一个作业再拆旧建新，缩小不重建。5. 拆堆
 * 放掉两块；keep_va 为 1 时只摘记录。 */
static void
case_post_convert(void)
{
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_dec_cmd *cmd;

   /* 1. H.264 NV12 1920×1088、参考为空、转换到 960×540：解码写进堆内原生面，转换
    * 与直方图都取原生面。转换派背景、层、输出亮度、输出色度四趟，直方图再清零与
    * 累计两趟；两份参数块与直接调换算对同一份输入算出的逐项相等。 */
   open_record_device();
   if (!exec_env_open_at(&guid_h264, DXGI_FORMAT_NV12, 1920, 1088, 1920, 1080,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_env_merge_texture_heaps();
   {
      struct d3d12_video_decoder_heap *dh =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      struct d3d12_video_res_layout native_layout, out_layout;
      struct d3d12_video_vp_layer_params want_layer;
      struct d3d12_video_vp_output_params want_params;
      struct d3d12_video_dec_core_counts counts;
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_H264;
      uint64_t native_va = 0;
      uint64_t inter;
      unsigned long heaps = 0;
      uint32_t luma = 0, chroma = 0, stride = 0, aligned = 0, dxgi = 0;
      uint32_t f;
      int compact = 1;

      for (f = 0; f < 2u; ++f) {
         if (f != 0u)
            record_begin();
         exec_frame_init(codec, 0u, k_dump_pcm_176x144_stream_bytes[0]);
         exec_hist_bind(0x1u);
         xf.out.ConversionArguments.Enable = TRUE;
         xf.out.ConversionArguments.hDrvReferenceTexture2D.pDrvPrivate = NULL;
         xf.out.ConversionArguments.OutputWidth = 960;
         xf.out.ConversionArguments.OutputHeight = 540;
         xf.out.ConversionArguments.DecodeColorSpace =
            DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
         xf.out.ConversionArguments.OutputColorSpace =
            DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
         exec_record_frame();
         if (f == 0u) {
            rec = exec_record_at(0);
            CHECK(rec != NULL);
            if (rec == NULL) {
               exec_env_close();
               close_record_device();
               return;
            }
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->conv.native_internal == 1);
            CHECK(cmd->output == NULL);
            /* 参考为空、8 位、非直写：目标同样是堆内原生面。 */
            CHECK(d3d12_video_dec_core_test_target(dh, cmd, 0, &luma, &chroma,
                                                  &stride, &aligned, &compact,
                                                  &dxgi) == 0);
            CHECK(compact == 0);
            CHECK(dxgi == (uint32_t)DXGI_FORMAT_NV12);
            CHECK(dh->native_surface != NULL);
            native_va = dh->native_surface->va32;
            CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 1920, 1088, 1,
                                              D3D12_VIDEO_RES_KIND_PLAIN,
                                              &native_layout));
            CHECK(stride == (uint32_t)native_layout.row_pitch);
            CHECK(aligned == native_layout.aligned_height);
            CHECK(luma == (uint32_t)(native_va + native_layout.plane_offset[0]));
            CHECK(chroma ==
                  (uint32_t)(native_va + native_layout.plane_offset[1]));
            sink_reset();
            d3d12_video_dec_post_test_capture(1);
         }
         exec_fill_stream(codec, 0u);
         exec_close_and_batch();
         CHECK(exec_wait_x(f + 1u, 10000));
         if (f == 0u) {
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
            CHECK(exec_cmd_count("cmd:dispatch") == 6);
            /* 转换三趟之后、直方图清零之后与两段提交的关闭各一条屏障。 */
            CHECK(exec_cmd_count("cmd:barrier") == 6);
            CHECK(exec_dispatch_at(0) != NULL &&
                  exec_dispatch_at(0)->group[0] == 120 &&
                  exec_dispatch_at(0)->group[1] == 68);
            CHECK(exec_dispatch_at(1) != NULL &&
                  exec_dispatch_at(1)->group[0] == 120 &&
                  exec_dispatch_at(1)->group[1] == 68);
            CHECK(exec_dispatch_at(2) != NULL &&
                  exec_dispatch_at(2)->group[0] == 120 &&
                  exec_dispatch_at(2)->group[1] == 68);
            CHECK(exec_dispatch_at(3) != NULL &&
                  exec_dispatch_at(3)->group[0] == 60 &&
                  exec_dispatch_at(3)->group[1] == 34);
            CHECK(sink_contains("video: decode post conv=1 in=103 out=103 "
                                "size=960x540 hist=0x1 native=internal"));
            CHECK(dh->post_block != NULL);
            CHECK(dh->post_width == 960u && dh->post_height == 540u);
            if (dh->post_block != NULL) {
               inter = dh->post_block->va32 + D3D12_VIDEO_DEC_POST_INTER_OFFSET;
               CHECK(d3d12_video_res_layout_get(&exec_out_res, &out_layout));
               CHECK(post_conv_expected(
                        (uint32_t)DXGI_FORMAT_NV12,
                        (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
                        (uint32_t)DXGI_FORMAT_NV12,
                        (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
                        1920, 1088, 960, 540, native_va, &native_layout,
                        0x10000000ull, &out_layout, inter, &want_layer,
                        &want_params) == 0);
               CHECK(want_layer.format == (uint32_t)D3D12_VIDEO_VP_FMT_NV12);
               CHECK(want_params.format == (uint32_t)D3D12_VIDEO_VP_FMT_NV12);
               CHECK(memcmp((unsigned char *)dh->post_block->cpu, &want_layer,
                            sizeof want_layer) == 0);
               CHECK(memcmp((unsigned char *)dh->post_block->cpu +
                               D3D12_VIDEO_DEC_POST_OUTPUT_OFFSET,
                            &want_params, sizeof want_params) == 0);
            }
            d3d12_video_dec_core_counts_get(&counts);
            heaps = counts.heaps;
         } else {
            rec = exec_record_at(0);
            CHECK(rec != NULL);
            if (rec != NULL) {
               const struct d3d12_video_dec_cmd *cmd2 =
                  d3d12_video_cmd_payload(rec);

               CHECK(cmd2->result.outcome == (uint32_t)VCORE_C_DEC_OK);
            }
            /* 第二帧：原生面与驱动自有的堆都不再增加。 */
            CHECK(dh->native_surface != NULL &&
                  dh->native_surface->va32 == native_va);
            d3d12_video_dec_core_counts_get(&counts);
            CHECK(counts.heaps == heaps);
         }
      }
      exec_env_close();
   }
   close_record_device();

   /* 2. AV1 8 位 66×66、参考为空、转换到 66×66：AV1 直写的目标、转换的输入与直方图
    * 的源都是堆内原生面；两帧之后原生面只建了一次。 */
   open_record_device();
   if (!exec_env_open_at(&guid_av1, DXGI_FORMAT_NV12, 66, 66, 66, 66, 2)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_decoder_heap *dh =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      struct d3d12_video_vp_layer_params want_layer;
      struct d3d12_video_vp_output_params want_params;
      struct d3d12_video_res_layout in_layout, out_layout;
      uint64_t native_va = 0;
      uint64_t inter;
      uint32_t luma = 0, chroma = 0, stride = 0, aligned = 0, dxgi = 0;
      int compact = 1;
      uint32_t f;
      const uint32_t layer0 = k_dump_av1_1_b8_01_size_66x66_surface[0];

      for (f = 0; f < k_dump_av1_1_b8_01_size_66x66_item_count; ++f) {
         if (f != 0u)
            record_begin();
         exec_av1_frame_init(k_dump_av1_1_b8_01_size_66x66_pic[f],
                             k_dump_av1_1_b8_01_size_66x66_tiles[f],
                             k_dump_av1_1_b8_01_size_66x66_tile_count[f],
                             layer0,
                             k_dump_av1_1_b8_01_size_66x66_stream_bytes[f]);
         exec_hist_bind(0x1u);
         xf.out.ConversionArguments.Enable = TRUE;
         xf.out.ConversionArguments.hDrvReferenceTexture2D.pDrvPrivate = NULL;
         xf.out.ConversionArguments.OutputWidth = 66;
         xf.out.ConversionArguments.OutputHeight = 66;
         xf.out.ConversionArguments.DecodeColorSpace =
            DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
         xf.out.ConversionArguments.OutputColorSpace =
            DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
         exec_record_frame();
         exec_write_stream(k_dump_av1_1_b8_01_size_66x66_stream_data +
                              k_dump_av1_1_b8_01_size_66x66_stream_off[f],
                           k_dump_av1_1_b8_01_size_66x66_stream_bytes[f]);
         if (f == 0u) {
            rec = exec_record_at(0);
            CHECK(rec != NULL);
            if (rec == NULL) {
               exec_env_close();
               close_record_device();
               return;
            }
            cmd = d3d12_video_cmd_payload(rec);
            CHECK(cmd->conv.native_internal == 1);
            CHECK(cmd->output == NULL);
            /* AV1 直写（direct 为 1）、参考为空：目标同样是原生面。 */
            CHECK(d3d12_video_dec_core_test_target(dh, cmd, 1, &luma, &chroma,
                                                  &stride, &aligned, &compact,
                                                  &dxgi) == 0);
            CHECK(compact == 0);
            CHECK(dxgi == (uint32_t)DXGI_FORMAT_NV12);
            CHECK(dh->native_surface != NULL);
            native_va = dh->native_surface->va32;
            sink_reset();
            d3d12_video_dec_post_test_capture(1);
         }
         exec_close_and_batch();
         CHECK(exec_wait_x(f + 1u, 10000));
         if (f == 0u) {
            CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
            /* 转换四趟、直方图清零与累计两趟；两段提交的关闭屏障各一条，加转换
             * 三趟之后与直方图清零之后各一条。 */
            CHECK(exec_cmd_count("cmd:dispatch") == 6);
            CHECK(exec_cmd_count("cmd:barrier") == 6);
            CHECK(exec_dispatch_at(0) != NULL &&
                  exec_dispatch_at(0)->group[0] == 9 &&
                  exec_dispatch_at(0)->group[1] == 9);
            CHECK(exec_dispatch_at(1) != NULL &&
                  exec_dispatch_at(1)->group[0] == 9 &&
                  exec_dispatch_at(1)->group[1] == 9);
            CHECK(exec_dispatch_at(2) != NULL &&
                  exec_dispatch_at(2)->group[0] == 9 &&
                  exec_dispatch_at(2)->group[1] == 9);
            CHECK(exec_dispatch_at(3) != NULL &&
                  exec_dispatch_at(3)->group[0] == 5 &&
                  exec_dispatch_at(3)->group[1] == 5);
            CHECK(sink_contains("video: decode post conv=1 in=103 out=103 "
                                "size=66x66 hist=0x1 native=internal"));
            CHECK(dh->post_block != NULL);
            CHECK(dh->post_width == 66u && dh->post_height == 66u);
            if (dh->post_block != NULL) {
               inter = dh->post_block->va32 + D3D12_VIDEO_DEC_POST_INTER_OFFSET;
               CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 66, 66, 1,
                                                 D3D12_VIDEO_RES_KIND_PLAIN,
                                                 &in_layout));
               CHECK(d3d12_video_res_layout_get(&exec_out_res, &out_layout));
               CHECK(post_conv_expected(
                        (uint32_t)DXGI_FORMAT_NV12,
                        (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
                        (uint32_t)DXGI_FORMAT_NV12,
                        (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
                        66, 66, 66, 66, native_va, &in_layout,
                        0x10000000ull + (uint64_t)layer0 * out_layout.array_stride,
                        &out_layout, inter, &want_layer, &want_params) == 0);
               CHECK(want_layer.format == (uint32_t)D3D12_VIDEO_VP_FMT_NV12);
               CHECK(memcmp((unsigned char *)dh->post_block->cpu, &want_layer,
                            sizeof want_layer) == 0);
               CHECK(memcmp((unsigned char *)dh->post_block->cpu +
                               D3D12_VIDEO_DEC_POST_OUTPUT_OFFSET,
                            &want_params, sizeof want_params) == 0);
            }
         }
      }
      CHECK(dh->native_surface != NULL && dh->native_surface->va32 == native_va);
      exec_env_close();
   }
   close_record_device();

   /* 3. HEVC Main10 P010、参考为空、转换到 NV12 同尺寸。 */
   open_record_device();
   if (!exec_env_open_at(&guid_hevc_main10, DXGI_FORMAT_P010, 320, 240, 320,
                         240, 17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_env_merge_texture_heaps();
   if (!exec_conv_output_open(DXGI_FORMAT_NV12, 320, 240)) {
      CHECK(0);
      exec_conv_output_close();
      exec_env_close();
      close_record_device();
      return;
   }
   {
      struct d3d12_video_decoder_heap *dh =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      const uint32_t codec = (uint32_t)VCORE_C_CODEC_HEVC_MAIN10;
      const uint64_t bytes = k_dump_hevc_main10_320x240_stream_bytes[0];
      struct d3d12_video_vp_layer_params want_layer;
      struct d3d12_video_vp_output_params want_params;
      struct d3d12_video_res_layout in_layout, out_layout;
      uint32_t luma = 0, chroma = 0, stride = 0, aligned = 0, dxgi = 0;
      int compact = 1;
      uint64_t inter;

      exec_frame_init(codec, 0u, bytes);
      exec_hist_bind(0x1u);
      /* 转换的目的地换成 NV12 的单独纹理：堆的输出格式是 P010，而转换的输出只收
       * NV12 与 P010 里与应用一项相符的那一个。 */
      xf.out.hDrvOutputTexture2D.pDrvPrivate = &exec_conv_res;
      xf.out.OutputSubresource = 0;
      xf.out.ConversionArguments.Enable = TRUE;
      xf.out.ConversionArguments.hDrvReferenceTexture2D.pDrvPrivate = NULL;
      xf.out.ConversionArguments.OutputWidth = 320;
      xf.out.ConversionArguments.OutputHeight = 240;
      xf.out.ConversionArguments.DecodeColorSpace =
         DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020;
      xf.out.ConversionArguments.OutputColorSpace =
         DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020;
      exec_record_frame();
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec == NULL) {
         exec_conv_output_close();
         exec_env_close();
         close_record_device();
         return;
      }
      cmd = d3d12_video_cmd_payload(rec);
      CHECK(cmd->conv.native_internal == 1);
      /* 10 位、非直写：解码仍写紧凑面（target 回调交紧凑面）。 */
      CHECK(d3d12_video_dec_core_test_target(dh, cmd, 0, &luma, &chroma,
                                            &stride, &aligned, &compact,
                                            &dxgi) == 0);
      CHECK(compact == 1);
      exec_fill_stream(codec, 0u);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
      /* b10_convert 亮度与色度两趟、转换四趟、直方图两趟。 */
      CHECK(exec_cmd_count("cmd:dispatch") == 8);
      CHECK(sink_contains("video: decode post conv=1 in=104 out=103 "
                          "size=320x240 hist=0x1 native=internal"));
      CHECK(dh->native_surface != NULL);
      CHECK(dh->post_block != NULL);
      if (dh->native_surface != NULL && dh->post_block != NULL) {
         inter = dh->post_block->va32 + D3D12_VIDEO_DEC_POST_INTER_OFFSET;
         CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_P010, 320, 240, 1,
                                           D3D12_VIDEO_RES_KIND_PLAIN,
                                           &in_layout));
         CHECK(d3d12_video_res_layout_get(&exec_conv_res, &out_layout));
         CHECK(post_conv_expected(
                  (uint32_t)DXGI_FORMAT_P010,
                  (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020,
                  (uint32_t)DXGI_FORMAT_NV12,
                  (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020,
                  320, 240, 320, 240, dh->native_surface->va32, &in_layout,
                  0x50000000ull, &out_layout, inter, &want_layer, &want_params) ==
               0);
         CHECK(want_layer.format == (uint32_t)D3D12_VIDEO_VP_FMT_P010);
         CHECK(want_params.format == (uint32_t)D3D12_VIDEO_VP_FMT_NV12);
         CHECK(memcmp((unsigned char *)dh->post_block->cpu, &want_layer,
                      sizeof want_layer) == 0);
         CHECK(memcmp((unsigned char *)dh->post_block->cpu +
                         D3D12_VIDEO_DEC_POST_OUTPUT_OFFSET,
                      &want_params, sizeof want_params) == 0);
      }
      exec_conv_output_close();
      exec_env_close();
   }
   close_record_device();

   /* 4. 后处理块：直接调 d3d12_video_dec_heap_post_ensure 的入口（不另录大尺寸的
    * 转换帧）：960×540 建出，1920×1080 扩大一次（先等最后一个作业），再回到
    * 960×540 不重建。同一台设备上另建一个堆，只调块的入口，不录帧。 */
   open_record_device();
   if (!exec_env_open_at(&guid_h264, DXGI_FORMAT_NV12, 1920, 1088, 1920, 1080,
                         17)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_decoder_heap *dh =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      struct d3d12_video_dec_core_counts counts;
      const char *why = NULL;
      uint64_t bytes_960;
      unsigned long waits;
      unsigned long releases;

      bytes_960 = (uint64_t)D3D12_VIDEO_DEC_POST_INTER_OFFSET +
                  (((uint64_t)960u * 540u * 8u + 4095u) & ~(uint64_t)4095u);
      CHECK(d3d12_video_dec_heap_post_ensure(dh, 960u, 540u, &why) == S_OK);
      CHECK(dh->post_block != NULL && dh->post_bytes == bytes_960);
      CHECK(d3d12_video_dec_heap_post_ensure(dh, 320u, 240u, &why) == S_OK);
      CHECK(dh->post_width == 960u && dh->post_height == 540u);

      /* 先执行一帧（不开后处理），让环里有一个作业、假后端的作业栅栏到 100：
       * 扩块时的 CPU 等随即返回，同时核到"扩大前等一次、拆旧块一次"。 */
      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u,
                      k_dump_pcm_176x144_stream_bytes[0]);
      exec_record_frame();
      exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      d3d12_video_dec_core_test_mark_job(dh, 0u,
                                         D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE);
      d3d12_video_dec_core_counts_get(&counts);
      waits = counts.waits;
      releases = counts.releases;
      CHECK(d3d12_video_dec_heap_post_ensure(dh, 1920u, 1080u, &why) == S_OK);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.waits == waits + 1u);
      CHECK(counts.releases == releases + 1u);
      CHECK(dh->post_width == 1920u && dh->post_height == 1080u);
      CHECK(dh->post_block != NULL);
      CHECK(dh->post_bytes ==
            (uint64_t)D3D12_VIDEO_DEC_POST_INTER_OFFSET +
               (((uint64_t)1920u * 1080u * 8u + 4095u) & ~(uint64_t)4095u));

      /* 缩回 960×540：不重建、不等、不拆。 */
      d3d12_video_dec_core_counts_get(&counts);
      waits = counts.waits;
      releases = counts.releases;
      CHECK(d3d12_video_dec_heap_post_ensure(dh, 960u, 540u, &why) == S_OK);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.waits == waits);
      CHECK(counts.releases == releases);
      CHECK(dh->post_width == 1920u && dh->post_height == 1080u);
      exec_env_close();
   }
   close_record_device();

   /* 5. 拆堆：后处理块与原生面各放一次。这里用不建公共层块的堆对象（未绑定队列），
    * 拆堆的放块只有这两块。keep_va 为 1 的一支在 case_post_keep_va（解绑的用例之后）。 */
   open_record_device();
   {
      void *mem = exec_extra_heap_alloc(&guid_h264, DXGI_FORMAT_NV12, 1920,
                                        1088, 17);
      struct d3d12_video_decoder_heap *dh =
         (struct d3d12_video_decoder_heap *)mem;
      struct d3d12_video_dec_core_counts counts;
      struct d3d12_video_dec_block *native = NULL;
      struct d3d12_video_res_layout layout;
      const char *why = NULL;
      unsigned long releases;

      CHECK(mem != NULL);
      if (mem != NULL) {
         CHECK(d3d12_video_dec_heap_native_surface(dh, &native, &layout,
                                                   &why) == 0);
         CHECK(native != NULL);
         CHECK(d3d12_video_dec_heap_post_ensure(dh, 960u, 540u, &why) == S_OK);
         d3d12_video_dec_core_counts_get(&counts);
         releases = counts.releases;
         destroy_heap(mem);
         d3d12_video_dec_core_counts_get(&counts);
         CHECK(counts.releases == releases + 2u);
         free(mem);
      }
   }
   close_record_device();
}

/* ---- 旧格式与 JPEG 的直方图与解码时转换 ------------------------------------ */

/* 一帧开解码时转换：输出到环境的输出纹理（0x10000000）的 out_w × out_h，两侧颜色
 * 空间都是 BT.709 有限范围；参考纹理取 ref 的 ref_subresource 层，ref 为空时参考
 * 纹理为空（解码写堆内原生面）。 */
static void
legacy_post_conv_bind(struct d3d12_resource *ref, uint32_t ref_subresource,
                      uint32_t out_w, uint32_t out_h)
{
   xf.out.ConversionArguments.Enable = TRUE;
   xf.out.ConversionArguments.hDrvReferenceTexture2D.pDrvPrivate = ref;
   xf.out.ConversionArguments.ReferenceSubresource = ref_subresource;
   xf.out.ConversionArguments.OutputWidth = out_w;
   xf.out.ConversionArguments.OutputHeight = out_h;
   xf.out.ConversionArguments.DecodeColorSpace =
      DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
   xf.out.ConversionArguments.OutputColorSpace =
      DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
}

/* 转换的两份参数块与直接调换算对同一份输入（in_base 起、in_layout 的原生输出）
 * 算出的逐项相等：转换读的就是旧格式拷贝写进、直方图读的那一份。 */
static void
legacy_post_check_conv(uint32_t decode_w, uint32_t decode_h, uint32_t out_w,
                       uint32_t out_h, uint64_t in_base,
                       const struct d3d12_video_res_layout *in_layout)
{
   struct d3d12_video_decoder_heap *dh =
      (struct d3d12_video_decoder_heap *)exec_heap_mem;
   struct d3d12_video_vp_layer_params want_layer;
   struct d3d12_video_vp_output_params want_params;
   struct d3d12_video_res_layout out_layout;

   CHECK(dh->post_block != NULL);
   CHECK(d3d12_video_res_layout_get(&exec_out_res, &out_layout));
   if (dh->post_block == NULL)
      return;
   CHECK(post_conv_expected(
            (uint32_t)DXGI_FORMAT_NV12,
            (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
            (uint32_t)DXGI_FORMAT_NV12,
            (uint32_t)DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709, decode_w,
            decode_h, out_w, out_h, in_base, in_layout, 0x10000000ull,
            &out_layout,
            dh->post_block->va32 + D3D12_VIDEO_DEC_POST_INTER_OFFSET,
            &want_layer, &want_params) == 0);
   CHECK(memcmp((unsigned char *)dh->post_block->cpu, &want_layer,
                sizeof want_layer) == 0);
   CHECK(memcmp((unsigned char *)dh->post_block->cpu +
                   D3D12_VIDEO_DEC_POST_OUTPUT_OFFSET,
                &want_params, sizeof want_params) == 0);
}

/* 一帧的结局与状态都是 OK。 */
static void
legacy_post_check_ok(void)
{
   const struct d3d12_video_cmd_record *rec = exec_record_at(0);

   CHECK(rec != NULL);
   if (rec != NULL) {
      const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

      CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
      CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
   }
}

/* 旧格式与 JPEG 的直方图、解码时转换与 H.264、HEVC 同一次序：解码单元先写出原生
 * 输出（旧格式经 W 专用队列的两趟拷贝从原生缓冲拷进它，JPEG 直写它，灰度图的色度
 * 先填好），结束帧之后直方图按这一份算、转换以它为输入。三处（拷贝或填充的目的、
 * 直方图的源、转换的输入）是同一个地址；派发序列里拷贝排在直方图与转换之前。
 * 期望值：MPEG-4 176×144 的原生块行距 176、色度从 25,344 起，拷贝两趟 44 字 ×
 * 144 行与 44 字 × 72 行；直方图累计的组数 Y (22, 18)、U 与 V (11, 9)；视频纹理
 * 176×144 的行距 256、平面 1 偏移 49,152（d3d12_video_res_layout_fill）。 */
static void
case_legacy_post(void)
{
   struct d3d12_video_res_layout layout;
   struct d3d12_video_dec_block *block;
   struct d3d12_video_dec_post_test_hist h[6];
   uint64_t ref_layer3 = 0;
   uint32_t k;

   /* 1. MPEG-4 不开转换、三个分量都给：拷贝两趟写进应用的输出纹理，直方图六趟按
    * 输出纹理算（清零 ×3、屏障、累计 ×3）。码流拷贝、原生缓冲拷贝与后处理三次
    * W 专用队列提交。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 176, 144, 176, 144,
                         1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 176u, 144u, 0u);
   exec_hist_bind(0x7u);
   exec_record_frame();
   sink_reset();
   d3d12_video_dec_post_test_capture(1);
   exec_close_and_batch();
   CHECK(exec_wait_x(1, 10000));
   CHECK(exec_op_count("SHADOW_LEG submit") == 1);
   CHECK(exec_op_count("WORKER submit 1") == 3);
   CHECK(exec_cmd_count("cmd:dispatch") == 8);
   CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
   CHECK(layout.row_pitch == 256u && layout.plane_offset[1] == 49152u);
   block = d3d12_video_dec_core_test_last_block_record();
   CHECK(block != NULL);
   if (block != NULL) {
      CHECK(block->size == 40960u);
      exec_check_copy_trip(0, block->gpu_va, 0x10000000ull + layout.plane_offset[0],
                           176u, 256u, 44u, 144u);
      exec_check_copy_trip(1, block->gpu_va + 25344u,
                           0x10000000ull + layout.plane_offset[1], 176u, 256u,
                           44u, 72u);
   }
   for (k = 2u; k < 5u; ++k)
      CHECK(exec_dispatch_at((int)k) != NULL &&
            exec_dispatch_at((int)k)->group[0] == 1 &&
            exec_dispatch_at((int)k)->group[1] == 1);
   CHECK(exec_dispatch_at(5) != NULL && exec_dispatch_at(5)->group[0] == 22 &&
         exec_dispatch_at(5)->group[1] == 18);
   CHECK(exec_dispatch_at(6) != NULL && exec_dispatch_at(6)->group[0] == 11 &&
         exec_dispatch_at(6)->group[1] == 9);
   CHECK(exec_dispatch_at(7) != NULL && exec_dispatch_at(7)->group[0] == 11 &&
         exec_dispatch_at(7)->group[1] == 9);
   CHECK(d3d12_video_dec_post_test_hist_count() == 6u);
   for (k = 0; k < 6u; ++k)
      CHECK(d3d12_video_dec_post_test_hist_at(k, &h[k]) == 1);
   CHECK(h[3].component == 0u && h[3].mode == 1u);
   CHECK(h[3].src == 0x10000000ull + layout.plane_offset[0]);
   CHECK(h[3].pitch == 256u && h[3].width == 176u && h[3].height == 144u);
   CHECK(h[4].component == 1u &&
         h[4].src == 0x10000000ull + layout.plane_offset[1]);
   CHECK(h[5].component == 2u &&
         h[5].src == 0x10000000ull + layout.plane_offset[1] + 1u);
   legacy_post_check_ok();
   CHECK(sink_contains("hist=0x7 native=output"));
   CHECK(!sink_contains("field=native-copy"));
   d3d12_video_dec_post_test_capture(0);
   exec_env_close();
   close_record_device();

   /* 2. MPEG-4 开转换（4 层参考纹理 0x20000000 的层 3，输出 88×72）、只给 Y：拷贝
    * 两趟写进参考纹理的层 3，随后转换四趟以它为输入、直方图两趟按它算；三处都加
    * 3 × 层距。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 176, 144, 176, 144,
                         4)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 176u, 144u, 0u);
   exec_hist_bind(0x1u);
   legacy_post_conv_bind(&exec_ref_res, 3u, 88u, 72u);
   exec_record_frame();
   sink_reset();
   d3d12_video_dec_post_test_capture(1);
   exec_close_and_batch();
   CHECK(exec_wait_x(1, 10000));
   CHECK(exec_cmd_count("cmd:dispatch") == 8);
   CHECK(d3d12_video_res_layout_get(&exec_ref_res, &layout));
   ref_layer3 = 0x20000000ull + 3u * layout.array_stride;
   CHECK(layout.array_stride != 0u);
   block = d3d12_video_dec_core_test_last_block_record();
   CHECK(block != NULL);
   if (block != NULL) {
      exec_check_copy_trip(0, block->gpu_va, ref_layer3 + layout.plane_offset[0],
                           176u, 256u, 44u, 144u);
      exec_check_copy_trip(1, block->gpu_va + 25344u,
                           ref_layer3 + layout.plane_offset[1], 176u, 256u,
                           44u, 72u);
   }
   /* 转换的背景一趟（88×72 按 8×8 取整是 (11, 9)）紧接拷贝的两趟。 */
   CHECK(exec_dispatch_at(2) != NULL && exec_dispatch_at(2)->group[0] == 11 &&
         exec_dispatch_at(2)->group[1] == 9);
   CHECK(d3d12_video_dec_post_test_hist_count() == 2u);
   CHECK(d3d12_video_dec_post_test_hist_at(1, &h[0]) == 1);
   CHECK(h[0].component == 0u && h[0].mode == 1u);
   CHECK(h[0].src == ref_layer3 + layout.plane_offset[0]);
   legacy_post_check_conv(176u, 144u, 88u, 72u, ref_layer3, &layout);
   legacy_post_check_ok();
   CHECK(sink_contains("hist=0x1 native=ref"));
   CHECK(!sink_contains("field=native-copy"));
   d3d12_video_dec_post_test_capture(0);
   exec_env_close();
   close_record_device();

   /* 3. MPEG-4 开转换、参考纹理为空：拷贝两趟写进堆内原生面（它的 32 位地址），
    * 转换与直方图都取这一块。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 176, 144, 176, 144,
                         1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 176u, 144u, 0u);
   exec_hist_bind(0x1u);
   legacy_post_conv_bind(NULL, 0u, 88u, 72u);
   exec_record_frame();
   sink_reset();
   d3d12_video_dec_post_test_capture(1);
   exec_close_and_batch();
   CHECK(exec_wait_x(1, 10000));
   CHECK(exec_cmd_count("cmd:dispatch") == 8);
   CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 176, 144, 1,
                                     D3D12_VIDEO_RES_KIND_PLAIN, &layout));
   {
      struct d3d12_video_decoder_heap *dh =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      const uint64_t native_va =
         dh->native_surface != NULL ? dh->native_surface->va32 : 0u;

      CHECK(dh->native_surface != NULL && native_va != 0u);
      block = d3d12_video_dec_core_test_last_block_record();
      CHECK(block != NULL);
      if (block != NULL) {
         exec_check_copy_trip(0, block->gpu_va, native_va + layout.plane_offset[0],
                              176u, 256u, 44u, 144u);
         exec_check_copy_trip(1, block->gpu_va + 25344u,
                              native_va + layout.plane_offset[1], 176u, 256u,
                              44u, 72u);
      }
      CHECK(d3d12_video_dec_post_test_hist_count() == 2u);
      CHECK(d3d12_video_dec_post_test_hist_at(1, &h[0]) == 1);
      CHECK(h[0].src == native_va + layout.plane_offset[0]);
      legacy_post_check_conv(176u, 144u, 88u, 72u, native_va, &layout);
   }
   legacy_post_check_ok();
   CHECK(sink_contains("hist=0x1 native=internal"));
   CHECK(!sink_contains("field=native-copy"));
   d3d12_video_dec_post_test_capture(0);
   exec_env_close();
   close_record_device();

   /* 4. MJPEG 4:2:0 的灰度图 227×149、开转换且参考纹理为空（输出 112×74）、只给 Y：
    * 视频作业之前色度填充写堆内原生面的平面 1（6,144 字），单元直写同一块，结束帧
    * 之后转换四趟与直方图两趟都取这一块。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mjpeg_420, DXGI_FORMAT_NV12, 227, 149, 227, 149,
                         1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   exec_jpeg_plain_frame_init(227u, 149u, 1);
   exec_hist_bind(0x1u);
   legacy_post_conv_bind(NULL, 0u, 112u, 74u);
   exec_record_frame();
   exec_write_stream(jpeg_plain_stream, JPEG_PLAIN_LEN);
   sink_reset();
   d3d12_video_dec_post_test_capture(1);
   exec_close_and_batch();
   CHECK(exec_wait_x(1, 10000));
   CHECK(exec_op_count("SHADOW_JPG submit") == 1);
   CHECK(exec_cmd_count("cmd:dispatch") == 7);
   CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 227, 149, 1,
                                     D3D12_VIDEO_RES_KIND_PLAIN, &layout));
   {
      struct d3d12_video_decoder_heap *dh =
         (struct d3d12_video_decoder_heap *)exec_heap_mem;
      const uint64_t native_va =
         dh->native_surface != NULL ? dh->native_surface->va32 : 0u;

      uint32_t luma = 0, chroma = 0;

      CHECK(dh->native_surface != NULL && native_va != 0u);
      /* JPEG 单元直写的目标就是堆内原生面：亮度地址是它的 32 位地址加平面 0 偏移
       * （平面 0 偏移为 0），色度是平面 1。 */
      d3d12_video_dec_core_test_last_target(&luma, &chroma, NULL, NULL, NULL);
      CHECK(layout.plane_offset[0] == 0u);
      CHECK(luma == (uint32_t)dh->native_surface->va32);
      CHECK(chroma == (uint32_t)(native_va + layout.plane_offset[1]));
      exec_check_fill(0u, 6144u, native_va + layout.plane_offset[1]);
      CHECK(d3d12_video_dec_post_test_hist_count() == 2u);
      CHECK(d3d12_video_dec_post_test_hist_at(1, &h[0]) == 1);
      CHECK(h[0].src == native_va + layout.plane_offset[0]);
      CHECK(h[0].width == 227u && h[0].height == 149u);
      legacy_post_check_conv(227u, 149u, 112u, 74u, native_va, &layout);
   }
   legacy_post_check_ok();
   CHECK(sink_contains("video: DecodeFrame chroma fill words=6144"));
   CHECK(sink_contains("hist=0x1 native=internal"));
   CHECK(!sink_contains("field=chroma-fill"));
   d3d12_video_dec_post_test_capture(0);
   exec_env_close();
   close_record_device();

   /* 5. MPEG-4 不开转换、输出是 4 层数组的层 2、只给 Y：拷贝两趟写进输出纹理的
    * 层 2，直方图累计的源同样加 2 × 层距。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 176, 144, 176, 144,
                         4)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 176u, 144u, 2u);
   exec_hist_bind(0x1u);
   exec_record_frame();
   sink_reset();
   d3d12_video_dec_post_test_capture(1);
   exec_close_and_batch();
   CHECK(exec_wait_x(1, 10000));
   CHECK(exec_cmd_count("cmd:dispatch") == 4);
   CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
   CHECK(layout.array_stride != 0u);
   {
      const uint64_t layer2 = 0x10000000ull + 2u * layout.array_stride;

      block = d3d12_video_dec_core_test_last_block_record();
      CHECK(block != NULL);
      if (block != NULL) {
         exec_check_copy_trip(0, block->gpu_va, layer2 + layout.plane_offset[0],
                              176u, 256u, 44u, 144u);
         exec_check_copy_trip(1, block->gpu_va + 25344u,
                              layer2 + layout.plane_offset[1], 176u, 256u, 44u,
                              72u);
      }
      CHECK(d3d12_video_dec_post_test_hist_count() == 2u);
      CHECK(d3d12_video_dec_post_test_hist_at(1, &h[0]) == 1);
      CHECK(h[0].component == 0u && h[0].mode == 1u);
      CHECK(h[0].src == layer2 + layout.plane_offset[0]);
   }
   legacy_post_check_ok();
   CHECK(sink_contains("layer=2"));
   CHECK(sink_contains("hist=0x1 native=output"));
   d3d12_video_dec_post_test_capture(0);
   exec_env_close();
   close_record_device();

   /* 6. 目的的行数不够：堆 176×144、输出纹理 176×64（对齐高度 64 < 144 行）。拷贝在
    * 取命令缓冲之前按 dest-height 拒绝，写一行原因（带目的行距与行数），这一帧
    * FAILED、状态 CONTINUE，直方图不做。 */
   open_record_device_legacy();
   if (!exec_env_open_at(&guid_mpeg4_sp, DXGI_FORMAT_NV12, 176, 144, 176, 64,
                         1)) {
      CHECK(0);
      close_record_device();
      return;
   }
   exec_push_hook_install();
   exec_mpeg4_frame_init(0, 1u, 0xFFFFu, 176u, 144u, 0u);
   exec_hist_bind(0x1u);
   exec_record_frame();
   sink_reset();
   d3d12_video_dec_post_test_capture(1);
   exec_close_and_batch();
   CHECK(exec_wait_x(1, 10000));
   CHECK(d3d12_video_res_layout_get(&exec_out_res, &layout));
   CHECK(layout.aligned_height == 64u);
   CHECK(exec_cmd_count("cmd:dispatch") == 0);
   CHECK(d3d12_video_dec_post_test_hist_count() == 0u);
   CHECK(sink_contains("field=native-copy value=dest-height"));
   CHECK(sink_contains("dst_pitch=256 dst_rows=64"));
   {
      const struct d3d12_video_cmd_record *rec = exec_record_at(0);

      CHECK(rec != NULL);
      if (rec != NULL) {
         const struct d3d12_video_dec_cmd *cmd = d3d12_video_cmd_payload(rec);

         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_CONTINUE);
      }
   }
   d3d12_video_dec_post_test_capture(0);
   exec_env_close();
   close_record_device();
}

/* 后处理块与堆内原生面在 keep_va 为 1 时拆堆：各只摘记录、不解映射，假后端的视频
 * 调用不变。放在解绑的用例之后：按 keep_va 留下的块占着假后端的可写映射槽位，之后
 * 不再有用例要放块。 */
static void
case_post_keep_va(void)
{
   void *mem;

   open_record_device();
   d3d12_fake_backend_set_writable_mapping(1);
   mem = exec_extra_heap_alloc(&guid_h264, DXGI_FORMAT_NV12, 1920, 1088, 17);
   CHECK(mem != NULL);
   if (mem != NULL) {
      struct d3d12_video_decoder_heap *dh =
         (struct d3d12_video_decoder_heap *)mem;
      struct d3d12_video_dec_core_counts counts;
      struct d3d12_video_dec_block *native = NULL;
      struct d3d12_video_res_layout layout;
      const char *why = NULL;
      unsigned long kept;
      unsigned long heap_destroys;

      CHECK(d3d12_video_dec_heap_native_surface(dh, &native, &layout,
                                                &why) == 0);
      CHECK(d3d12_video_dec_heap_post_ensure(dh, 960u, 540u, &why) == S_OK);
      dh->keep_va = 1;
      d3d12_video_dec_core_counts_get(&counts);
      kept = counts.kept;
      heap_destroys = counts.heap_destroys;
      destroy_heap(mem);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.kept == kept + 2u);
      CHECK(counts.heap_destroys == heap_destroys);
      free(mem);
   }
   d3d12_fake_backend_set_writable_mapping(0);
   close_record_device();
}

/* ---- 结果码、设备丢失、跨堆参考与队列上的"最近一帧" ------------------------ */

/* 另一个解码器堆的对象（不建块）。profile 必须已报出；入参取同一份能力回答。 */
static void *
exec_extra_heap_alloc(const GUID *profile, DXGI_FORMAT format, uint32_t width,
                      uint32_t height, uint32_t dpb)
{
   const size_t bytes = calc_heap_size(profile, &guid_none, width, height, format,
                                       dpb);
   void *mem = heap_mem_alloc(bytes);

   if (mem == NULL)
      return NULL;
   if (create_heap(profile, &guid_none, 0, 0,
                   (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){ 0 }, width, height,
                   format, dpb, mem) != S_OK) {
      free(mem);
      return NULL;
   }
   return mem;
}

/* 本堆的 VP9 表里 index 号那一项；没有记入时回 0，记入时回 1 并写出六项。 */
static int
exec_vp9_entry(void *heap_mem, uint32_t index, uint64_t *out_luma,
               uint32_t *out_width, uint32_t *out_height, uint32_t *out_stride,
               uint32_t *out_height_aligned, uint32_t *out_bit_depth)
{
   return vcore_c_dec_vp9_query(
             d3d12_video_dec_heap_core((struct d3d12_video_decoder_heap *)heap_mem),
             index, out_luma, out_width, out_height, out_stride,
             out_height_aligned, out_bit_depth) == 0;
}

/* 5. VP9 第二帧的参考 0 带另一个堆：从那个堆的表导入一次，结果 OK。
 * 6. AV1 的参考带另一个堆：一行原因，结果按"可继续、不显示"记。
 * 7. 假 kmod 提交回设备已移除：设备置移除、X 仍然一次、状态记 NONE。
 * 8. 两帧之后取队列上的"最近一帧"：第二帧的结果。
 */
static void
case_result(void)
{
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_dec_cmd *cmd;

   /* 5. */
   open_record_device();
   {
      D3D12DDI_HRTTABLE hrt_table;

      memset(&exec_queue_table, 0, sizeof exec_queue_table);
      memset(&hrt_table, 0, sizeof hrt_table);
      hrt_table.handle = (void *)0x0D0DEC0DEu;
      CHECK(SUCCEEDED(rt.funcs.pfnFillDDITable(
         open_args.hAdapter,
         D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE, &exec_queue_table,
         sizeof exec_queue_table, 0, hrt_table)));
   }
   if (!exec_env_open(&guid_vp9_p0, (uint32_t)VCORE_C_CODEC_VP9_PROFILE0,
                      DXGI_FORMAT_NV12)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      /* 假后端只有 20 个可写映射槽位，一个 VP9 解码器堆要建 11 块，两个堆同时建块
       * 放不下：这一组的"另一个堆"是一个与本堆共用公共层对象（同一个 VP9 表）的
       * 堆对象。导入的读侧与写侧走与两个真堆相同的代码；表中的这一项由本用例先
       * 记入，导入之后必须仍是它（不是本帧参考纹理算出的地址）。 */
      void *heap2_mem = exec_extra_heap_alloc(&guid_vp9_p0, DXGI_FORMAT_NV12, 1920,
                                              1088, 17);
      struct d3d12_video_dec_core_counts counts;
      uint64_t luma = 0;
      uint32_t width = 0, height = 0, stride = 0, aligned = 0, bits = 0;
      DXVA_PicParams_VP9 *pic;
      unsigned i;

      CHECK(heap2_mem != NULL);
      if (heap2_mem == NULL) {
         exec_env_close();
         close_record_device();
         return;
      }
      CHECK(d3d12_video_dec_core_test_alias(
               (struct d3d12_video_decoder_heap *)heap2_mem,
               (struct d3d12_video_decoder_heap *)exec_heap_mem) == 0);
      CHECK(vcore_c_dec_vp9_import(
               d3d12_video_dec_heap_core(
                  (struct d3d12_video_decoder_heap *)exec_heap_mem),
               3u, 0x22000000u, 352u, 240u, 768u, 256u, 8u) == 0);
      CHECK(exec_vp9_entry(heap2_mem, 3u, &luma, &width, &height, &stride,
                           &aligned, &bits) == 1);
      CHECK(luma == 0x22000000u && width == 352u && height == 240u &&
            stride == 768u && aligned == 256u && bits == 8u);

      d3d12_video_dec_core_counts_reset();
      exec_frame_init((uint32_t)VCORE_C_CODEC_VP9_PROFILE0, 1u,
                      k_dump_vp9_conf_lf_deltas_stream_bytes[1]);
      pic = (DXVA_PicParams_VP9 *)xf.pic;
      /* 当前帧换一个号；参考 0 指向那个堆的表面号 3，并在参考表里占一个槽（码流的
       * found_ref 按槽取尺寸，槽的编码宽高取向量数据的 352×240）。 */
      pic->CurrPic.Index7Bits = 4u;
      pic->frame_refs[0].Index7Bits = 3u;
      for (i = 0; i < 8u; ++i) {
         pic->ref_frame_map[i].Index7Bits = 3u;
         pic->ref_frame_coded_width[i] = 352u;
         pic->ref_frame_coded_height[i] = 240u;
      }
      xf.ref_texture[3].pDrvPrivate = &exec_ref_res;
      xf.ref_subresource[3] = 0u;
      xf.ref_heap[3].pDrvPrivate = heap2_mem;
      xf.in.ReferenceFrames.NumTexture2Ds = 4u;
      exec_record_frame();
      exec_fill_stream((uint32_t)VCORE_C_CODEC_VP9_PROFILE0, 1u);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_MAIN submit") == 1);
      d3d12_video_dec_core_counts_get(&counts);
      CHECK(counts.ref_imports == 1u);
      CHECK(sink_contains("video: DecodeFrame exec codec=VP9 Profile 0"));
      CHECK(!sink_contains("field=ref-heap"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_OK);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_OK);
      }
      /* 表里这一项仍是导入的值：参考的地址不按本帧参考纹理算。 */
      CHECK(exec_vp9_entry(exec_heap_mem, 3u, &luma, &width, &height, &stride,
                           &aligned, &bits) == 1);
      CHECK(luma == 0x22000000u && stride == 768u && aligned == 256u &&
            bits == 8u);

      /* 这个堆没有自己的块：清掉"已建块"再拆（否则拆堆会去拆共用那一份的块）。 */
      ((struct d3d12_video_decoder_heap *)heap2_mem)->built = 0;
      destroy_heap(heap2_mem);
      free(heap2_mem);
      exec_env_close();
   }
   close_record_device();

   /* 6. */
   open_record_device();
   if (!exec_env_open_at(&guid_av1, DXGI_FORMAT_NV12, 66, 66, 66, 66, 2)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      void *heap2_mem = exec_extra_heap_alloc(&guid_h264, DXGI_FORMAT_NV12, 1920,
                                              1088, 17);

      CHECK(heap2_mem != NULL);
      if (heap2_mem == NULL) {
         exec_env_close();
         close_record_device();
         return;
      }
      exec_av1_frame_init(k_dump_av1_1_b8_01_size_66x66_pic[0],
                          k_dump_av1_1_b8_01_size_66x66_tiles[0],
                          k_dump_av1_1_b8_01_size_66x66_tile_count[0],
                          k_dump_av1_1_b8_01_size_66x66_surface[0],
                          k_dump_av1_1_b8_01_size_66x66_stream_bytes[0]);
      xf.ref_heap[0].pDrvPrivate = heap2_mem;
      exec_record_frame();
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("SHADOW_AUX submit") == 0);
      CHECK(sink_count("field=ref-heap") == 1);
      CHECK(sink_contains("only supported for VP9"));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_FAILED);
         CHECK(cmd->result.status ==
               D3D12_VIDEO_DEC_STATUS_CONTINUE_SKIP_DISPLAY);
      }
      destroy_heap(heap2_mem);
      free(heap2_mem);
      exec_env_close();
   }
   close_record_device();

   /* 7. */
   open_record_device();
   if (!exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                      DXGI_FORMAT_NV12)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u,
                      k_dump_pcm_176x144_stream_bytes[0]);
      exec_record_frame();
      d3d12_fake_backend_fail_video_worker_submit(1, E_FAIL);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(1, 10000));
      CHECK(exec_op_count("cpu signal X=1") == 1);
      CHECK(d3d12_device_is_removed(&dev));
      rec = exec_record_at(0);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(cmd->result.outcome == (uint32_t)VCORE_C_DEC_DEVICE_LOST);
         CHECK(cmd->result.status == D3D12_VIDEO_DEC_STATUS_NONE);
      }
      d3d12_device_clear_removed_for_test(&dev);
      exec_env_close();
   }
   close_record_device();

   /* 8. */
   open_record_device();
   if (!exec_env_open(&guid_h264, (uint32_t)VCORE_C_CODEC_H264,
                      DXGI_FORMAT_NV12)) {
      CHECK(0);
      close_record_device();
      return;
   }
   {
      struct d3d12_video_dec_result last;
      struct d3d12_queue *queue = (struct d3d12_queue *)exec_queue_mem;

      exec_frame_init((uint32_t)VCORE_C_CODEC_H264, 0u,
                      k_dump_pcm_176x144_stream_bytes[0]);
      exec_record_frame();
      exec_record_frame();
      exec_fill_stream((uint32_t)VCORE_C_CODEC_H264, 0u);
      sink_reset();
      exec_close_and_batch();
      CHECK(exec_wait_x(2, 10000));
      CHECK(d3d12_video_dec_last_result(queue, &last) == 1);
      rec = exec_record_at(1);
      CHECK(rec != NULL);
      if (rec != NULL) {
         cmd = d3d12_video_cmd_payload(rec);
         CHECK(last.status == cmd->result.status);
         CHECK(last.mb_count == cmd->result.mb_count);
         CHECK(last.fence == cmd->result.fence);
         CHECK(last.outcome == cmd->result.outcome);
      }
      /* 176×144：11 × 9 个宏块；这一帧解成了。 */
      CHECK(last.mb_count == 99u);
      CHECK(last.status == D3D12_VIDEO_DEC_STATUS_OK);
      exec_env_close();
      /* 队列销毁之后这一条不再有"最近一帧"。 */
      CHECK(d3d12_video_dec_last_result(queue, &last) == 0);
   }
   close_record_device();
}

int
main(void)
{
   static const struct d3d12_policy_input accept_input = {      "d3d12videodectest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };
   struct d3d12_video_facts_kmt kmt;

   kmt.enum_adapters2 = (void *)&fake_enum_adapters2;
   kmt.query_adapter_info = (void *)&fake_query_adapter_info;
   kmt.escape = (void *)&fake_escape;
   kmt.close_adapter = (void *)&fake_close_adapter;

   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   d3d12_fake_rt_init(&rt);
   d3d12_video_facts_set_test_kmt(&kmt);
   d3d12_video_facts_set_test_video_caps_env("");

   /* 设备视频表：填桩之后由视频区装能力分派与解码器、解码器堆 6 项。 */
   memset(&video_table, 0, sizeof video_table);
   d3d12_ddi_stubs_video_device(&video_table);
   {
      struct d3d12_ddi_tables tables;

      memset(&tables, 0, sizeof tables);
      tables.video_device = &video_table;
      d3d12_ddi_area_video(&tables);
   }
   CHECK(video_table.pfnCalcPrivateVideoDecoderSize ==
         d3d12_video_dec_calc_private_decoder_size);
   CHECK(video_table.pfnCreateVideoDecoder == d3d12_video_dec_create_decoder);
   CHECK(video_table.pfnDestroyVideoDecoder ==
         d3d12_video_dec_destroy_decoder);
   CHECK(video_table.pfnCalcPrivateVideoDecoderHeapSize ==
         d3d12_video_dec_calc_private_heap_size);
   CHECK(video_table.pfnCreateVideoDecoderHeap ==
         d3d12_video_dec_create_heap);
   CHECK(video_table.pfnDestroyVideoDecoderHeap ==
         d3d12_video_dec_destroy_heap);

   case_pair();
   case_format();
   case_size();
   case_profile();
   case_fields();
   case_dpb();
   case_once();
   case_mpeg1_not_reported();
   case_record();
   case_bind();
   case_exec();
   case_b10();
   case_post();
   case_post_convert();
   case_av1();
   case_legacy();
   case_legacy_copy();
   case_legacy_nvop();
   case_legacy_jpeg();
   case_jpeg_yuy2();
   case_jpeg_chroma_fill();
   case_jpeg_chroma_fill_fail();
   case_legacy_post();
   /* 结果一层在解绑的用例之前：那一组按 keep_va 留下的块占着假后端的可写映射槽位，
    * 之后再也放不出来（跨堆参考的用例要 14 个）。 */
   case_result();
   /* 三个按 keep_va 留下块的用例排在最后，前面的块会一直占着假后端的可写映射：
    * 旧格式的先运行（峰值十格），其后是解绑的 H.264 用例与后处理块的用例。 */
   case_legacy_keep();
   case_unbind_keep();
   case_post_keep_va();

   CHECK(d3d12_video_dec_heap_registry_count() == 0);

   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_video_dec_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
