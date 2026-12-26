/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理器对象的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：设备视频表
 * 的 3 项经视频区装进一张表后逐个调用。视频事实经 d3d12_video_facts.h 的注入
 * 钩子传入假的 gdi32：节点表取开发板实测的节点映射（Mali-G610 在节点 0、
 * VDPU381=1、VDPU981=2、VEPU580=3），0xE08 取开发板实测的版本 2 与 104 字节
 * 出参，四个开关全开。日志走输出钩子（d3d12_log_set_sink），不写日志文件。
 *
 * 建参的取值取探针 d3d12probe_vproc.h 实际交的那一组（-vproc 十四项）：源与目标
 * 宽高比 1/1、帧率 30/1、尺寸范围的上限取这一路实际用的宽高、立体 MONO、去隔行
 * NONE 或 BOB、滤镜只开亮度与对比度、参考帧 0 与将来帧 0、自动处理假、输出
 * alpha 填充 OPAQUE。格式与颜色空间取十四项用到的 NV12、P010、YUY2、AYUV、
 * B8G8R8A8（YCbCr 有限范围 BT.709 与 RGB 全范围 BT.709）。限制：这些取值的
 * 开发板实测未取得，按 DDI 枚举原值同样输入一遍：立体 SEPARATE（3）、去隔行
 * 的 CUSTOM（0x80000000）、alpha
 * 填充 4、滤镜的 NOISE_REDUCTION（第 4 位）、格式 UNKNOWN（0）与颜色空间
 * RESERVED（4）。
 *
 * 用例按六条组织（第七条是现有的 d3d12_video_caps_test，不在这里）：一路
 * 与八路成功、格式对的三次拒绝、五个字段的拒绝、输出一侧与 alpha 流的拒绝、同
 * 一组格式对的 PROCESS_SUPPORT 与建处理器一一对应。另核建参大小与"同一原因只
 * 写一行"。视频特性版本 37 以上的 _0106 版建处理器另有一组：每路的
 * ConfigurationLUT 存进对象，CUSTOM 的流核配置、其余流要求全 0。
 *
 * 录制入口另有一条处理列表的谓词用例：SetPredication(EQUAL_ZERO) 之后一帧的每
 * 次派发在绑着色器之前设上、派发之后清空（cover_meta 假），派发本身与没有谓词
 * 时逐条相同；清除谓词之后一帧没有任何 cmd_set_predicate（模块文档
 * docs/d3d12/queries-indirect/predication/）。非线性输出的拷回同样套一次区间，
 * cover_meta 真（拷回经 PanVK 的 meta 作业）：跳过的一帧不把未被写过的暂存写进
 * 应用可见的输出面；非线性输入的拷入只写驱动自己的暂存，不套区间。
 *
 * 输出是保留资源的一帧另有一条：层级 2 时列表把输出纹理记成写目的一份，并在同一
 * 张命令缓冲里、这一帧写到输出的各趟之后录一段零页清零（屏障 → 64 KiB 填 0 →
 * 屏障）：带硬件单元的处理队列有上下文组，提交入口的整段清零被跳过，清零只能录在
 * 这里；两帧各录一段，层级 1 时不记写记录也不多录命令。
 * 文档：VID-D12V
 */

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_internal_shader.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_tcopy_rules.h"
#include "d3d12_video_caps.h"
#include "d3d12_video_ddi_ver.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_res.h"
#include "d3d12_video_vp.h"

#include <math.h>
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

/* C 外壳：0xE08 请求缓冲的字数。 */
#include "rockchip/vcore/vcore_c.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志钩子（写法同 d3d12_video_dec_test.c） ----------------------------- */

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
   int count = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      ++count;
      p += len;
   }
   return count;
}

/* ---- 假的 gdi32（写法同 d3d12_video_dec_test.c） --------------------------- */

struct fake_node {
   const wchar_t *name;
   unsigned engine_type;
};

struct fake_adapter {
   int ours;
   unsigned luid_low;
   unsigned node_count;
   struct fake_node nodes[8];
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

/* ---- 设备与视频表 ----------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static D3D12DDIARG_OPENADAPTER open_args;
static struct d3d12_device dev;
static D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 video_table;
static D3D12DDI_DEVICE_FUNCS_VIDEO_0110 video_table_0110;

/* 不受保护：建参时这一份零值传给每一项（本驱动不报受保护会话）。 */
static const D3D12DDI_HPROTECTEDRESOURCESESSION_0030 no_session;

/* 开发板实测的节点名与引擎类型（内核 driver/ddi.c 的取值）。 */
static const wchar_t *const unit_names[3] = { L"VDPU381", L"VDPU981",
                                              L"VEPU580" };
static const unsigned unit_engine[3] = {
   DXGK_ENGINE_TYPE_VIDEO_DECODE, DXGK_ENGINE_TYPE_VIDEO_DECODE,
   DXGK_ENGINE_TYPE_VIDEO_ENCODE,
};

/* 核心层的假分配回调（定义在录制用例之前；设备的打开用例先引用它们）。 */
static HRESULT APIENTRY
fake_allocate_cb(D3D10DDI_HRTDEVICE hRTDevice, D3D12DDICB_ALLOCATE_0022 *pAllocate);
static HRESULT APIENTRY
fake_deallocate_cb(D3D10DDI_HRTDEVICE hRTDevice, const D3D12DDICB_DEALLOCATE_0022 *pDeallocate);

/* 录制用例的后端表（定义在录制用例之前；设备的打开用例先引用它）。 */
static const struct d3d12_device_backend *rec_backend_table(void);

/* 配一台本驱动的适配器并打开，设备对象指到它；节点映射 VDPU381=1、
 * VDPU981=2、VEPU580=3，Mali-G610 在节点 0，四个开关都在且为 1。 */
static void
open_case(void)
{
   struct fake_adapter *a;
   unsigned u;

   memset(g_adapters, 0, sizeof g_adapters);
   g_adapter_count = 0;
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

   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   memset(&dev, 0, sizeof dev);
   dev.adapter = open_args.hAdapter.pDrvPrivate;
   /* 录制用例要经设备后端表取命令池、屏障、派发与拷贝的假实现，另在假后端上
    * 包一层记下推常量与参数块的内容；其余用例不用后端。 */
   dev.backend = rec_backend_table();
   dev.um_callbacks.pfnAllocateCb = fake_allocate_cb;
   dev.um_callbacks.pfnDeallocateCb = fake_deallocate_cb;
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

/* ---- 建参的取值 ------------------------------------------------------------- */

/* 本组用到的 DXGI_FORMAT 值（处理各值与 VideoProcessorState.h 的 DxgiFormat 同
 * 值；探针十四项用到的六种输入与两种输出；R8_UNORM 不在格式表里，按 SDK 头
 * dxgiformat.h 的原值输入；UNKNOWN 取 DXGI_FORMAT_UNKNOWN 的原值 0）。 */
enum {
   DXGI_FMT_TEST_UNKNOWN = 0,
   DXGI_FMT_TEST_R16G16B16A16_FLOAT = 10,
   DXGI_FMT_TEST_R10G10B10A2_UNORM = 24,
   DXGI_FMT_TEST_R8G8B8A8_UNORM = 28,
   DXGI_FMT_TEST_R8_UNORM = 61,
   DXGI_FMT_TEST_B8G8R8A8_UNORM = 87,
   DXGI_FMT_TEST_B8G8R8X8_UNORM = 88,
   DXGI_FMT_TEST_AYUV = 100,
   DXGI_FMT_TEST_NV12 = 103,
   DXGI_FMT_TEST_P010 = 104,
   DXGI_FMT_TEST_YUY2 = 107,
};

/* 本组用到的 DXGI_COLOR_SPACE_TYPE 值（D3DDDI_COLOR_SPACE_TYPE 的原值：RGB 全
 * 范围 BT.709、YCbCr 有限与全范围的 BT.601 与 BT.709、保留值 4）。 */
enum {
   DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 = 0,
   DXGI_CS_TEST_RESERVED = 4,
   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601 = 6,
   DXGI_CS_TEST_YCBCR_FULL_G22_LEFT_P601 = 7,
   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 = 8,
   DXGI_CS_TEST_YCBCR_FULL_G22_LEFT_P709 = 9,
   DXGI_CS_TEST_RGB_FULL_G2084_NONE_P2020 = 12,
   DXGI_CS_TEST_YCBCR_STUDIO_G2084_LEFT_P2020 = 13,
};

#define DXGI_CS_TEST_CUSTOM 0xFFFFFFFFu

/* 一路输入描述：探针 d12v_vp_rig_open 交的那一组。 */
static void
stream_desc(D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *d, unsigned format,
            unsigned color_space, unsigned width, unsigned height)
{
   memset(d, 0, sizeof *d);
   d->Format = (DXGI_FORMAT)format;
   d->ColorSpace = (DXGI_COLOR_SPACE_TYPE)color_space;
   d->SourceAspectRatio.Numerator = 1;
   d->SourceAspectRatio.Denominator = 1;
   d->DestinationAspectRatio = d->SourceAspectRatio;
   d->FrameRate.Numerator = 30;
   d->FrameRate.Denominator = 1;
   d->SourceSizeRange.MaxWidth = width;
   d->SourceSizeRange.MaxHeight = height;
   d->SourceSizeRange.MinWidth = width;
   d->SourceSizeRange.MinHeight = height;
   d->DestinationSizeRange = d->SourceSizeRange;
   d->EnableOrientation = FALSE;
   d->FilterFlags = D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_NONE;
   d->StereoFormat = D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_MONO;
   d->DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_NONE;
   d->EnableAlphaBlending = FALSE;
   d->LumaKey.Enable = FALSE;
   d->NumPastFrames = 0;
   d->NumFutureFrames = 0;
   d->EnableAutoProcessing = FALSE;
}

/* 输出描述：探针交的 alpha 填充 OPAQUE、背景色与帧率。 */
static void
output_desc(D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 *o, unsigned format,
            unsigned color_space)
{
   memset(o, 0, sizeof *o);
   o->Format = (DXGI_FORMAT)format;
   o->ColorSpace = (DXGI_COLOR_SPACE_TYPE)color_space;
   o->AlphaFillMode = D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_OPAQUE;
   o->AlphaFillModeSourceStreamIndex = 0;
   o->BackgroundColor[0] = 0.0f;
   o->BackgroundColor[1] = 0.0f;
   o->BackgroundColor[2] = 0.0f;
   o->BackgroundColor[3] = 1.0f;
   o->FrameRate.Numerator = 30;
   o->FrameRate.Denominator = 1;
   o->EnableStereo = FALSE;
}

/* ---- 3 项的调用 ------------------------------------------------------------- */

static SIZE_T
calc_size(void)
{
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 args;

   memset(&args, 0, sizeof args);
   return video_table.pfnCalcPrivateVideoProcessorSize(hdevice(), &args);
}

static HRESULT
create_processor(UINT node_mask, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
                 const D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 *out,
                 const D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *streams,
                 UINT count, void *mem)
{
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 args;
   D3D12DDI_HVIDEOPROCESSOR_0020 h;

   memset(&args, 0, sizeof args);
   args.NodeMask = node_mask;
   args.OutputStream = *out;
   args.pInputStreams =
      (D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *)streams;
   args.NumInputStreams = count;
   args.hDrvProtectedResourceSession = session;
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem;
   return video_table.pfnCreateVideoProcessor(hdevice(), &args, h);
}

static void
destroy_processor(void *mem)
{
   D3D12DDI_HVIDEOPROCESSOR_0020 h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem;
   video_table.pfnDestroyVideoProcessor(hdevice(), h);
}

/* 一路输入描述（_0106 版）：0043 版的前缀与 stream_desc 相同，表尾的
 * ConfigurationLUT 由调用方按用例填。 */
static void
stream_desc_0106(D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 *d,
                 unsigned format, unsigned color_space, unsigned width,
                 unsigned height)
{
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 base;

   stream_desc(&base, format, color_space, width, height);
   memset(d, 0, sizeof *d);
   memcpy(d, &base, sizeof base);
}

/* 版本 37 以上的两项：设备视频表 0110 的建参大小与建。 */
static SIZE_T
calc_size_0106(void)
{
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 args;

   memset(&args, 0, sizeof args);
   return video_table_0110.pfnCalcPrivateVideoProcessorSize(hdevice(), &args);
}

static HRESULT
create_processor_0106(UINT node_mask,
                      D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
                      const D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 *out,
                      const D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106
                         *streams,
                      UINT count, void *mem)
{
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 args;
   D3D12DDI_HVIDEOPROCESSOR_0020 h;

   memset(&args, 0, sizeof args);
   args.NodeMask = node_mask;
   args.OutputStream = *out;
   args.pInputStreams =
      (D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 *)streams;
   args.NumInputStreams = count;
   args.hDrvProtectedResourceSession = session;
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem;
   return video_table_0110.pfnCreateVideoProcessor(hdevice(), &args, h);
}

/* 单路、单格式对的建参。 */
static HRESULT
create_pair(unsigned in_format, unsigned in_cs, unsigned out_format,
            unsigned out_cs, unsigned width, unsigned height, void *mem)
{
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 stream;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;

   stream_desc(&stream, in_format, in_cs, width, height);
   output_desc(&out, out_format, out_cs);
   return create_processor(0, no_session, &out, &stream, 1, mem);
}

/* 输入的私有区：按建参大小一次给足，堆上分配。 */
static void *
alloc_processor(void)
{
   SIZE_T bytes = calc_size();

   CHECK(bytes == sizeof(struct d3d12_video_processor));
   return calloc(1, bytes);
}

/* 一次 ALL_PROCESS_SUPPORT 查询（立体 MONO、两侧帧率 30/1、节点 0）。 */
static HRESULT
query_caps(D3D12DDICAPS_TYPE_VIDEO_0020 type, void *data, UINT size)
{
   D3D12DDIARG_VIDEO_GETCAPS_0020 args;

   memset(&args, 0, sizeof args);
   args.Type = type;
   args.pData = data;
   args.DataSize = size;
   return video_table.pfnGetCaps(hdevice(), &args);
}

/* ---- 用例 ------------------------------------------------------------------- */

/* 建参大小：对象头加 8 份输入描述（与能力 9 的 0 常量无关，那两项是 GPU 内存
 * 池）。pArgs 为空回 0 并写一行。 */
static void
case_size(void)
{
   sink_reset();
   CHECK(video_table.pfnCalcPrivateVideoProcessorSize(hdevice(), NULL) == 0);
   CHECK(sink_contains("pfnCalcPrivateVideoProcessorSize: invalid argument"));
   CHECK(calc_size() == sizeof(struct d3d12_video_processor));
   CHECK(calc_size() >=
         8u * sizeof(D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043));
}

/* 单测 1：一路 NV12（YCbCr BT.709 有限范围）→ B8G8R8A8（RGB BT.709 全范围）、
 * 1920×1080、OPAQUE 支持；对象存下路数、输出格式与这一路的格式。 */
static void
case_one_stream(void)
{
   void *mem = alloc_processor();
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 stream;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;
   struct d3d12_video_processor *proc;

   CHECK(mem != NULL);
   stream_desc(&stream, DXGI_FMT_TEST_NV12,
               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
   output_desc(&out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) == S_OK);
   proc = (struct d3d12_video_processor *)mem;
   CHECK(proc->magic == D3D12_VIDEO_PROCESSOR_MAGIC);
   CHECK(proc->stream_count == 1u);
   CHECK((unsigned)proc->output.Format == DXGI_FMT_TEST_B8G8R8A8_UNORM);
   CHECK((unsigned)proc->output.AlphaFillMode == 0u);
   CHECK((unsigned)proc->streams[0].Format == DXGI_FMT_TEST_NV12);
   CHECK((unsigned)proc->streams[1].Format == 0u); /* 只存前 stream_count 份 */
   CHECK(sink_contains("pfnCreateVideoProcessor: processor"));
   CHECK(sink_contains("streams=1"));
   destroy_processor(mem);
   CHECK(proc->magic == 0u);
   CHECK(sink_contains("pfnDestroyVideoProcessor: processor"));
   free(mem);
}


/* 单测 2：八路各种输入 → NV12 支持；九路按 stream-count 拒。 */
static void
case_eight_streams(void)
{
   static const struct {
      unsigned format;
      unsigned color_space;
   } inputs[8] = {
      { DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 },
      { DXGI_FMT_TEST_P010, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 },
      { DXGI_FMT_TEST_YUY2, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 },
      { DXGI_FMT_TEST_AYUV, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 },
      { DXGI_FMT_TEST_R8G8B8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_B8G8R8X8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_R10G10B10A2_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_R16G16B16A16_FLOAT, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
   };
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 streams[9];
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;
   void *mem = alloc_processor();
   unsigned i;

   CHECK(mem != NULL);
   for (i = 0; i < 8u; ++i)
      stream_desc(&streams[i], inputs[i].format, inputs[i].color_space, 1920u,
                  1080u);
   output_desc(&out, DXGI_FMT_TEST_NV12,
               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709);
   CHECK(create_processor(0, no_session, &out, streams, 8, mem) == S_OK);
   CHECK(sink_contains("streams=8"));
   destroy_processor(mem);

   sink_reset();
   streams[8] = streams[7];
   CHECK(create_processor(0, no_session, &out, streams, 9, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=stream-count value=9 stream=none"));
   CHECK(sink_contains("return E_INVALIDARG"));
   free(mem);
}

/* 单测 3：格式对的三次拒绝（输入格式、输出格式、尺寸），原因取自共用判定；
 * 也核共用判定本身给的原因字（与 PROCESS_SUPPORT 的原因行同字）。 */
static void
case_pair(void)
{
   void *mem = alloc_processor();
   const char *why = NULL;
   unsigned char buf[sizeof(struct d3d12_video_processor)];

   CHECK(mem != NULL);
   /* 输入 R8_UNORM 不在格式表。 */
   sink_reset();
   CHECK(create_pair(DXGI_FMT_TEST_R8_UNORM,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 1920u, 1080u,
                     mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=pair value=input-format in=61/8 out=87/0"));
   CHECK(sink_contains("stream=0"));
   /* 输出 P010 只作输入。 */
   CHECK(create_pair(DXGI_FMT_TEST_NV12,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_P010,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u,
                     mem) == E_INVALIDARG);
   CHECK(sink_contains("value=output-format in=103/8 out=104/8"));
   /* 宽 16385 超出纹理上限（源与目标尺寸范围都取它）。 */
   CHECK(create_pair(DXGI_FMT_TEST_NV12,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 16385u, 1080u,
                     mem) == E_INVALIDARG);
   CHECK(sink_contains("value=size in=103/8 out=87/0 16385x1080"));

   /* 共用判定逐项（与 PROCESS_SUPPORT 的三种原因同一份）。 */
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_R8_UNORM, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
            1920u, 1080u, 0, &why) == 0);
   CHECK(strcmp(why, "input-format") == 0);
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FMT_TEST_P010, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u,
            1080u, 0, &why) == 0);
   CHECK(strcmp(why, "output-format") == 0);
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
            16385u, 1080u, 0, &why) == 0);
   CHECK(strcmp(why, "size") == 0);
   /* 立体一支（PROCESS_SUPPORT 的输入或输出立体不是 MONO 时走它）。 */
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
            1920u, 1080u, 1, &why) == 0);
   CHECK(strcmp(why, "stereo") == 0);
   /* 支持的这一对回 1、原因为空。 */
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
            1920u, 1080u, 0, &why) == 1);
   CHECK(why == NULL);

   /* 颜色空间与格式类型不符（NV12 配 RGB 色彩空间）：原因 color-space。 */
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_NV12, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
            DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
            1920u, 1080u, 0, &why) == 0);
   CHECK(strcmp(why, "color-space") == 0);

   /* 输入描述数组为空：按 stream-count 拒绝，取值写 null。 */
   sink_reset();
   {
      D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 empty_out;

      output_desc(&empty_out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
      CHECK(create_processor(0, no_session, &empty_out, NULL, 1, buf) ==
            E_INVALIDARG);
      CHECK(sink_contains("reject field=stream-count value=null stream=none"));
   }

   free(mem);
}

/* 单测 4：每路的五个字段拒绝，逐项核对原因短词与取值。 */
static void
case_fields(void)
{
   void *mem = alloc_processor();
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 stream;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;

   CHECK(mem != NULL);
   output_desc(&out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   stream_desc(&stream, DXGI_FMT_TEST_NV12,
               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);

   sink_reset();
   stream.DeinterlaceMode =
      (D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAGS_0020)0x80000000u;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=deinterlace value=0x80000000 stream=0"));
   stream.DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_NONE;

   stream.FilterFlags =
      D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_NOISE_REDUCTION;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=filter value=0x10 stream=0"));
   stream.FilterFlags = D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_BRIGHTNESS |
                        D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_CONTRAST;

   stream.LumaKey.Enable = TRUE;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=luma-key value=1 stream=0"));
   stream.LumaKey.Enable = FALSE;

   stream.NumPastFrames = 1;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=reference-frames value=past=1 future=0 "
                       "stream=0"));
   stream.NumPastFrames = 0;

   stream.EnableAutoProcessing = TRUE;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=auto-processing value=1 stream=0"));
   stream.EnableAutoProcessing = FALSE;

   /* 次序：去隔行与滤镜同时不合时写去隔行。 */
   stream.DeinterlaceMode =
      (D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAGS_0020)0x80000000u;
   stream.FilterFlags =
      D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_NOISE_REDUCTION;
   sink_reset();
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=deinterlace"));

   /* 立体格式：MONO 收，SEPARATE（"未定"一类的取值）拒。 */
   stream.DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_NONE;
   stream.FilterFlags = D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_NONE;
   stream.StereoFormat = D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_SEPARATE;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=stereo value=3 stream=0"));

   free(mem);
}

/* 单测 5：输出一侧的拒绝（立体、alpha 填充的越界值、SOURCE_STREAM 的流号），
 * 以及节点号与受保护会话。 */
static void
case_output(void)
{
   void *mem = alloc_processor();
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 stream;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;

   CHECK(mem != NULL);
   stream_desc(&stream, DXGI_FMT_TEST_NV12,
               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
   output_desc(&out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);

   sink_reset();
   out.EnableStereo = TRUE;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=stereo value=1 stream=output"));
   out.EnableStereo = FALSE;

   out.AlphaFillMode = (D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020)4u;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=alpha-fill value=4 stream=output"));

   out.AlphaFillMode = D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_SOURCE_STREAM;
   out.AlphaFillModeSourceStreamIndex = 1;
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=alpha-stream value=1 stream=output"));
   out.AlphaFillMode = D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_OPAQUE;
   out.AlphaFillModeSourceStreamIndex = 0;

   CHECK(create_processor(2, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=node-mask value=2 stream=none"));

   memset(&session, 0, sizeof session);
   session.pDrvPrivate = mem;
   CHECK(create_processor(0, session, &out, &stream, 1, mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=protected-session value=1 stream=none"));

   free(mem);
}

/* 单测 6：同一组格式对的 PROCESS_SUPPORT 与建处理器一一对应。-vproc 十四项用
 * 到的格式对逐个比，另加三种不支持的（R8_UNORM 输入、输出 P010、宽 16385）。 */
static void
case_agree(void)
{
   static const struct {
      unsigned in_format, in_cs, out_format, out_cs;
   } pairs[] = {
      { DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_P010, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_YUY2, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_AYUV, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
        DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
        DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 },
      { DXGI_FMT_TEST_R8G8B8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
        DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 },
      /* 不支持的三种。 */
      { DXGI_FMT_TEST_R8_UNORM, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
      { DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FMT_TEST_P010, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 },
      { DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 },
   };
   const unsigned pair_count = (unsigned)(sizeof pairs / sizeof pairs[0]);
   void *mem = alloc_processor();
   unsigned i;

   CHECK(mem != NULL);
   for (i = 0; i < pair_count; ++i) {
      D3D12DDI_VIDEO_PROCESS_SUPPORT_DATA_0032 support;
      /* 最后一项宽 16385 超出上限，其余取探针的 1920×1080。 */
      unsigned width = i + 1u == pair_count ? 16385u : 1920u;
      unsigned height = 1080u;
      int supported;

      memset(&support, 0, sizeof support);
      support.InputSample.Width = width;
      support.InputSample.Height = height;
      support.InputSample.Format.Format = (DXGI_FORMAT)pairs[i].in_format;
      support.InputSample.Format.ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)pairs[i].in_cs;
      support.InputFrameRate.Numerator = 30;
      support.InputFrameRate.Denominator = 1;
      support.OutputFormat.Format = (DXGI_FORMAT)pairs[i].out_format;
      support.OutputFormat.ColorSpace = (DXGI_COLOR_SPACE_TYPE)pairs[i].out_cs;
      support.OutputFrameRate.Numerator = 30;
      support.OutputFrameRate.Denominator = 1;
      CHECK(query_caps(D3D12DDICAPS_TYPE_VIDEO_0020_PROCESS_SUPPORT,
                       &support, sizeof support) == S_OK);
      supported = support.SupportFlags ==
                  D3D12DDI_VIDEO_PROCESS_SUPPORT_FLAG_0022_SUPPORTED;
      CHECK((create_pair(pairs[i].in_format, pairs[i].in_cs,
                         pairs[i].out_format, pairs[i].out_cs, width, height,
                         mem) == S_OK) == supported);
   }

   free(mem);
}

/* 同一原因只写第一次：同一种拒绝做两次，只写一行原因。 */
static void
case_once(void)
{
   void *mem = alloc_processor();
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 stream;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;

   CHECK(mem != NULL);
   stream_desc(&stream, DXGI_FMT_TEST_R8_UNORM,
               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
   output_desc(&out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);

   sink_reset();
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(create_processor(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_count("reject field=pair value=input-format") == 1);

   /* 拆一个没建过的处理器：写一行，不崩。 */
   sink_reset();
   memset(mem, 0, sizeof(struct d3d12_video_processor));
   destroy_processor(mem);
   CHECK(sink_contains("was not created"));
   free(mem);
}

/* 视频特性版本 37 以上的建处理器：每路的 ConfigurationLUT 存进对象并核对。
 * 输入取探针的 NV12 与 R10G10B10A2；两个 CUSTOM 用例取查找表规范的 Custom to sRGB 与 HDR10 (YUV) to HDR10。 */
static void
case_create_0106(void)
{
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 stream;
   struct d3d12_video_processor *proc;
   void *mem = alloc_processor();

   CHECK(mem != NULL);
   CHECK(calc_size_0106() == sizeof(struct d3d12_video_processor));

   /* 版本 30 的同一组输入（ConfigurationLUT 全 0）：收下，这一路的配置全 0。 */
   stream_desc_0106(&stream, DXGI_FMT_TEST_NV12,
                    DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
   output_desc(&out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) == S_OK);
   proc = (struct d3d12_video_processor *)mem;
   CHECK(proc->stream_count == 1u);
   CHECK(proc->output.Format == (DXGI_FORMAT)DXGI_FMT_TEST_B8G8R8A8_UNORM);
   CHECK(proc->streams[0].Format == (DXGI_FORMAT)DXGI_FMT_TEST_NV12);
   CHECK(proc->lut[0].ConfigFlags == 0u);
   CHECK(proc->lut[0].Format1DLUT == 0u);
   destroy_processor(mem);

   /* CUSTOM + ENABLE：配置逐项存进对象，输入流为 R10G10B10A2。 */
   stream_desc_0106(&stream, DXGI_FMT_TEST_R10G10B10A2_UNORM,
                    DXGI_CS_TEST_CUSTOM, 1920u, 1080u);
   stream.ConfigurationLUT.ConfigFlags =
      D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
   stream.ConfigurationLUT.Format1DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   stream.ConfigurationLUT.Format3DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   stream.ConfigurationLUT.ColorSpace3DLUTOutput =
      (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
   stream.ConfigurationLUT.Interpolation3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TETRAHEDRAL;
   stream.ConfigurationLUT.Dimension3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_33x33x33;
   output_desc(&out, DXGI_FMT_TEST_R8G8B8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) == S_OK);
   CHECK(proc->lut[0].ConfigFlags ==
         (uint32_t)D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE);
   CHECK(proc->lut[0].Format1DLUT ==
         (uint32_t)DXGI_FMT_TEST_R10G10B10A2_UNORM);
   CHECK(proc->lut[0].Format3DLUT ==
         (uint32_t)DXGI_FMT_TEST_R10G10B10A2_UNORM);
   CHECK(proc->lut[0].ColorSpace3DLUTOutput ==
         (uint32_t)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   CHECK(proc->lut[0].Interpolation3DLUT ==
         (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TETRAHEDRAL);
   CHECK(proc->lut[0].Dimension3DLUT ==
         (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_33x33x33);
   destroy_processor(mem);

   /* YUV 输入的 CUSTOM 流（查找表规范的 HDR10 (YUV) to HDR10）：3DLUT 输出取 YCbCr 的 P2020
    * G2084 有限范围（13），与 P010 的打包类型相符；输出是 RGB 的 P2020。 */
   stream_desc_0106(&stream, DXGI_FMT_TEST_P010, DXGI_CS_TEST_CUSTOM, 1920u,
                    1080u);
   stream.ConfigurationLUT.ConfigFlags =
      D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
   stream.ConfigurationLUT.Format1DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R8G8B8A8_UNORM;
   stream.ConfigurationLUT.Format3DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R8G8B8A8_UNORM;
   stream.ConfigurationLUT.ColorSpace3DLUTOutput =
      (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_YCBCR_STUDIO_G2084_LEFT_P2020;
   stream.ConfigurationLUT.Interpolation3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TRILINEAR;
   stream.ConfigurationLUT.Dimension3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17;
   output_desc(&out, DXGI_FMT_TEST_R10G10B10A2_UNORM,
               DXGI_CS_TEST_RGB_FULL_G2084_NONE_P2020);
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) == S_OK);
   CHECK(proc->lut[0].Format1DLUT ==
         (uint32_t)DXGI_FMT_TEST_R8G8B8A8_UNORM);
   destroy_processor(mem);

   /* 3DLUT 的输出空间取 YCbCr（13）：格式对按 AYUV 与这个空间判（Format3DLUT
    * 是 RGB 格式，直接配 YCbCr 空间会被判成类型不符）。 */
   stream.ConfigurationLUT.ColorSpace3DLUTOutput =
      (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_YCBCR_STUDIO_G2084_LEFT_P2020;
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) == S_OK);
   CHECK(proc->lut[0].ColorSpace3DLUTOutput ==
         (uint32_t)DXGI_CS_TEST_YCBCR_STUDIO_G2084_LEFT_P2020);
   destroy_processor(mem);

   /* 两路：第 1 路 CUSTOM + ENABLE，第 2 路已定义颜色空间且配置全 0。两路的
    * 配置各存一份，第 2 路存的是全 0。 */
   {
      D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 two[2];

      stream_desc_0106(&two[0], DXGI_FMT_TEST_R10G10B10A2_UNORM,
                       DXGI_CS_TEST_CUSTOM, 1920u, 1080u);
      two[0].ConfigurationLUT.ConfigFlags =
         D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
      two[0].ConfigurationLUT.Format1DLUT =
         (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      two[0].ConfigurationLUT.Format3DLUT =
         (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
      two[0].ConfigurationLUT.ColorSpace3DLUTOutput =
         (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
      two[0].ConfigurationLUT.Interpolation3DLUT =
         D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TRILINEAR;
      two[0].ConfigurationLUT.Dimension3DLUT =
         D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17;
      stream_desc_0106(&two[1], DXGI_FMT_TEST_NV12,
                       DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
      output_desc(&out, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
      CHECK(create_processor_0106(0, no_session, &out, two, 2, mem) == S_OK);
      CHECK(proc->stream_count == 2u);
      CHECK(proc->streams[1].Format == (DXGI_FORMAT)DXGI_FMT_TEST_NV12);
      CHECK(proc->lut[0].ConfigFlags ==
            (uint32_t)D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE);
      CHECK(proc->lut[0].Format3DLUT ==
            (uint32_t)DXGI_FMT_TEST_R10G10B10A2_UNORM);
      CHECK(proc->lut[0].ColorSpace3DLUTOutput ==
            (uint32_t)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
      CHECK(proc->lut[1].ConfigFlags == 0u);
      CHECK(proc->lut[1].Format1DLUT == 0u);
      CHECK(proc->lut[1].Format3DLUT == 0u);
      CHECK(proc->lut[1].Dimension3DLUT == 0u);
      destroy_processor(mem);
   }

   /* CUSTOM 而 ConfigurationLUT 没开 ENABLE：color-space，私有区清零。 */
   sink_reset();
   stream_desc_0106(&stream, DXGI_FMT_TEST_R10G10B10A2_UNORM,
                    DXGI_CS_TEST_CUSTOM, 1920u, 1080u);
   output_desc(&out, DXGI_FMT_TEST_R8G8B8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   memset(mem, 0xA5, sizeof(struct d3d12_video_processor));
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=color-space value=0xffffffff "
                       "ConfigFlags=0x0 stream=0"));
   CHECK(proc->magic == 0u);

   /* 维度 4 不在 0～3：lut-dimension，取值 4。 */
   sink_reset();
   stream.ConfigurationLUT.ConfigFlags =
      D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
   stream.ConfigurationLUT.Format1DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   stream.ConfigurationLUT.Format3DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   stream.ConfigurationLUT.ColorSpace3DLUTOutput =
      (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
   stream.ConfigurationLUT.Interpolation3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TRILINEAR;
   stream.ConfigurationLUT.Dimension3DLUT =
      (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106)4;
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=lut-dimension value=4 stream=0"));

   /* 一维表的格式取 NV12：lut-format-1d，取值 103。 */
   sink_reset();
   stream.ConfigurationLUT.Format1DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_NV12;
   stream.ConfigurationLUT.Dimension3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17;
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=lut-format-1d value=103 stream=0"));

   /* 插值模式 2 不在 0～1：lut-interp，取值 2。 */
   sink_reset();
   stream.ConfigurationLUT.Format1DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   stream.ConfigurationLUT.Interpolation3DLUT =
      (D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106)2;
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=lut-interp value=2 stream=0"));

   /* 颜色空间已定义（NV12 + BT.709）而配置开了 ENABLE：lut-flags，取值 0x1。 */
   sink_reset();
   stream_desc_0106(&stream, DXGI_FMT_TEST_NV12,
                    DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
   stream.ConfigurationLUT.ConfigFlags =
      D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=lut-flags value=0x1 stream=0"));

   /* 两路，第 2 路的 CUSTOM 流没开 ENABLE：color-space，拒绝行写 stream=1，
    * 私有区清零。 */
   sink_reset();
   {
      D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 two[2];

      stream_desc_0106(&two[0], DXGI_FMT_TEST_NV12,
                       DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
      stream_desc_0106(&two[1], DXGI_FMT_TEST_R10G10B10A2_UNORM,
                       DXGI_CS_TEST_CUSTOM, 1920u, 1080u);
      output_desc(&out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
      memset(mem, 0xA5, sizeof(struct d3d12_video_processor));
      CHECK(create_processor_0106(0, no_session, &out, two, 2, mem) ==
            E_INVALIDARG);
      CHECK(sink_contains("reject field=color-space value=0xffffffff "
                          "ConfigFlags=0x0 stream=1"));
      CHECK(proc->magic == 0u);
   }

   /* CUSTOM 流的 3DLUT 输出空间取 CUSTOM：共用判定按 color-space 拒绝，输入
    * 一侧写代入的格式与颜色空间。 */
   sink_reset();
   stream_desc_0106(&stream, DXGI_FMT_TEST_R10G10B10A2_UNORM,
                    DXGI_CS_TEST_CUSTOM, 1920u, 1080u);
   stream.ConfigurationLUT.ConfigFlags =
      D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
   stream.ConfigurationLUT.Format1DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   stream.ConfigurationLUT.Format3DLUT =
      (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   stream.ConfigurationLUT.ColorSpace3DLUTOutput =
      (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_CUSTOM;
   stream.ConfigurationLUT.Interpolation3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TRILINEAR;
   stream.ConfigurationLUT.Dimension3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17;
   output_desc(&out, DXGI_FMT_TEST_R8G8B8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=pair value=color-space "
                       "in=24/4294967295"));

   /* 3DLUT 的输出空间取未定义的保留值 4（未定一类的取值）：同样 color-space，
    * 代入值写 4。 */
   sink_reset();
   stream.ConfigurationLUT.ColorSpace3DLUTOutput = (DXGI_COLOR_SPACE_TYPE)4;
   CHECK(create_processor_0106(0, no_session, &out, &stream, 1, mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("reject field=pair value=color-space in=24/4"));

   /* 空描述交给基表入口判断，答复与原因行相同。 */
   sink_reset();
   {
      D3D12DDI_HVIDEOPROCESSOR_0020 h;

      memset(&h, 0, sizeof h);
      CHECK(video_table_0110.pfnCreateVideoProcessor(hdevice(), NULL, h) ==
            E_INVALIDARG);
   }
   CHECK(sink_contains("pfnCreateVideoProcessor: invalid argument: pArgs is "
                       "NULL"));

   free(mem);
}

/* 未定/未指定一类的取值：格式 DXGI_FORMAT_UNKNOWN（0）与颜色空间
 * DXGI_COLOR_SPACE_RESERVED（4）。共用判定把格式的原因给 input-format 或
 * output-format，把颜色空间的原因给 color-space；建参把它们写进
 * field=pair 的 value，同一原因只写第一次。 */
static void
case_undefined(void)
{
   void *mem = alloc_processor();
   const char *why = NULL;

   CHECK(mem != NULL);

   /* 共用判定：输入格式取 UNKNOWN。 */
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_UNKNOWN, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
            1920u, 1080u, 0, &why) == 0);
   CHECK(strcmp(why, "input-format") == 0);

   /* 建参：输入格式取 UNKNOWN，拒绝行 field=pair value=input-format。 */
   sink_reset();
   CHECK(create_pair(DXGI_FMT_TEST_UNKNOWN,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 1920u, 1080u,
                     mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=pair value=input-format in=0/8 out=87/0"));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));
   CHECK(create_pair(DXGI_FMT_TEST_UNKNOWN,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 1920u, 1080u,
                     mem) == E_INVALIDARG);
   CHECK(sink_count("reject field=pair value=input-format") == 1);

   /* 共用判定：输出格式取 UNKNOWN。 */
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FMT_TEST_UNKNOWN, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 1920u,
            1080u, 0, &why) == 0);
   CHECK(strcmp(why, "output-format") == 0);

   /* 建参：输出格式取 UNKNOWN，拒绝行 field=pair value=output-format。 */
   sink_reset();
   CHECK(create_pair(DXGI_FMT_TEST_NV12,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_UNKNOWN, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                     1920u, 1080u, mem) == E_INVALIDARG);
   CHECK(sink_contains(
      "reject field=pair value=output-format in=103/8 out=0/0"));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));
   CHECK(create_pair(DXGI_FMT_TEST_NV12,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_UNKNOWN, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                     1920u, 1080u, mem) == E_INVALIDARG);
   CHECK(sink_count("reject field=pair value=output-format") == 1);

   /* 共用判定：输入颜色空间取 RESERVED。 */
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_NV12, DXGI_CS_TEST_RESERVED,
            DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
            1920u, 1080u, 0, &why) == 0);
   CHECK(strcmp(why, "color-space") == 0);

   /* 建参：输入颜色空间取 RESERVED，拒绝行 field=pair value=color-space。 */
   sink_reset();
   CHECK(create_pair(DXGI_FMT_TEST_NV12, DXGI_CS_TEST_RESERVED,
                     DXGI_FMT_TEST_B8G8R8A8_UNORM,
                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 1920u, 1080u,
                     mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=pair value=color-space in=103/4 out=87/0"));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));

   /* 共用判定：输出颜色空间取 RESERVED，原因同为 color-space。 */
   CHECK(d3d12_video_process_pair_check(
            DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RESERVED, 1920u, 1080u,
            0, &why) == 0);
   CHECK(strcmp(why, "color-space") == 0);

   /* 建参：输出颜色空间取 RESERVED，拒绝行写输出一侧的取值。 */
   sink_reset();
   CHECK(create_pair(DXGI_FMT_TEST_NV12,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RESERVED,
                     1920u, 1080u, mem) == E_INVALIDARG);
   CHECK(sink_contains("reject field=pair value=color-space in=103/8 out=87/4"));
   CHECK(create_pair(DXGI_FMT_TEST_NV12,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                     DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RESERVED,
                     1920u, 1080u, mem) == E_INVALIDARG);
   CHECK(sink_count("reject field=pair value=color-space") == 1);

   free(mem);
}

/* ---- 每帧的颜色与几何换算（d3d12_video_vp_build_params）--------------------- */

/* 换算用例各用一份处理器对象，地址互不相同（颜色空间回落与 alpha 越界的说明
 * 按处理器只写一次，键里带这个地址）。 */
static struct d3d12_video_processor g_procs[13];

/* 换算用例的处理器描述：直接填对象，建参的核对另有上面的用例覆盖。 */
static void
make_processor(unsigned slot, unsigned streams, unsigned out_format,
               unsigned out_cs, unsigned in_format, unsigned in_cs,
               unsigned in_w, unsigned in_h)
{
   struct d3d12_video_processor *proc = &g_procs[slot];
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 in;
   unsigned i;

   memset(proc, 0, sizeof *proc);
   proc->magic = D3D12_VIDEO_PROCESSOR_MAGIC;
   proc->stream_count = streams;
   output_desc(&out, out_format, out_cs);
   proc->output = out;
   stream_desc(&in, in_format, in_cs, in_w, in_h);
   for (i = 0; i < streams; ++i)
      proc->streams[i] = in;
}

/* 一个平面的取用信息。 */
static struct d3d12_video_vp_plane
plane_of(unsigned long long va, unsigned pitch, unsigned width, unsigned height,
         float rows)
{
   struct d3d12_video_vp_plane p;

   p.gpu_va = (uint64_t)va;
   p.pitch = pitch;
   p.width = width;
   p.height = height;
   p.rows = rows;
   p.linear = 1;
   return p;
}

/* 一帧的参数：n 路的源与目标矩形、输出目标矩形、朝向与场类型都相同。 */
static void
frame_args(D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
           D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, unsigned n,
           int sl, int st, int sr, int sb, int dl, int dt, int dr, int db,
           int tl, int tt, int tr, int tb, unsigned orientation,
           unsigned field)
{
   unsigned i;

   memset(in, 0, n * sizeof in[0]);
   for (i = 0; i < n; ++i) {
      in[i].Transform.SourceRectangle.left = sl;
      in[i].Transform.SourceRectangle.top = st;
      in[i].Transform.SourceRectangle.right = sr;
      in[i].Transform.SourceRectangle.bottom = sb;
      in[i].Transform.DestinationRectangle.left = dl;
      in[i].Transform.DestinationRectangle.top = dt;
      in[i].Transform.DestinationRectangle.right = dr;
      in[i].Transform.DestinationRectangle.bottom = db;
      in[i].Transform.Orientation =
         (D3D12DDI_VIDEO_PROCESS_ORIENTATION_0020)orientation;
      in[i].RateInfo.OutputIndex = 0;
      in[i].FieldType = (D3D12DDI_VIDEO_FIELD_TYPE_0020)field;
      in[i].AlphaBlending.Alpha = 1.0f;
   }
   memset(out, 0, sizeof *out);
   out->TargetRectangle.left = tl;
   out->TargetRectangle.top = tt;
   out->TargetRectangle.right = tr;
   out->TargetRectangle.bottom = tb;
}

/* 一次换算：planes 共 n + 1 项（前 n 项各路输入，最后一项输出）。返回
 * build_params 的返回值，plan 交回。 */
static int
build_one(unsigned slot, D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
          D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, unsigned n,
          const struct d3d12_video_vp_planes *planes,
          struct d3d12_video_vp_layer_params *layer,
          struct d3d12_video_vp_output_params *output,
          struct d3d12_video_vp_plan *plan)
{
   return d3d12_video_vp_build_params(&g_procs[slot], out, in, n, planes, layer,
                                      output, plan);
}

/* 一次换算，带每路的查找表项（走复合级的一路在解码半上用 ColorSpace3DLUTOutput
 * 与 UpsampledChromaInput）。 */
static int
build_one_lut(
   unsigned slot, D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, unsigned n,
   const struct d3d12_video_vp_lut_frame *lut,
   const struct d3d12_video_vp_planes *planes,
   struct d3d12_video_vp_layer_params *layer,
   struct d3d12_video_vp_output_params *output,
   struct d3d12_video_vp_plan *plan)
{
   return d3d12_video_vp_build_params_lut(&g_procs[slot], out, in, n, lut, planes,
                                          layer, output, plan);
}

/* 3×4 的矩阵按行主序乘一个三分量的向量。 */
static void
apply_matrix(const float m[12], const float in[3], float out[3])
{
   int row;

   for (row = 0; row < 3; ++row)
      out[row] = m[row * 4 + 0] * in[0] + m[row * 4 + 1] * in[1] +
                 m[row * 4 + 2] * in[2] + m[row * 4 + 3];
}

/* 由 YCbCr 样值（0～255）经矩阵换算成 RGB，按 8 位四舍五入，容差 2。 */
static void
check_ycbcr_rgb(const char *label, const float m[12], unsigned count,
                const unsigned char ycc[][3], const unsigned char rgb[][3])
{
   unsigned i;
   int c;

   for (i = 0; i < count; ++i) {
      float in[3];
      float out[3];

      in[0] = (float)ycc[i][0] / 255.0f;
      in[1] = (float)ycc[i][1] / 255.0f;
      in[2] = (float)ycc[i][2] / 255.0f;
      apply_matrix(m, in, out);
      for (c = 0; c < 3; ++c) {
         int v = (int)floorf(out[c] * 255.0f + 0.5f);

         if (v < 0)
            v = 0;
         if (v > 255)
            v = 255;
         if (v - (int)rgb[i][c] > 2 || (int)rgb[i][c] - v > 2) {
            fprintf(stderr, "FAIL %s sample %u channel %d: got %d want %u\n",
                    label, i, c, v, rgb[i][c]);
            fails++;
         }
      }
   }
}

/* 单测 1～3：NV12 输入的解码矩阵。8 位样值与 RGB 的对照按同一矩阵算式推出。 */
static void
case_samples(void)
{
   static const unsigned char p601[][3] = {
      { 235, 128, 128 }, { 16, 128, 128 }, { 81, 90, 240 },
      { 145, 54, 34 },   { 41, 240, 110 },
   };
   static const unsigned char p601_rgb[][3] = {
      { 255, 255, 255 }, { 0, 0, 0 }, { 255, 0, 0 }, { 0, 255, 0 },
      { 0, 0, 255 },
   };
   /* 探针 -vproc 的 64×32 一项上的 BT.709 样值（按 BT.709 矩阵算出）。 */
   static const unsigned char p709[][3] = {
      { 235, 128, 128 }, { 16, 128, 128 }, { 63, 102, 240 },
      { 173, 42, 26 },   { 32, 240, 118 },
   };
   static const unsigned char p709_rgb[][3] = {
      { 255, 255, 255 }, { 0, 0, 0 }, { 255, 0, 0 }, { 0, 255, 0 },
      { 0, 0, 255 },
   };
   /* 全范围 BT.601。 */
   static const unsigned char full601[][3] = {
      { 255, 128, 128 }, { 76, 85, 255 }, { 29, 255, 107 },
   };
   static const unsigned char full601_rgb[][3] = {
      { 255, 255, 255 }, { 255, 0, 0 }, { 0, 0, 255 },
   };
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   /* 三组样值都取探针 -vproc 前三项与 nv12_out 那一项的尺寸 64×64、整幅源。 */
   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 256, 64, 64, 64.0f);

   /* 单测 1：BT.601 有限范围 → RGB 全范围。 */
   make_processor(0, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601, 64, 64);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   sink_reset();
   CHECK(build_one(0, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_OK);
   CHECK(plan.target_width == 64u && plan.target_height == 64u);
   CHECK(plan.layer[0].status == D3D12_VIDEO_VP_LAYER_DRAWN);
   CHECK(layer[0].format == D3D12_VIDEO_VP_FMT_NV12);
   CHECK(layer[0].field == D3D12_VIDEO_VP_FIELD_PROGRESSIVE);
   CHECK(layer[0].plane0_addr == 0x1000u && layer[0].plane1_addr == 0x2000u);
   check_ycbcr_rgb("601", layer[0].decode, 5, p601, p601_rgb);

   /* 单测 2：BT.709 有限范围。 */
   make_processor(1, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   CHECK(build_one(1, &out, in, 1, planes, layer, &output, &plan) == 1);
   check_ycbcr_rgb("709", layer[0].decode, 5, p709, p709_rgb);

   /* 单测 3：全范围 BT.601。 */
   make_processor(2, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_FULL_G22_LEFT_P601, 64, 64);
   CHECK(build_one(2, &out, in, 1, planes, layer, &output, &plan) == 1);
   check_ycbcr_rgb("full601", layer[0].decode, 3, full601, full601_rgb);
}

/* 单测 4：输出 NV12 BT.709 有限范围的编码矩阵（输出参数块的 encode）。 */
static void
case_encode_nv12(void)
{
   static const struct {
      float rgb[3];
      unsigned char ycc[3];
   } cases[] = {
      { { 1.0f, 1.0f, 1.0f }, { 235, 128, 128 } },
      { { 1.0f, 0.0f, 0.0f }, { 63, 102, 240 } },
      { { 0.0f, 1.0f, 0.0f }, { 173, 42, 26 } },
   };
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   unsigned i;
   int c;

   /* 尺寸取探针 -vproc 的 vproc_nv12_out 一项（64×64、整幅源与整幅目标）。 */
   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 64, 64, 64, 64.0f);
   planes[1].plane[1] = plane_of(0x4000, 32, 32, 32, 32.0f);

   make_processor(3, 1, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   CHECK(build_one(3, &out, in, 1, planes, layer, &output, &plan) == 1);
   /* 色度一趟的取样偏移取输出颜色空间的采样位置（709 的 _LEFT_：du = -0.5/宽）。 */
   CHECK(fabsf(output.out_du + 0.5f / 64.0f) < 1e-7f);
   CHECK(output.out_dv == 0.0f);
   CHECK(output.origin1_x == 0u && output.origin1_y == 0u);
   /* 层的编码半是单位阵（中间缓冲是全范围 RGB），编码在输出一趟。 */
   CHECK(layer[0].encode[0] == 1.0f && layer[0].encode[5] == 1.0f &&
         layer[0].encode[10] == 1.0f);
   for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      float got[3];

      apply_matrix(output.encode, cases[i].rgb, got);
      for (c = 0; c < 3; ++c) {
         int v = (int)floorf(got[c] * 255.0f + 0.5f);

         if (v < 0)
            v = 0;
         if (v > 255)
            v = 255;
         if (v - (int)cases[i].ycc[c] > 1 || (int)cases[i].ycc[c] - v > 1) {
            fprintf(stderr, "FAIL encode case %u channel %d: got %d want %u\n", i,
                    c, v, cases[i].ycc[c]);
            fails++;
         }
      }
   }
}

/* 单测 5：64×32 源、目标 32×64、朝向 2（顺时针 90）：中间缓冲像素 (31,0) 的
 * 中心映到源像素 (0,0) 的中心。 */
static void
case_rotate90(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   float u;
   float v;

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 256, 64, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x2000, 128, 32, 64, 64.0f);

   make_processor(4, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                  DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 64, 32);
   frame_args(&out, in, 1, 0, 0, 64, 32, 0, 0, 32, 64, 0, 0, 32, 64, 2, 0);
   CHECK(build_one(4, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(plan.target_width == 32u && plan.target_height == 64u);
   CHECK(plan.layer[0].status == D3D12_VIDEO_VP_LAYER_DRAWN);
   CHECK(plan.layer[0].clip[0] == 0u && plan.layer[0].clip[1] == 0u &&
         plan.layer[0].clip[2] == 32u && plan.layer[0].clip[3] == 64u);
   u = layer[0].affine_u[0] * 31.5f + layer[0].affine_u[1] * 0.5f +
       layer[0].affine_u[2];
   v = layer[0].affine_v[0] * 31.5f + layer[0].affine_v[1] * 0.5f +
       layer[0].affine_v[2];
   CHECK(fabsf(u - 0.5f / 64.0f) < 1e-5f);
   CHECK(fabsf(v - 0.5f / 32.0f) < 1e-5f);
}

/* 单测 6：朝向 5（垂直翻转）：64×32 上的源像素 (3,5) 落到输出 (3,26)。 */
static void
case_flip_vertical(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   float u;
   float v;

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 256, 64, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x2000, 256, 64, 32, 32.0f);

   make_processor(5, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                  DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 64, 32);
   frame_args(&out, in, 1, 0, 0, 64, 32, 0, 0, 64, 32, 0, 0, 64, 32, 5, 0);
   CHECK(build_one(5, &out, in, 1, planes, layer, &output, &plan) == 1);
   u = layer[0].affine_u[0] * 3.5f + layer[0].affine_u[1] * 26.5f +
       layer[0].affine_u[2];
   v = layer[0].affine_v[0] * 3.5f + layer[0].affine_v[1] * 26.5f +
       layer[0].affine_v[2];
   CHECK(fabsf(u - 3.5f / 64.0f) < 1e-5f);
   CHECK(fabsf(v - 5.5f / 32.0f) < 1e-5f);
}

/* 单测 7：1920×1080 的内容放在 1088 行的平面里。整幅源的 v1 = 1080/1088；
 * bob 顶场最后一行取第 1078 行，底场取第 1079 行（与
 * VideoProcessorState.h 的 BobRowsAt 相同）。 */
static void
case_padded_plane(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   float v_last;
   float v1;
   unsigned field;

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 1920, 1920, 1088, 1080.0f);
   planes[0].plane[1] = plane_of(0x2000, 960, 960, 544, 540.0f);
   planes[1].plane[0] = plane_of(0x3000, 7680, 1920, 1080, 1080.0f);

   make_processor(6, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   g_procs[6].streams[0].DeinterlaceMode =
      D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   frame_args(&out, in, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920,
              1080, 0, 1);
   CHECK(build_one(6, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(layer[0].field == 0);
   v_last = layer[0].affine_v[1] * 1079.5f + layer[0].affine_v[2];
   CHECK(fabsf(v_last - 1079.5f / 1088.0f) < 1e-6f);
   /* 整幅源的下边按纹理的 1088 行归一化，不是 1.0。 */
   v1 = layer[0].affine_v[1] * 1080.0f + layer[0].affine_v[2];
   CHECK(fabsf(v1 - 1080.0f / 1088.0f) < 1e-6f);
   /* 按场取行的最后一行（BobRowsAt 的算式：q = (p - field - 0.5) / 2，两个
    * 序号都夹在 [0, floor((内容行数 - 1 - field) / 2)] 内）。 */
   for (field = 0; field < 2u; ++field) {
      const float q = (v_last * 1088.0f - (float)field - 0.5f) * 0.5f;
      float last = floorf((1080.0f - 1.0f - (float)field) * 0.5f + 0.25f);
      const float k = floorf(q);
      float k1;
      unsigned row1;

      if (last < 0.0f)
         last = 0.0f;
      k1 = k + 1.0f < last ? k + 1.0f : last;
      if (k1 < 0.0f)
         k1 = 0.0f;
      row1 = (unsigned)k1 * 2u + field;
      CHECK(row1 == 1078u + field);
   }

   /* 底场：场类型取底场优先，场号 1，最后一行是第 1079 行。 */
   make_processor(7, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   g_procs[7].streams[0].DeinterlaceMode =
      D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   frame_args(&out, in, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920,
              1080, 0, 2);
   CHECK(build_one(7, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(layer[0].field == 1);
}

/* 单测 8：色度采样位置 _LEFT_、64 宽 NV12：du = 0.5/64、dv = 0。 */
static void
case_chroma_offset(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 256, 64, 64, 64.0f);

   make_processor(8, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601, 64, 64);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   CHECK(build_one(8, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(fabsf(layer[0].du - 0.5f / 64.0f) < 1e-7f);
   CHECK(layer[0].dv == 0.0f);
   CHECK(layer[0].plane1_width == 32u && layer[0].plane1_height == 32u);
}

/* 单测 9：平面 alpha 1.5、-0.1、NaN 裁到 1.0、0.0、1.0，原因各一行（只写一
 * 次）。 */
static void
case_plane_alpha(void)
{
   float values[3];
   static const float clamped[3] = { 1.0f, 0.0f, 1.0f };
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   unsigned i;

   values[0] = 1.5f;
   values[1] = -0.1f;
   values[2] = (float)NAN;
   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 1920, 1920, 1080, 1080.0f);
   planes[0].plane[1] = plane_of(0x2000, 960, 960, 540, 540.0f);
   planes[1].plane[0] = plane_of(0x3000, 7680, 1920, 1080, 1080.0f);

   /* 三种越界各用一个处理器对象（说明按处理器只写一次）。 */
   for (i = 0; i < 3u; ++i) {
      make_processor(9u + i, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
      frame_args(&out, in, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920,
                 1080, 0, 0);
      in[0].AlphaBlending.Enable = TRUE;
      in[0].AlphaBlending.Alpha = values[i];
      sink_reset();
      CHECK(build_one(9u + i, &out, in, 1, planes, layer, &output, &plan) == 1);
      CHECK(layer[0].plane_alpha == clamped[i]);
      /* NV12 没有像素 alpha 通道，flags 的一位都不置。 */
      CHECK(layer[0].flags == 0u);
      CHECK(sink_count("field=stream-alpha") == 1);
      CHECK(sink_contains("clamp field=stream-alpha"));
      /* 同一原因再算一次：仍只一行。 */
      CHECK(build_one(9u + i, &out, in, 1, planes, layer, &output, &plan) == 1);
      CHECK(sink_count("field=stream-alpha") == 1);
   }
   /* 未启用 alpha 混合时越界值不参与，不写原因。 */
   make_processor(2, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   frame_args(&out, in, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920,
              1080, 0, 0);
   in[0].AlphaBlending.Enable = FALSE;
   in[0].AlphaBlending.Alpha = 1.5f;
   sink_reset();
   CHECK(build_one(2, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(layer[0].plane_alpha == 1.0f);
   CHECK(sink_count("field=stream-alpha") == 0);
}

/* 单测 10：颜色空间保留值拒绝（color-space）；RGB 输入配 YCbCr 色彩空间按格式
 * 缺省画、写一行说明。 */
static void
case_color_space(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 1920, 1920, 1080, 1080.0f);
   planes[0].plane[1] = plane_of(0x2000, 960, 960, 540, 540.0f);
   planes[1].plane[0] = plane_of(0x3000, 7680, 1920, 1080, 1080.0f);

   /* 输入一侧取保留值：拒绝，路号为 0。 */
   make_processor(3, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_RESERVED, 1920, 1080);
   frame_args(&out, in, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920,
              1080, 0, 0);
   CHECK(build_one(3, &out, in, 1, planes, layer, &output, &plan) == 0);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_COLOR_SPACE);
   CHECK(plan.bad_stream == 0u);

   /* 输出一侧取保留值：原因在输出一侧。 */
   make_processor(4, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM, DXGI_CS_TEST_RESERVED,
                  DXGI_FMT_TEST_NV12, DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                  1920, 1080);
   CHECK(build_one(4, &out, in, 1, planes, layer, &output, &plan) == 0);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_COLOR_SPACE);
   CHECK(plan.bad_stream == D3D12_VIDEO_VP_STREAM_OUTPUT);

   /* RGB 输入配 YCbCr 色彩空间：按该格式的 11.1 缺省画，一行说明只在第一次
    * 写。 */
   make_processor(5, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                  DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   sink_reset();
   CHECK(build_one(5, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_OK);
   CHECK(layer[0].tone == 0u); /* 回落后的 RGB 709 全范围与输出同侧 */
   CHECK(sink_count("field=color-space") == 1);
   CHECK(build_one(5, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(sink_count("field=color-space") == 1);
}

/* 绘制计划：源矩形为空与目标矩形与输出目标矩形不相交时不画，不算错误。 */
static void
case_plan_skip(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 1920, 1920, 1080, 1080.0f);
   planes[0].plane[1] = plane_of(0x2000, 960, 960, 540, 540.0f);
   planes[1].plane[0] = plane_of(0x3000, 7680, 1920, 1080, 1080.0f);

   /* 源矩形为空（探针 -vproc 的源矩形一项给整幅，这一支是未在开发板验证的边界）。 */
   make_processor(6, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   frame_args(&out, in, 1, 0, 0, 0, 1080, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0,
              0);
   CHECK(build_one(6, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(plan.layer[0].status == D3D12_VIDEO_VP_LAYER_SOURCE_RECT_EMPTY);

   /* 目标矩形在输出面之内、但在输出目标矩形之外：这一路不画。 */
   frame_args(&out, in, 1, 0, 0, 1920, 1080, 1200, 0, 1920, 1080, 0, 0, 1000,
              1080, 0, 0);
   CHECK(build_one(6, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(plan.layer[0].status == D3D12_VIDEO_VP_LAYER_NO_OVERLAP);
}

/* 核心层的假分配回调：临时缓冲的堆要经它取一条分配。假分配只给一个递增的句
 * 柄（后端的内存导入是假的，不解引用句柄）；释放时什么也不做。 */
static UINT g_next_alloc = 1;

static HRESULT APIENTRY
fake_allocate_cb(D3D10DDI_HRTDEVICE hRTDevice, D3D12DDICB_ALLOCATE_0022 *pAllocate)
{
   (void)hRTDevice;
   if (pAllocate == NULL || pAllocate->pAllocationInfo == NULL ||
       pAllocate->NumAllocations == 0u)
      return E_INVALIDARG;
   pAllocate->pAllocationInfo[0].hAllocation =
      (D3DKMT_HANDLE)(g_next_alloc++);
   return S_OK;
}

static HRESULT APIENTRY
fake_deallocate_cb(D3D10DDI_HRTDEVICE hRTDevice, const D3D12DDICB_DEALLOCATE_0022 *pDeallocate)
{
   (void)hRTDevice;
   (void)pDeallocate;
   return S_OK;
}

/* ---- 录制用例的后端表：记下推常量与参数块 ----------------------------------- */

/* 一次内部计算着色器的推常量：参数块的 GPU 地址与趟别。四字的推常量只由视频
 * 处理的着色器发，参数与 d3d12_internal_vp_push 逐字段一致。 */
struct rec_push {
   uint64_t params;
   uint32_t pass;
};

/* 录制用例的一次推常量条数与参数块的上传内容：参数块在运行期不再改，进程函数
 * 返回之后栈上的副本不能再用，所以在 cmd_update_buffer 里当场复制一份。 */
#define REC_PUSH_CALLS 16
#define REC_PARAMS_BYTES 4096

static struct d3d12_device_backend rec_backend;
static struct d3d12_cmd_backend rec_cmd;
static int rec_backend_ready;
static struct rec_push rec_pushes[REC_PUSH_CALLS];
static unsigned rec_push_count;
static _Alignas(16) unsigned char rec_params[REC_PARAMS_BYTES];
static uint64_t rec_params_size;

static void
rec_capture_reset(void)
{
   rec_push_count = 0u;
   rec_params_size = 0u;
   memset(rec_params, 0, sizeof rec_params);
}

static HRESULT
rec_capture_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                      const uint32_t *push, uint32_t dwords)
{
   if (push != NULL && dwords == 4u && rec_push_count < REC_PUSH_CALLS) {
      const struct d3d12_internal_vp_push *vp =
         (const struct d3d12_internal_vp_push *)push;

      rec_pushes[rec_push_count].params = vp->params;
      rec_pushes[rec_push_count].pass = vp->pass;
      ++rec_push_count;
   }
   return d3d12_fake_backend_table()->cmd->cmd_push_root(dev, cmdbuf, stages, push,
                                                   dwords);
}

static HRESULT
rec_capture_update_buffer(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                          uint64_t offset, uint64_t size, const void *data)
{
   if (data != NULL && size <= sizeof rec_params) {
      memcpy(rec_params, data, (size_t)size);
      rec_params_size = size;
   }
   return d3d12_fake_backend_table()->cmd->cmd_update_buffer(dev, cmdbuf, buffer,
                                                      offset, size, data);
}

/* 假后端表原样保留，只把推常量与参数块更新两项换成上面两个包装。 */
static const struct d3d12_device_backend *
rec_backend_table(void)
{
   if (!rec_backend_ready) {
      rec_backend = *d3d12_fake_backend_table();
      rec_cmd = *rec_backend.cmd;
      rec_cmd.cmd_push_root = rec_capture_push_root;
      rec_cmd.cmd_update_buffer = rec_capture_update_buffer;
      rec_backend.cmd = &rec_cmd;
      rec_backend_ready = 1;
   }
   return &rec_backend;
}

/* ---- 录制入口（每帧核对、派发次序与暂存） ---------------------------------- */

static D3D12DDI_DEVICE_FUNCS_CORE_0109 rec_core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 rec_cl_table;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 rec_process_table;
static uint64_t rec_pool_mem[64];
static uint64_t rec_recorder_mem[64];
static uint64_t rec_list_mem[512];

static struct d3d12_resource rec_res_in[2];
static struct d3d12_resource rec_res_out;

/* 设备的三个核心表（池、录制器与列表）与处理列表表。处理列表表经视频区的
 * 填表入口装上录制入口（背后是 3D 列表对象）。 */
static void
rec_setup_tables(void)
{
   struct d3d12_ddi_tables tables;

   memset(&rec_core_table, 0, sizeof rec_core_table);
   memset(&rec_cl_table, 0, sizeof rec_cl_table);
   memset(&rec_process_table, 0, sizeof rec_process_table);
   memset(&tables, 0, sizeof tables);
   tables.device_core = &rec_core_table;
   tables.command_list = &rec_cl_table;
   d3d12_ddi_area_command_lists(&tables);
   /* 设谓词的用例要在同一张核心表上建出谓词缓冲，内存一区一并装上。 */
   memset(&tables, 0, sizeof tables);
   tables.device_core = &rec_core_table;
   d3d12_ddi_area_memory(&tables);

   d3d12_ddi_stubs_video_process_list(&rec_process_table);
   memset(&tables, 0, sizeof tables);
   tables.video_process_list = &rec_process_table;
   d3d12_ddi_area_video(&tables);
   CHECK(rec_process_table.pfnProcessFrame == d3d12_video_vp_process_frame);
}

static D3D12DDI_HCOMMANDLIST
rec_list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = rec_list_mem;
   return h;
}

static void
rec_begin(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   d3d12_fake_backend_reset();
   rec_capture_reset();
   memset(rec_pool_mem, 0, sizeof rec_pool_mem);
   memset(&pool_args, 0, sizeof pool_args);
   memset(&hPool, 0, sizeof hPool);
   hPool.pDrvPrivate = rec_pool_mem;
   CHECK(rec_core_table.pfnCreateCommandPool(hdevice(), &pool_args, hPool) ==
         S_OK);

   memset(rec_recorder_mem, 0, sizeof rec_recorder_mem);
   memset(&recorder_args, 0, sizeof recorder_args);
   recorder_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof hRecorder);
   hRecorder.pDrvPrivate = rec_recorder_mem;
   CHECK(rec_core_table.pfnCreateCommandRecorder(hdevice(), &recorder_args,
                                                 hRecorder) == S_OK);
   rec_core_table.pfnCommandRecorderSetCommandPoolAsTarget(hdevice(), hRecorder,
                                                          hPool);

   memset(rec_list_mem, 0, sizeof rec_list_mem);
   memset(&list_args, 0, sizeof list_args);
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   list_args.ID = 1;
   memset(&hRTList, 0, sizeof hRTList);
   hRTList.handle = &rt;
   CHECK(rec_core_table.pfnCreateCommandList(hdevice(), &list_args,
                                             rec_list_handle(), hRTList) ==
         S_OK);

   memset(&reset_args, 0, sizeof reset_args);
   reset_args.hDrvCommandRecorder.pDrvPrivate = rec_recorder_mem;
   rec_cl_table.pfnResetCommandList(rec_list_handle(), &reset_args);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
rec_end(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   rec_core_table.pfnDestroyCommandList(hdevice(), rec_list_handle());
   memset(&hRecorder, 0, sizeof hRecorder);
   hRecorder.pDrvPrivate = rec_recorder_mem;
   rec_core_table.pfnDestroyCommandRecorder(hdevice(), hRecorder);
   memset(&hPool, 0, sizeof hPool);
   hPool.pDrvPrivate = rec_pool_mem;
   rec_core_table.pfnDestroyCommandPool(hdevice(), hPool);
}

/* 一次 ProcessFrame：处理列表表上的录制入口，处理器对象是 g_procs 的一项。 */
static void
rec_frame(struct d3d12_video_processor *proc,
          D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
          D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, unsigned n)
{
   D3D12DDI_HVIDEOPROCESSOR_0020 h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = proc;
   rec_process_table.pfnProcessFrame(rec_list_handle(), h, out, in, n);
}

/* 一边的假资源：视频平面格式按布局函数填行距、平面偏移与对齐高度（与建立时
 * 同一个函数）；RGB 纹理只填录制核对与取平面读的字段，布局类别由调用方给。 */
static void
fake_video_res(struct d3d12_resource *res, DXGI_FORMAT format, unsigned width,
               unsigned height, uint64_t address)
{
   struct d3d12_video_res_layout layout;

   memset(res, 0, sizeof *res);
   res->type = D3D12DDI_RT_TEXTURE2D;
   res->texture.image = (void *)(uintptr_t)1;
   res->texture.format = format;
   res->texture.layout = D3D12_IMAGE_LAYOUT_LINEAR;
   res->desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   res->desc.Format = format;
   res->desc.Width = width;
   res->desc.Height = height;
   res->desc.MipLevels = 1;
   res->desc.DepthOrArraySize = 1;
   res->address = address;
   res->size = 64u * 1024u * 1024u;
   CHECK(d3d12_video_res_layout_fill(format, width, height, 1,
                                     D3D12_VIDEO_RES_KIND_PLAIN, &layout));
   d3d12_video_res_cache_set(&res->texture.video, &layout);
}

static void
fake_rgb_res(struct d3d12_resource *res, DXGI_FORMAT format, unsigned width,
             unsigned height, unsigned layout, uint64_t address)
{
   memset(res, 0, sizeof *res);
   res->type = D3D12DDI_RT_TEXTURE2D;
   res->texture.image = (void *)(uintptr_t)1;
   res->texture.format = format;
   res->texture.layout = layout;
   res->texture.subresource_count = 1;
   res->desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   res->desc.Format = format;
   res->desc.Width = width;
   res->desc.Height = height;
   res->desc.MipLevels = 1;
   res->desc.DepthOrArraySize = 1;
   res->address = address;
   res->size = 64u * 1024u * 1024u;
}

/* 后端调用的次序核对：从 mark 起逐个比较命令缓冲十九项的名字。 */
static int rec_cmd_mark;
static int rec_draw_mark;
static int rec_bind_mark;
static int rec_step_mark;

static void
rec_mark(void)
{
   rec_cmd_mark = d3d12_fake_backend_cmd_call_count();
   rec_draw_mark = d3d12_fake_backend_draw_call_count();
   rec_bind_mark = d3d12_fake_backend_bind_call_count();
   rec_step_mark = d3d12_fake_backend_step_count();
}

/* 后端步骤表把命令与绘制的调用记在同一条次序上：按名字找 mark 之后的第一处与
 * 最后一处，回相对 rec_mark 的下标；找不到回 -1。 */
static int
rec_step_first(const char *name)
{
   int n = d3d12_fake_backend_step_count();
   int i;

   for (i = rec_step_mark; i < n; ++i) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0)
         return i - rec_step_mark;
   }
   return -1;
}

static int
rec_step_last(const char *name)
{
   int n = d3d12_fake_backend_step_count();
   int found = -1;
   int i;

   for (i = rec_step_mark; i < n; ++i) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0)
         found = i - rec_step_mark;
   }
   return found;
}

/* mark 之后的步骤条数与第 k 步的名字。 */
static unsigned
rec_step_count(void)
{
   return (unsigned)(d3d12_fake_backend_step_count() - rec_step_mark);
}

static const char *
rec_step_at(unsigned k)
{
   return d3d12_fake_backend_step(rec_step_mark + (int)k);
}

static void
check_cmd_sequence(const char *const *names, unsigned count)
{
   int n = d3d12_fake_backend_cmd_call_count();
   unsigned i;

   CHECK((unsigned)(n - rec_cmd_mark) == count);
   for (i = 0; i < count && rec_cmd_mark + (int)i < n; ++i) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(rec_cmd_mark + (int)i);

      if (rec == NULL || rec->name == NULL || strcmp(rec->name, names[i]) != 0) {
         fprintf(stderr, "FAIL command %u: got %s want %s\n", i,
                 rec != NULL && rec->name != NULL ? rec->name : "(null)",
                 names[i]);
         fails++;
      }
   }
}

static int
rec_draw_count(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;
   int count = 0;

   for (i = rec_draw_mark; i < n; ++i) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

/* mark 之后的第 k 次图像到缓冲的拷贝记录。 */
static const struct d3d12_fake_backend_draw_call *
rec_draw_at(unsigned k)
{
   return d3d12_fake_backend_draw_call(rec_draw_mark + (int)k);
}

/* mark 之后某个名字的命令条数（定义在谓词用例之后）。 */
static unsigned rec_cmd_count(const char *name);

static const struct d3d12_fake_backend_draw_call *
rec_draw_last(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;
   const struct d3d12_fake_backend_draw_call *found = NULL;

   for (i = rec_draw_mark; i < n; ++i) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

/* mark 之后的第 k 条命令记录。 */
static const struct d3d12_fake_backend_cmd_call *
rec_cmd_at(unsigned k)
{
   return d3d12_fake_backend_cmd_call(rec_cmd_mark + (int)k);
}

/* 单测 1：一路 NV12（线性）→ B8G8R8A8（线性）、OPAQUE。次序：参数块更新、
 * 屏障、背景、屏障、层、屏障、输出、屏障；没有拷贝。 */
static void
case_record_basic(void)
{
   struct d3d12_video_processor *proc = &g_procs[0];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   static const char *const expected[] = {
      "cmd:update_buffer", "cmd:barrier", "cmd:bind_compute_shader",
      "cmd:dispatch", "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch",
      "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
   };
   const struct d3d12_fake_backend_cmd_call *rec;

   make_processor(0, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x2000u);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(proc, &out, in, 1);
   check_cmd_sequence(expected, (unsigned)(sizeof expected / sizeof expected[0]));
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 0);
   CHECK(rec_draw_count("draw:copy_buffer_to_image") == 0);
   CHECK(sink_contains("video: ProcessFrame route=panvk streams=1 in=1 out=6"));
   CHECK(sink_contains("target=64x64 staged_in=0 staged_out=0 bob=0"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 背景、层、输出三趟的组数：64×64 都是 (8, 8)。 */
   rec = rec_cmd_at(3);
   CHECK(rec != NULL && rec->group[0] == 8u && rec->group[1] == 8u &&
         rec->group[2] == 1u);
   rec = rec_cmd_at(6);
   CHECK(rec != NULL && rec->group[0] == 8u && rec->group[1] == 8u);
   rec = rec_cmd_at(9);
   CHECK(rec != NULL && rec->group[0] == 8u && rec->group[1] == 8u);
   rec_end();
}

/* 输出纹理的保留资源建立与销毁：与保留资源用例同一组空入参（堆描述、hHeap、
 * hRTHeap 与基资源都为空），资源私有内存就是 rec_res_out 本身。 */
static HRESULT
rec_reserved_output_create(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_CLEAR_VALUES clear_values;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&desc, 0, sizeof desc);
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 64u;
   desc.Height = 64u;
   /* 假后端的稀疏查询把 mip 尾放在第 3 级起（128×128 块、单份尾 64 KiB），
    * 级数少于 4 时建立入口按"尾起点超出级数"拒绝，因此给 4 级。 */
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 4;
   desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10u;
   memset(&clear_values, 0, sizeof clear_values);
   clear_values.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
   memset(&hHeap, 0, sizeof hHeap);
   memset(&hRTHeap, 0, sizeof hRTHeap);
   memset(&session, 0, sizeof session);
   memset(&hResource, 0, sizeof hResource);
   hResource.pDrvPrivate = &rec_res_out;
   return rec_core_table.pfnCreateHeapAndResource(
      hdevice(), NULL, hHeap, hRTHeap, &desc, &clear_values, session,
      hResource);
}

static void
rec_reserved_output_destroy(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof hHeap);
   memset(&hResource, 0, sizeof hResource);
   hResource.pDrvPrivate = &rec_res_out;
   rec_core_table.pfnDestroyHeapAndResource(hdevice(), hHeap, hResource);
}

/* 输出是保留资源：与单测 1 同一帧，只把输出纹理换成一张真的保留纹理（经
 * pfnCreateHeapAndResource 建出，零页与驻留表随它一并建出；建完把录制一侧读的
 * 纹理字段按假资源的面填上）。层级 2 时列表把输出记成写目的的一份，并在同一张
 * 命令缓冲里、这一帧写到输出的各趟与屏障之后录一段"屏障 → 把零页填回 0（偏移
 * 0、64 KiB）→ 屏障"：处理列表就是 3D 列表对象，带硬件单元的处理队列有上下文组，
 * 提交入口的整段清零被 queue->video_group 条件跳过，清零因此只能在这里录。同一张
 * 列表录两帧仍只记一份写记录，每帧各录一段清零。层级 1 时不记写记录，也不多录
 * 命令。层级直接写设备的层级缓存（层级加 1），用完清回 0。 */
static void
case_record_reserved_output(void)
{
   struct d3d12_video_processor *proc = &g_procs[0];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   const struct d3d12_queue_submittable *sub =
      (const struct d3d12_queue_submittable *)rec_list_mem;
   static const char *const expected[] = {
      "cmd:update_buffer", "cmd:barrier", "cmd:bind_compute_shader",
      "cmd:dispatch", "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch",
      "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:barrier", "cmd:fill_buffer", "cmd:barrier",
   };
   const struct d3d12_fake_backend_cmd_call *rec;

   make_processor(0, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   /* 建出保留纹理：建立入口要层级不为 0，这里先写成层级 2。 */
   memset(&rec_res_out, 0, sizeof rec_res_out);
   InterlockedExchange(&dev.reserved_tier_cache,
                       (LONG)D3D12DDI_TILED_RESOURCES_TIER_2 + 1);
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(rec_reserved_output_create() == S_OK);
   /* 录制一侧读的纹理字段按假资源的面填上（保留资源建立入口不建图像）。 */
   rec_res_out.texture.image = (void *)(uintptr_t)1;
   rec_res_out.texture.format = DXGI_FORMAT_B8G8R8A8_UNORM;
   rec_res_out.texture.layout = D3D12_IMAGE_LAYOUT_LINEAR;
   rec_res_out.texture.subresource_count = 1;

   rec_begin();
   rec_mark();
   rec_frame(proc, &out, in, 1);
   check_cmd_sequence(expected, (unsigned)(sizeof expected / sizeof expected[0]));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sub->reserved_write_count == 1u &&
         sub->reserved_writes[0] == &rec_res_out);

   /* 清零的那一段：与写到输出的那一趟同一条命令缓冲，排在它之后；填的是零页的
    * 偏移 0、64 KiB、值 0。 */
   rec = rec_cmd_at(12);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "cmd:fill_buffer") == 0);
   if (rec != NULL) {
      const struct d3d12_fake_backend_cmd_call *dispatch = rec_cmd_at(9);

      CHECK(rec->cmdbuf != NULL);
      CHECK(dispatch != NULL && dispatch->cmdbuf == rec->cmdbuf);
      CHECK(rec->dst_buffer != NULL);
      CHECK(rec->offset == 0u && rec->size == 65536u && rec->value == 0u);
   }

   rec_frame(proc, &out, in, 1);
   CHECK(sub->reserved_write_count == 1u);
   CHECK(rec_cmd_count("cmd:fill_buffer") == 2u);
   rec_end();

   InterlockedExchange(&dev.reserved_tier_cache,
                       (LONG)D3D12DDI_TILED_RESOURCES_TIER_1 + 1);
   rec_begin();
   rec_mark();
   rec_frame(proc, &out, in, 1);
   CHECK(sub->reserved_write_count == 0u);
   CHECK(rec_cmd_count("cmd:fill_buffer") == 0u);
   CHECK(d3d12_fake_backend_cmd_call_count() - rec_cmd_mark == 11);
   rec_end();

   InterlockedExchange(&dev.reserved_tier_cache, 0);
   rec_reserved_output_destroy();
   d3d12_fake_backend_set_writable_mapping(0);
   memset(&rec_res_out, 0, sizeof rec_res_out);
}

/* ---- 0106 版处理列表入口的对照 ---------------------------------------------- */

/* pfnSetCommandListErrorCb 的调用记录：列表拒绝（3D 列表与视频列表）都经它把
 * 错误交给运行时。 */
struct rec_list_error {
   void *command_list;
   HRESULT hr;
};

static struct rec_list_error rec_list_errors[4];
static unsigned rec_list_error_count;

static VOID APIENTRY CALLBACK
rec_capture_set_command_list_error(D3D12DDI_HRTCOMMANDLIST hRTCommandList,
                                   HRESULT hr)
{
   if (rec_list_error_count <
       sizeof(rec_list_errors) / sizeof(rec_list_errors[0])) {
      rec_list_errors[rec_list_error_count].command_list =
         hRTCommandList.handle;
      rec_list_errors[rec_list_error_count].hr = hr;
   }
   rec_list_error_count++;
}

/* 一次录制的对照快照：参数块的字节、推常量的趟别与后端的调用段（起点下标与
 * 条数）。缓冲句柄、偏移与 GPU 地址是每次录制从命令池取的临时缓冲，两次不同，
 * 不记；参数块的内容另行逐字节比较。 */
struct rec_frame_snapshot {
   unsigned char params[REC_PARAMS_BYTES];
   uint64_t params_size;
   unsigned push_count;
   uint32_t push_passes[REC_PUSH_CALLS];
   int cmd_first;
   int cmd_count;
};

static void
rec_snapshot(struct rec_frame_snapshot *s)
{
   unsigned i;

   memcpy(s->params, rec_params, sizeof s->params);
   s->params_size = rec_params_size;
   s->push_count = rec_push_count;
   for (i = 0; i < rec_push_count && i < REC_PUSH_CALLS; ++i)
      s->push_passes[i] = rec_pushes[i].pass;
   s->cmd_first = rec_cmd_mark;
   s->cmd_count = d3d12_fake_backend_cmd_call_count() - rec_cmd_mark;
}

/* 两份快照是不是同一组命令：参数块逐字节、推常量的趟别次序、后端调用的名字与
 * 决定 GPU 命令的字段（派发组数、屏障掩码、更新与拷贝的长度与图案、着色的句柄）。 */
static void
rec_snapshot_compare(const struct rec_frame_snapshot *a,
                     const struct rec_frame_snapshot *b)
{
   unsigned i;

   CHECK(a->params_size == b->params_size);
   CHECK(a->params_size > 0u);
   CHECK(memcmp(a->params, b->params, (size_t)a->params_size) == 0);
   CHECK(a->push_count == b->push_count);
   for (i = 0; i < a->push_count && i < REC_PUSH_CALLS; ++i)
      CHECK(a->push_passes[i] == b->push_passes[i]);
   CHECK(a->cmd_count == b->cmd_count);
   for (i = 0; i < (unsigned)a->cmd_count; ++i) {
      const struct d3d12_fake_backend_cmd_call *ca =
         d3d12_fake_backend_cmd_call(a->cmd_first + (int)i);
      const struct d3d12_fake_backend_cmd_call *cb =
         d3d12_fake_backend_cmd_call(b->cmd_first + (int)i);

      CHECK(ca != NULL && cb != NULL);
      if (ca == NULL || cb == NULL)
         continue;
      CHECK(ca->name != NULL && cb->name != NULL &&
            strcmp(ca->name, cb->name) == 0);
      CHECK(ca->group[0] == cb->group[0] && ca->group[1] == cb->group[1] &&
            ca->group[2] == cb->group[2]);
      CHECK(ca->src_stages == cb->src_stages &&
            ca->src_access == cb->src_access &&
            ca->dst_stages == cb->dst_stages &&
            ca->dst_access == cb->dst_access);
      CHECK(ca->offset == cb->offset && ca->size == cb->size &&
            ca->value == cb->value);
      CHECK(ca->dst_offset == cb->dst_offset &&
            ca->src_offset == cb->src_offset);
      /* 绑着色器交的是内部着色器的句柄，两次相同；更新缓冲交的 CPU 指针是各次
       * 录制的栈地址，不比。 */
      if (ca->name != NULL && strcmp(ca->name, "cmd:bind_compute_shader") == 0)
         CHECK(ca->data == cb->data);
   }
}

/* 一组输入与输出资源：1920×1080 的 NV12 输入、1280×720 的 B8G8R8A8 输出（探针
 * -vproc 那一组），处理器描述与它们同格式。 */
static void
record_pair_1080p(struct d3d12_video_processor **proc,
                  D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
                  D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in)
{
   *proc = &g_procs[0];
   make_processor(0, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 1920, 1080, 0x1000u);
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x2000u);
   frame_args(out, in, 1, 0, 0, 1920, 1080, 0, 0, 1280, 720, 0, 0, 1280, 720,
              0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out->OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;
}

/* 0106 版的每帧参数：0043 版的字段原样复制，表尾的 LUTMode 缺省（全 0）。 */
static void
frame_args_0106(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 *out,
                const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in)
{
   memset(out, 0, sizeof *out);
   memcpy(out, in, sizeof(*in));
}

/* 同一帧经 0094 基表入口与 0106 版入口：录下的命令与参数块逐字节相同。 */
static void
case_record_0106_same(void)
{
   struct d3d12_video_processor *proc;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 in6[1];
   D3D12DDI_HVIDEOPROCESSOR_0020 h;
   struct rec_frame_snapshot base, new;

   record_pair_1080p(&proc, &out, in);
   frame_args_0106(in6, in);
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = proc;

   /* 基表入口（0094）：1920×1080 NV12 → 1280×720 B8G8R8A8。 */
   rec_begin();
   sink_reset();
   rec_capture_reset();
   rec_mark();
   rec_process_table.pfnProcessFrame(rec_list_handle(), h, &out, in, 1);
   rec_snapshot(&base);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   rec_end();

   /* 0106 版入口：同一帧，参数由 0043 版复制而来。 */
   rec_begin();
   sink_reset();
   rec_capture_reset();
   rec_mark();
   d3d12_ddi_0106_pfnProcessFrame(rec_list_handle(), h, &out, in6, 1);
   rec_snapshot(&new);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   rec_end();

   rec_snapshot_compare(&base, &new);

   /* 一条 1920×1080 的 NV12 输入、1280×720 的输出：命令不止一条，参数块非空。 */
   CHECK(base.cmd_count >= 11);
   CHECK(base.params_size >= sizeof(struct d3d12_video_vp_layer_params) +
                               sizeof(struct d3d12_video_vp_output_params));
   CHECK(base.push_count > 0u);
}

/* ---- 查找表一帧的录制 -------------------------------------------------------- */

/* 一张表的假资源：一维表宽 width、三维表三边 width（height 与 depth 给非立方的
 * 拒绝用例），只填录制一侧读的字段。 */
static void
fake_table_res(struct d3d12_resource *res, unsigned dimension, DXGI_FORMAT format,
               unsigned width, unsigned height, unsigned depth, uint64_t address)
{
   memset(res, 0, sizeof *res);
   res->type = (D3D12DDI_RESOURCE_TYPE)dimension;
   res->texture.image = (void *)(uintptr_t)1;
   res->texture.format = format;
   res->texture.subresource_count = 1u;
   res->desc.ResourceType = (D3D12DDI_RESOURCE_TYPE)dimension;
   res->desc.Format = format;
   res->desc.Width = width;
   res->desc.Height = height;
   res->desc.MipLevels = 1;
   res->desc.DepthOrArraySize = depth;
   res->address = address;
   res->size = 64u * 1024u * 1024u;
}

/* 建处理器时存下的查找表配置（_0106 建参存下的一份与它同形）。 */
static void
make_lut_config(unsigned slot, unsigned stream, unsigned fmt1d, unsigned fmt3d,
                unsigned cs3d, unsigned chroma_in, unsigned interp, unsigned dim)
{
   struct d3d12_video_lut_config_view *lut = &g_procs[slot].lut[stream];

   memset(lut, 0, sizeof *lut);
   lut->ConfigFlags = D3D12_VIDEO_LUT_CONFIG_ENABLE;
   lut->UpsampledChromaInput = chroma_in;
   lut->Format1DLUT = fmt1d;
   lut->Format3DLUT = fmt3d;
   lut->ColorSpace3DLUTOutput = cs3d;
   lut->Interpolation3DLUT = interp;
   lut->Dimension3DLUT = dim;
}

/* 一帧的 LUTMode：配置取建处理器时的那一份，三张表的句柄与子资源按参数给（空
 * 指针表示不给）。 */
static void
lut_mode_fill(D3D12DDI_VIDEO_PROCESS_TRANSFORM_LUT_0111_0 *mode,
              const struct d3d12_video_lut_config_view *cfg,
              struct d3d12_resource *table1d, UINT sub1d,
              struct d3d12_resource *spacing, UINT sub_spacing,
              struct d3d12_resource *table3d)
{
   memset(mode, 0, sizeof *mode);
   mode->Configuration.ConfigFlags =
      (D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAGS_0111_0)
         cfg->ConfigFlags;
   mode->Configuration.UpsampledChromaInput =
      (DXGI_COLOR_SPACE_TYPE)cfg->UpsampledChromaInput;
   mode->Configuration.Format1DLUT = (DXGI_FORMAT)cfg->Format1DLUT;
   mode->Configuration.Format3DLUT = (DXGI_FORMAT)cfg->Format3DLUT;
   mode->Configuration.ColorSpace3DLUTOutput =
      (DXGI_COLOR_SPACE_TYPE)cfg->ColorSpace3DLUTOutput;
   mode->Configuration.Interpolation3DLUT =
      (D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106)
         cfg->Interpolation3DLUT;
   mode->Configuration.Dimension3DLUT =
      (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106)cfg->Dimension3DLUT;
   if (table1d != NULL)
      mode->hDrv1DLUTtransform.pDrvPrivate = (void *)table1d;
   mode->Subresource1DLUT = sub1d;
   if (spacing != NULL)
      mode->hDrv1DLUTInputSpacing.pDrvPrivate = (void *)spacing;
   mode->Subresource1DLUTInputSpacing = sub_spacing;
   if (table3d != NULL)
      mode->hDrv3DLUTTransform.pDrvPrivate = (void *)table3d;
}

/* 一帧的 CSC 取单位阵（规范允许应用用它作缺省值）。 */
static void
lut_csc_identity(D3D12DDI_VIDEO_PROCESS_TRANSFORM_LUT_0111_0 *mode)
{
   memset(mode->pCSCMatrix, 0, sizeof mode->pCSCMatrix);
   mode->pCSCMatrix[0][0] = 1.0f;
   mode->pCSCMatrix[1][1] = 1.0f;
   mode->pCSCMatrix[2][2] = 1.0f;
}

/* 一路 R10G10B10A2 CUSTOM 64×64 → R8G8B8A8 的查找表一帧：资源、参数与处理器都
 * 按本组用到的取值填。table3d_n 是三维表的边长（拒绝用例给 33）。 */
struct lut_case {
   struct d3d12_video_processor *proc;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 in6[1];
   D3D12DDI_HVIDEOPROCESSOR_0020 h;
   struct d3d12_resource in_res;
   struct d3d12_resource out_res;
   struct d3d12_resource table1d;
   struct d3d12_resource table3d;
   struct d3d12_resource spacing;
};

static void
lut_case_setup(struct lut_case *c, unsigned slot, unsigned table3d_n,
               int with_spacing)
{
   c->proc = &g_procs[slot];
   make_processor(slot, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                  DXGI_FMT_TEST_R10G10B10A2_UNORM, DXGI_CS_TEST_CUSTOM, 64, 64);
   make_lut_config(slot, 0, DXGI_FMT_TEST_R10G10B10A2_UNORM,
                   DXGI_FMT_TEST_R16G16B16A16_FLOAT,
                   DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                   DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                   D3D12_VIDEO_LUT_MODE_TRILINEAR, D3D12_VIDEO_LUT_DIMENSION_17);
   fake_rgb_res(&c->in_res, DXGI_FORMAT_R10G10B10A2_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x1000u);
   fake_rgb_res(&c->out_res, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x2000u);
   fake_table_res(&c->table1d, D3D12DDI_RT_TEXTURE1D,
                  DXGI_FORMAT_R10G10B10A2_UNORM, 1024, 1, 1, 0x3000u);
   fake_table_res(&c->table3d, D3D12DDI_RT_TEXTURE3D,
                  DXGI_FORMAT_R16G16B16A16_FLOAT, table3d_n, table3d_n,
                  table3d_n, 0x4000u);
   memset(&c->spacing, 0, sizeof c->spacing);
   if (with_spacing)
      fake_table_res(&c->spacing, D3D12DDI_RT_TEXTURE1D, DXGI_FORMAT_R16_FLOAT,
                     1024, 1, 1, 0x5000u);

   frame_args(&c->out, c->in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   c->in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &c->in_res;
   c->out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &c->out_res;
   frame_args_0106(c->in6, c->in);
   lut_mode_fill(&c->in6[0].LUTMode, &c->proc->lut[0], &c->table1d, 0u,
                 with_spacing ? &c->spacing : NULL, 0u, &c->table3d);
   lut_csc_identity(&c->in6[0].LUTMode);

   memset(&c->h, 0, sizeof c->h);
   c->h.pDrvPrivate = c->proc;
}

/* 一路 NV12 CUSTOM 64×64 → R8G8B8A8 的查找表一帧：三维表的输出空间与上采样的
 * 取样位置都是 BT.709 有限范围（枚举 8）。 */
static void
lut_case_setup_nv12(struct lut_case *c, unsigned slot)
{
   c->proc = &g_procs[slot];
   make_processor(slot, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_CUSTOM, 64, 64);
   make_lut_config(slot, 0, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                   DXGI_FMT_TEST_R16G16B16A16_FLOAT,
                   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                   D3D12_VIDEO_LUT_MODE_TRILINEAR, D3D12_VIDEO_LUT_DIMENSION_17);
   fake_video_res(&c->in_res, DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   fake_rgb_res(&c->out_res, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x2000u);
   fake_table_res(&c->table1d, D3D12DDI_RT_TEXTURE1D,
                  DXGI_FORMAT_R8G8B8A8_UNORM, 1024, 1, 1, 0x3000u);
   fake_table_res(&c->table3d, D3D12DDI_RT_TEXTURE3D,
                  DXGI_FORMAT_R16G16B16A16_FLOAT, 17, 17, 17, 0x4000u);
   memset(&c->spacing, 0, sizeof c->spacing);

   frame_args(&c->out, c->in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   c->in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &c->in_res;
   c->out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &c->out_res;
   frame_args_0106(c->in6, c->in);
   lut_mode_fill(&c->in6[0].LUTMode, &c->proc->lut[0], &c->table1d, 0u, NULL, 0u,
                 &c->table3d);
   lut_csc_identity(&c->in6[0].LUTMode);

   memset(&c->h, 0, sizeof c->h);
   c->h.pDrvPrivate = c->proc;
}

/* 一帧经 0106 入口录进处理列表。 */
static void
lut_case_record(struct lut_case *c)
{
   d3d12_ddi_0106_pfnProcessFrame(rec_list_handle(), c->h, &c->out, c->in6, 1);
}

/* 一路 R10G10B10A2 CUSTOM 64×64 → R8G8B8A8：一维表 1024 项 R10G10B10A2、三维表
 * 17³ RGBA16F、三线性。两次拷入（行距 4096 与 256）、一条暂存屏障、层参数块的
 * lut_params 非 0、查找表参数块的字段。 */
static void
case_lut_record(void)
{
   struct lut_case c;
   const struct d3d12_fake_backend_draw_call *copy;
   const struct d3d12_video_vp_layer_params *layer;
   const struct d3d12_video_vp_output_params *output;
   const struct d3d12_video_vp_lut_params *lut;

   lut_case_setup(&c, 0, 17, 0);
   rec_begin();
   sink_reset();
   rec_capture_reset();
   rec_mark();
   lut_case_record(&c);

   /* 一维表一行（宽 1024、行距 4096、层高 0）；三维表一整块（17³、行距 256、
    * 层高 17）。 */
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 2);
   CHECK(rec_draw_count("draw:copy_buffer_to_image") == 0);
   copy = rec_draw_at(0);
   CHECK(copy != NULL && copy->copy_region_count == 1u);
   CHECK(copy->copy_regions[0].extent[0] == 1024u);
   CHECK(copy->copy_regions[0].extent[1] == 1u);
   CHECK(copy->copy_regions[0].extent[2] == 1u);
   CHECK(copy->copy_regions[0].row_length == 1024u);
   CHECK(copy->copy_regions[0].image_height == 0u);
   copy = rec_draw_at(1);
   CHECK(copy != NULL && copy->copy_region_count == 1u);
   CHECK(copy->copy_regions[0].extent[0] == 17u);
   CHECK(copy->copy_regions[0].extent[1] == 17u);
   CHECK(copy->copy_regions[0].extent[2] == 17u);
   CHECK(copy->copy_regions[0].row_length == 32u);
   CHECK(copy->copy_regions[0].image_height == 17u);

   /* 参数块：层、输出、查找表三块，查找表块接在输出块之后。 */
   CHECK(rec_params_size ==
         sizeof(struct d3d12_video_vp_layer_params) +
            sizeof(struct d3d12_video_vp_output_params) +
            sizeof(struct d3d12_video_vp_lut_params));
   layer = (const struct d3d12_video_vp_layer_params *)(const void *)rec_params;
   output = (const struct d3d12_video_vp_output_params *)(const void *)
               (rec_params + sizeof *layer);
   lut = (const struct d3d12_video_vp_lut_params *)(const void *)
            (rec_params + sizeof *layer + sizeof *output);
   CHECK(layer->lut_params != 0u);
   CHECK(lut->enable == 1u);
   CHECK(lut->in_map == 0u);
   CHECK(lut->out_yuv == 0u);
   CHECK(lut->interp == (uint32_t)D3D12_VIDEO_LUT_MODE_TRILINEAR);
   CHECK(lut->csc[0] == 1.0f && lut->csc[5] == 1.0f && lut->csc[10] == 1.0f);
   CHECK(lut->lut1d_fmt == (uint32_t)D3D12_VIDEO_VP_FMT_R10G10B10A2);
   CHECK(lut->lut1d_size == 1024u);
   CHECK(lut->lut1d_addr != 0u);
   CHECK(lut->spacing_addr == 0u);
   CHECK(lut->lut3d_fmt == (uint32_t)D3D12_VIDEO_VP_FMT_R16G16B16A16_FLOAT);
   CHECK(lut->lut3d_n == 17u);
   CHECK(lut->lut3d_addr != 0u);
   CHECK(lut->lut3d_row_pitch == 256u);
   CHECK(lut->lut3d_slice_pitch == 4352u);

   /* 一次暂存屏障，加原来的参数块、背景、层、输出四条。 */
   CHECK(rec_cmd_count("cmd:barrier") == 5);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_contains("video: ProcessFrame lut in=8 fmt1d=8 fmt3d=9 n=17 "
                       "interp=tri spacing=0 cs3d=0"));
   rec_end();
}

/* 同上加间隔曲线：三次拷入，查找表参数块的 spacing_addr 非 0。 */
static void
case_lut_spacing(void)
{
   struct lut_case c;
   const struct d3d12_video_vp_layer_params *layer;
   const struct d3d12_video_vp_lut_params *lut;

   lut_case_setup(&c, 1, 17, 1);
   rec_begin();
   sink_reset();
   rec_capture_reset();
   rec_mark();
   lut_case_record(&c);
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 3);

   layer = (const struct d3d12_video_vp_layer_params *)(const void *)rec_params;
   lut = (const struct d3d12_video_vp_lut_params *)(const void *)
            (rec_params + sizeof *layer +
             sizeof(struct d3d12_video_vp_output_params));
   CHECK(layer->lut_params != 0u);
   CHECK(lut->spacing_addr != 0u);
   CHECK(sink_contains("spacing=1 cs3d=0"));
   rec_end();
}

/* NV12 CUSTOM 一路、三维表的输出空间是 YCbCr（BT.709 有限范围）、上采样的取样
 * 位置同侧。换算一侧：解码半、色度取样偏移与原色换算与 NV12 BT.709 普通一路
 * （不开查找表）相同。录制一侧：同一帧经 0106 入口录进处理列表，从录下的查找表
 * 参数块核对 in_map 与 out_yuv 都是 1。 */
static void
case_lut_nv12(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer_lut[1];
   struct d3d12_video_vp_layer_params layer_plain[1];
   struct d3d12_video_vp_output_params output_lut;
   struct d3d12_video_vp_output_params output_plain;
   struct d3d12_video_vp_plan plan;
   struct d3d12_video_vp_lut_frame lut[1];
   const struct d3d12_video_vp_layer_params *rec_layer;
   const struct d3d12_video_vp_lut_params *rec_lut;
   struct lut_case c;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 256, 64, 64, 64.0f);

   /* 走复合级的一路。 */
   make_processor(2, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_CUSTOM, 64, 64);
   make_lut_config(2, 0, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                   DXGI_FMT_TEST_R16G16B16A16_FLOAT,
                   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                   D3D12_VIDEO_LUT_MODE_TRILINEAR, D3D12_VIDEO_LUT_DIMENSION_17);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   lut[0].enabled = 1u;
   lut[0].color_space_out = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709;
   lut[0].format_3d = DXGI_FMT_TEST_R16G16B16A16_FLOAT;
   lut[0].upsampled_chroma = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709;
   CHECK(build_one_lut(2, &out, in, 1, lut, planes, layer_lut, &output_lut,
                       &plan) == 1);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_OK);

   /* 普通的一路：NV12 配 BT.709 有限范围的颜色空间，不带查找表。 */
   make_processor(3, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   CHECK(build_one(3, &out, in, 1, planes, layer_plain, &output_plain, &plan) ==
         1);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_OK);

   /* 解码半、色度取样偏移与原色换算都相同。 */
   CHECK(memcmp(layer_lut[0].decode, layer_plain[0].decode,
                sizeof layer_plain[0].decode) == 0);
   CHECK(layer_lut[0].du == layer_plain[0].du);
   CHECK(layer_lut[0].dv == layer_plain[0].dv);
   CHECK(layer_lut[0].tone == layer_plain[0].tone);
   CHECK(memcmp(layer_lut[0].primaries, layer_plain[0].primaries,
                sizeof layer_plain[0].primaries) == 0);
   CHECK(memcmp(layer_lut[0].encode, layer_plain[0].encode,
                sizeof layer_plain[0].encode) == 0);

   /* 同一帧经 0106 入口录制：查找表参数块接在输出参数块之后，NV12 输入的 in_map
    * 与 YCbCr 输出空间的 out_yuv 都是 1。 */
   lut_case_setup_nv12(&c, 2);
   rec_begin();
   sink_reset();
   rec_capture_reset();
   rec_mark();
   lut_case_record(&c);
   CHECK(rec_params_size ==
         sizeof(struct d3d12_video_vp_layer_params) +
            sizeof(struct d3d12_video_vp_output_params) +
            sizeof(struct d3d12_video_vp_lut_params));
   rec_layer =
      (const struct d3d12_video_vp_layer_params *)(const void *)rec_params;
   rec_lut = (const struct d3d12_video_vp_lut_params *)(const void *)
                (rec_params + sizeof *rec_layer +
                 sizeof(struct d3d12_video_vp_output_params));
   CHECK(rec_layer->lut_params != 0u);
   CHECK(rec_lut->enable == 1u);
   CHECK(rec_lut->in_map == 1u);
   CHECK(rec_lut->out_yuv == 1u);
   CHECK(rec_lut->lut3d_n == 17u);
   CHECK(rec_lut->lut1d_addr != 0u);
   CHECK(rec_lut->lut3d_addr != 0u);
   CHECK(sink_contains("video: ProcessFrame lut in=1 fmt1d=5 fmt3d=9 n=17 "
                       "interp=tri spacing=0 cs3d=8"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   rec_end();
}

/* NV12 CUSTOM 一路、三维表的输出空间是 RGB 全范围 BT.709、三维表 R8G8B8A8。
 * 复合级之后的值已是 RGB，解码半按 (R8G8B8A8, RGB 全范围) 构造：与 R8G8B8A8
 * 配 RGB 全范围的普通一路相同（单位阵），不得按 NV12 核类型、退回 NV12 缺省的
 * YCbCr 解码，也不写类型不符的一行。规范：复合级之后的空间由
 * ColorSpace3DLUTOutput 定义（D3D12_Video_Processing_LUT.md 第 22 行）。
 * 开发板实测输入（探针 vlut_yuv）：processor in=103/CUSTOM out=28/0 tables=28/28
 * cs3d=0 upsampled=8 dimension=0；读数 (205, 229, 76)，期望 (192, 64, 128)。 */
static void
case_lut_nv12_rgb_out(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer_lut[1];
   struct d3d12_video_vp_layer_params layer_plain[1];
   struct d3d12_video_vp_output_params output_lut;
   struct d3d12_video_vp_output_params output_plain;
   struct d3d12_video_vp_plan plan;
   struct d3d12_video_vp_lut_frame lut[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 256, 64, 64, 64.0f);

   make_processor(2, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_CUSTOM, 64, 64);
   make_lut_config(2, 0, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                   DXGI_FMT_TEST_R8G8B8A8_UNORM,
                   DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                   D3D12_VIDEO_LUT_MODE_TRILINEAR, D3D12_VIDEO_LUT_DIMENSION_17);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   memset(lut, 0, sizeof lut);
   lut[0].enabled = 1u;
   lut[0].color_space_out = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
   lut[0].format_3d = DXGI_FMT_TEST_R8G8B8A8_UNORM;
   lut[0].upsampled_chroma = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709;
   sink_reset();
   CHECK(build_one_lut(2, &out, in, 1, lut, planes, layer_lut, &output_lut,
                       &plan) == 1);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_OK);
   CHECK(!sink_contains("not-applied field=color-space"));

   /* 普通的一路：R8G8B8A8 配 RGB 全范围 BT.709，不带查找表。 */
   make_processor(3, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                  DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 64, 64);
   CHECK(build_one(3, &out, in, 1, planes, layer_plain, &output_plain, &plan) ==
         1);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_OK);
   CHECK(memcmp(layer_lut[0].decode, layer_plain[0].decode,
                sizeof layer_plain[0].decode) == 0);
   CHECK(layer_lut[0].tone == layer_plain[0].tone);
   CHECK(memcmp(layer_lut[0].encode, layer_plain[0].encode,
                sizeof layer_plain[0].encode) == 0);
   /* 单位阵：(192, 64, 128)/255 经解码半与编码半不变。 */
   {
      unsigned r, k;

      for (r = 0; r < 3u; ++r)
         for (k = 0; k < 4u; ++k)
            CHECK(layer_lut[0].decode[r * 4u + k] == (k == r ? 1.0f : 0.0f));
   }
}

/* R8G8B8A8 CUSTOM 一路、三维表的输出空间是 BT.709 有限范围 YCbCr、三维表
 * R8G8B8A8。复合级之后的值是 YCbCr（输出映射已按 Y = B、U = G、V = R 排回），
 * 解码半按 (AYUV, YCbCr BT.709 有限范围) 构造：与 AYUV 配同一空间的普通一路
 * 相同，不按 R8G8B8A8 核类型退回 RGB 全范围（单位阵），也不写类型不符的一行。 */
static void
case_lut_rgb_yuv_out(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer_lut[1];
   struct d3d12_video_vp_layer_params layer_plain[1];
   struct d3d12_video_vp_output_params output_lut;
   struct d3d12_video_vp_output_params output_plain;
   struct d3d12_video_vp_plan plan;
   struct d3d12_video_vp_lut_frame lut[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 256, 64, 64, 64.0f);
   planes[1].plane[0] = plane_of(0x3000, 256, 64, 64, 64.0f);

   make_processor(2, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                  DXGI_FMT_TEST_R8G8B8A8_UNORM, DXGI_CS_TEST_CUSTOM, 64, 64);
   make_lut_config(2, 0, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                   DXGI_FMT_TEST_R8G8B8A8_UNORM,
                   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
                   DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                   D3D12_VIDEO_LUT_MODE_TRILINEAR, D3D12_VIDEO_LUT_DIMENSION_17);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   memset(lut, 0, sizeof lut);
   lut[0].enabled = 1u;
   lut[0].color_space_out = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709;
   lut[0].format_3d = DXGI_FMT_TEST_R8G8B8A8_UNORM;
   lut[0].upsampled_chroma = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
   sink_reset();
   CHECK(build_one_lut(2, &out, in, 1, lut, planes, layer_lut, &output_lut,
                       &plan) == 1);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_OK);
   CHECK(!sink_contains("not-applied field=color-space"));

   /* 普通的一路：AYUV 配 BT.709 有限范围 YCbCr，不带查找表。 */
   make_processor(3, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_AYUV,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   CHECK(build_one(3, &out, in, 1, planes, layer_plain, &output_plain, &plan) ==
         1);
   CHECK(plan.status == D3D12_VIDEO_VP_BUILD_OK);
   CHECK(memcmp(layer_lut[0].decode, layer_plain[0].decode,
                sizeof layer_plain[0].decode) == 0);
   CHECK(layer_lut[0].tone == layer_plain[0].tone);
   /* 不是单位阵：Y 一列的系数是 255/219。 */
   CHECK(layer_lut[0].decode[0] != 1.0f);
}

/* 拒绝：配置与建处理器时不同（lut-config）、三维表边长与配置的维度不同
 * （lut-3d value=33）、一维表为空（lut-1d）、一维表宽不是 1024（lut-1d-width）、
 * 间隔曲线的格式不是 R16_FLOAT（lut-spacing）、子资源不是平面 0、mip 0、层 0
 * （lut-subresource）。每次都没有录下命令、列表进入出错态并经
 * pfnSetCommandListErrorCb 把 E_INVALIDARG 交给运行时。 */
static void
case_lut_rejects(void)
{
   static const struct {
      const char *field;
      const char *value;
   } expects[] = {
      {"lut-config", "Dimension3DLUT=1 described=0"},
      {"lut-3d", "value=33"},
      {"lut-1d", "hDrv1DLUTtransform=0"},
      {"lut-1d-width", "value=512"},
      {"lut-spacing", "format=24"},
      {"lut-subresource", "1d=1"},
   };
   struct lut_case c;
   unsigned k;
   unsigned table3d_n;

   dev.um_callbacks.pfnSetCommandListErrorCb =
      rec_capture_set_command_list_error;

   for (k = 0; k < sizeof expects / sizeof expects[0]; ++k) {
      table3d_n = 17u;
      lut_case_setup(&c, 4, table3d_n, 0);
      switch (k) {
      case 0:
         /* 帧里的维度码与建处理器时的 17³ 不同。 */
         c.in6[0].LUTMode.Configuration.Dimension3DLUT =
            (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106)
               D3D12_VIDEO_LUT_DIMENSION_33;
         break;
      case 1:
         /* 三维表是 33³，配置的维度仍是 17³。 */
         fake_table_res(&c.table3d, D3D12DDI_RT_TEXTURE3D,
                        DXGI_FORMAT_R16G16B16A16_FLOAT, 33, 33, 33, 0x4000u);
         c.in6[0].LUTMode.hDrv3DLUTTransform.pDrvPrivate = (void *)&c.table3d;
         break;
      case 2:
         c.in6[0].LUTMode.hDrv1DLUTtransform.pDrvPrivate = NULL;
         break;
      case 3:
         fake_table_res(&c.table1d, D3D12DDI_RT_TEXTURE1D,
                        DXGI_FORMAT_R10G10B10A2_UNORM, 512, 1, 1, 0x3000u);
         c.in6[0].LUTMode.hDrv1DLUTtransform.pDrvPrivate = (void *)&c.table1d;
         break;
      case 4:
         /* 间隔曲线给成 10 位 RGB 的一维表：格式不是 R16_FLOAT。 */
         fake_table_res(&c.spacing, D3D12DDI_RT_TEXTURE1D,
                        DXGI_FORMAT_R10G10B10A2_UNORM, 1024, 1, 1, 0x5000u);
         c.in6[0].LUTMode.hDrv1DLUTInputSpacing.pDrvPrivate = (void *)&c.spacing;
         break;
      default:
         c.in6[0].LUTMode.Subresource1DLUT = 1u;
         break;
      }

      rec_list_error_count = 0u;
      rec_begin();
      sink_reset();
      rec_capture_reset();
      rec_mark();
      lut_case_record(&c);
      CHECK(rec_step_count() == 0u);
      CHECK(rec_cmd_mark == d3d12_fake_backend_cmd_call_count());
      CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
            D3D12_CMD_LIST_STATE_ERROR);
      CHECK(sink_contains(expects[k].field));
      CHECK(sink_contains(expects[k].value));
      CHECK(rec_list_error_count == 1u);
      CHECK(rec_list_errors[0].hr == E_INVALIDARG);
      CHECK(rec_list_errors[0].command_list == &rt);
      rec_end();
   }

   dev.um_callbacks.pfnSetCommandListErrorCb = NULL;
}

/* 单测 2：输出非线性（u-interleaved）：末尾多一次拷回（区域是目标矩形）与
 * 它前面的屏障。 */
static void
case_record_staged_output(void)
{
   struct d3d12_video_processor *proc = &g_procs[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   static const char *const expected[] = {
      "cmd:update_buffer", "cmd:barrier", "cmd:bind_compute_shader",
      "cmd:dispatch", "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch",
      "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
   };
   const struct d3d12_fake_backend_draw_call *draw;

   make_processor(1, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 0x2000u);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(proc, &out, in, 1);
   check_cmd_sequence(expected, (unsigned)(sizeof expected / sizeof expected[0]));
   CHECK(rec_draw_count("draw:copy_buffer_to_image") == 1);
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 0);
   draw = rec_draw_last("draw:copy_buffer_to_image");
   CHECK(draw != NULL && draw->copy_region_count == 1u);
   CHECK(draw != NULL && draw->copy_regions[0].extent[0] == 64u &&
         draw->copy_regions[0].extent[1] == 64u);
   CHECK(draw != NULL && draw->copy_regions[0].offset[0] == 0 &&
         draw->copy_regions[0].offset[1] == 0);
   /* 拷回是这一帧的最后一条调用：紧接在输出一趟之后的屏障之后。 */
   CHECK(rec_step_last("draw:copy_buffer_to_image") ==
         (int)rec_step_count() - 1);
   CHECK(strcmp(rec_step_at(rec_step_count() - 2u), "cmd:barrier") == 0);
   CHECK(sink_contains("staged_out=1"));
   rec_end();
}

/* 单测 3：两路（NV12 线性、B8G8R8A8 非线性）→ NV12。开头一次拷入，两次层
 * 派发，输出亮度与色度两趟（组数按 1920×1080：(240,135)、(120,68)）。 */
static void
case_record_two_streams(void)
{
   struct d3d12_video_processor *proc = &g_procs[2];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[2];
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 desc[2];
   static const char *const expected[] = {
      "cmd:barrier", "cmd:update_buffer", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:bind_compute_shader",
      "cmd:dispatch", "cmd:barrier",
   };
   const struct d3d12_fake_backend_cmd_call *rec;
   const struct d3d12_fake_backend_draw_call *draw;

   make_processor(2, 2, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   stream_desc(&desc[1], DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 1920u, 1080u);
   proc->streams[1] = desc[1];
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 1920, 1080, 0x1000u);
   fake_rgb_res(&rec_res_in[1], DXGI_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 0x3000u);
   fake_video_res(&rec_res_out, DXGI_FORMAT_NV12, 1920, 1080, 0x2000u);
   frame_args(&out, in, 2, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920, 1080,
              0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   in[1].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[1];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(proc, &out, in, 2);
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 1);
   draw = rec_draw_last("draw:copy_image_to_buffer");
   CHECK(draw != NULL && draw->copy_regions[0].extent[0] == 1920u &&
         draw->copy_regions[0].extent[1] == 1080u);
   check_cmd_sequence(expected, (unsigned)(sizeof expected / sizeof expected[0]));

   rec = rec_cmd_at(4);
   CHECK(rec != NULL && rec->group[0] == 240u && rec->group[1] == 135u);
   rec = rec_cmd_at(7);
   CHECK(rec != NULL && rec->group[0] == 240u && rec->group[1] == 135u);
   rec = rec_cmd_at(10);
   CHECK(rec != NULL && rec->group[0] == 240u && rec->group[1] == 135u);
   rec = rec_cmd_at(13);
   CHECK(rec != NULL && rec->group[0] == 240u && rec->group[1] == 135u);
   rec = rec_cmd_at(15);
   CHECK(rec != NULL && rec->group[0] == 120u && rec->group[1] == 68u);
   /* 非线性输入的拷贝相对次序：拷入在参数块更新与背景派发之前，屏障紧跟拷入
    * 之后；输出是线性 NV12，没有拷回。 */
   {
      int copy = rec_step_first("draw:copy_image_to_buffer");

      CHECK(copy >= 0);
      CHECK(rec_step_first("cmd:update_buffer") > copy);
      CHECK(rec_step_first("cmd:dispatch") > copy);
      CHECK(strcmp(rec_step_at((unsigned)(copy + 1)), "cmd:barrier") == 0);
      CHECK(rec_step_first("draw:copy_buffer_to_image") == -1);
   }
   CHECK(sink_contains("staged_in=1 staged_out=0"));
   rec_end();
}

/* 单测 4：输出 NV12、目标矩形 (1,1)–(17,17)（原点为奇数）：色度一趟按输出的
 * 原点取奇数值算组数；原点取 0 折半时只有 (1,1)。 */
static void
case_record_chroma_groups(void)
{
   struct d3d12_video_processor *proc = &g_procs[12];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   static const char *const expected[] = {
      "cmd:update_buffer", "cmd:barrier", "cmd:bind_compute_shader",
      "cmd:dispatch", "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch",
      "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
   };
   uint32_t groups_x = 0u;
   uint32_t groups_y = 0u;
   const struct d3d12_fake_backend_cmd_call *rec;

   /* 组数的算式本身：原点 1 时 16 宽高覆盖 9 个色度样本，(2,2)；原点 0 时
    * 只有 8 个样本，(1,1)。 */
   d3d12_video_vp_chroma_groups(16u, 16u, 1u, 1u, &groups_x, &groups_y);
   CHECK(groups_x == 2u && groups_y == 2u);
   d3d12_video_vp_chroma_groups(16u, 16u, 0u, 0u, &groups_x, &groups_y);
   CHECK(groups_x == 1u && groups_y == 1u);

   make_processor(12, 1, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   fake_video_res(&rec_res_out, DXGI_FORMAT_NV12, 64, 64, 0x2000u);
   frame_args(&out, in, 1, 0, 0, 64, 64, 1, 1, 17, 17, 1, 1, 17, 17, 0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(proc, &out, in, 1);
   check_cmd_sequence(expected, (unsigned)(sizeof expected / sizeof expected[0]));
   /* 色度一趟是第 12 条命令（亮度之后、末尾屏障之前），组数就是 (2,2)：录制
    * 入口把输出原点 1 交给了 d3d12_video_vp_chroma_groups。 */
   rec = rec_cmd_at(11);
   CHECK(rec != NULL && rec->group[0] == 2u && rec->group[1] == 2u);
   CHECK(sink_contains("target=16x16"));
   rec_end();
}

/* 单测 5：目标矩形完全在输出面外：没有任何后端调用，一行说明，不置出错。 */
static void
case_record_target_outside(void)
{
   struct d3d12_video_processor *proc = &g_procs[3];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   int commands;

   make_processor(3, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x2000u);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 1000, 0, 1100, 100, 0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(proc, &out, in, 1);
   commands = d3d12_fake_backend_cmd_call_count() - rec_cmd_mark;
   CHECK(commands == 0);
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 0);
   CHECK(sink_contains("not-applied field=target-rect"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   rec_end();
}

/* 单测 6：每帧核对的五种拒绝，短词依次 input-format、input-plane、orientation、
 * stereo、field-type；每行写该字段的实际取值。每一处不合都让列表进入出错态。 */
static void
case_record_rejects(void)
{
   struct d3d12_video_processor *proc = &g_procs[4];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[2];
   struct {
      const char *field;
      const char *value; /* 原因行里 field= 之后的整段取值与流号 */
      unsigned configure;
   } cases[5] = {
      { "input-format", "value=87 described=103 stream=0", 0 },
      { "input-plane", "value=subresource=1 stream=0", 1 },
      { "orientation", "value=2 stream=0", 2 },
      { "stereo", "value=present stream=0", 3 },
      { "field-type", "value=3 stream=0", 4 },
   };
   unsigned c;

   for (c = 0; c < 5u; ++c) {
      make_processor(4, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                     DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                     DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
      fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
      fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                   D3D12_IMAGE_LAYOUT_LINEAR, 0x2000u);
      frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
      in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
      out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

      switch (cases[c].configure) {
      case 0: /* 资源格式与该路描述的格式不同 */
         fake_rgb_res(&rec_res_in[0], DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                      D3D12_IMAGE_LAYOUT_LINEAR, 0x1000u);
         break;
      case 1: /* 子资源是平面 1 */
         in[0].InputStream[0].Subresource = 1u;
         break;
      case 2: /* 朝向 2，描述 EnableOrientation 为假 */
         in[0].Transform.Orientation =
            D3D12DDI_VIDEO_PROCESS_ORIENTATION_0020_CLOCKWISE_90;
         break;
      case 3: /* InputStream[1] 非空 */
         fake_rgb_res(&rec_res_in[1], DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                      D3D12_IMAGE_LAYOUT_LINEAR, 0x3000u);
         in[0].InputStream[1].hDrvInputTexture.pDrvPrivate = &rec_res_in[1];
         break;
      default: /* 场类型 3（未定值） */
         in[0].FieldType = (D3D12DDI_VIDEO_FIELD_TYPE_0020)3;
         break;
      }

      rec_begin();
      sink_reset();
      rec_frame(proc, &out, in, 1);
      CHECK(sink_contains("reject field="));
      CHECK(sink_contains(cases[c].field));
      CHECK(sink_contains(cases[c].value));
      CHECK(sink_contains("return E_INVALIDARG"));
      CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
            D3D12_CMD_LIST_STATE_ERROR);
      rec_end();
   }

   /* 同一原因只写第一次：短词相同、取值不同也只写一行，此后只计数。 */
   sink_reset();
   fake_rgb_res(&rec_res_in[0], DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x1000u);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   rec_begin();
   rec_frame(proc, &out, in, 1);
   rec_end();
   fake_rgb_res(&rec_res_in[0], DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x1000u);
   rec_begin();
   rec_frame(proc, &out, in, 1);
   rec_end();
   CHECK(sink_count("reject field=input-format") == 1);
   CHECK(sink_contains("value=87 described=103"));
}

/* 单测 7：同一张列表录两帧：两份参数块的临时缓冲偏移不同。 */
static void
case_record_twice(void)
{
   struct d3d12_video_processor *proc = &g_procs[5];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   unsigned i;
   int updates = 0;
   uint64_t first_offset = 0u;
   uint64_t second_offset = 0u;

   make_processor(5, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 32, 64);
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 32, 64, 0x1000u);
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 32, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x2000u);
   frame_args(&out, in, 1, 0, 0, 32, 64, 0, 0, 32, 64, 0, 0, 32, 64, 0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   rec_begin();
   rec_mark();
   rec_frame(proc, &out, in, 1);
   rec_frame(proc, &out, in, 1);
   for (i = 0u; i < 32u; ++i) {
      const struct d3d12_fake_backend_cmd_call *rec = rec_cmd_at(i);
      int n = d3d12_fake_backend_cmd_call_count();

      if (rec_cmd_mark + (int)i >= n)
         break;
      if (rec != NULL && rec->name != NULL &&
          strcmp(rec->name, "cmd:update_buffer") == 0) {
         if (updates == 0)
            first_offset = rec->offset;
         else if (updates == 1)
            second_offset = rec->offset;
         updates++;
      }
   }
   CHECK(updates == 2);
   CHECK(first_offset != second_offset);
   rec_end();
}

/* ---- 处理列表的谓词 -------------------------------------------------------- */

/* 谓词缓冲与解析结果：设谓词取偏移 8，缓冲 Width 256 覆盖这 8 字节；一帧两路
 * 输入共五次派发（背景、两路层、输出的亮度与色度），因此五对区间。 */
#define REC_PREDICATE_WIDTH 256u
#define REC_PREDICATE_RT_RESOURCE 0x40000741u
#define REC_PREDICATE_PAIRS 5u
/* 这一帧没有 meta 作业：五对区间的 cover_meta 都为假。 */
#define REC_PREDICATE_META_PAIRS 0u

/* 非线性输出的一帧：两路输入（一路线性、一路非线性）共四次派发（背景、两路
 * 层、输出），加非线性输出的拷回一次，因此五对区间。第 5 对（下标 4）是拷回，
 * 它经 PanVK 的 meta 作业，cover_meta 为真；其余四对是派发，为假。 */
#define REC_PREDICATE_STAGED_PAIRS 5u
#define REC_PREDICATE_STAGED_META_PAIRS (1u << 4u)

static uint64_t rec_pred_heap_mem[64];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t rec_pred_res_mem[96];

/* 一块谓词用的缓冲：堆与资源经设备核心表真实建出，假后端交给它一块缓冲，写法
 * 同 d3d12_cmd_predicate_test.c 的 create_buffer。 */
static HRESULT
rec_create_predicate_buffer(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(rec_pred_heap_mem, 0, sizeof rec_pred_heap_mem);
   memset(rec_pred_res_mem, 0, sizeof rec_pred_res_mem);

   memset(&heap_desc, 0, sizeof heap_desc);
   heap_desc.ByteSize = 65536u;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof resource_desc);
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = REC_PREDICATE_WIDTH;
   resource_desc.Height = 1;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_UNKNOWN;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof hHeap);
   memset(&hRTHeap, 0, sizeof hRTHeap);
   memset(&session, 0, sizeof session);
   memset(&hResource, 0, sizeof hResource);
   hHeap.pDrvPrivate = rec_pred_heap_mem;
   hRTHeap.handle = (void *)REC_PREDICATE_RT_RESOURCE;
   hResource.pDrvPrivate = rec_pred_res_mem;
   return rec_core_table.pfnCreateHeapAndResource(
      hdevice(), &heap_desc, hHeap, hRTHeap, &resource_desc, NULL, session,
      hResource);
}

static D3D12DDI_HRESOURCE
rec_predicate_resource(void)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = rec_pred_res_mem;
   return h;
}

/* 空句柄：清除谓词。 */
static D3D12DDI_HRESOURCE
rec_no_resource(void)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof h);
   return h;
}

static void
rec_destroy_predicate_buffer(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof hHeap);
   memset(&hResource, 0, sizeof hResource);
   hHeap.pDrvPrivate = rec_pred_heap_mem;
   hResource.pDrvPrivate = rec_pred_res_mem;
   rec_core_table.pfnDestroyHeapAndResource(hdevice(), hHeap, hResource);
}

/* mark 之后某个名字的命令条数。 */
static unsigned
rec_cmd_count(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   unsigned count = 0u;
   unsigned i;

   for (i = 0u; rec_cmd_mark + (int)i < n; ++i) {
      const struct d3d12_fake_backend_cmd_call *rec = rec_cmd_at(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

/* 去掉区间那一对 cmd_set_predicate 之后，命令名字序列与 names 逐条相同：核对
 * 派发本身与没有谓词时相同。 */
static void
check_unpredicated_sequence(const char *const *names, unsigned count)
{
   int n = d3d12_fake_backend_cmd_call_count();
   unsigned i = 0u;
   unsigned k;

   for (k = 0u; rec_cmd_mark + (int)k < n; ++k) {
      const struct d3d12_fake_backend_cmd_call *rec = rec_cmd_at(k);

      if (rec != NULL && rec->name != NULL &&
          strcmp(rec->name, "cmd:set_predicate") == 0)
         continue;
      if (i >= count) {
         fprintf(stderr, "FAIL command %u: extra %s\n", i,
                 rec != NULL && rec->name != NULL ? rec->name : "(null)");
         fails++;
         i++;
         continue;
      }
      if (rec == NULL || rec->name == NULL || strcmp(rec->name, names[i]) != 0) {
         fprintf(stderr, "FAIL command %u: got %s want %s\n", i,
                 rec != NULL && rec->name != NULL ? rec->name : "(null)",
                 names[i]);
         fails++;
      }
      i++;
   }
   CHECK(i == count);
}

/* 步骤表把命令、绑与绘制，以及首次用到时建图像、缓冲与映射的条目记在同一条次序
 * 上。核"去掉区间的命令序列与没有谓词时逐条相同"时只取前几类，并去掉区间那一对
 * cmd:set_predicate；首次用到才有的建条目不参与。 */
static int
rec_step_is_command(const char *name)
{
   return name != NULL &&
          (strncmp(name, "cmd:", 4) == 0 || strncmp(name, "bind:", 5) == 0 ||
           strncmp(name, "draw:", 4) == 0);
}

/* 收 mark 之后的命令序列，去掉 cmd:set_predicate，回条数。 */
static unsigned
rec_collect_steps(const char **out, unsigned max)
{
   unsigned count = 0u;
   unsigned k;

   for (k = 0u; k < rec_step_count(); ++k) {
      const char *name = rec_step_at(k);

      if (!rec_step_is_command(name) ||
          strcmp(name, "cmd:set_predicate") == 0)
         continue;
      if (count < max)
         out[count] = name;
      count++;
   }
   return count;
}

/* 两帧的命令序列逐条相同。 */
static void
check_step_sequences_match(const char *const *a, unsigned na,
                           const char *const *b, unsigned nb)
{
   unsigned i;

   CHECK(na == nb);
   for (i = 0u; i < na && i < nb; ++i) {
      if (strcmp(a[i], b[i]) != 0) {
         fprintf(stderr, "FAIL step %u: %s vs %s\n", i, a[i], b[i]);
         fails++;
      }
   }
}

/* 每一对区间的字段：偶数个（设上）的谓词缓冲与偏移是解析结果，cover_meta 按
 * meta_pairs 的第几位置真（第 k 对为真表示这一对罩住的是经 meta 作业录的命令，
 * 例如非线性输出的拷回；派发为假）；奇数个（清空）的缓冲为空。 */
static void
check_predicate_pairs(const struct d3d12_cmd_predicate_resolve *set,
                      unsigned pairs, unsigned meta_pairs)
{
   int n = d3d12_fake_backend_cmd_call_count();
   unsigned seen = 0u;
   unsigned k;

   for (k = 0u; rec_cmd_mark + (int)k < n; ++k) {
      const struct d3d12_fake_backend_cmd_call *rec = rec_cmd_at(k);

      if (rec == NULL || rec->name == NULL ||
          strcmp(rec->name, "cmd:set_predicate") != 0)
         continue;
      if ((seen & 1u) == 0u) {
         CHECK(rec->predicate_buffer == set->buffer);
         CHECK(rec->predicate_offset == set->offset);
         CHECK(rec->predicate_cover_meta ==
               (((meta_pairs >> (seen / 2u)) & 1u) != 0u));
      } else {
         CHECK(rec->predicate_buffer == NULL);
      }
      seen++;
   }
   CHECK(seen == 2u * pairs);
}

/* 每条派发占一对区间：绑着色器之前一条是设上，派发之后一条是清空。 */
static void
check_predicate_brackets(unsigned dispatches)
{
   int n = d3d12_fake_backend_cmd_call_count();
   unsigned sets = 0u;
   unsigned clears = 0u;
   unsigned k;

   for (k = 0u; rec_cmd_mark + (int)k < n; ++k) {
      const struct d3d12_fake_backend_cmd_call *rec = rec_cmd_at(k);

      if (rec == NULL || rec->name == NULL)
         continue;
      if (strcmp(rec->name, "cmd:bind_compute_shader") == 0) {
         CHECK(k > 0u);
         if (k > 0u) {
            const struct d3d12_fake_backend_cmd_call *before =
               rec_cmd_at(k - 1u);

            CHECK(before != NULL && before->name != NULL &&
                  strcmp(before->name, "cmd:set_predicate") == 0);
         }
         sets++;
      } else if (strcmp(rec->name, "cmd:dispatch") == 0) {
         const struct d3d12_fake_backend_cmd_call *after = rec_cmd_at(k + 1u);

         CHECK(after != NULL && after->name != NULL &&
               strcmp(after->name, "cmd:set_predicate") == 0);
         clears++;
      }
   }
   CHECK(sets == dispatches);
   CHECK(clears == dispatches);
}

/* mark 之后第 k 个派发的组数。 */
static void
check_dispatch_groups(unsigned kth, uint32_t x, uint32_t y)
{
   int n = d3d12_fake_backend_cmd_call_count();
   unsigned found = 0u;
   unsigned k;

   for (k = 0u; rec_cmd_mark + (int)k < n; ++k) {
      const struct d3d12_fake_backend_cmd_call *rec = rec_cmd_at(k);

      if (rec == NULL || rec->name == NULL ||
          strcmp(rec->name, "cmd:dispatch") != 0)
         continue;
      if (found == kth) {
         CHECK(rec->group[0] == x && rec->group[1] == y && rec->group[2] == 1u);
         return;
      }
      found++;
   }
   CHECK(0);
}

/* 处理列表的谓词：设谓词之后一帧的每次派发各一对区间，清除之后再录一帧与没有
 * 谓词时逐条相同。 */
static void
case_record_predicated(void)
{
   struct d3d12_video_processor *proc = &g_procs[2];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[2];
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 desc[2];
   static const char *const expected[] = {
      "cmd:barrier", "cmd:update_buffer", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:bind_compute_shader",
      "cmd:dispatch", "cmd:barrier",
   };
   struct d3d12_cmd_predicate_resolve set;

   make_processor(2, 2, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   stream_desc(&desc[1], DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 1920u, 1080u);
   proc->streams[1] = desc[1];
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 1920, 1080, 0x1000u);
   fake_rgb_res(&rec_res_in[1], DXGI_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 0x3000u);
   fake_video_res(&rec_res_out, DXGI_FORMAT_NV12, 1920, 1080, 0x2000u);
   frame_args(&out, in, 2, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920, 1080,
              0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   in[1].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[1];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   CHECK(rec_create_predicate_buffer() == S_OK);

   rec_begin();
   sink_reset();

   /* 设谓词：一次解析派发（绑着色器加派发）与它后面的一条屏障。 */
   rec_mark();
   rec_process_table.pfnSetPredication(
      rec_list_handle(), rec_predicate_resource(), 8,
      D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(rec_cmd_count("cmd:bind_compute_shader") == 1u);
   CHECK(rec_cmd_count("cmd:dispatch") == 1u);
   CHECK(rec_cmd_count("cmd:barrier") == 1u);
   CHECK(d3d12_cmd_predicate_active((struct d3d12_cmd_list *)rec_list_mem));
   CHECK(d3d12_cmd_predicate_resolve_for_test(&set));

   /* 一帧：五次派发各一对区间；组数与没有谓词时相同。假后端的命令记录上限
    * 是 32 条，一帧加十次设谓词共 27 条，先清掉设谓词那几条记录。 */
   d3d12_fake_backend_reset();
   rec_mark();
   rec_frame(proc, &out, in, 2);
   CHECK(rec_cmd_count("cmd:set_predicate") == 2u * REC_PREDICATE_PAIRS);
   check_predicate_pairs(&set, REC_PREDICATE_PAIRS, REC_PREDICATE_META_PAIRS);
   check_predicate_brackets(REC_PREDICATE_PAIRS);
   check_unpredicated_sequence(expected,
                               (unsigned)(sizeof expected / sizeof expected[0]));
   check_dispatch_groups(0u, 240u, 135u);
   check_dispatch_groups(1u, 240u, 135u);
   check_dispatch_groups(2u, 240u, 135u);
   check_dispatch_groups(3u, 240u, 135u);
   check_dispatch_groups(4u, 120u, 68u);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 清除谓词不录命令；之后一帧没有任何 cmd_set_predicate，与没有谓词时逐条
    * 相同。 */
   rec_mark();
   rec_process_table.pfnSetPredication(
      rec_list_handle(), rec_no_resource(), 8,
      D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(rec_cmd_count("cmd:set_predicate") == 0u);
   CHECK(!d3d12_cmd_predicate_active((struct d3d12_cmd_list *)rec_list_mem));

   d3d12_fake_backend_reset();
   rec_mark();
   rec_frame(proc, &out, in, 2);
   CHECK(rec_cmd_count("cmd:set_predicate") == 0u);
   check_cmd_sequence(expected, (unsigned)(sizeof expected / sizeof expected[0]));

   rec_end();
   rec_destroy_predicate_buffer();
}

/* 非线性输出的拷回套一次谓词区间：跳过的一帧各趟派发不干活，暂存里是未被写过
 * 的内容；拷回不受条件渲染管时会把它写进应用可见的输出面。拷回在 PanVK 里是
 * meta 作业，这一对区间的 cover_meta 因此为真，否则 meta 在开始前把条件渲染关
 * 掉、谓词为零时拷回仍无条件执行。谓词缓冲在建立时清零，偏移 8 处的 64 位值是
 * 0，EQUAL_ZERO 在 GPU 上判为真（这一帧仍然执行）；假后端只记调用次序与入参，
 * 不判取值。非线性输入的拷入只写驱动自己的暂存，不在区间内。 */
static void
case_record_predicated_staged_output(void)
{
   struct d3d12_video_processor *proc = &g_procs[12];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[2];
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 desc[2];
   struct d3d12_cmd_predicate_resolve set;
   const char *with_pred[64];
   const char *without[64];
   unsigned with_n;
   unsigned without_n;
   unsigned before;
   int copy_back;
   int copy_in;
   unsigned k;

   make_processor(12, 2, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   stream_desc(&desc[1], DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 1920u, 1080u);
   proc->streams[1] = desc[1];
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 1920, 1080, 0x1000u);
   fake_rgb_res(&rec_res_in[1], DXGI_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 0x3000u);
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 0x2000u);
   frame_args(&out, in, 2, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920, 1080,
              0, 0);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   in[1].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[1];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;

   CHECK(rec_create_predicate_buffer() == S_OK);

   rec_begin();
   sink_reset();

   /* 设谓词：一次解析派发与它后面的一条屏障。 */
   rec_mark();
   rec_process_table.pfnSetPredication(
      rec_list_handle(), rec_predicate_resource(), 8,
      D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_active((struct d3d12_cmd_list *)rec_list_mem));
   CHECK(d3d12_cmd_predicate_resolve_for_test(&set));

   /* 一帧：四次派发各一对区间，非线性输出的拷回再一对，共五对。命令记录的上
    * 限是 32 条，一帧加十次设谓词共 25 条，先清掉设谓词那几条记录。 */
   d3d12_fake_backend_reset();
   rec_mark();
   rec_frame(proc, &out, in, 2);
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 1);
   CHECK(rec_draw_count("draw:copy_buffer_to_image") == 1);
   CHECK(rec_cmd_count("cmd:set_predicate") ==
         2u * REC_PREDICATE_STAGED_PAIRS);
   check_predicate_pairs(&set, REC_PREDICATE_STAGED_PAIRS,
                         REC_PREDICATE_STAGED_META_PAIRS);
   check_predicate_brackets(4u);
   with_n = rec_collect_steps(with_pred,
                              (unsigned)(sizeof with_pred /
                                         sizeof with_pred[0]));
   CHECK(with_n < (unsigned)(sizeof with_pred / sizeof with_pred[0]));
   CHECK(with_n > 0u);
   CHECK(strcmp(with_pred[0], "draw:copy_image_to_buffer") == 0);
   CHECK(strcmp(with_pred[with_n - 1], "draw:copy_buffer_to_image") == 0);

   /* 拷回落在一次区间的内部：前后各一条设谓词。设谓词成对出现，拷回之前的设谓
    * 词条数为奇数即说明它在一条设上与清空之间。 */
   copy_back = rec_step_first("draw:copy_buffer_to_image");
   CHECK(copy_back > 0);
   before = 0u;
   for (k = 0u; k < (unsigned)copy_back; ++k) {
      const char *name = rec_step_at(k);

      if (name != NULL && strcmp(name, "cmd:set_predicate") == 0)
         before++;
   }
   CHECK((before & 1u) == 1u);
   CHECK(strcmp(rec_step_at((unsigned)(copy_back - 1)),
                "cmd:set_predicate") == 0);
   CHECK(rec_step_at((unsigned)(copy_back + 1)) != NULL &&
         strcmp(rec_step_at((unsigned)(copy_back + 1)),
                "cmd:set_predicate") == 0);

   /* 非线性输入的拷入是这一帧的第一条命令，前面没有设谓词。 */
   copy_in = rec_step_first("draw:copy_image_to_buffer");
   CHECK(copy_in >= 0 && rec_step_first("cmd:set_predicate") > copy_in);

   /* 清除谓词不录命令；之后一帧没有任何 cmd_set_predicate，命令序列与套区间那
    * 一帧逐条相同。 */
   rec_mark();
   rec_process_table.pfnSetPredication(
      rec_list_handle(), rec_no_resource(), 8,
      D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(rec_cmd_count("cmd:set_predicate") == 0u);
   CHECK(!d3d12_cmd_predicate_active((struct d3d12_cmd_list *)rec_list_mem));

   d3d12_fake_backend_reset();
   rec_mark();
   rec_frame(proc, &out, in, 2);
   CHECK(rec_cmd_count("cmd:set_predicate") == 0u);
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 1);
   CHECK(rec_draw_count("draw:copy_buffer_to_image") == 1);
   without_n = rec_collect_steps(without,
                                 (unsigned)(sizeof without /
                                            sizeof without[0]));
   CHECK(without_n < (unsigned)(sizeof without / sizeof without[0]));
   CHECK(strcmp(without[0], "draw:copy_image_to_buffer") == 0);
   CHECK(strcmp(without[without_n - 1], "draw:copy_buffer_to_image") == 0);
   check_step_sequences_match(with_pred, with_n, without, without_n);

   rec_end();
   rec_destroy_predicate_buffer();
}

/* ---- alpha 填充的 DESTINATION、SOURCE_STREAM，bob 与滤镜 ------------------- */

/* 一帧的输入参数里改输出帧号（隔行输入 0 取第一场、1 取第二场）。 */
static void
frame_output_index(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in,
                   unsigned n, unsigned index)
{
   unsigned i;

   for (i = 0; i < n; ++i)
      in[i].RateInfo.OutputIndex = index;
}

/* 单测 1、2：DESTINATION。换算一侧把输出的 alpha 标成不写、背景 alpha 取 1；
 * 线性输出没有多余的拷贝，非线性输出在输出一趟之前拷入目标矩形、之后拷回。 */
static void
case_alpha_destination(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   static const char *const expected[] = {
      "cmd:update_buffer", "cmd:barrier", "cmd:bind_compute_shader",
      "cmd:dispatch", "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch",
      "cmd:barrier", "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
   };
   /* 非线性输出：拷入之后先一条屏障接到计算读写，再更新参数块。 */
   static const char *const expected_staged[] = {
      "cmd:barrier", "cmd:update_buffer", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
   };
   const struct d3d12_fake_backend_draw_call *draw;
   int copy_in;
   int copy_back;

   make_processor(9, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   g_procs[9].output.AlphaFillMode =
      D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_DESTINATION;
   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 256, 64, 64, 64.0f);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   CHECK(build_one(9, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(output.alpha_write == 0u);
   CHECK(output.background[3] == 1.0f);
   CHECK(plan.alpha_stream == -1);

   /* 线性输出：与 OPAQUE 的调用序列相同，没有拷贝。 */
   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x2000u);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;
   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(&g_procs[9], &out, in, 1);
   check_cmd_sequence(expected, (unsigned)(sizeof expected / sizeof expected[0]));
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 0);
   CHECK(rec_draw_count("draw:copy_buffer_to_image") == 0);
   CHECK(sink_contains("staged_out=0"));
   rec_end();

   /* 非线性输出（u-interleaved）：输出一趟之前拷入目标矩形、之后拷回，各一次。 */
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 0x2000u);
   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(&g_procs[9], &out, in, 1);
   check_cmd_sequence(expected_staged,
                      (unsigned)(sizeof expected_staged /
                                 sizeof expected_staged[0]));
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 1);
   CHECK(rec_draw_count("draw:copy_buffer_to_image") == 1);
   draw = rec_draw_last("draw:copy_image_to_buffer");
   CHECK(draw != NULL && draw->copy_regions[0].extent[0] == 64u &&
         draw->copy_regions[0].extent[1] == 64u);
   CHECK(draw != NULL && draw->copy_regions[0].offset[0] == 0 &&
         draw->copy_regions[0].offset[1] == 0);
   /* 拷入在参数块更新与输出一趟之前，屏障紧跟拷入；拷回是这一帧的最后一条。 */
   copy_in = rec_step_first("draw:copy_image_to_buffer");
   copy_back = rec_step_first("draw:copy_buffer_to_image");
   CHECK(copy_in >= 0 && copy_back > copy_in);
   CHECK(rec_step_first("cmd:update_buffer") > copy_in);
   CHECK(strcmp(rec_step_at((unsigned)(copy_in + 1)), "cmd:barrier") == 0);
   CHECK(copy_back == (int)rec_step_count() - 1);
   CHECK(sink_contains("staged_out=1"));
   rec_end();
}

/* 单测 3、4：SOURCE_STREAM。带 alpha 的那一路本帧画了：各层之后多派一趟只写
 * alpha；不带 alpha 的一路由背景连同 1.0 写满，不多派。 */
static void
case_alpha_source_stream(void)
{
   struct d3d12_video_vp_planes planes[3];
   struct d3d12_video_vp_layer_params layer[2];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[2];
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 desc[2];
   static const char *const expect_two[] = {
      "cmd:update_buffer", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
   };
   static const char *const expect_nv12[] = {
      "cmd:update_buffer", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:barrier",
      "cmd:bind_compute_shader", "cmd:dispatch", "cmd:bind_compute_shader",
      "cmd:dispatch", "cmd:barrier",
   };
   const struct d3d12_fake_backend_cmd_call *rec;

   /* 格式码的 alpha 通道：九种格式与 VideoProcessorState.h 的 FormatHasAlpha
    * 对同一组 DXGI 值同结果。 */
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_NV12) == 0);
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_P010) == 0);
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_YUY2) == 0);
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_AYUV) == 1);
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_R8G8B8A8) == 1);
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_B8G8R8A8) == 1);
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_B8G8R8X8) == 0);
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_R10G10B10A2) == 1);
   CHECK(d3d12_video_vp_fmt_has_alpha(D3D12_VIDEO_VP_FMT_R16G16B16A16_FLOAT) == 1);

   /* 单测 3：第 1 路 B8G8R8A8（带 alpha），输出 B8G8R8A8 线性；第 1 路的目标
    * 矩形偏在输出目标矩形之内（左 16、上 8，宽高各 32）。 */
   make_processor(10, 2, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   stream_desc(&desc[1], DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 64u, 64u);
   g_procs[10].streams[1] = desc[1];
   g_procs[10].output.AlphaFillMode =
      D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_SOURCE_STREAM;
   g_procs[10].output.AlphaFillModeSourceStreamIndex = 1u;
   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 256, 64, 64, 64.0f);
   planes[2].plane[0] = plane_of(0x4000, 256, 64, 64, 64.0f);
   frame_args(&out, in, 2, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   in[1].Transform.DestinationRectangle.left = 16;
   in[1].Transform.DestinationRectangle.top = 8;
   in[1].Transform.DestinationRectangle.right = 48;
   in[1].Transform.DestinationRectangle.bottom = 40;
   CHECK(build_one(10, &out, in, 2, planes, layer, &output, &plan) == 1);
   CHECK(output.alpha_write == 1u);
   CHECK(plan.alpha_stream == 1);
   CHECK(plan.layer[1].clip[0] == 16u && plan.layer[1].clip[1] == 8u &&
         plan.layer[1].clip[2] == 48u && plan.layer[1].clip[3] == 40u);

   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   fake_rgb_res(&rec_res_in[1], DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x3000u);
   fake_rgb_res(&rec_res_out, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64,
                D3D12_IMAGE_LAYOUT_LINEAR, 0x4000u);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   in[1].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[1];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;
   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(&g_procs[10], &out, in, 2);
   check_cmd_sequence(expect_two, (unsigned)(sizeof expect_two / sizeof expect_two[0]));
   /* 三份层参数（含只写 alpha 那份）与两份输出参数。 */
   rec = rec_cmd_at(0);
   CHECK(rec != NULL && rec->size == 3u * sizeof layer[0] + 2u * sizeof output);
   CHECK(rec_params_size == 3u * sizeof layer[0] + 2u * sizeof output);
   {
      const struct d3d12_video_vp_layer_params *blocks =
         (const struct d3d12_video_vp_layer_params *)(const void *)rec_params;
      const struct d3d12_video_vp_output_params *first =
         (const struct d3d12_video_vp_output_params *)(const void *)
            (rec_params + 3u * sizeof layer[0]);
      const struct d3d12_video_vp_output_params *second = first + 1;
      const uint64_t params_address = rec_pushes[1].params;

      /* 层参数块：前两路画 RGB，第三份（下标 NumInputStreams）只写 alpha。 */
      CHECK(blocks[0].mode == D3D12_VIDEO_VP_PASS_LAYER_RGB);
      CHECK(blocks[2].mode == D3D12_VIDEO_VP_PASS_LAYER_ALPHA);
      /* 第一趟整块只写 RGB；第二趟只写交内的 alpha，中间缓冲按交的左、上偏移
       * 起读（行距 64×8 字节、每像素 8 字节：8×512 + 16×8 = 4224）。 */
      CHECK(first->alpha_write == 0u);
      CHECK(first->width == 64u && first->height == 64u);
      CHECK(second->alpha_write == 1u);
      CHECK(second->inter_addr == first->inter_addr + 4224u);
      CHECK(second->origin0_x == 16u && second->origin0_y == 8u);
      CHECK(second->width == 32u && second->height == 32u);
      CHECK(second->plane0_addr == first->plane0_addr &&
            second->plane0_pitch == first->plane0_pitch);
      /* 推常量的参数块地址：只写 alpha 那趟在 NumInputStreams 下标，输出两趟
       * 接在全部层参数之后。 */
      CHECK(rec_push_count == 6u);
      CHECK(rec_pushes[1].pass == D3D12_VIDEO_VP_PASS_LAYER_RGB);
      CHECK(rec_pushes[3].pass == D3D12_VIDEO_VP_PASS_LAYER_ALPHA);
      CHECK(rec_pushes[3].params ==
            params_address + 2u * (uint64_t)sizeof layer[0]);
      CHECK(rec_pushes[3].params != rec_pushes[4].params);
      CHECK(rec_pushes[4].pass == D3D12_VIDEO_VP_PASS_OUTPUT_RGB);
      CHECK(rec_pushes[4].params ==
            params_address + 3u * (uint64_t)sizeof layer[0]);
      CHECK(rec_pushes[4].params == rec_pushes[3].params + sizeof layer[0]);
      CHECK(rec_pushes[5].pass == D3D12_VIDEO_VP_PASS_OUTPUT_RGB);
      CHECK(rec_pushes[5].params == rec_pushes[4].params + sizeof output);
   }
   /* 只写 alpha 的一趟按它的裁剪框（右、下边界 48、40）取组数 (6, 5)；输出
    * 两趟分别是整块 64×64 的 (8, 8) 与交的 (4, 4)，两趟之间有一条屏障。 */
   rec = rec_cmd_at(12);
   CHECK(rec != NULL && rec->group[0] == 6u && rec->group[1] == 5u);
   rec = rec_cmd_at(15);
   CHECK(rec != NULL && rec->group[0] == 8u && rec->group[1] == 8u);
   rec = rec_cmd_at(16);
   CHECK(rec != NULL && rec->name != NULL &&
         strcmp(rec->name, "cmd:barrier") == 0);
   rec = rec_cmd_at(18);
   CHECK(rec != NULL && rec->group[0] == 4u && rec->group[1] == 4u);
   CHECK(rec_draw_count("draw:copy_image_to_buffer") == 0);
   rec_end();

   /* alpha 流的目标矩形等于整个输出目标矩形：第二趟覆盖整块，宽高就是目标
    * 矩形，中间缓冲与输出面的原点都不平移。 */
   in[1].Transform.DestinationRectangle.left = 0;
   in[1].Transform.DestinationRectangle.top = 0;
   in[1].Transform.DestinationRectangle.right = 64;
   in[1].Transform.DestinationRectangle.bottom = 64;
   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(&g_procs[10], &out, in, 2);
   check_cmd_sequence(expect_two, (unsigned)(sizeof expect_two / sizeof expect_two[0]));
   CHECK(rec_params_size == 3u * sizeof layer[0] + 2u * sizeof output);
   {
      const struct d3d12_video_vp_output_params *first =
         (const struct d3d12_video_vp_output_params *)(const void *)
            (rec_params + 3u * sizeof layer[0]);
      const struct d3d12_video_vp_output_params *second = first + 1;

      CHECK(first->alpha_write == 0u && second->alpha_write == 1u);
      CHECK(second->width == first->width);
      CHECK(second->height == first->height);
      CHECK(second->width == 64u && second->height == 64u);
      CHECK(second->inter_addr == first->inter_addr);
      CHECK(second->origin0_x == first->origin0_x &&
            second->origin0_y == first->origin0_y);
   }
   rec_end();

   /* 单测 4：SOURCE_STREAM 指向 NV12 的第 0 路：背景 alpha 1.0 且写 alpha，不多派。 */
   make_processor(11, 1, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   g_procs[11].output.AlphaFillMode =
      D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_SOURCE_STREAM;
   g_procs[11].output.AlphaFillModeSourceStreamIndex = 0u;
   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 64, 64, 64, 64.0f);
   planes[1].plane[1] = plane_of(0x4000, 32, 32, 32, 32.0f);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   CHECK(build_one(11, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(output.alpha_write == 1u);
   CHECK(output.background[3] == 1.0f);
   CHECK(plan.alpha_stream == 0);

   fake_video_res(&rec_res_in[0], DXGI_FORMAT_NV12, 64, 64, 0x1000u);
   fake_video_res(&rec_res_out, DXGI_FORMAT_NV12, 64, 64, 0x2000u);
   in[0].InputStream[0].hDrvInputTexture.pDrvPrivate = &rec_res_in[0];
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &rec_res_out;
   rec_begin();
   sink_reset();
   rec_mark();
   rec_frame(&g_procs[11], &out, in, 1);
   check_cmd_sequence(expect_nv12,
                      (unsigned)(sizeof expect_nv12 / sizeof expect_nv12[0]));
   rec = rec_cmd_at(0);
   CHECK(rec != NULL && rec->size == sizeof layer[0] + sizeof output);
   CHECK(rec_draw_count("draw:copy_buffer_to_image") == 0);
   rec_end();
}

/* 单测 5：BACKGROUND 的背景 alpha 0.5、输出 NV12：背景参数块取 0.5，写一次原因。 */
static void
case_alpha_background_nv12(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   make_processor(12, 1, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   g_procs[12].output.AlphaFillMode =
      D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_BACKGROUND;
   g_procs[12].output.BackgroundColor[3] = 0.5f;
   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 64, 64, 64, 64.0f);
   planes[0].plane[1] = plane_of(0x2000, 32, 32, 32, 32.0f);
   planes[1].plane[0] = plane_of(0x3000, 64, 64, 64, 64.0f);
   planes[1].plane[1] = plane_of(0x4000, 32, 32, 32, 32.0f);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   sink_reset();
   CHECK(build_one(12, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(output.alpha_write == 1u);
   CHECK(output.background[3] == 0.5f);
   CHECK(sink_contains("field=AlphaFillMode value=1 stream=0 alpha=0.500000"));
   CHECK(sink_contains("an NV12 output has no alpha channel"));
   /* 同一处理器再算一帧：同一原因只写一行。 */
   CHECK(build_one(12, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(sink_count("field=AlphaFillMode") == 1);
}

/* 单测 6、7：场号由帧格式与输出帧号定；描述没有开 BOB 时按逐行画并写一次。 */
static void
case_deinterlace_fields(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 1920, 1920, 1088, 1080.0f);
   planes[0].plane[1] = plane_of(0x2000, 960, 960, 544, 540.0f);
   planes[1].plane[0] = plane_of(0x3000, 7680, 1920, 1080, 1080.0f);
   frame_args(&out, in, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920,
              1080, 0, 1);

   /* 单测 6：顶场先，OutputIndex 0、1 → 场号 0、1；底场先 → 1、0。 */
   make_processor(0, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   g_procs[0].streams[0].DeinterlaceMode =
      D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   sink_reset();
   frame_output_index(in, 1, 0u);
   CHECK(build_one(0, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(layer[0].field == 0);
   frame_output_index(in, 1, 1u);
   CHECK(build_one(0, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(layer[0].field == 1);

   make_processor(1, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   g_procs[1].streams[0].DeinterlaceMode =
      D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   in[0].FieldType =
      D3D12DDI_VIDEO_FIELD_TYPE_0020_INTERLACED_BOTTOM_FIELD_FIRST;
   frame_output_index(in, 1, 0u);
   CHECK(build_one(1, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(layer[0].field == 1);
   frame_output_index(in, 1, 1u);
   CHECK(build_one(1, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(layer[0].field == 0);
   CHECK(!sink_contains("field=DeinterlaceMode"));

   /* 单测 7：隔行但描述不含 BOB：场号 -1（逐行），写一次原因。 */
   make_processor(2, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_NV12,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920, 1080);
   in[0].FieldType =
      D3D12DDI_VIDEO_FIELD_TYPE_0020_INTERLACED_TOP_FIELD_FIRST;
   frame_output_index(in, 1, 0u);
   sink_reset();
   CHECK(build_one(2, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(layer[0].field == D3D12_VIDEO_VP_FIELD_PROGRESSIVE);
   CHECK(sink_contains("field=DeinterlaceMode value=0x0 stream=0"));
   CHECK(build_one(2, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(sink_count("field=DeinterlaceMode") == 1);
}

/* 单测 8：亮度开、本帧取值 300 越界：裁到 100（系数 1.0），写一次原因。 */
static void
case_filter_clamp(void)
{
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];

   make_processor(3, 1, DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
                  DXGI_FMT_TEST_R8G8B8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, 64, 64);
   g_procs[3].streams[0].FilterFlags =
      D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_BRIGHTNESS;
   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 256, 64, 64, 64.0f);
   planes[1].plane[0] = plane_of(0x2000, 256, 64, 64, 64.0f);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   in[0].FilterLevels[0] = 300;
   sink_reset();
   CHECK(build_one(3, &out, in, 1, planes, layer, &output, &plan) == 1);
   /* 亮度 300 裁到 100，系数 1.0，三个分量的偏移都加 1.0。 */
   CHECK(fabsf(layer[0].decode[3] - 1.0f) < 1e-6f);
   CHECK(fabsf(layer[0].decode[7] - 1.0f) < 1e-6f);
   CHECK(fabsf(layer[0].decode[11] - 1.0f) < 1e-6f);
   CHECK(sink_contains("field=FilterLevels value=300 index=0 stream=0"));
   CHECK(sink_contains("range=-100..100"));
   CHECK(build_one(3, &out, in, 1, planes, layer, &output, &plan) == 1);
   CHECK(sink_count("field=FilterLevels") == 1);
}

/* ---- 端到端：探针 -vproc 十四项的录制 ---------------------------------------- */

/* 探针（`d3d12probe_vproc.h`）十四项的配置与期望。一个配置一行，每行的调用
 * 序列相同：参数块更新、屏障；背景一趟（绑定、派发、屏障）；每路一趟（绑定、
 * 派发、屏障）；输出一趟（NV12 输出为亮度与色度两趟，中间不隔屏障）、屏障。
 * 全部面都按线性布局（非线性面的暂存由前面的用例覆盖），因此没有拷贝。
 *
 * | 项 | 输入 | 输出 | 尺寸 | 源 → 目标矩形 | 朝向 | 其它 |
 * |---|---|---|---|---|---|---|
 * | `vproc_nv12_bgra_601` | NV12、BT.601 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_nv12_bgra_709` | NV12、BT.709 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_full_range` | NV12、BT.709 全范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_scale.down` | NV12、BT.601 限范围 | B8G8R8A8 | 128×128 → 96×96 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_scale.up` | NV12、BT.601 限范围 | B8G8R8A8 | 64×64 → 128×128 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_rotate_mirror.rot90` 等五项 | NV12、BT.601 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 2、4、6、1、5 | 无 |
 * | `vproc_rect_bg.src_dst_rect` | NV12、BT.601 限范围 | B8G8R8A8 | 128×128 | (0,0)-(64,64) → (32,32)-(96,96) | 无 | 无 |
 * | `vproc_rect_bg.background` | NV12、BT.601 限范围 | B8G8R8A8 | 128×128 | 整幅 → (16,16)-(112,112) | 无 | 背景填充，背景色 (128,0,128) |
 * | `vproc_p010_in` | P010、BT.601 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_yuy2_in` | YUY2、BT.601 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_ayuv_in` | AYUV、BT.601 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_rgb_in` | B8G8R8A8、RGB 全范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_nv12_out` | B8G8R8A8、RGB 全范围 | NV12、BT.601 限范围 | 64×64 | 整幅 → 整幅 | 无 | 无 |
 * | `vproc_alpha_blend.multi_stream` | 两路 NV12、BT.601 限范围 | B8G8R8A8 | 64×64 | 第 1 路 (32,0)-(64,64) → 同 | 无 | 无 |
 * | `vproc_alpha_blend.plane_0.5` | NV12、BT.601 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 平面 alpha 0.5 |
 * | `vproc_bob`（两帧，`OutputIndex` 0、1） | NV12、BT.601 限范围、隔行顶场先 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 场号 0、1 |
 * | `vproc_procamp.brightness` | NV12、BT.601 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 亮度 32 |
 * | `vproc_procamp.contrast` | NV12、BT.601 限范围 | B8G8R8A8 | 64×64 | 整幅 → 整幅 | 无 | 对比度 160 |
 *
 * 参数块的关键字段逐项核对：格式码、解码半第一行的 Y 系数、Cr 系数与偏移
 * （BT.601 限范围、BT.709 限范围、BT.709 全范围三种，滤镜另算）、NV12 输出的
 * 编码半第一行、场号、平面 alpha、输出的 alpha 标志与背景色。数值取
 * VideoProcessorState.h 的 `DecodeToFullRgb`、`EncodeFromFullRgb` 与
 * `ApplyFilters` 算出的值，八位分量的端点按 16/255、235/255、128/255、240/255。
 */

#define VPROC_NO_FILTER 0xffu

/* 探针的一个配置。矩形全 0 表示整幅（源取输入尺寸、目标取输出尺寸）。 */
struct vproc_cfg {
   const char *item;
   unsigned in_fmt, out_fmt; /* DXGI 值 */
   unsigned in_cs, out_cs;   /* 2.0 版色彩空间 */
   unsigned iw, ih, ow, oh;
   int src[4], dst[4];       /* 第 0 路的源与目标矩形 */
   int s1_src[4], s1_dst[4]; /* 第 1 路的源与目标矩形 */
   unsigned orientation;
   unsigned streams;
   int alpha_enable;
   float alpha;
   unsigned alpha_fill; /* 0 = OPAQUE，1 = BACKGROUND */
   unsigned bg[3];      /* 背景色，0～255 */
   int filter_on;
   unsigned filter_index;
   int filter_level;
   int bob;
   /* 解码半第一行（R = Cs·Y + Cr·C）的期望：Y 系数、Cr 系数与偏移；Y 系数为
    * 0 表示这一行不核对（P010 的分量位宽是 16 位，端点不同）。 */
   float dec_y, dec_cr, dec_bias;
};

static const struct vproc_cfg vproc_cfgs[] = {
   {
      .item = "vproc_nv12_bgra_601",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_nv12_bgra_709",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .dec_y = 1.164384f, .dec_cr = 1.792741f, .dec_bias = -0.972945f,
   },
   {
      .item = "vproc_full_range",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_FULL_G22_LEFT_P709,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .dec_y = 1.0f, .dec_cr = 1.581f, .dec_bias = -0.7936f,
   },
   {
      .item = "vproc_scale.down",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 128, .ih = 128, .ow = 96, .oh = 96, .streams = 1,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_scale.up",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 128, .oh = 128, .streams = 1,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_rotate_mirror.rot90",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .orientation = 2,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_rotate_mirror.rot180",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .orientation = 4,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_rotate_mirror.rot270",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .orientation = 6,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_rotate_mirror.flip_h",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .orientation = 1,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_rotate_mirror.flip_v",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .orientation = 5,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_rect_bg.src_dst_rect",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 128, .ih = 128, .ow = 128, .oh = 128, .streams = 1,
      .src = { 0, 0, 64, 64 }, .dst = { 32, 32, 96, 96 },
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_rect_bg.background",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 128, .ih = 128, .ow = 128, .oh = 128, .streams = 1,
      .dst = { 16, 16, 112, 112 }, .alpha_fill = 1u, .bg = { 128, 0, 128 },
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_p010_in",
      .in_fmt = DXGI_FMT_TEST_P010, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
   },
   {
      .item = "vproc_yuy2_in",
      .in_fmt = DXGI_FMT_TEST_YUY2, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_ayuv_in",
      .in_fmt = DXGI_FMT_TEST_AYUV, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_rgb_in",
      .in_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .dec_y = 1.0f,
   },
   {
      .item = "vproc_nv12_out",
      .in_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM, .out_fmt = DXGI_FMT_TEST_NV12,
      .in_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .out_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .dec_y = 1.0f,
   },
   {
      .item = "vproc_alpha_blend.multi_stream",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 2,
      .s1_src = { 32, 0, 64, 64 }, .s1_dst = { 32, 0, 64, 64 },
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_alpha_blend.plane_0.5",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .alpha_enable = 1, .alpha = 0.5f,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_bob",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1, .bob = 1,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.874202f,
   },
   {
      .item = "vproc_procamp.brightness",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .filter_on = 1, .filter_index = 0, .filter_level = 32,
      .dec_y = 1.164384f, .dec_cr = 1.596027f, .dec_bias = -0.554064f,
   },
   {
      .item = "vproc_procamp.contrast",
      .in_fmt = DXGI_FMT_TEST_NV12, .out_fmt = DXGI_FMT_TEST_B8G8R8A8_UNORM,
      .in_cs = DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601,
      .out_cs = DXGI_CS_TEST_RGB_FULL_G22_NONE_P709,
      .iw = 64, .ih = 64, .ow = 64, .oh = 64, .streams = 1,
      .filter_on = 1, .filter_index = 1, .filter_level = 160,
      .dec_y = 1.863014f, .dec_cr = 2.553643f, .dec_bias = -1.698724f,
   },
};

static int
vproc_two_planes(unsigned fmt)
{
   return fmt == DXGI_FMT_TEST_NV12 || fmt == DXGI_FMT_TEST_P010;
}

/* 矩形：全 0 表示整幅，按 width、height 填成 (0,0)-(宽,高)。 */
static void
vproc_rect(D3D12DDI_RECT *r, const int edge[4], unsigned width,
           unsigned height)
{
   if (edge[0] == 0 && edge[1] == 0 && edge[2] == 0 && edge[3] == 0) {
      r->left = 0;
      r->top = 0;
      r->right = (LONG)width;
      r->bottom = (LONG)height;
      return;
   }
   r->left = (LONG)edge[0];
   r->top = (LONG)edge[1];
   r->right = (LONG)edge[2];
   r->bottom = (LONG)edge[3];
}

/* 一次命令记录的组数。 */
static int
vproc_groups_at(unsigned k, unsigned *x, unsigned *y)
{
   const struct d3d12_fake_backend_cmd_call *rec = rec_cmd_at(k);

   if (rec == NULL)
      return 0;
   *x = rec->group[0];
   *y = rec->group[1];
   return 1;
}

/* 一个配置：按探针交的描述建处理器、按每帧参数录一帧（bob 录两帧，场号
 * 依次 0、1），核对调用序列、组数、参数块的关键字段与关键行。 */
static _Alignas(16) unsigned char vproc_mem[sizeof(struct d3d12_video_processor)];

static void
vproc_run_cfg(const struct vproc_cfg *cfg)
{
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 desc[2];
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 odesc;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 no_session;
   struct d3d12_resource in_res[2];
   struct d3d12_resource out_res;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[2];
   struct d3d12_video_processor *proc =
      (struct d3d12_video_processor *)(void *)vproc_mem;
   unsigned nv12_out = cfg->out_fmt == DXGI_FMT_TEST_NV12;
   unsigned passes = cfg->bob ? 2u : 1u;
   unsigned in_fmt_code = (unsigned)d3d12_video_vp_fmt_of_dxgi(cfg->in_fmt);
   unsigned out_fmt_code = (unsigned)d3d12_video_vp_fmt_of_dxgi(cfg->out_fmt);
   unsigned pass;
   unsigned i;

   memset(desc, 0, sizeof desc);
   stream_desc(&desc[0], cfg->in_fmt, cfg->in_cs, cfg->iw, cfg->ih);
   if (cfg->streams > 1u)
      desc[1] = desc[0];
   if (cfg->orientation != 0u)
      desc[0].EnableOrientation = TRUE;
   if (cfg->alpha_enable)
      desc[0].EnableAlphaBlending = TRUE;
   if (cfg->bob)
      desc[0].DeinterlaceMode = D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB;
   if (cfg->filter_on)
      desc[0].FilterFlags =
         (D3D12DDI_VIDEO_PROCESS_FILTER_FLAGS_0020)(1u << cfg->filter_index);
   output_desc(&odesc, cfg->out_fmt, cfg->out_cs);
   if (cfg->alpha_fill == 1u) {
      odesc.AlphaFillMode =
         D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_BACKGROUND;
      odesc.BackgroundColor[0] = (float)cfg->bg[0] / 255.0f;
      odesc.BackgroundColor[1] = (float)cfg->bg[1] / 255.0f;
      odesc.BackgroundColor[2] = (float)cfg->bg[2] / 255.0f;
      odesc.BackgroundColor[3] = 1.0f;
   }
   memset(&no_session, 0, sizeof no_session);
   memset(vproc_mem, 0, sizeof vproc_mem);
   CHECK(create_processor(0, no_session, &odesc, desc, cfg->streams, vproc_mem) ==
         S_OK);

   for (i = 0; i < cfg->streams; ++i) {
      if (vproc_two_planes(cfg->in_fmt))
         fake_video_res(&in_res[i], (DXGI_FORMAT)cfg->in_fmt, cfg->iw, cfg->ih,
                        0x1000u + 0x1000u * i);
      else
         fake_rgb_res(&in_res[i], (DXGI_FORMAT)cfg->in_fmt, cfg->iw, cfg->ih,
                      D3D12_IMAGE_LAYOUT_LINEAR, 0x1000u + 0x1000u * i);
   }
   if (nv12_out)
      fake_video_res(&out_res, DXGI_FORMAT_NV12, cfg->ow, cfg->oh, 0x4000u);
   else
      fake_rgb_res(&out_res, (DXGI_FORMAT)cfg->out_fmt, cfg->ow, cfg->oh,
                   D3D12_IMAGE_LAYOUT_LINEAR, 0x4000u);

   for (pass = 0; pass < passes; ++pass) {
      const char *names[2 + 3 + 3 * 2 + 2 + 2 + 1];
      unsigned count = 0u;
      unsigned gx = 0u;
      unsigned gy = 0u;
      unsigned right;
      unsigned bottom;
      char in_codes[16];
      char want[160];
      size_t used = 0u;

      frame_args(&out, in, cfg->streams, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                 cfg->orientation, cfg->bob ? 1u : 0u);
      for (i = 0; i < cfg->streams; ++i) {
         const int *src = i == 0 ? cfg->src : cfg->s1_src;
         const int *dst = i == 0 ? cfg->dst : cfg->s1_dst;

         vproc_rect(&in[i].Transform.SourceRectangle, src, cfg->iw, cfg->ih);
         vproc_rect(&in[i].Transform.DestinationRectangle, dst, cfg->ow,
                    cfg->oh);
         in[i].InputStream[0].hDrvInputTexture.pDrvPrivate = &in_res[i];
         in[i].RateInfo.OutputIndex = pass;
      }
      in[0].AlphaBlending.Enable = cfg->alpha_enable ? TRUE : FALSE;
      in[0].AlphaBlending.Alpha = cfg->alpha_enable ? cfg->alpha : 1.0f;
      if (cfg->filter_on)
         in[0].FilterLevels[cfg->filter_index] = cfg->filter_level;
      out.TargetRectangle.left = 0;
      out.TargetRectangle.top = 0;
      out.TargetRectangle.right = (LONG)cfg->ow;
      out.TargetRectangle.bottom = (LONG)cfg->oh;
      out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &out_res;

      rec_begin();
      sink_reset();
      rec_mark();
      rec_frame(proc, &out, in, cfg->streams);

      /* 调用序列：更新、屏障、背景、每路、输出、末尾屏障。 */
      names[count++] = "cmd:update_buffer";
      names[count++] = "cmd:barrier";
      names[count++] = "cmd:bind_compute_shader";
      names[count++] = "cmd:dispatch";
      names[count++] = "cmd:barrier";
      for (i = 0; i < cfg->streams; ++i) {
         names[count++] = "cmd:bind_compute_shader";
         names[count++] = "cmd:dispatch";
         names[count++] = "cmd:barrier";
      }
      names[count++] = "cmd:bind_compute_shader";
      names[count++] = "cmd:dispatch";
      if (nv12_out) {
         names[count++] = "cmd:bind_compute_shader";
         names[count++] = "cmd:dispatch";
      }
      names[count++] = "cmd:barrier";
      check_cmd_sequence(names, count);
      CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)rec_list_mem) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      CHECK(rec_draw_count("draw:copy_image_to_buffer") == 0);
      CHECK(rec_draw_count("draw:copy_buffer_to_image") == 0);

      /* 组数：背景按目标矩形；每路按裁剪框的右、下边界；输出按目标矩形的
       * 宽高，NV12 的色度一趟按向外取整的样本数。 */
      d3d12_video_vp_groups(cfg->ow, cfg->oh, &gx, &gy);
      CHECK(vproc_groups_at(3u, &right, &bottom) && right == gx && bottom == gy);
      for (i = 0; i < cfg->streams; ++i) {
         const int *dst = i == 0 ? cfg->dst : cfg->s1_dst;

         right = dst[2] != 0 ? (unsigned)dst[2] : cfg->ow;
         bottom = dst[3] != 0 ? (unsigned)dst[3] : cfg->oh;
         d3d12_video_vp_groups(right, bottom, &gx, &gy);
         CHECK(vproc_groups_at(6u + 3u * i, &right, &bottom) && right == gx &&
               bottom == gy);
      }
      d3d12_video_vp_groups(cfg->ow, cfg->oh, &gx, &gy);
      CHECK(vproc_groups_at(6u + 3u * cfg->streams, &right, &bottom) &&
            right == gx && bottom == gy);
      if (nv12_out) {
         d3d12_video_vp_chroma_groups(cfg->ow, cfg->oh, 0u, 0u, &gx, &gy);
         CHECK(vproc_groups_at(8u + 3u * cfg->streams, &right, &bottom) &&
               right == gx && bottom == gy);
      }

      /* 参数块：每路一份层参数块，输出一份接在后面。 */
      {
         const struct d3d12_video_vp_layer_params *blocks =
            (const struct d3d12_video_vp_layer_params *)(const void *)
               rec_params;
         const struct d3d12_video_vp_output_params *outp =
            (const struct d3d12_video_vp_output_params *)(const void *)
               (rec_params + cfg->streams * sizeof blocks[0]);

         CHECK(rec_params_size ==
               cfg->streams * sizeof blocks[0] + sizeof *outp);
         CHECK(blocks[0].format == in_fmt_code);
         if (cfg->streams > 1u)
            CHECK(blocks[1].format == in_fmt_code);
         CHECK(blocks[0].field ==
               (cfg->bob ? (int)pass : D3D12_VIDEO_VP_FIELD_PROGRESSIVE));
         CHECK(blocks[0].flags == 0u);
         CHECK(blocks[0].plane_alpha == (cfg->alpha_enable ? cfg->alpha : 1.0f));
         CHECK(outp->format == out_fmt_code);
         CHECK(outp->width == cfg->ow && outp->height == cfg->oh);
         CHECK(outp->origin0_x == 0u && outp->origin0_y == 0u);
         CHECK(outp->alpha_write == 1u);
         CHECK(outp->background[3] == 1.0f);
         if (cfg->alpha_fill == 1u) {
            CHECK(fabsf(outp->background[0] - (float)cfg->bg[0] / 255.0f) <
                  1e-6f);
            CHECK(fabsf(outp->background[1] - (float)cfg->bg[1] / 255.0f) <
                  1e-6f);
            CHECK(fabsf(outp->background[2] - (float)cfg->bg[2] / 255.0f) <
                  1e-6f);
         }
         if (cfg->dec_y != 0.0f) {
            CHECK(fabsf(blocks[0].decode[0] - cfg->dec_y) < 1e-3f);
            CHECK(fabsf(blocks[0].decode[2] - cfg->dec_cr) < 1e-3f);
            CHECK(fabsf(blocks[0].decode[3] - cfg->dec_bias) < 1e-3f);
            CHECK(blocks[0].decode[1] == 0.0f);
         }
         if (nv12_out) {
            CHECK(fabsf(outp->encode[0] - 0.256788f) < 1e-3f);
            CHECK(fabsf(outp->encode[3] - 0.0627451f) < 1e-3f);
         }
      }

      /* 关键行：这一种（输入格式、输出格式、路由、是否经暂存、是否 bob）的
       * 第一帧写一行。 */
      for (i = 0; i < cfg->streams; ++i)
         used += (size_t)snprintf(&in_codes[used], sizeof in_codes - used,
                                  i == 0u ? "%u" : ",%u", in_fmt_code);
      snprintf(want, sizeof want,
               "video: ProcessFrame route=panvk streams=%u in=%s out=%u "
               "target=%ux%u staged_in=0 staged_out=0 bob=%d",
               cfg->streams, in_codes, out_fmt_code, cfg->ow, cfg->oh,
               cfg->bob ? 1 : 0);
      CHECK(sink_contains(want));

      rec_end();
   }

   destroy_processor(vproc_mem);
}

/* 端到端用例：探针十四项的每个配置各录一帧（bob 两帧），逐项核对。 */
static void
case_vproc_table(void)
{
   unsigned i;

   for (i = 0; i < sizeof vproc_cfgs / sizeof vproc_cfgs[0]; ++i)
      vproc_run_cfg(&vproc_cfgs[i]);
}

/* 按 vp_layer.comp 与 vp_output.comp 的同式算式，把一个 AYUV 像素的四字节
 * （依次 V、U、Y、A）经层参数块的 decode 矩阵换算成 8 位 RGBA 输出。 */
static void
ayuv_eval_pixel(const float decode[12], const uint8_t bytes[4],
                uint8_t out_rgba[4])
{
   float yuva[4];
   float rgb[3];

   d3d12_video_vp_unpack_ayuv(d3d12_video_vp_ayuv_word(bytes), yuva);
   apply_matrix(decode, yuva, rgb);
   out_rgba[0] = (uint8_t)d3d12_video_vp_pack_unorm(rgb[0], 8u);
   out_rgba[1] = (uint8_t)d3d12_video_vp_pack_unorm(rgb[1], 8u);
   out_rgba[2] = (uint8_t)d3d12_video_vp_pack_unorm(rgb[2], 8u);
   out_rgba[3] = (uint8_t)d3d12_video_vp_pack_unorm(yuva[3], 8u);
}

/* AYUV 输入的通道映射与上传行长：
 *   1. 黑色有限范围像素（V=128、U=128、Y=16、A=255）换算输出 RGB (0,0,0)、A=255；
 *   2. 开发板实测 vproc_ayuv_in 的 64×64 输入图样（行距 256 字节）：经纹理拷贝
 *      计划拷入平面后，第 (4,4)、(12,4)、(20,4) 点分别输出黑 (0,0,0)、白
 *      (255,255,255)、灰 (128,128,128)；第 16 行同列的青、洋红、黄三块则对应
 *      每行错跨 4 行（1024 字节步长）时开发板实测读到的 (0,191,190)、(191,0,192)、
 *      (191,190,0)；
 *   3. 非对称高饱和彩色像素（V、U、Y、A 与 R、G、B 互不相等）：BT.601 与 BT.709
 *      有限范围下三通道与 alpha 均符合期望。 */
static void
case_ayuv_channel_and_upload(void)
{
   /* 探针 10 种 8×8 块色经 VprRgbToYuv（BT.601 有限范围）得到的 (V, U, Y, A) 字节。 */
   static const uint8_t k_ayuv_blocks[10][4] = {
      { 128u, 128u,  16u, 255u }, /* 0: 黑 (0, 0, 0) */
      { 128u, 128u, 235u, 255u }, /* 1: 白 (255, 255, 255) */
      { 128u, 128u, 126u, 255u }, /* 2: 灰 (128, 128, 128) */
      { 212u, 100u,  65u, 255u }, /* 3: 红 (191, 0, 0) */
      {  58u,  72u, 112u, 255u }, /* 4: 绿 (0, 191, 0) */
      { 114u, 212u,  35u, 255u }, /* 5: 蓝 (0, 0, 191) */
      {  44u, 156u, 131u, 255u }, /* 6: 青 (0, 191, 191) */
      { 198u, 184u,  84u, 255u }, /* 7: 洋红 (191, 0, 191) */
      { 142u,  44u, 161u, 255u }, /* 8: 黄 (191, 191, 0) */
      { 128u, 128u,  71u, 255u }, /* 9: 暗灰 (64, 64, 64) */
   };
   static const uint8_t black_px[4] = { 128u, 128u, 16u, 255u };
   static const uint8_t asym_601[4] = { 182u, 83u, 121u, 200u };
   static const uint8_t asym_709[4] = { 180u, 89u, 115u, 200u };
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer601[1];
   struct d3d12_video_vp_layer_params layer709[1];
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in[1];
   D3D12DDIARG_CREATERESOURCE_0109 tex_desc;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT fp_layout;
   struct d3d12_tcopy_footprint fp;
   struct d3d12_tcopy_plan copy_plan;
   uint8_t upload_buf[64u * 256u];
   uint8_t image_buf[64u * 256u];
   uint8_t rgba[4];
   unsigned x;
   unsigned y;

   memset(planes, 0, sizeof planes);
   planes[0].plane[0] = plane_of(0x1000, 256, 64, 64, 64.0f);
   planes[1].plane[0] = plane_of(0x3000, 256, 64, 64, 64.0f);

   make_processor(0, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_AYUV,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P601, 64, 64);
   frame_args(&out, in, 1, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
   CHECK(build_one(0, &out, in, 1, planes, layer601, &output, &plan) == 1);
   CHECK(layer601[0].format == D3D12_VIDEO_VP_FMT_AYUV);

   make_processor(1, 1, DXGI_FMT_TEST_B8G8R8A8_UNORM,
                  DXGI_CS_TEST_RGB_FULL_G22_NONE_P709, DXGI_FMT_TEST_AYUV,
                  DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 64, 64);
   CHECK(build_one(1, &out, in, 1, planes, layer709, &output, &plan) == 1);

   /* 1. 黑色有限范围 AYUV 像素 (128,128,16,255) -> (0,0,0,255)。 */
   ayuv_eval_pixel(layer601[0].decode, black_px, rgba);
   CHECK(rgba[0] == 0u && rgba[1] == 0u && rgba[2] == 0u && rgba[3] == 255u);
   ayuv_eval_pixel(layer709[0].decode, black_px, rgba);
   CHECK(rgba[0] == 0u && rgba[1] == 0u && rgba[2] == 0u && rgba[3] == 255u);

   /* 2. 开发板实测 vproc_ayuv_in 64×64 图样的上传与块中心读数。 */
   for (y = 0u; y < 64u; ++y) {
      for (x = 0u; x < 64u; ++x) {
         unsigned idx = ((y / 8u) * 8u + (x / 8u)) % 10u;

         memcpy(&upload_buf[y * 256u + x * 4u], k_ayuv_blocks[idx], 4u);
      }
   }
   memset(&tex_desc, 0, sizeof tex_desc);
   tex_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   tex_desc.Width = 64u;
   tex_desc.Height = 64u;
   tex_desc.DepthOrArraySize = 1u;
   tex_desc.MipLevels = 1u;
   tex_desc.Format = DXGI_FORMAT_AYUV;
   tex_desc.SampleDesc.Count = 1u;
   tex_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;

   memset(&fp_layout, 0, sizeof fp_layout);
   fp_layout.Format = DXGI_FORMAT_AYUV;
   fp_layout.PhysicalWidth = 64u;
   fp_layout.PhysicalHeight = 64u;
   fp_layout.PhysicalDepth = 1u;
   fp_layout.Pitch = 256u;
   fp_layout.SlicePitch = 16384u;

   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &fp_layout, 0u,
            DXGI_FORMAT_AYUV, false, &fp) == D3D12_TCOPY_OK);
   CHECK(fp.block_bytes == 4u && fp.block_width == 1u && fp.block_height == 1u);
   CHECK(d3d12_tcopy_plan_buffer_to_image(&tex_desc, 0u, &fp, 0u, 0u, 0u, NULL,
                                          &copy_plan) == D3D12_TCOPY_OK);
   CHECK(copy_plan.buffer_row_length == 64u);
   CHECK(copy_plan.image_extent[0] == 64u && copy_plan.image_extent[1] == 64u);

   /* 按 VkImage（R8G8B8A8_UNORM，每纹素 4 字节）的拷贝语义模拟缓冲到图像：
    * 源缓冲行步长 = buffer_row_length × 4 字节。 */
   memset(image_buf, 0, sizeof image_buf);
   for (y = 0u; y < copy_plan.image_extent[1]; ++y) {
      uint32_t src_off = (uint32_t)copy_plan.buffer_offset +
                         y * copy_plan.buffer_row_length * 4u;

      memcpy(&image_buf[y * 256u], &upload_buf[src_off],
             copy_plan.image_extent[0] * 4u);
   }

   /* 第 (4,4)、(12,4)、(20,4) 点的实测输入像素：(128,128,16,255)、
    * (128,128,235,255)、(128,128,126,255)，输出分别为黑、白、灰。 */
   CHECK(memcmp(&image_buf[4u * 256u + 4u * 4u], black_px, 4u) == 0);
   ayuv_eval_pixel(layer601[0].decode, &image_buf[4u * 256u + 4u * 4u], rgba);
   CHECK(rgba[0] == 0u && rgba[1] == 0u && rgba[2] == 0u && rgba[3] == 255u);
   ayuv_eval_pixel(layer601[0].decode, &image_buf[4u * 256u + 12u * 4u], rgba);
   CHECK(rgba[0] == 255u && rgba[1] == 255u && rgba[2] == 255u &&
         rgba[3] == 255u);
   ayuv_eval_pixel(layer601[0].decode, &image_buf[4u * 256u + 20u * 4u], rgba);
   CHECK(rgba[0] == 128u && rgba[1] == 128u && rgba[2] == 128u &&
         rgba[3] == 255u);

   /* 第 16 行（即源行步长误按 1024 字节时 y=4 落到的第 4×4=16 行）的青、洋红、
    * 黄像素输出：与开发板实测旧读数 (0,191,190)、(191,0,192)、(191,190,0) 一致。 */
   ayuv_eval_pixel(layer601[0].decode, &image_buf[16u * 256u + 4u * 4u], rgba);
   CHECK(rgba[0] == 0u && rgba[1] == 191u && rgba[2] == 190u &&
         rgba[3] == 255u);
   ayuv_eval_pixel(layer601[0].decode, &image_buf[16u * 256u + 12u * 4u], rgba);
   CHECK(rgba[0] == 191u && rgba[1] == 0u && rgba[2] == 192u &&
         rgba[3] == 255u);
   ayuv_eval_pixel(layer601[0].decode, &image_buf[16u * 256u + 20u * 4u], rgba);
   CHECK(rgba[0] == 191u && rgba[1] == 190u && rgba[2] == 0u &&
         rgba[3] == 255u);

   /* 3. 非对称高饱和彩色像素（RGB 208,96,32 对应的 V、U、Y、A 四分量互不相等）：
    * 校验 BT.601 与 BT.709 有限范围下 R、G、B 与 alpha 四通道均无对调。 */
   ayuv_eval_pixel(layer601[0].decode, asym_601, rgba);
   CHECK(rgba[0] == 208u && rgba[1] == 96u && rgba[2] == 31u &&
         rgba[3] == 200u);
   ayuv_eval_pixel(layer709[0].decode, asym_709, rgba);
   CHECK(rgba[0] == 208u && rgba[1] == 96u && rgba[2] == 33u &&
         rgba[3] == 200u);
}

int
main(void)
{
   static const struct d3d12_policy_input accept_input = {
      "d3d12videovptest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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
   d3d12_fake_backend_install();
   d3d12_video_facts_set_test_kmt(&kmt);
   d3d12_video_facts_set_test_video_caps_env("");
   /* 处理一类按"已实现"报出：PROCESS_SUPPORT 才答支持（与能力用例的覆盖同一
    * 写法）。 */
   d3d12_video_caps_set_test_implemented(0, 1, 0);

   /* 设备视频表：填桩之后由视频区装能力分派、解码器 6 项、处理器 3 项与编码器
    * 6 项。 */
   memset(&video_table, 0, sizeof video_table);
   d3d12_ddi_stubs_video_device(&video_table);
   {
      struct d3d12_ddi_tables tables;

      memset(&tables, 0, sizeof tables);
      tables.video_device = &video_table;
      d3d12_ddi_area_video(&tables);
   }
   CHECK(video_table.pfnCalcPrivateVideoProcessorSize ==
         d3d12_video_vp_calc_private_size);
   CHECK(video_table.pfnCreateVideoProcessor == d3d12_video_vp_create);
   CHECK(video_table.pfnDestroyVideoProcessor == d3d12_video_vp_destroy);

   /* 视频特性版本 44 的设备视频表 0110：从基表换成 _0106 版的两个建处理器
    * 入口，其余项沿用基表。 */
   memset(&video_table_0110, 0, sizeof video_table_0110);
   d3d12_video_ddi_ver_fill_device_0110(&video_table_0110, &video_table);
   CHECK(video_table_0110.pfnCalcPrivateVideoProcessorSize ==
         d3d12_ddi_0110_pfnCalcPrivateVideoProcessorSize);
   CHECK(video_table_0110.pfnCreateVideoProcessor ==
         d3d12_ddi_0110_pfnCreateVideoProcessor);
   CHECK(video_table_0110.pfnDestroyVideoProcessor == d3d12_video_vp_destroy);

   open_case();
   case_size();
   case_one_stream();
   case_eight_streams();
   case_pair();
   case_fields();
   case_output();
   case_agree();
   case_once();
   case_create_0106();
   case_undefined();
   case_samples();
   case_encode_nv12();
   case_rotate90();
   case_flip_vertical();
   case_padded_plane();
   case_chroma_offset();
   case_plane_alpha();
   case_color_space();
   case_plan_skip();

   /* 录制入口：处理列表表装的是本测试的录制入口，逐项核对调用序列与暂存。 */
   rec_setup_tables();
   case_record_basic();
   case_record_reserved_output();
   case_record_0106_same();
   case_lut_record();
   case_lut_spacing();
   case_lut_nv12();
   case_lut_nv12_rgb_out();
   case_lut_rgb_yuv_out();
   case_lut_rejects();
   case_record_staged_output();
   case_record_two_streams();
   case_record_chroma_groups();
   case_record_target_outside();
   case_record_rejects();
   case_record_twice();
   case_record_predicated();
   case_record_predicated_staged_output();
   case_alpha_destination();
   case_alpha_source_stream();
   case_alpha_background_nv12();
   case_deinterlace_fields();
   case_filter_clamp();
   case_vproc_table();
   case_ayuv_channel_and_upload();

   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_video_vp_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
