/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：VID-D12V
 */

/*
 * 编码的端到端单测（模块文档 rk3588gpu-win/docs/video/d3d12-video/encoder/）。
 *
 * 一台假设备、一条编码队列与一条解析队列（mesa 的两条编码队列：A 执行
 * EncodeFrame 之后信号 LastSlice，B 等它再执行 ResolveEncoderOutputMetadata）。
 * 四条用例：
 *   1. H.264 HIGH 1280×720、POC 类型 0、CQP 26 的 IDR 帧；
 *   2. 同一尺寸的 H.264 POC 类型 2 的 P 帧（编码核把片写进堆内暂存前半）；
 *   3. HEVC MAIN 1920×1080、CBR 的 IDR 帧，输入不能直读，先走输入拷贝的伴随段；
 *   4. 解析队列抢在编码队列整批之前执行，假件按操作串报次序错。
 *
 * 假后端不执行命令缓冲里的拷贝。编码的元数据伴随段、POC 类型 2 的片拷贝与解析的
 * 96 字节拷贝在录制时把参数记进假后端的调用记录，本文件按记录重放这些拷贝，再从
 * 可读元数据缓冲逐字段核对。拷贝的参数、元数据的内容、写表与用户序号都由驱动给，
 * 重放的只有"GPU 执行拷贝"这一步。
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_deferred.h"
#include "d3d12_video_enc.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_list.h"
#include "d3d12_video_res.h"

#include "lib/kmod/pan_wddm_kmod_video.h"

#include "rk3588gpu_wddm.h"
#include "rockchip/vcore/vcore_c.h"

#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif
#include <d3dkmthk.h>

#include "d3d12_fake_backend.h"
#include "d3d12_fake_kmod.h"
#include "d3d12_fake_rt.h"
#include "venc_bits.h"

static int fails;

#define CHECK(cond)                                                           \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                    \
         fails++;                                                              \
      }                                                                        \
   } while (0)

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[64 * 1024];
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

/* 收集到的日志里是否出现过 needle。 */
static int
sink_contains(const char *needle)
{
   return needle != NULL && strstr(sink_buf, needle) != NULL;
}

/* ---- 假的 gdi32（与编码执行的单测同一份，缩成一台适配器） ------------------ */

/* H.264、HEVC 两个编码开关与 H.264 LTR 开关。 */
static unsigned g_enc_on[2] = { 1u, 1u };
static unsigned g_h264_ltr_on = 0u;
/* 建 H.264 编码器时是否开 CABAC：POC 类型 2 的片来自 CAVLC 的一组，用例关掉。 */
static unsigned g_h264_cabac = 1u;

static const wchar_t *const node_names[4] = {
   L"Mali-G610 CSF", L"VDPU381", L"VDPU981", L"VEPU580",
};
static const unsigned node_engine[4] = {
   DXGK_ENGINE_TYPE_3D, DXGK_ENGINE_TYPE_VIDEO_DECODE,
   DXGK_ENGINE_TYPE_VIDEO_DECODE, DXGK_ENGINE_TYPE_VIDEO_ENCODE,
};
static const WCHAR *const enc_switch_names[3] = {
   D3D12_VIDEO_ENC_SWITCH_H264, D3D12_VIDEO_ENC_SWITCH_HEVC,
   D3D12_VIDEO_ENC_SWITCH_H264_LTR,
};

static void
fake_node_name(WCHAR *dst, const wchar_t *src)
{
   size_t i;

   for (i = 0; src[i] != 0 && i + 1 < DXGK_MAX_METADATA_NAME_LENGTH; ++i)
      dst[i] = src[i];
   dst[i] = 0;
}

static NTSTATUS APIENTRY
fake_enum_adapters2(CONST D3DKMT_ENUMADAPTERS2 *e)
{
   D3DKMT_ENUMADAPTERS2 *m = (D3DKMT_ENUMADAPTERS2 *)e;

   if (m->pAdapters == NULL) {
      m->NumAdapters = 1;
      return (NTSTATUS)0xC0000023L;
   }
   if (m->NumAdapters < 1)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   m->pAdapters[0].hAdapter = (D3DKMT_HANDLE)1;
   m->pAdapters[0].AdapterLuid.HighPart = 0;
   m->pAdapters[0].AdapterLuid.LowPart = 1;
   m->pAdapters[0].NumOfSources = 1;
   m->pAdapters[0].bPrecisePresentRegionsPreferred = FALSE;
   return 0;
}

static NTSTATUS APIENTRY
fake_query_adapter_info(CONST D3DKMT_QUERYADAPTERINFO *q)
{
   if (q->hAdapter != (D3DKMT_HANDLE)1)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   switch (q->Type) {
   case KMTQAITYPE_ADAPTERTYPE: {
      D3DKMT_ADAPTERTYPE *t = (D3DKMT_ADAPTERTYPE *)q->pPrivateDriverData;

      memset(t, 0, sizeof *t);
      t->Paravirtualized = 1;
      t->RenderSupported = 1;
      return 0;
   }
   case KMTQAITYPE_UMDRIVERPRIVATE: {
      unsigned char *buf = (unsigned char *)q->pPrivateDriverData;
      RKG_QAI_PRIV_HDR h;

      memset(&h, 0, sizeof h);
      h.Magic = RKG_QAI_PRIV_MAGIC;
      h.Version = (uint16_t)RKG_QAI_PRIV_VERSION;
      h.Type = (uint16_t)RKG_QAI_VERSION;
      h.PayloadSize = 152;
      memcpy(buf, &h, sizeof h);
      return 0;
   }
   case KMTQAITYPE_NODEMETADATA: {
      D3DKMT_NODEMETADATA *md = (D3DKMT_NODEMETADATA *)q->pPrivateDriverData;
      unsigned ordinal = md->NodeOrdinalAndAdapterIndex & 0xFFFFu;

      if (ordinal > 3u)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      md->NodeData.EngineType = (DXGK_ENGINE_TYPE)node_engine[ordinal];
      fake_node_name(md->NodeData.FriendlyName, node_names[ordinal]);
      return 0;
   }
   case KMTQAITYPE_QUERYREGISTRY: {
      D3DDDI_QUERYREGISTRY_INFO *info =
         (D3DDDI_QUERYREGISTRY_INFO *)q->pPrivateDriverData;
      unsigned i;

      if (info->QueryType != (D3DDDI_QUERYREGISTRY_TYPE)1u ||
          info->ValueType != REG_DWORD)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      for (i = 0; i < 3u; ++i)
         if (wcscmp(info->ValueName, enc_switch_names[i]) == 0)
            break;
      if (i == 3u)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      info->Status = 0;
      info->OutputValueSize = 4;
      info->OutputDword = i < 2u ? g_enc_on[i] : (g_h264_ltr_on ? 1u : 0u);
      return 0;
   }
   default:
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   }
}

static NTSTATUS APIENTRY
fake_escape(CONST D3DKMT_ESCAPE *esc)
{
   rkgpu_esc_hdr *h;
   rkgpu_video_state *vs;

   if (esc->hAdapter != (D3DKMT_HANDLE)1 ||
       esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE || esc->hDevice != 0 ||
       esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   h = (rkgpu_esc_hdr *)esc->pPrivateDriverData;
   vs = (rkgpu_video_state *)((unsigned char *)esc->pPrivateDriverData +
                              RKGPU_ESC_ARGS_OFFSET);
   vs->Size = 104;
   vs->Version = 2;
   vs->Nodes = 3;
   vs->VideoEnable = 1;
   vs->Running = 1;
   h->args_size = 104;
   h->status = 0;
   return 0;
}

static NTSTATUS APIENTRY
fake_close_adapter(CONST D3DKMT_CLOSEADAPTER *c)
{
   (void)c;
   return 0;
}

/* ---- 设备与 DDI 表 -------------------------------------------------------- */

static const struct d3d12_policy_input accept_input = {
   "d3d12videoence2etest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
   NULL, NULL, NULL, NULL,
};
static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };
static const struct d3d12_video_facts_kmt fake_kmt = {
   .enum_adapters2 = (void *)fake_enum_adapters2,
   .query_adapter_info = (void *)fake_query_adapter_info,
   .escape = (void *)fake_escape,
   .close_adapter = (void *)fake_close_adapter,
};

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 video_table;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 encode_list_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 encode_queue_table;
static D3D12DDIARG_OPENADAPTER open_args;

static _Alignas(16) unsigned char enc_mem[12288];
/* 编码器堆对象的私有内存：H.264 要三份内部堆的存储（输入副本面与暂存两半），
 * 单测的上限由编码对象的单测一条核对（回答不小于私有内存的大小）。 */
static _Alignas(16) unsigned char enc_heap_mem[8192];

/* 池、录制器、列表与队列对象各占一块静态内存。编码队列与解析队列各一组。 */
#define TEST_POOL_BYTES 1024u
#define TEST_RECORDER_BYTES 256u
#define TEST_LIST_BYTES 4096u
#define TEST_QUEUE_BYTES 4096u

static _Alignas(16) unsigned char pool_mem[TEST_POOL_BYTES];
static _Alignas(16) unsigned char recorder_mem[TEST_RECORDER_BYTES];
static _Alignas(16) unsigned char list_mem[TEST_LIST_BYTES];
static _Alignas(16) unsigned char queue_mem[TEST_QUEUE_BYTES];
static _Alignas(16) unsigned char pool2_mem[TEST_POOL_BYTES];
static _Alignas(16) unsigned char recorder2_mem[TEST_RECORDER_BYTES];
static _Alignas(16) unsigned char list2_mem[TEST_LIST_BYTES];
static _Alignas(16) unsigned char queue2_mem[TEST_QUEUE_BYTES];

static _Alignas(16) unsigned char res_heap_mem[6][4096];
static _Alignas(16) unsigned char res_mem[6][1024];

static const D3D12DDI_CLEAR_VALUES clear_values = {
   .Format = DXGI_FORMAT_NV12,
   .Color = { 0.0f, 0.0f, 0.0f, 0.0f },
};

enum {
   RES_INPUT = 0,
   RES_RECON = 1,
   RES_REF = 2,
   RES_BITSTREAM = 3,
   RES_METADATA = 4,
   RES_METADATA_READABLE = 5,
   RES_COUNT = 6,
};

#define BITSTREAM_BYTES (1ull << 20)
#define METADATA_BYTES 65536ull

/* 提交给编码作业的码流偏移：与编码库要求的 8 字节对齐一致，前面留给参数集。 */
#define BITSTREAM_OFFSET 32ull

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev_mem;
   return h;
}

static void
setup_tables(void)
{
   struct d3d12_ddi_tables tables;
   D3D12DDI_HRTTABLE hrt;

   memset(&core_table, 0, sizeof(core_table));
   memset(&encode_queue_table, 0, sizeof(encode_queue_table));
   memset(&encode_list_table, 0, sizeof(encode_list_table));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
   d3d12_ddi_area_memory(&tables);
   d3d12_ddi_area_command_lists(&tables);
   d3d12_ddi_area_queues(&tables);

   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)0xA11CE5u;
   CHECK(SUCCEEDED(rt.funcs.pfnFillDDITable(
      open_args.hAdapter, D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE,
      &encode_list_table, sizeof(encode_list_table), 0, hrt)));
   CHECK(SUCCEEDED(rt.funcs.pfnFillDDITable(
      open_args.hAdapter, D3D12DDI_TABLE_TYPE_0053_COMMAND_QUEUE_VIDEO_ENCODE,
      &encode_queue_table, sizeof(encode_queue_table), 0, hrt)));

   d3d12_ddi_stubs_video_device(&video_table);
   memset(&tables, 0, sizeof(tables));
   tables.video_device = &video_table;
   d3d12_ddi_area_video(&tables);
}

static void
open_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&open_args, 0, sizeof(open_args));
   CHECK(SUCCEEDED(d3d12_fake_rt_open(&rt, &open_args)));
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(SUCCEEDED(d3d12_device_create(open_args.hAdapter, &args)));
   setup_tables();
}

static void
close_device(void)
{
   d3d12_device_destroy(make_device());
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

/* ---- 假 kmod 与 0xE0A ----------------------------------------------------- */

static struct d3d12_fake_kmod fake_kmod;
static struct pan_wddm_xport kmod_xport;
static NTSTATUS (*saved_escape)(void *, D3DKMT_ESCAPE *, uint64_t);
static struct pan_kmod_dev *kmod_device;

static rkgpu_video_enc_result fake_result;
static uint32_t fake_result_calls;
static const uint32_t *fake_pass_bytes;
static const uint32_t *fake_pass_qpsum;

/* 假 0xE0A：入参与出参在同一块缓冲的同一偏移，先把用户序号取出再写出参。 */
static NTSTATUS
test_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   rkgpu_esc_hdr *h;
   rkgpu_esc_video_enc_result_in *in;
   rkgpu_video_enc_result *out;

   if (args == NULL || args->pPrivateDriverData == NULL)
      return saved_escape(ctx, args, hcontext);
   h = (rkgpu_esc_hdr *)args->pPrivateDriverData;
   if (h->code != (uint32_t)RKGPU_ESC_VIDEO_ENC_RESULT)
      return saved_escape(ctx, args, hcontext);

   in = (rkgpu_esc_video_enc_result_in *)((uint8_t *)h + RKGPU_ESC_ARGS_OFFSET);
   out = (rkgpu_video_enc_result *)((uint8_t *)h + RKGPU_ESC_ARGS_OFFSET);
   {
      uint64_t seq = in->seq;
      uint32_t call_idx = fake_result_calls++;

      *out = fake_result;
      out->Size = (uint32_t)sizeof(*out);
      out->Version = (uint32_t)RKGPU_VIDEO_ENC_RESULT_VERSION;
      out->UserSeq = seq;
      if (fake_pass_bytes != NULL && call_idx < 2u) {
         out->BsBytes = fake_pass_bytes[call_idx];
         out->QpSum = fake_pass_qpsum[call_idx];
      }
   }
   h->args_size = (uint32_t)sizeof(*out);
   h->status = 0;
   return 0;
}

static void
open_kmod(void)
{
   d3d12_fake_kmod_init(&fake_kmod);
   fake_kmod.props = true;
   saved_escape = fake_kmod.escape_xport.escape;
   kmod_xport = fake_kmod.escape_xport;
   kmod_xport.escape = test_escape;
   kmod_device = d3d12_fake_kmod_build_dev(&fake_kmod, &kmod_xport);
   CHECK(kmod_device != NULL);
   /* 建出物理设备之后前端不再持有 kmod 设备；单测把它放回这一项，0xE0A 的
    * 执行侧按这一项取。 */
   dev_mem.kmod_device = kmod_device;
}

static void
close_kmod(void)
{
   dev_mem.kmod_device = NULL;
   if (kmod_device != NULL) {
      pan_kmod_dev_destroy(kmod_device);
      kmod_device = NULL;
   }
}

/* ---- 编码器、堆与资源 ----------------------------------------------------- */

static D3D12DDI_HRESOURCE
handle_at(unsigned index)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = res_mem[index];
   return h;
}

static uint64_t
align64k(uint64_t bytes)
{
   return (bytes + 65535u) / 65536u * 65536u;
}

static void
args_h264(D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *a,
          D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 *prof,
          D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 *cfg)
{
   memset(a, 0, sizeof(*a));
   memset(cfg, 0, sizeof(*cfg));
   *prof = D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
   /* 缺省开 CABAC（mesa 的缺省）；POC 类型 2 的一组片是 CAVLC，由 g_h264_cabac
    * 关掉。 */
   cfg->ConfigurationFlags =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAGS_0080)
         ((g_h264_cabac ? VENC_D3D12_H264_FLAG_CABAC_ENCODING : 0u) |
          VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM);
   cfg->DirectModeConfig =
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080_DISABLED;
   cfg->DisableDeblockingFilterConfig =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODES_0082_0)
         VENC_D3D12_H264_DEBLOCK_ALL;
   a->NodeMask = 1;
   a->Flags = D3D12DDI_VIDEO_ENCODER_FLAG_0080_NONE;
   a->EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   a->EncodeProfile.DataSize = sizeof(*prof);
   a->EncodeProfile.pH264Profile = prof;
   a->InputFormat = DXGI_FORMAT_NV12;
   a->CodecConfiguration.DataSize = sizeof(*cfg);
   a->CodecConfiguration.pH264Config = cfg;
   a->MaxMotionEstimationPrecision =
      D3D12DDI_VIDEO_ENCODER_MOTION_ESTIMATION_PRECISION_MODE_0080_MAXIMUM;
}

static void
args_hevc(D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *a,
          D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 *prof,
          D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 *cfg)
{
   memset(a, 0, sizeof(*a));
   memset(cfg, 0, sizeof(*cfg));
   *prof = D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080_MAIN;
   cfg->ConfigurationFlags =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAGS_0082_0)
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_ENABLE_SAO_FILTER;
   cfg->MinLumaCodingUnitSize =
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_8x8;
   cfg->MaxLumaCodingUnitSize =
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_64x64;
   cfg->MinLumaTransformUnitSize =
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_4x4;
   cfg->MaxLumaTransformUnitSize =
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_32x32;
   cfg->max_transform_hierarchy_depth_inter = VENC_H265_MAX_TR_DEPTH;
   cfg->max_transform_hierarchy_depth_intra = VENC_H265_MAX_TR_DEPTH;
   a->NodeMask = 1;
   a->Flags = D3D12DDI_VIDEO_ENCODER_FLAG_0080_NONE;
   a->EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   a->EncodeProfile.DataSize = sizeof(*prof);
   a->EncodeProfile.pHEVCProfile = prof;
   a->InputFormat = DXGI_FORMAT_NV12;
   a->CodecConfiguration.DataSize = sizeof(*cfg);
   a->CodecConfiguration.pHEVCConfig = cfg;
   a->MaxMotionEstimationPrecision =
      D3D12DDI_VIDEO_ENCODER_MOTION_ESTIMATION_PRECISION_MODE_0080_MAXIMUM;
}

static void
heap_args_h264(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *a,
               D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 *prof,
               D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 *lvl,
               D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 *res,
               UINT count)
{
   memset(a, 0, sizeof(*a));
   *prof = D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
   *lvl = D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41;
   a->NodeMask = 1;
   a->Flags = D3D12DDI_VIDEO_ENCODER_HEAP_FLAG_NONE_0080;
   a->EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   a->EncodeProfile.DataSize = sizeof(*prof);
   a->EncodeProfile.pH264Profile = prof;
   a->EncodeLevel.DataSize = sizeof(*lvl);
   a->EncodeLevel.pH264LevelSetting = lvl;
   a->pResolutionList = res;
   a->ResolutionsListCount = count;
}

static void
heap_args_hevc(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *a,
               D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 *prof,
               D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 *lvl,
               D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 *res,
               UINT count)
{
   memset(a, 0, sizeof(*a));
   *prof = D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080_MAIN;
   memset(lvl, 0, sizeof(*lvl));
   lvl->Level = D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_41;
   lvl->Tier = D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN;
   a->NodeMask = 1;
   a->Flags = D3D12DDI_VIDEO_ENCODER_HEAP_FLAG_NONE_0080;
   a->EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   a->EncodeProfile.DataSize = sizeof(*prof);
   a->EncodeProfile.pHEVCProfile = prof;
   a->EncodeLevel.DataSize = sizeof(*lvl);
   a->EncodeLevel.pHEVCLevelSetting = lvl;
   a->pResolutionList = res;
   a->ResolutionsListCount = count;
}

static HRESULT
enc_create(const D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *args)
{
   D3D12DDI_HVIDEOENCODER_0080 h;

   memset(enc_mem, 0, sizeof(enc_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = enc_mem;
   return video_table.pfnCreateVideoEncoder(make_device(), args, h);
}

static HRESULT
heap_create(const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *args)
{
   D3D12DDI_HVIDEOENCODERHEAP_0080 h;

   memset(enc_heap_mem, 0, sizeof(enc_heap_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = enc_heap_mem;
   return video_table.pfnCreateVideoEncoderHeap(make_device(), args, h);
}

static void
enc_destroy(void)
{
   D3D12DDI_HVIDEOENCODER_0080 h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = enc_mem;
   video_table.pfnDestroyVideoEncoder(make_device(), h);
}

static void
heap_destroy(void)
{
   D3D12DDI_HVIDEOENCODERHEAP_0080 h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = enc_heap_mem;
   video_table.pfnDestroyVideoEncoderHeap(make_device(), h);
}

/* 视频纹理的公共层布局：算建堆的字节数用。 */
static struct d3d12_video_res_layout tex_layout;

static struct d3d12_device_backend test_backend;

static void
install_test_backend(void)
{
   test_backend = *d3d12_fake_backend_table();
   d3d12_fake_backend_video_images(&test_backend);
   dev_mem.backend = &test_backend;
}

static D3D12DDIARG_CREATERESOURCE_0109
texture_desc(unsigned width, unsigned height, D3D12DDI_RESOURCE_FLAGS_0003 flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 d;

   memset(&d, 0, sizeof(d));
   d.ResourceType = D3D12DDI_RT_TEXTURE2D;
   d.Width = width;
   d.Height = height;
   d.DepthOrArraySize = 1;
   d.MipLevels = 1;
   d.Format = DXGI_FORMAT_NV12;
   d.SampleDesc.Count = 1;
   d.Layout = D3D12DDI_TL_UNDEFINED;
   d.Flags = flags;
   d.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return d;
}

static D3D12DDIARG_CREATERESOURCE_0109
buffer_desc(uint64_t width)
{
   D3D12DDIARG_CREATERESOURCE_0109 d;

   memset(&d, 0, sizeof(d));
   d.ResourceType = D3D12DDI_RT_BUFFER;
   d.Width = width;
   d.Height = 1;
   d.DepthOrArraySize = 1;
   d.MipLevels = 1;
   d.Format = DXGI_FORMAT_UNKNOWN;
   d.SampleDesc.Count = 1;
   d.Layout = D3D12DDI_TL_ROW_MAJOR;
   d.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return d;
}

/* 建一块堆加一个资源。cpu_visible 为真时建能映射的堆（写回），并把映射交回
 * *out_cpu：单测按录制的拷贝重放之后要从这块内存读结果。 */
static HRESULT
create_resource(unsigned index, D3D12DDI_HEAP_FLAGS flags, uint64_t heap_bytes,
                const D3D12DDIARG_CREATERESOURCE_0109 *desc, int cpu_visible,
                void **out_cpu)
{
   D3D12DDIARG_CREATEHEAP_0001 hd;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hRes;
   HRESULT hr;

   if (out_cpu != NULL)
      *out_cpu = NULL;
   memset(res_heap_mem[index], 0, sizeof(res_heap_mem[index]));
   memset(res_mem[index], 0, sizeof(res_mem[index]));
   memset(&hd, 0, sizeof(hd));
   hd.ByteSize = heap_bytes;
   hd.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   hd.CPUPageProperty = cpu_visible ? D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK
                                    : D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   hd.Flags = flags;
   hd.CreationNodeMask = 1;
   hd.VisibleNodeMask = 1;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = res_heap_mem[index];
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   hRTHeap.handle = (void *)(uintptr_t)(0x40000700u + index);
   memset(&session, 0, sizeof(session));
   memset(&hRes, 0, sizeof(hRes));
   hRes.pDrvPrivate = res_mem[index];
   hr = core_table.pfnCreateHeapAndResource(
      make_device(), &hd, hHeap, hRTHeap, desc, &clear_values, session, hRes);
   if (SUCCEEDED(hr) && cpu_visible && out_cpu != NULL)
      CHECK(core_table.pfnMapHeap(make_device(), hHeap, out_cpu) == S_OK);
   return hr;
}

static HRESULT
create_texture(unsigned index, unsigned w, unsigned h,
               D3D12DDI_RESOURCE_FLAGS_0003 flags, int short_mapping)
{
   D3D12DDIARG_CREATERESOURCE_0109 d;
   unsigned kind =
      ((uint64_t)flags &
       (uint64_t)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) != 0u
         ? D3D12_VIDEO_RES_KIND_ENCODE_REF
         : D3D12_VIDEO_RES_KIND_PLAIN;
   uint64_t bytes;
   HRESULT hr;

   if (!d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, w, h, 1, kind,
                                    &tex_layout))
      return E_FAIL;
   d = texture_desc(w, h, flags);
   /* 正常资源按整片分配，堆按 64 KiB 取整。short_mapping 在建成之后把纹理布局
    * 的色度起点改到映射末尾，让直读判定为假；这只是录制路径的假资源，编码核不会
    * 真的读这一份（单测不执行拷贝）。 */
   bytes = align64k(tex_layout.total_size);
   hr = create_resource(index, D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, bytes, &d,
                        0, NULL);
   if (SUCCEEDED(hr) && short_mapping) {
      struct d3d12_resource *resource =
         (struct d3d12_resource *)res_mem[index];

      /* 色度起点放到"映射末尾减去一半行数"：编码核按对齐高度读会越界，而拷贝
       * 只拷可见的行，正好落在映射之内。 */
      resource->texture.video.plane_offset[1] =
         d3d12_heap_byte_size(d3d12_resource_heap(resource)) -
         (uint64_t)resource->texture.video.row_pitch * (h / 2u);
   }
   return hr;
}

static void
destroy_resource(unsigned index)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hRes;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = res_heap_mem[index];
   memset(&hRes, 0, sizeof(hRes));
   hRes.pDrvPrivate = res_mem[index];
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hRes);
}

/* ---- 列表与队列 ----------------------------------------------------------- */

static void
begin_list_at(void *pool, void *recorder, void *list)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pa;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 ra;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 la;
   D3D12DDIARG_RESETCOMMANDLIST_0040 rs;
   D3D12DDI_HCOMMANDPOOL_0040 hp;
   D3D12DDI_HCOMMANDRECORDER_0040 hr;
   D3D12DDI_HCOMMANDLIST hl;
   D3D12DDI_HRTCOMMANDLIST hrt;

   memset(pool, 0, TEST_POOL_BYTES);
   memset(recorder, 0, TEST_RECORDER_BYTES);
   memset(list, 0, TEST_LIST_BYTES);
   memset(&pa, 0, sizeof(pa));
   memset(&hp, 0, sizeof(hp));
   hp.pDrvPrivate = pool;
   CHECK(core_table.pfnCreateCommandPool(make_device(), &pa, hp) == S_OK);
   memset(&ra, 0, sizeof(ra));
   ra.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
   memset(&hr, 0, sizeof(hr));
   hr.pDrvPrivate = recorder;
   CHECK(core_table.pfnCreateCommandRecorder(make_device(), &ra, hr) == S_OK);
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(), hr, hp);
   memset(&la, 0, sizeof(la));
   la.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   la.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = &rt;
   CHECK(core_table.pfnCreateCommandList(make_device(), &la, hl, hrt) == S_OK);
   memset(&rs, 0, sizeof(rs));
   rs.hDrvCommandRecorder.pDrvPrivate = recorder;
   encode_list_table.pfnResetCommandList(hl, &rs);
}

static void
begin_list(void)
{
   begin_list_at(pool_mem, recorder_mem, list_mem);
}

static void
end_list_at(void *pool, void *recorder, void *list)
{
   D3D12DDI_HCOMMANDPOOL_0040 hp;
   D3D12DDI_HCOMMANDRECORDER_0040 hr;
   D3D12DDI_HCOMMANDLIST hl;

   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list;
   core_table.pfnDestroyCommandList(make_device(), hl);
   memset(&hr, 0, sizeof(hr));
   hr.pDrvPrivate = recorder;
   core_table.pfnDestroyCommandRecorder(make_device(), hr);
   memset(&hp, 0, sizeof(hp));
   hp.pDrvPrivate = pool;
   core_table.pfnDestroyCommandPool(make_device(), hp);
}

static void
end_list(void)
{
   end_list_at(pool_mem, recorder_mem, list_mem);
}

static HRESULT
create_encode_queue_at(void *memory)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hq;
   D3D12DDI_HRTCOMMANDQUEUE hrq;

   memset(memory, 0, TEST_QUEUE_BYTES);
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
   memset(&hq, 0, sizeof(hq));
   hq.pDrvPrivate = memory;
   memset(&hrq, 0, sizeof(hrq));
   hrq.handle = memory;
   return core_table.pfnCreateCommandQueue(make_device(), &args, hq, hrq);
}

static void
destroy_encode_queue_at(void *memory)
{
   D3D12DDI_HCOMMANDQUEUE hq;

   memset(&hq, 0, sizeof(hq));
   hq.pDrvPrivate = memory;
   core_table.pfnDestroyCommandQueue(make_device(), hq);
}

/* 关闭一张列表并在指定的队列上执行。 */
static void
execute_list_on_queue(void *list, void *queue)
{
   D3D12DDI_HCOMMANDLIST hl;
   D3D12DDI_HCOMMANDQUEUE hq;

   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list;
   encode_list_table.pfnCloseCommandList(hl);
   memset(&hq, 0, sizeof(hq));
   hq.pDrvPrivate = queue;
   encode_queue_table.pfnExecuteCommandLists(hq, 1, &hl);
}

/* ---- 一帧的入参（沿用编码执行单测的两组，按用例改 GOP 与码率） ------------ */

struct frame_inputs {
   unsigned codec;
   D3D12DDI_HRESOURCE input, recon, ref, bitstream, metadata;
   D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_DESC_0082_0 seq;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_DESC_0082_0 pic;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_0080_2 rc;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 cqp;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 cbr;
   union {
      D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_H264_0082_0 h264;
      D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_HEVC_0082_0 hevc;
   } gop;
   union {
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_0082_0 h264;
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC_0082_0 hevc;
   } codec_data;
   D3D12DDI_VIDEO_ENCODE_REFERENCE_FRAMES_0080 refs;
   union {
      D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080 h264[1];
      D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_HEVC_0082_0 hevc[1];
   } descriptors;
   UINT list0[1];
   UINT ref_subresources[1];
   D3D12DDI_HRESOURCE ref_textures[1];
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 in;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 out;
};

static void
inputs_apply(struct frame_inputs *f)
{
   f->seq.RateControl = f->rc;
   if (f->codec == D3D12_VIDEO_ENC_CODEC_H264) {
      f->seq.CodecGopSequence.DataSize = sizeof(f->gop.h264);
      f->seq.CodecGopSequence.pH264GroupOfPictures = &f->gop.h264;
      f->pic.PictureControlCodecData.DataSize = sizeof(f->codec_data.h264);
      f->pic.PictureControlCodecData.pH264PicData = &f->codec_data.h264;
   } else {
      f->seq.CodecGopSequence.DataSize = sizeof(f->gop.hevc);
      f->seq.CodecGopSequence.pHEVCGroupOfPictures = &f->gop.hevc;
      f->pic.PictureControlCodecData.DataSize = sizeof(f->codec_data.hevc);
      f->pic.PictureControlCodecData.pHEVCPicData = &f->codec_data.hevc;
   }
   f->pic.ReferenceFrames = f->refs;
   memset(&f->in, 0, sizeof(f->in));
   f->in.SequenceControlDesc = f->seq;
   f->in.PictureControlDesc = f->pic;
   f->in.hDrvInputTexture2D = f->input;
   memset(&f->out, 0, sizeof(f->out));
   f->out.CompressedBitstream.hDrvBuffer = f->bitstream;
   f->out.CompressedBitstream.Offset = BITSTREAM_OFFSET;
   f->out.ReconstructedPicture.hDrvTexture2D = f->recon;
   f->out.HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer = f->metadata;
}

static void
inputs_h264(struct frame_inputs *f, unsigned w, unsigned h, int idr, int qp)
{
   memset(f, 0, sizeof(*f));
   f->codec = D3D12_VIDEO_ENC_CODEC_H264;
   f->gop.h264.GOPLength = 60u;
   f->gop.h264.PPicturePeriod = 1u;
   f->gop.h264.pic_order_cnt_type = 0u;
   f->gop.h264.log2_max_frame_num_minus4 = 4u;
   f->gop.h264.log2_max_pic_order_cnt_lsb_minus4 = 5u;
   f->rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
   f->cqp.ConstantQP_FullIntracodedFrame = (UINT)qp;
   f->cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = (UINT)qp;
   f->cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = (UINT)qp;
   f->rc.ConfigParams.DataSize = sizeof(f->cqp);
   f->rc.ConfigParams.pConfiguration_CQP = &f->cqp;
   f->rc.TargetFrameRate.Numerator = 30u;
   f->rc.TargetFrameRate.Denominator = 1u;
   f->seq.IntraRefreshConfig.Mode =
      D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   f->seq.PictureTargetResolution.Width = w;
   f->seq.PictureTargetResolution.Height = h;
   f->seq.SelectedLayoutMode =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
   f->codec_data.h264.FrameType =
      idr ? D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_IDR_FRAME
          : D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_P_FRAME;
   f->codec_data.h264.pic_parameter_set_id = 0u;
   f->codec_data.h264.idr_pic_id = 0u;
   f->codec_data.h264.PictureOrderCountNumber = idr ? 0u : 2u;
   f->codec_data.h264.FrameDecodingOrderNumber = idr ? 0u : 1u;
   f->codec_data.h264.TemporalLayerIndex = 0u;
   f->pic.Flags =
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE;
}

static void
inputs_h264_p(struct frame_inputs *f)
{
   f->codec_data.h264.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_P_FRAME;
   f->codec_data.h264.PictureOrderCountNumber = 2u;
   f->codec_data.h264.FrameDecodingOrderNumber = 1u;
   f->list0[0] = 0u;
   f->codec_data.h264.List0ReferenceFramesCount = 1u;
   f->codec_data.h264.pList0ReferenceFrames = f->list0;
   f->codec_data.h264.ReferenceFramesReconPictureDescriptorsCount = 1u;
   f->codec_data.h264.pReferenceFramesReconPictureDescriptors =
      f->descriptors.h264;
   f->descriptors.h264[0].ReconstructedPictureResourceIndex = 0u;
   f->descriptors.h264[0].PictureOrderCountNumber = 0u;
   f->ref_textures[0] = f->ref;
   f->ref_subresources[0] = 0u;
   f->refs.NumTexture2Ds = 1u;
   f->refs.hDrvTexture2Ds = f->ref_textures;
   f->refs.pSubresources = f->ref_subresources;
}

/* POC 类型 2 的一帧：两个长度位取编码库单测里与这组片 NAL 相符的那一组。 */
static void
inputs_h264_poc2(struct frame_inputs *f, unsigned log2_frame_num,
                 unsigned log2_poc)
{
   f->gop.h264.pic_order_cnt_type = 2u;
   f->gop.h264.log2_max_frame_num_minus4 = log2_frame_num;
   f->gop.h264.log2_max_pic_order_cnt_lsb_minus4 = log2_poc;
}

static void
inputs_hevc(struct frame_inputs *f, unsigned w, unsigned h, int idr, int qp)
{
   memset(f, 0, sizeof(*f));
   f->codec = D3D12_VIDEO_ENC_CODEC_HEVC;
   f->gop.hevc.GOPLength = 60u;
   f->gop.hevc.PPicturePeriod = 1u;
   f->gop.hevc.log2_max_pic_order_cnt_lsb_minus4 = 5u;
   f->rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
   f->cqp.ConstantQP_FullIntracodedFrame = (UINT)qp;
   f->cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = (UINT)qp;
   f->cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = (UINT)qp;
   f->rc.ConfigParams.DataSize = sizeof(f->cqp);
   f->rc.ConfigParams.pConfiguration_CQP = &f->cqp;
   f->rc.TargetFrameRate.Numerator = 30u;
   f->rc.TargetFrameRate.Denominator = 1u;
   f->seq.IntraRefreshConfig.Mode =
      D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   f->seq.PictureTargetResolution.Width = w;
   f->seq.PictureTargetResolution.Height = h;
   f->seq.SelectedLayoutMode =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
   f->codec_data.hevc.FrameType =
      idr ? D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_IDR_FRAME
          : D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_P_FRAME;
   f->codec_data.hevc.slice_pic_parameter_set_id = 0u;
   f->codec_data.hevc.PictureOrderCountNumber = idr ? 0u : 2u;
   f->codec_data.hevc.TemporalLayerIndex = 0u;
   f->pic.Flags =
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE;
}

/* CBR 的一帧：目标码率与帧率取上游 MFT 的缺省（2 Mbit/s、30/1）。 */
static void
inputs_hevc_cbr(struct frame_inputs *f, uint32_t target_bps)
{
   f->cbr.TargetBitRate = target_bps;
   f->rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
   f->rc.ConfigParams.DataSize = sizeof(f->cbr);
   f->rc.ConfigParams.pConfiguration_CBR = &f->cbr;
}

static void
fill_inputs(struct frame_inputs *f, unsigned codec, unsigned w, unsigned h,
            int idr, int qp)
{
   if (codec == D3D12_VIDEO_ENC_CODEC_H264)
      inputs_h264(f, w, h, idr, qp);
   else
      inputs_hevc(f, w, h, idr, qp);
   f->input = handle_at(RES_INPUT);
   f->recon = handle_at(RES_RECON);
   f->ref = handle_at(RES_REF);
   f->bitstream = handle_at(RES_BITSTREAM);
   f->metadata = handle_at(RES_METADATA);
}

static void
record_frame(const struct frame_inputs *f)
{
   D3D12DDI_HCOMMANDLIST hl;
   D3D12DDI_HVIDEOENCODER_0080 he;
   D3D12DDI_HVIDEOENCODERHEAP_0080 hh;
   struct frame_inputs copy = *f;

   inputs_apply(&copy);
   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list_mem;
   memset(&he, 0, sizeof(he));
   he.pDrvPrivate = enc_mem;
   memset(&hh, 0, sizeof(hh));
   hh.pDrvPrivate = enc_heap_mem;
   encode_list_table.pfnEncodeFrame(hl, he, hh, &copy.in, &copy.out);
}

/* ---- 一帧的公共安排：编码器、堆、六个资源、两条队列 ---------------------- */

/* 三块按录制的拷贝重放时要写或读的缓冲的 CPU 指针。假队列不执行命令缓冲，单测按
 * 假后端的调用记录做这些拷贝，因此三个堆建能映射的（写回）堆。 */
static void *bitstream_cpu;
static void *metadata_cpu;
static void *readable_cpu;

/* 假后端的 buffer_create 给所有缓冲交同一个对象，按缓冲句柄认不出是哪一块；
 * 因此重放按录制时的参数与调用在该用例里的位置取，源与目的的 CPU 基址由调用方
 * 给出。 */
static void
replay_copy(const struct d3d12_fake_backend_cmd_call *call, const void *src_base,
            void *dst_base)
{
   if (call == NULL || src_base == NULL || dst_base == NULL)
      return;
   memcpy((uint8_t *)dst_base + call->dst_offset,
          (const uint8_t *)src_base + call->src_offset, (size_t)call->size);
}

/* 从第 from 条调用记录起第 n 次缓冲拷贝（n 从 0 起）；没有回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
copy_call_from_n(int from, unsigned n)
{
   int i;

   for (i = from; i < d3d12_fake_backend_cmd_call_count(); ++i) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && call->name != NULL &&
          strcmp(call->name, "cmd:copy_buffer") == 0) {
         if (n == 0u)
            return call;
         n--;
      }
   }
   return NULL;
}

/* 从第 from 条调用记录起第一次缓冲拷贝；没有回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
copy_call_from(int from)
{
   return copy_call_from_n(from, 0u);
}

/* 调假后端并返回视频操作串里第一次出现 needle 的下标；没有回 -1。 */
static int
op_index(const char *needle)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_video_op_count(); ++i) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op != NULL && strstr(op, needle) != NULL)
         return i;
   }
   return -1;
}

/* 一段操作（从 from 起）主上下文的最后一条下标；没有回 -1。工作线程的
 * "SHADOW_MAIN …" 与 CPU 信号不算。 */
static int
main_batch_end(int from)
{
   int i, last = -1;

   for (i = from; i < d3d12_fake_backend_video_op_count(); ++i) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op != NULL && strncmp(op, "MAIN ", 5) == 0)
         last = i;
   }
   return last;
}

/* 假件的次序报错：解析队列的第一条操作必须排在编码队列整批之后。假后端不执行
 * 命令，两个队列之间的先后只能从操作串看出来：编码队列整批的最后一步是主上下文
 * 等元数据伴随段的 Q（"MAIN wait Q>="），encode_end 是执行编码队列之后主上下文的
 * 最后一条操作下标（编码队列没执行时为 -1）。错序时写一行 video order error 并
 * 回假。 */
static int
resolve_after_encode(int resolve_from, int encode_end)
{
   if (encode_end < 0 ||
       strstr(d3d12_fake_backend_video_op(encode_end), "MAIN wait Q>=") ==
          NULL ||
       resolve_from <= encode_end) {
      fprintf(stderr,
              "video order error: the resolve queue started at operation %d, the "
              "encode queue finished its batch at operation %d\n",
              resolve_from, encode_end);
      return 0;
   }
   return 1;
}

/* 等本段的工作线程写完元数据：X 信号到 want，上限 10 s。等的是假后端的变化
 * 计数（见 d3d12_fake_backend.h），信号一到即醒，不按毫秒轮询。 */
static int
wait_deferred(uint64_t want)
{
   ULONGLONG deadline = GetTickCount64() + 10000u;

   for (;;) {
      unsigned seen = d3d12_fake_backend_video_changes();
      ULONGLONG now;

      if (d3d12_fake_backend_video_group_fence(
             D3D12_VIDEO_FENCE_DEFERRED_DONE) >= want)
         return 1;
      now = GetTickCount64();
      if (now >= deadline)
         return 0;
      d3d12_fake_backend_video_wait_change(seen, (unsigned)(deadline - now));
   }
}

static const struct d3d12_video_enc_metadata *
metadata_of(unsigned slot)
{
   const struct d3d12_video_enc_block *block =
      d3d12_video_enc_heap_meta_block(
         (const struct d3d12_video_enc_heap *)enc_heap_mem);

   return block != NULL
             ? (const struct d3d12_video_enc_metadata
                   *)((const uint8_t *)block->cpu + (size_t)slot * 4096u)
             : NULL;
}

/* 一条列表里的编码记录；没有回 NULL。 */
static const struct d3d12_video_enc_cmd *
encode_cmd_of(struct d3d12_video_list *list)
{
   const struct d3d12_video_cmd_record *rec = d3d12_video_list_first_record(list);

   while (rec != NULL && rec->kind != D3D12_VIDEO_CMD_ENCODE_FRAME)
      rec = rec->next;
   return rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
}

/* 开一台设备并建出编码器、堆、六个资源、两条队列，以及重放要用的三块映射。 */
static void
e2e_open(unsigned codec, unsigned w, unsigned h, int short_input_mapping)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 ha;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 p264;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 l264;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 ph;
   D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 lh;

   open_device();
   install_test_backend();
   open_kmod();
   g_enc_on[0] = 1u;
   g_enc_on[1] = 1u;

   res.Width = w;
   res.Height = h;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 a;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 p;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 c;

      args_h264(&a, &p, &c);
      CHECK(enc_create(&a) == S_OK);
      heap_args_h264(&ha, &p264, &l264, &res, 1u);
   } else {
      D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 a;
      D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 p;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 c;

      args_hevc(&a, &p, &c);
      CHECK(enc_create(&a) == S_OK);
      heap_args_hevc(&ha, &ph, &lh, &res, 1u);
   }
   CHECK(heap_create(&ha) == S_OK);

   CHECK(create_texture(RES_INPUT, w, h, D3D12DDI_RESOURCE_FLAG_0003_NONE,
                        short_input_mapping) == S_OK);
   CHECK(create_texture(
            RES_RECON, w, h,
            D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY, 0) == S_OK);
   CHECK(create_texture(
            RES_REF, w, h,
            D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY, 0) == S_OK);
   {
      D3D12DDIARG_CREATERESOURCE_0109 d = buffer_desc(BITSTREAM_BYTES);

      CHECK(create_resource(RES_BITSTREAM, D3D12DDI_HEAP_FLAG_BUFFERS,
                            BITSTREAM_BYTES, &d, 1, &bitstream_cpu) == S_OK);
      d = buffer_desc(METADATA_BYTES);
      CHECK(create_resource(RES_METADATA, D3D12DDI_HEAP_FLAG_BUFFERS,
                            METADATA_BYTES, &d, 1, &metadata_cpu) == S_OK);
      CHECK(create_resource(RES_METADATA_READABLE, D3D12DDI_HEAP_FLAG_BUFFERS,
                            METADATA_BYTES, &d, 1, &readable_cpu) == S_OK);
   }
   begin_list();
   begin_list_at(pool2_mem, recorder2_mem, list2_mem);
   CHECK(create_encode_queue_at(queue_mem) == S_OK);
   CHECK(create_encode_queue_at(queue2_mem) == S_OK);
}

static void
e2e_close(void)
{
   destroy_encode_queue_at(queue2_mem);
   destroy_encode_queue_at(queue_mem);
   end_list_at(pool2_mem, recorder2_mem, list2_mem);
   end_list();
   destroy_resource(RES_METADATA_READABLE);
   destroy_resource(RES_METADATA);
   destroy_resource(RES_BITSTREAM);
   destroy_resource(RES_REF);
   destroy_resource(RES_RECON);
   destroy_resource(RES_INPUT);
   heap_destroy();
   enc_destroy();
   close_kmod();
   close_device();
   bitstream_cpu = NULL;
   metadata_cpu = NULL;
   readable_cpu = NULL;
}

/* 录一次解析（mesa 的入参：编码标准与 profile 只进日志，解析不核它们）。 */
static void
record_resolve(void *list, unsigned codec, unsigned w, unsigned h)
{
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 out;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 p264;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 phevc;
   D3D12DDI_HCOMMANDLIST hl;

   memset(&in, 0, sizeof(in));
   memset(&out, 0, sizeof(out));
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      memset(&p264, 0, sizeof(p264));
      p264 = D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
      in.EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
      in.EncoderProfile.DataSize = sizeof(p264);
      in.EncoderProfile.pH264Profile = &p264;
   } else {
      memset(&phevc, 0, sizeof(phevc));
      phevc = D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080_MAIN;
      in.EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
      in.EncoderProfile.DataSize = sizeof(phevc);
      in.EncoderProfile.pHEVCProfile = &phevc;
   }
   in.EncoderInputFormat = DXGI_FORMAT_NV12;
   in.EncodedPictureEffectiveResolution.Width = w;
   in.EncodedPictureEffectiveResolution.Height = h;
   in.HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer = handle_at(RES_METADATA);
   out.ResolvedLayoutEncoderMetadataDrvBuffer.hDrvBuffer =
      handle_at(RES_METADATA_READABLE);
   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list;
   encode_list_table.pfnResolveEncoderOutputMetadata(hl, &in, &out);
}

/* 等编码队列的一帧走完、录并与执行解析，重放录制的拷贝，回可读元数据在可读缓冲
 * 里的位置。encode_end 是编码队列整批的最后一条操作下标，用于核与解析队列的
 * 先后。 */
static const struct d3d12_video_enc_metadata *
run_resolve(unsigned codec, unsigned w, unsigned h, int encode_end,
            const struct d3d12_fake_backend_cmd_call *slice_copy,
            const struct d3d12_fake_backend_cmd_call *meta_copy)
{
   const struct d3d12_fake_backend_cmd_call *resolve_copy;
   const struct d3d12_video_enc_metadata *meta;
   const struct d3d12_video_enc_block *staging =
      d3d12_video_enc_heap_meta_block(
         (const struct d3d12_video_enc_heap *)enc_heap_mem);
   const struct d3d12_video_enc_block *poc2 =
      d3d12_video_enc_heap_poc2_block(
         (const struct d3d12_video_enc_heap *)enc_heap_mem);
   int resolve_from, copies_before;

   sink_reset();
   copies_before = d3d12_fake_backend_cmd_call_count();
   record_resolve(list2_mem, codec, w, h);
   CHECK(d3d12_video_list_record_count(
            (struct d3d12_video_list *)list2_mem) == 1u);
   resolve_from = d3d12_fake_backend_video_op_count();
   execute_list_on_queue(list2_mem, queue2_mem);
   CHECK(resolve_after_encode(resolve_from, encode_end));
   /* 解析段在主上下文上等到自己的 Q：假后端的伴随栅栏值不小于 1。 */
   CHECK(d3d12_fake_backend_video_group_fence(
            D3D12_VIDEO_FENCE_COMPANION_DONE) >= 1u);

   resolve_copy = copy_call_from(copies_before);
   CHECK(resolve_copy != NULL);
   if (resolve_copy == NULL)
      return NULL;
   CHECK(resolve_copy->size == D3D12_VIDEO_ENC_METADATA_READABLE_BYTES);
   CHECK(resolve_copy->src_offset ==
         d3d12_resource_offset((struct d3d12_resource *)res_mem[RES_METADATA]));
   CHECK(resolve_copy->dst_offset ==
         d3d12_resource_offset(
            (struct d3d12_resource *)res_mem[RES_METADATA_READABLE]));
   CHECK(meta_copy != NULL);

   /* 按次序重放：片（POC 类型 2 才有）→ 元数据（暂存 → 不透明缓冲）→ 解析
    * （不透明 → 可读缓冲）。 */
   replay_copy(slice_copy, poc2 != NULL ? poc2->cpu : NULL, bitstream_cpu);
   replay_copy(meta_copy, staging != NULL ? staging->cpu : NULL, metadata_cpu);
   replay_copy(resolve_copy, metadata_cpu, readable_cpu);
   meta = (const struct d3d12_video_enc_metadata
              *)((const uint8_t *)readable_cpu + resolve_copy->dst_offset);
   return meta;
}

/* 可读布局的 96 字节逐字段核对：错误位、平均 QP、五个统计、字节数、子区域。
 * intra、inter 是收假结果八项计数之后换算出的帧内与帧间块数（跳过块与两个运动
 * 矢量均值恒 0）。 */
static void
check_readable(const struct d3d12_video_enc_metadata *meta, uint32_t bytes,
               uint32_t average_qp, uint64_t intra, uint64_t inter)
{
   CHECK(meta != NULL);
   if (meta == NULL)
      return;
   CHECK(meta->EncodeErrorFlags == 0u);
   CHECK(meta->AverageQP == average_qp);
   CHECK(meta->IntraCodingUnitsCount == intra);
   CHECK(meta->InterCodingUnitsCount == inter);
   CHECK(meta->SkipCodingUnitsCount == 0u);
   CHECK(meta->AverageMotionEstimationXDirection == 0u);
   CHECK(meta->AverageMotionEstimationYDirection == 0u);
   CHECK(meta->EncodedBitstreamWrittenBytesCount == bytes);
   CHECK(meta->WrittenSubregionsCount == 1u);
   CHECK(meta->SubregionSize == bytes);
   CHECK(meta->SubregionStartOffset == 0u);
   CHECK(meta->SubregionHeaderSize == 0u);
}

/* ---- 第 1 行：H.264 POC 类型 0 的 IDR 帧 ----------------------------------- */

/* 1280×720 的 H.264 宏块数（16×16）：80 × 45。 */
#define H264_720P_BLOCKS 3600u

static void
case_h264_poc0(void)
{
   struct frame_inputs f;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta, *readable;
   const struct d3d12_fake_backend_cmd_call *meta_copy;
   struct d3d12_video_list *list = (struct d3d12_video_list *)list_mem;
   int encode_start, encode_end, copies_before;

   e2e_open(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 1, 26);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 1234u;
   fake_result.QpSum = 26u * H264_720P_BLOCKS;
   fake_result.ReadOk = 1u;
   /* 一个全部按 16×16 帧内编的 IDR 帧：I16 等于宏块数。 */
   fake_result.PnumI16 = H264_720P_BLOCKS;
   fake_result_calls = 0;

   sink_reset();
   copies_before = d3d12_fake_backend_cmd_call_count();
   record_frame(&f);
   CHECK(d3d12_video_list_record_count(list) == 2u);
   cmd = encode_cmd_of(list);
   CHECK(cmd != NULL && cmd->input_direct);
   CHECK(cmd != NULL && cmd->ps.h264.PocType == 0u);

   encode_start = d3d12_fake_backend_video_op_count();
   execute_list_on_queue(list_mem, queue_mem);
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   CHECK(d3d12_fake_backend_video_submit_bytes() ==
         (uint32_t)sizeof(RKG_VID_SUB_ENC_PRIV));
   CHECK(d3d12_fake_backend_video_submit_format() ==
         (uint32_t)RKG_VID_SUB_FMT_H264E);
   CHECK(op_index("SHADOW_MAIN submit") >= 0);
   encode_end = main_batch_end(encode_start);
   /* 编码队列整批的最后一步是主上下文等元数据伴随段的 Q。 */
   if (encode_end < 0 ||
       strstr(d3d12_fake_backend_video_op(encode_end), "MAIN wait Q>=") ==
          NULL) {
      int i;

      fprintf(stderr, "FAIL %d: the encode queue batch does not end with the "
                      "metadata companion wait\n", __LINE__);
      for (i = encode_start; i < d3d12_fake_backend_video_op_count(); ++i)
         fprintf(stderr, "  op %d: %s\n", i, d3d12_fake_backend_video_op(i));
      fails++;
   }

   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->Verdict == (uint32_t)RKGPU_VID_ENC_RD_DONE);
      CHECK(meta->Reason == 0u);
      CHECK(meta->UserSeq == 1u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 1234u);
   }

   meta_copy = copy_call_from(copies_before);
   CHECK(meta_copy != NULL);
   CHECK(meta_copy != NULL && cmd != NULL &&
         meta_copy->src_offset == cmd->meta_slot_offset);
   CHECK(meta_copy != NULL &&
         meta_copy->size == sizeof(struct d3d12_video_enc_metadata));
   CHECK(meta_copy != NULL &&
         meta_copy->dst_offset ==
            d3d12_resource_offset(
               (struct d3d12_resource *)res_mem[RES_METADATA]));

   readable = run_resolve(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, encode_end,
                          NULL, meta_copy);
   check_readable(readable, 1234u, 26u, H264_720P_BLOCKS, 0u);
   e2e_close();
}

/* ---- 第 2 行：H.264 POC 类型 2 的 P 帧 ------------------------------------- */

/* 两组片 NAL 的输入与期望，原样抄自编码库的单测（venc_ext_test.c，源数组与期望
 * 数组相邻）：CAVLC 的 P 片，帧号 4 位、POC 5 位，去掉 5 位之后新出现两个
 * 00 00 0x、多两个防竞争字节，19 字节变 20 字节。 */
static const uint8_t poc2_p_cavlc_shift_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEA, 0xA0, 0xDA, 0x28, 0x00, 0x00,
   0x0D, 0x60, 0x00, 0x00, 0x10, 0x00, 0x0B, 0xC0,
};

static const uint8_t poc2_p_cavlc_shift_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEA, 0x1B, 0x45, 0x00, 0x00, 0x03,
   0x01, 0xAC, 0x00, 0x00, 0x03, 0x02, 0x00, 0x01, 0x78,
};

static void
case_h264_poc2(void)
{
   struct frame_inputs f;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta, *readable;
   const struct d3d12_video_enc_block *block;
   const struct d3d12_fake_backend_cmd_call *slice_copy, *meta_copy;
   struct d3d12_video_list *list = (struct d3d12_video_list *)list_mem;
   const uint32_t src_len = (uint32_t)sizeof(poc2_p_cavlc_shift_src);
   const uint32_t want_len = (uint32_t)sizeof(poc2_p_cavlc_shift_dst);
   uint32_t half;
   int encode_start, encode_end, copies_before;

   /* POC 类型 2 的这一组片是 CAVLC：编码器要关掉 CABAC，建时按 g_h264_cabac。 */
   g_h264_cabac = 0u;
   e2e_open(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0);
   g_h264_cabac = 1u;

   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0, 26);
   inputs_h264_poc2(&f, 0u, 1u);
   inputs_h264_p(&f);
   f.ref = handle_at(RES_REF);

   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL);
   {
      struct d3d12_video_enc_input_layout input_layout;

      CHECK(d3d12_video_enc_heap_input_layout(
         (const struct d3d12_video_enc_heap *)enc_heap_mem, &input_layout));
      half = (uint32_t)input_layout.face_bytes;
   }
   memcpy(block->cpu, poc2_p_cavlc_shift_src, src_len);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = src_len;
   fake_result.QpSum = 26u * H264_720P_BLOCKS;
   fake_result.ReadOk = 1u;
   /* P 帧：100 个宏块按 16×16 帧内编，其余 3500 个按帧间编。 */
   fake_result.PnumI16 = 100u;
   fake_result_calls = 0;

   sink_reset();
   copies_before = d3d12_fake_backend_cmd_call_count();
   record_frame(&f);
   /* 直读：记录是编码记录加一段伴随段（片与元数据两次拷贝在同一段里）。 */
   CHECK(d3d12_video_list_record_count(list) == 2u);
   cmd = encode_cmd_of(list);
   CHECK(cmd != NULL && cmd->ps.h264.PocType == 2u);
   /* 段里的两次拷贝：先是暂存后半到码流缓冲的片，再是元数据。 */
   slice_copy = copy_call_from_n(copies_before, 0u);
   meta_copy = copy_call_from_n(copies_before, 1u);
   CHECK(slice_copy != NULL && meta_copy != NULL);
   CHECK(slice_copy != NULL && slice_copy->dst_offset == BITSTREAM_OFFSET);

   encode_start = d3d12_fake_backend_video_op_count();
   execute_list_on_queue(list_mem, queue_mem);
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   encode_end = main_batch_end(encode_start);

   /* 写表里的码流地址是暂存前半，不是应用的码流缓冲；改写后的片在暂存后半。 */
   CHECK(block->va32 > 0u && block->va32 <= 0xFFFFFFFFull);
   CHECK(d3d12_fake_backend_video_table_value_count((uint32_t)block->va32) >= 1u);
   CHECK(memcmp((const uint8_t *)block->cpu + half, poc2_p_cavlc_shift_dst,
                want_len) == 0);

   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->Verdict == (uint32_t)RKGPU_VID_ENC_RD_DONE);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == want_len);
   }

   readable = run_resolve(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, encode_end,
                          slice_copy, meta_copy);
   check_readable(readable, want_len, 26u, 100u, H264_720P_BLOCKS - 100u);

   /* 码流缓冲的 Offset 处是改写后的片，紧随其后是零（暂存后半只写了这一片）。 */
   CHECK(bitstream_cpu != NULL);
   if (bitstream_cpu != NULL) {
      const uint8_t *stream = (const uint8_t *)bitstream_cpu + BITSTREAM_OFFSET;

      CHECK(memcmp(stream, poc2_p_cavlc_shift_dst, want_len) == 0);
      CHECK(stream[want_len] == 0u);
   }
   e2e_close();
}

/* ---- 第 3 行：HEVC CBR 的 IDR 帧，输入不能直读 ---------------------------- */

/* 1920×1080 的 HEVC 8×8 块数：与编码库 venc_h265_rc_result 的取法相同
 * （CodedW / 8 × CodedH / 8），CodedH 按 64 的 CTU 对齐。 */
static uint32_t
hevc_1080p_blocks(void)
{
   struct VENC_H265_LAYOUT layout;

   if (venc_h265_layout(1920u, 1080u, VENC_H265_PROFILE_MAIN, 1920u, &layout,
                        NULL) != VENC_H265_LAYOUT_OK)
      return 0;
   return (layout.CodedW / 8u) * (layout.CodedH / 8u);
}

static void
case_hevc_cbr_copy(void)
{
   struct frame_inputs f;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta, *readable;
   struct d3d12_video_list *list = (struct d3d12_video_list *)list_mem;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_fake_backend_cmd_call *luma, *chroma, *meta_copy;
   const struct d3d12_video_enc_block *input_block;
   uint32_t blocks = hevc_1080p_blocks();
   int encode_start, encode_end, copies_before;

   CHECK(blocks != 0u);
   e2e_open(D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 1);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 1, 0);
   inputs_hevc_cbr(&f, 2000000u);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 2000u;
   fake_result.QpSum = 26u * blocks;
   fake_result.ReadOk = 1u;
   /* 一个全部按 32×32 帧内编的 IDR 帧：8×8 块数 32400 除以 16。 */
   fake_result.PnumI32 = blocks / 16u;
   fake_result_calls = 0;

   sink_reset();
   copies_before = d3d12_fake_backend_cmd_call_count();
   record_frame(&f);
   /* 输入不能直读：先是输入拷贝的伴随段，再编码记录，最后元数据的伴随段。 */
   CHECK(d3d12_video_list_record_count(list) == 3u);
   rec = d3d12_video_list_first_record(list);
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_COMPANION);
   rec = rec != NULL ? rec->next : NULL;
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && !cmd->input_direct);
   CHECK(rec != NULL && rec->next != NULL &&
         rec->next->kind == D3D12_VIDEO_CMD_COMPANION);

   /* 输入拷贝的两段区域：亮度与色度各段，目的都是堆内的输入副本面。 */
   input_block = d3d12_video_enc_heap_input_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   luma = copy_call_from_n(copies_before, 0u);
   chroma = copy_call_from_n(copies_before, 1u);
   meta_copy = copy_call_from_n(copies_before, 2u);
   CHECK(input_block != NULL && luma != NULL && chroma != NULL);
   CHECK(meta_copy != NULL);
   if (input_block != NULL && luma != NULL && chroma != NULL) {
      CHECK(luma->dst_buffer == input_block->buffer && luma->dst_offset == 0u);
      CHECK(chroma->dst_buffer == input_block->buffer);
   }

   encode_start = d3d12_fake_backend_video_op_count();
   execute_list_on_queue(list_mem, queue_mem);
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   CHECK(d3d12_fake_backend_video_submit_format() ==
         (uint32_t)RKG_VID_SUB_FMT_H265E);
   encode_end = main_batch_end(encode_start);

   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->Verdict == (uint32_t)RKGPU_VID_ENC_RD_DONE);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 2000u);
      CHECK(meta->AverageQP == 26u);
   }

   readable = run_resolve(D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, encode_end,
                          NULL, meta_copy);
   check_readable(readable, 2000u, 26u, blocks / 16u, 0u);
   e2e_close();
}

/* ---- 第 4 行：解析抢在编码队列之前执行，假件报次序错 ---------------------- */

/* 同一台设备、两条队列各录一条：先交解析队列（错序），假件报次序错；再在另一台
 * 设备上按正确的次序交（编码队列整批 → 解析队列），假件不报。两次用同一个判断
 * （resolve_after_encode），证明这条判断能查出次序问题。 */
static void
case_order(void)
{
   struct frame_inputs f;
   int encode_start, encode_end, resolve_from;

   /* 错序：编码队列的整批还没交，解析先交。 */
   e2e_open(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 1, 26);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 1234u;
   fake_result.QpSum = 26u * H264_720P_BLOCKS;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   record_frame(&f);
   record_resolve(list2_mem, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u);
   resolve_from = d3d12_fake_backend_video_op_count();
   sink_reset();
   execute_list_on_queue(list2_mem, queue2_mem);
   CHECK(!resolve_after_encode(resolve_from, -1));
   e2e_close();

   /* 正确次序：编码队列整批（含等元数据伴随段的 Q）之后才交解析队列。 */
   e2e_open(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 1, 26);
   fake_result_calls = 0;
   record_frame(&f);
   encode_start = d3d12_fake_backend_video_op_count();
   execute_list_on_queue(list_mem, queue_mem);
   CHECK(wait_deferred(1u));
   encode_end = main_batch_end(encode_start);
   record_resolve(list2_mem, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u);
   resolve_from = d3d12_fake_backend_video_op_count();
   execute_list_on_queue(list2_mem, queue2_mem);
   CHECK(resolve_after_encode(resolve_from, encode_end));
   e2e_close();
}

/* ---- 第 5 行：1080p 4 Mbit/s CBR 首帧超标重编并跨队列解析可读元数据 ------- */

static void
case_hevc_cbr_reencode_e2e(void)
{
   struct frame_inputs f;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta, *readable;
   struct d3d12_video_list *list = (struct d3d12_video_list *)list_mem;
   const struct d3d12_fake_backend_cmd_call *meta_copy;
   uint32_t blocks = hevc_1080p_blocks();
   uint32_t pass_bytes[2];
   uint32_t pass_qpsum[2];
   int encode_start, encode_end, copies_before;

   CHECK(blocks == 32400u);
   e2e_open(D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 0);
   {
      /* d3d12probe 在 1920×1080 下分配 3,211,264 字节码流缓冲。 */
      D3D12DDIARG_CREATERESOURCE_0109 d = buffer_desc(3211264ull);

      destroy_resource(RES_BITSTREAM);
      CHECK(create_resource(RES_BITSTREAM, D3D12DDI_HEAP_FLAG_BUFFERS,
                            3211264ull, &d, 1, &bitstream_cpu) == S_OK);
   }
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 1, 0);
   inputs_hevc_cbr(&f, 4000000u);

   /* 开发板实测 venc_hevc_cbr 首遍 1,161,145 字节、avg_qp 35；重编后 636,594 字节。 */
   pass_bytes[0] = 1161145u;
   pass_qpsum[0] = 35u * blocks;
   pass_bytes[1] = 636594u;
   pass_qpsum[1] = 43u * blocks;
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.ReadOk = 1u;
   /* 一个全部按 32×32 帧内编的 IDR 帧：8×8 块数 32400 除以 16。 */
   fake_result.PnumI32 = blocks / 16u;
   fake_result_calls = 0;
   fake_pass_bytes = pass_bytes;
   fake_pass_qpsum = pass_qpsum;

   sink_reset();
   copies_before = d3d12_fake_backend_cmd_call_count();
   record_frame(&f);
   cmd = encode_cmd_of(list);
   CHECK(cmd != NULL && cmd->input_direct);
   meta_copy = copy_call_from_n(copies_before, 0u);
   CHECK(meta_copy != NULL);

   encode_start = d3d12_fake_backend_video_op_count();
   execute_list_on_queue(list_mem, queue_mem);
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 2u);
   encode_end = main_batch_end(encode_start);

   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL && meta->UserSeq == 2u);
   readable = run_resolve(D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, encode_end,
                          NULL, meta_copy);
   check_readable(readable, 636594u, 43u, blocks / 16u, 0u);

   fake_pass_bytes = NULL;
   fake_pass_qpsum = NULL;
   e2e_close();
}

/* 第 5 行：H.264 1280×720 CQP 26、ENABLE_DELTA_QP，左半 +6 的图。执行之后写表含
 * 槽的两个 32 位地址，槽里的内容与直接调用 venc_roi_build 相同，槽空闲，平均 QP 29
 * （左半块 QP 32、右半 QP 26，按块平均即 29）。 */
static void
case_h264_qpmap(void)
{
   static int8_t map[3600];
   static uint8_t want_base[30720];
   static uint8_t want_qp[7680];
   struct frame_inputs f;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;
   const struct d3d12_video_enc_block *block;
   struct d3d12_video_enc_roi_layout lay;
   struct d3d12_video_list *list = (struct d3d12_video_list *)list_mem;
   VENC_ROI_ERROR err;
   uint64_t slot_base;
   unsigned x, y;

   e2e_open(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 1, 26);
   for (y = 0u; y < 45u; ++y)
      for (x = 0u; x < 80u; ++x)
         map[y * 80u + x] = (int8_t)(x < 40u ? 6 : 0);
   f.codec_data.h264.QPMapValuesCount = 3600u;
   f.codec_data.h264.pRateControlQPMap = map;
   f.rc.Flags = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080)
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 900u;
   fake_result.QpSum = 29u * H264_720P_BLOCKS;
   fake_result.ReadOk = 1u;
   fake_result.PnumI16 = H264_720P_BLOCKS;
   fake_result_calls = 0;

   sink_reset();
   record_frame(&f);
   CHECK(d3d12_video_list_record_count(list) == 2u);
   cmd = encode_cmd_of(list);
   CHECK(cmd != NULL && cmd->qpmap_count == 3600u && cmd->qpmap_absolute == 0u);

   execute_list_on_queue(list_mem, queue_mem);
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->AverageQP == 29u);
      CHECK(meta->IntraCodingUnitsCount == H264_720P_BLOCKS);
      CHECK(meta->InterCodingUnitsCount == 0u);
   }

   block = d3d12_video_enc_heap_roi_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL);
   CHECK(d3d12_video_enc_heap_roi_layout(
      (const struct d3d12_video_enc_heap *)enc_heap_mem, &lay));
   if (block != NULL && block->cpu != NULL && lay.base_bytes <= sizeof(want_base) &&
       lay.qp_bytes <= sizeof(want_qp)) {
      memset(&err, 0, sizeof(err));
      CHECK(venc_roi_build(VENC_ROI_CODEC_H264, 1280u, 720u, map, 3600u, 0u,
                           want_base, lay.base_bytes, want_qp, lay.qp_bytes,
                           &err) == VENC_ROI_OK);
      CHECK(memcmp(block->cpu, want_base, lay.base_bytes) == 0);
      CHECK(memcmp((const uint8_t *)block->cpu + lay.qp_offset, want_qp,
                   lay.qp_bytes) == 0);
      slot_base = block->va32;
      CHECK(d3d12_fake_backend_video_table_value_count((uint32_t)slot_base) >= 1u);
      CHECK(d3d12_fake_backend_video_table_value_count(
               (uint32_t)(slot_base + lay.qp_offset)) >= 1u);
   }
   CHECK(d3d12_video_enc_heap_roi_free(
            (struct d3d12_video_enc_heap *)enc_heap_mem) ==
         D3D12_VIDEO_ENC_ROI_SLOTS);
   e2e_close();
}

/* 构造 30 帧 L1T1 测试片 NAL（POC0 或 POC2，frame_num 8 位，POC 9 位，CABAC）。 */
static uint32_t
build_e2e_ltr_slice(uint32_t frame_idx, int include_poc_lsb,
                    uint8_t *out, uint32_t cap)
{
   static const uint8_t payload[] = { 0x33u, 0x44u, 0x00u, 0x00u, 0x01u, 0x77u };
   const int idr = (frame_idx == 0u);
   VENC_BITS b;
   uint32_t i;

   venc_bits_init(&b, out, cap);
   venc_bits_start_nal(&b);
   venc_bits_put_bits(&b, (3u << 5) | (idr ? 5u : 1u), 8u);
   venc_bits_put_ue(&b, 0u);
   venc_bits_put_ue(&b, idr ? 2u : 0u);
   venc_bits_put_ue(&b, 0u);
   venc_bits_put_bits(&b, frame_idx & 0xFFu, 8u);
   if (idr)
      venc_bits_put_ue(&b, 0u);
   if (include_poc_lsb)
      venc_bits_put_bits(&b, (frame_idx * 2u) & 0x1FFu, 9u);
   if (!idr) {
      venc_bits_put_bits(&b, 0u, 1u);     /* num_ref_idx_active_override_flag */
      venc_bits_put_bits(&b, 1u, 1u);     /* ref_pic_list_modification_flag_l0 */
      venc_bits_put_ue(&b, 2u);           /* idc = 2 (long_term_pic_num) */
      venc_bits_put_ue(&b, 0u);           /* long_term_pic_num = 0 */
      venc_bits_put_ue(&b, 3u);           /* terminator */
   }
   if (idr) {
      venc_bits_put_bits(&b, 0u, 1u);     /* no_output_of_prior_pics_flag */
      venc_bits_put_bits(&b, 1u, 1u);     /* long_term_reference_flag */
   } else {
      venc_bits_put_bits(&b, 1u, 1u);     /* adaptive_ref_pic_marking_mode_flag */
      venc_bits_put_ue(&b, 4u);           /* mmco 4 */
      venc_bits_put_ue(&b, 1u);           /* max_long_term_frame_idx_plus1 = 1 */
      venc_bits_put_ue(&b, 6u);           /* mmco 6 */
      venc_bits_put_ue(&b, 0u);           /* long_term_frame_idx = 0 */
      venc_bits_put_ue(&b, 0u);           /* terminator */
   }
   if (!idr)
      venc_bits_put_ue(&b, 0u);           /* cabac_init_idc */
   venc_bits_put_se(&b, 0);
   venc_bits_put_ue(&b, 0u);
   venc_bits_put_se(&b, 0);
   venc_bits_put_se(&b, 0);
   while (b.AccBits != 0u)
      venc_bits_put_bits(&b, 1u, 1u);
   for (i = 0u; i < sizeof(payload); i++)
      venc_bits_put_bits(&b, payload[i], 8u);
   venc_bits_rbsp_trailing(&b);
   CHECK(venc_bits_ok(&b) == 1);
   return (uint32_t)venc_bits_len(&b);
}

/*
 * 30 帧 L1T1 LTR 序列（1 IDR + 29 P，POC 类型 2，CABAC）：
 * 逐帧从录制→执行→写表核对（IDR 0x03C8=0x2；P 0x03C4=0x6、0x03C8=0x030000C4）
 * →POC2 改写→ResolveEncoderOutputMetadata 完整贯通。
 */
static void
case_h264_ltr_30frames(void)
{
   struct frame_inputs f;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta, *readable;
   const struct d3d12_video_enc_block *block;
   const struct d3d12_fake_backend_cmd_call *slice_copy, *meta_copy;
   struct d3d12_video_list *list = (struct d3d12_video_list *)list_mem;
   struct d3d12_video_enc_input_layout input_layout;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0 mmco[3];
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0 mods[2];
   uint8_t src[128], want[128];
   uint32_t half, frame;

   g_h264_ltr_on = 1u;
   g_h264_cabac = 1u;
   e2e_open(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0);
   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL);
   CHECK(d3d12_video_enc_heap_input_layout(
      (const struct d3d12_video_enc_heap *)enc_heap_mem, &input_layout));
   half = (uint32_t)input_layout.face_bytes;

   memset(mods, 0, sizeof(mods));
   mods[0].modification_of_pic_nums_idc = 2u;
   mods[0].long_term_pic_num = 0u;
   mods[1].modification_of_pic_nums_idc = 3u;

   for (frame = 0u; frame < 30u; ++frame) {
      uint32_t src_len = build_e2e_ltr_slice(frame, 1, src, sizeof(src));
      uint32_t want_len = build_e2e_ltr_slice(frame, 0, want, sizeof(want));
      int encode_start, encode_end, copies_before;

      if (frame > 0u) {
         end_list();
         begin_list();
      }
      fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, frame == 0u, 26);
      inputs_h264_poc2(&f, 4u, 5u);
      f.codec_data.h264.FrameDecodingOrderNumber = frame;
      f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
      f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
      if (frame == 0u) {
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 6u;
         mmco[1].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
      } else {
         f.recon = handle_at((frame & 1u) ? RES_REF : RES_RECON);
         f.ref = handle_at((frame & 1u) ? RES_RECON : RES_REF);
         inputs_h264_p(&f);
         f.codec_data.h264.FrameDecodingOrderNumber = frame;
         f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
         f.descriptors.h264[0].IsLongTermReference = TRUE;
         f.descriptors.h264[0].LongTermPictureIdx = 0u;
         f.descriptors.h264[0].FrameDecodingOrderNumber = frame - 1u;
         f.descriptors.h264[0].PictureOrderCountNumber = (frame - 1u) * 2u;
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 4u;
         mmco[0].max_long_term_frame_idx_plus1 = 1u;
         mmco[1].memory_management_control_operation = 6u;
         mmco[1].long_term_frame_idx = 0u;
         mmco[2].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 3u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         f.codec_data.h264.List0RefPicModificationsCount = 2u;
         f.codec_data.h264.pList0RefPicModifications = mods;
      }

      memcpy(block->cpu, src, src_len);
      memset(&fake_result, 0, sizeof(fake_result));
      fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
      fake_result.Status = 1u;
      fake_result.BsBytes = src_len;
      fake_result.BsPtr = ((uint32_t)block->va32 + src_len) & ~1u;
      fake_result.QpSum = 26u * H264_720P_BLOCKS;
      fake_result.ReadOk = 1u;
      fake_result.PnumI16 = frame == 0u ? H264_720P_BLOCKS : 100u;

      sink_reset();
      copies_before = d3d12_fake_backend_cmd_call_count();
      record_frame(&f);
      cmd = encode_cmd_of(list);
      CHECK(cmd != NULL);
      slice_copy = copy_call_from_n(copies_before, 0u);
      meta_copy = copy_call_from_n(copies_before, 1u);
      encode_start = d3d12_fake_backend_video_op_count();
      execute_list_on_queue(list_mem, queue_mem);
      /* 每帧占两段（编码延后段 + 伴随拷贝段），第 frame 帧的延后段号为 2*frame + 1。 */
      CHECK(wait_deferred((uint64_t)(frame * 2u + 1u)));
      encode_end = main_batch_end(encode_start);

      if (frame == 0u) {
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C4u / 4u) == 0u);
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == 0x00000002u);
      } else {
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C4u / 4u) == 0x00000006u);
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == 0x030000C4u);
      }

      meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
      CHECK(meta != NULL && meta->EncodeErrorFlags == 0u &&
            meta->EncodedBitstreamWrittenBytesCount == want_len);
      CHECK(memcmp((const uint8_t *)block->cpu + half, want, want_len) == 0);

      /* IDR（第 0 帧）与首个 LTR P 帧（第 1 帧）走完 ResolveEncoderOutputMetadata
       * （假后端视频操作串容量有限，留在前两帧做队列先后核对，其余 28 帧逐帧核写表、
       * 改写码流与元数据）。 */
      if (frame == 0u || frame == 1u) {
         if (frame == 1u) {
            end_list_at(pool2_mem, recorder2_mem, list2_mem);
            begin_list_at(pool2_mem, recorder2_mem, list2_mem);
         }
         readable = run_resolve(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u,
                                encode_end, slice_copy, meta_copy);
         check_readable(readable, want_len, 26u,
                        frame == 0u ? H264_720P_BLOCKS : 100u,
                        frame == 0u ? 0u : H264_720P_BLOCKS - 100u);
      }
   }

   e2e_close();
   g_h264_ltr_on = 0u;
}

/* 构造 L1T2 测试片 NAL（支持非参考 P 帧：nal_ref_idc=0，无 dec_ref_pic_marking）。 */
static uint32_t
build_e2e_ltr_l1t2_slice(uint32_t frame_idx, int nonref, int include_poc_lsb,
                         uint8_t *out, uint32_t cap)
{
   static const uint8_t payload[] = { 0x33u, 0x44u, 0x00u, 0x00u, 0x01u, 0x77u };
   const int idr = (frame_idx == 0u);
   VENC_BITS b;
   uint32_t i;

   venc_bits_init(&b, out, cap);
   venc_bits_start_nal(&b);
   venc_bits_put_bits(&b, ((nonref ? 0u : 3u) << 5) | (idr ? 5u : 1u), 8u);
   venc_bits_put_ue(&b, 0u);
   venc_bits_put_ue(&b, idr ? 2u : 0u);
   venc_bits_put_ue(&b, 0u);
   venc_bits_put_bits(&b, frame_idx & 0xFFu, 8u);
   if (idr)
      venc_bits_put_ue(&b, 0u);
   if (include_poc_lsb)
      venc_bits_put_bits(&b, (frame_idx * 2u) & 0x1FFu, 9u);
   if (!idr) {
      venc_bits_put_bits(&b, 0u, 1u);     /* num_ref_idx_active_override_flag */
      venc_bits_put_bits(&b, 1u, 1u);     /* ref_pic_list_modification_flag_l0 */
      venc_bits_put_ue(&b, 2u);           /* idc = 2 (long_term_pic_num) */
      venc_bits_put_ue(&b, 0u);           /* long_term_pic_num = 0 */
      venc_bits_put_ue(&b, 3u);           /* terminator */
   }
   if (idr) {
      venc_bits_put_bits(&b, 0u, 1u);     /* no_output_of_prior_pics_flag */
      venc_bits_put_bits(&b, 1u, 1u);     /* long_term_reference_flag */
   } else if (!nonref) {
      venc_bits_put_bits(&b, 1u, 1u);     /* adaptive_ref_pic_marking_mode_flag */
      venc_bits_put_ue(&b, 4u);           /* mmco 4 */
      venc_bits_put_ue(&b, 1u);           /* max_long_term_frame_idx_plus1 = 1 */
      venc_bits_put_ue(&b, 6u);           /* mmco 6 */
      venc_bits_put_ue(&b, 0u);           /* long_term_frame_idx = 0 */
      venc_bits_put_ue(&b, 0u);           /* terminator */
   }
   if (!idr)
      venc_bits_put_ue(&b, 0u);           /* cabac_init_idc */
   venc_bits_put_se(&b, 0);
   venc_bits_put_ue(&b, 0u);
   venc_bits_put_se(&b, 0);
   venc_bits_put_se(&b, 0);
   while (b.AccBits != 0u)
      venc_bits_put_bits(&b, 1u, 1u);
   for (i = 0u; i < sizeof(payload); i++)
      venc_bits_put_bits(&b, payload[i], 8u);
   venc_bits_rbsp_trailing(&b);
   CHECK(venc_bits_ok(&b) == 1);
   return (uint32_t)venc_bits_len(&b);
}

/*
 * Edge 158 单命令列表 L1T2 端到端（IDR → T1 非参考 P(recon=NULL) → T0 参考 P）：
 * 每帧在同一张编码命令列表上依次录 EncodeFrame → ResourceBarrier →
 * ResolveEncoderOutputMetadata，验证伴随段内 TRANSFER_WRITE→TRANSFER_READ 屏障、
 * 非参考 P 帧写表（0x03C4=0x6、0x03C8=0x0）、POC2 改写与可读元数据回读。
 */
static void
case_h264_ltr_l1t2_single_list(void)
{
   struct frame_inputs f;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta, *readable;
   const struct d3d12_video_enc_block *block, *staging;
   const struct d3d12_fake_backend_cmd_call *slice_copy, *meta_copy, *resolve_copy;
   struct d3d12_video_list *list = (struct d3d12_video_list *)list_mem;
   struct d3d12_video_enc_input_layout input_layout;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0 mmco[3];
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0 mods[2];
   D3D12DDIARG_RESOURCE_BARRIER_0022 barrier;
   D3D12DDI_HCOMMANDLIST hl;
   uint8_t src[128], want[128];
   uint32_t half, frame;

   g_h264_ltr_on = 1u;
   g_h264_cabac = 1u;
   e2e_open(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0);
   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   staging = d3d12_video_enc_heap_meta_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL && staging != NULL &&
         staging->cpu != NULL);
   CHECK(d3d12_video_enc_heap_input_layout(
      (const struct d3d12_video_enc_heap *)enc_heap_mem, &input_layout));
   half = (uint32_t)input_layout.face_bytes;

   memset(mods, 0, sizeof(mods));
   mods[0].modification_of_pic_nums_idc = 2u;
   mods[0].long_term_pic_num = 0u;
   mods[1].modification_of_pic_nums_idc = 3u;

   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Transition.hResource = handle_at(RES_METADATA);
   barrier.Transition.Subresource = 0xFFFFFFFFu;
   barrier.Transition.StateBefore =
      D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_WRITE;
   barrier.Transition.StateAfter =
      D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_READ;

   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list_mem;

   for (frame = 0u; frame < 3u; ++frame) {
      const int nonref = (frame == 1u);
      uint32_t src_len = build_e2e_ltr_l1t2_slice(frame, nonref, 1, src, sizeof(src));
      uint32_t want_len = build_e2e_ltr_l1t2_slice(frame, nonref, 0, want, sizeof(want));
      int copies_before, copies_after, i, saw_barrier = 0;

      if (frame > 0u) {
         end_list();
         begin_list();
      }
      fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, frame == 0u, 26);
      inputs_h264_poc2(&f, 4u, 5u);
      f.codec_data.h264.FrameDecodingOrderNumber = frame;
      f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
      f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
      if (frame == 0u) {
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 6u;
         mmco[1].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
      } else if (nonref) {
         /* L1T2 T1 非参考 P 帧：recon=NULL，引用第 0 帧 IDR（LTR 0），带 adaptive=1 + [0]。 */
         f.recon.pDrvPrivate = NULL;
         f.ref = handle_at(RES_RECON);
         inputs_h264_p(&f);
         f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_NONE;
         f.codec_data.h264.FrameDecodingOrderNumber = frame;
         f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
         f.descriptors.h264[0].IsLongTermReference = TRUE;
         f.descriptors.h264[0].LongTermPictureIdx = 0u;
         f.descriptors.h264[0].FrameDecodingOrderNumber = 0u;
         f.descriptors.h264[0].PictureOrderCountNumber = 0u;
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 1u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         f.codec_data.h264.List0RefPicModificationsCount = 2u;
         f.codec_data.h264.pList0RefPicModifications = mods;
      } else {
         /* L1T2 T0 参考 P 帧（frame=2，跨过非参考帧）：引用 LTR 0 并替换 LTR 0。 */
         f.recon = handle_at(RES_REF);
         f.ref = handle_at(RES_RECON);
         inputs_h264_p(&f);
         f.codec_data.h264.FrameDecodingOrderNumber = frame;
         f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
         f.descriptors.h264[0].IsLongTermReference = TRUE;
         f.descriptors.h264[0].LongTermPictureIdx = 0u;
         f.descriptors.h264[0].FrameDecodingOrderNumber = 0u;
         f.descriptors.h264[0].PictureOrderCountNumber = 0u;
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 4u;
         mmco[0].max_long_term_frame_idx_plus1 = 1u;
         mmco[1].memory_management_control_operation = 6u;
         mmco[1].long_term_frame_idx = 0u;
         mmco[2].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 3u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         f.codec_data.h264.List0RefPicModificationsCount = 2u;
         f.codec_data.h264.pList0RefPicModifications = mods;
      }

      memcpy(block->cpu, src, src_len);
      memset(&fake_result, 0, sizeof(fake_result));
      fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
      fake_result.Status = 1u;
      fake_result.BsBytes = src_len;
      fake_result.BsPtr = ((uint32_t)block->va32 + src_len) & ~1u;
      fake_result.QpSum = 26u * H264_720P_BLOCKS;
      fake_result.ReadOk = 1u;
      fake_result.PnumI16 = frame == 0u ? H264_720P_BLOCKS : 100u;

      sink_reset();
      copies_before = d3d12_fake_backend_cmd_call_count();
      record_frame(&f);
      encode_list_table.pfnResourceBarrier(hl, 1u, &barrier);
      record_resolve(list_mem, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u);
      copies_after = d3d12_fake_backend_cmd_call_count();

      CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
      for (i = copies_before; i < copies_after; ++i) {
         const struct d3d12_fake_backend_cmd_call *c =
            d3d12_fake_backend_cmd_call(i);
         if (c != NULL && c->name != NULL &&
             strcmp(c->name, "cmd:barrier") == 0)
            saw_barrier = 1;
      }
      CHECK(saw_barrier == 1);

      cmd = encode_cmd_of(list);
      CHECK(cmd != NULL);
      slice_copy = copy_call_from_n(copies_before, 0u);
      meta_copy = copy_call_from_n(copies_before, 1u);
      resolve_copy = copy_call_from_n(copies_before, 2u);
      CHECK(slice_copy != NULL && meta_copy != NULL && resolve_copy != NULL);

      execute_list_on_queue(list_mem, queue_mem);
      CHECK(wait_deferred((uint64_t)(frame * 2u + 1u)));

      if (frame == 0u) {
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C4u / 4u) == 0u);
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == 0x00000002u);
      } else if (nonref) {
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C4u / 4u) == 0x00000006u);
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == 0u);
      } else {
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C4u / 4u) == 0x00000006u);
         CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == 0x030000C4u);
      }

      meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
      CHECK(meta != NULL && meta->EncodeErrorFlags == 0u &&
            meta->EncodedBitstreamWrittenBytesCount == want_len);
      CHECK(memcmp((const uint8_t *)block->cpu + half, want, want_len) == 0);

      replay_copy(slice_copy, block->cpu, bitstream_cpu);
      replay_copy(meta_copy, staging->cpu, metadata_cpu);
      replay_copy(resolve_copy, metadata_cpu, readable_cpu);
      readable = (const struct d3d12_video_enc_metadata
                     *)((const uint8_t *)readable_cpu + resolve_copy->dst_offset);
      check_readable(readable, want_len, 26u,
                     frame == 0u ? H264_720P_BLOCKS : 100u,
                     frame == 0u ? 0u : H264_720P_BLOCKS - 100u);
   }

   e2e_close();
   g_h264_ltr_on = 0u;
}

/* ---- 换分辨率重建 + L1T2 长期参考：逐帧读回码流里的三项 ------------------ */

/*
 * 一份改写后的片 NAL 里与本单有关的那几项（7.3.3 的片头，POC 类型 2、CABAC、
 * 一帧一片）。
 */
struct ltr_slice_fields {
   uint32_t NalType;               /* nal_unit_type：IDR 5、非 IDR 的片 1 */
   uint32_t NalRefIdc;             /* nal_ref_idc：作参考 3/1，不作参考 0 */
   uint32_t L0ModCount;            /* ref_pic_list_modification 的有效条数 */
   uint32_t L0ModIdc;              /* 第一条的 modification_of_pic_nums_idc */
   uint32_t L0ModNum;              /* 第一条的 long_term_pic_num / abs_diff */
   uint32_t Adaptive;              /* adaptive_ref_pic_marking_mode_flag */
   uint32_t LongTermReferenceFlag; /* IDR 的 long_term_reference_flag */
   uint32_t MmcoCount;             /* MMCO 条数（不含结束码 0） */
   uint32_t MmcoOps[4];            /* 前四条 MMCO 的 memory_management_control_operation */
   uint32_t BadSyntax;             /* 1 = 片头读不下去（起始码、NAL 头或位不够） */
};

/* 片 NAL 的位读取器：数据是按 Annex B 转义之后的字节，跳过防竞争字节。 */
typedef struct ltr_bits {
   const uint8_t *Data;
   uint32_t       Len;
   uint32_t       Pos;
   uint32_t       Acc;
   uint32_t       AccBits;
   uint32_t       ZeroRun;
   int            Failed;
} ltr_bits;

static void
ltr_bits_init(ltr_bits *B, const uint8_t *Data, uint32_t Len)
{
   memset(B, 0, sizeof(*B));
   B->Data = Data;
   B->Len = Len;
}

static uint32_t
ltr_bits_bit(ltr_bits *B)
{
   if (B->AccBits == 0u) {
      for (;;) {
         uint8_t byte;

         if (B->Pos >= B->Len) {
            B->Failed = 1;
            return 0u;
         }
         byte = B->Data[B->Pos++];
         if (B->ZeroRun >= 2u && byte == 0x03u) {
            /* 防竞争字节：跳过，不计入 RBSP。 */
            B->ZeroRun = 0u;
            continue;
         }
         B->ZeroRun = byte == 0x00u ? B->ZeroRun + 1u : 0u;
         B->Acc = byte;
         B->AccBits = 8u;
         break;
      }
   }
   B->AccBits--;
   return (B->Acc >> B->AccBits) & 1u;
}

static uint32_t
ltr_bits_get(ltr_bits *B, uint32_t Count)
{
   uint32_t value = 0u, i;

   for (i = 0u; i < Count; ++i)
      value = (value << 1) | ltr_bits_bit(B);
   return value;
}

static uint32_t
ltr_bits_ue(ltr_bits *B)
{
   uint32_t zeros = 0u;

   while (!B->Failed && ltr_bits_bit(B) == 0u) {
      if (++zeros > 31u) {
         B->Failed = 1;
         return 0u;
      }
   }
   return ((1u << zeros) - 1u) + ltr_bits_get(B, zeros);
}

/* 从改写后的片 NAL 里读回 nal_unit_type、long_term_reference_flag 与 MMCO。 */
static void
read_ltr_slice_fields(const uint8_t *Nal, uint32_t Len,
                      struct ltr_slice_fields *Out)
{
   ltr_bits B;

   memset(Out, 0, sizeof(*Out));
   if (Nal == NULL || Len < 6u || Nal[0] != 0u || Nal[1] != 0u ||
       Nal[2] != 0u || Nal[3] != 1u) {
      Out->BadSyntax = 1u;
      return;
   }
   Out->NalRefIdc = (uint32_t)(Nal[4] >> 5);
   Out->NalType = (uint32_t)(Nal[4] & 0x1Fu);

   ltr_bits_init(&B, Nal + 5u, Len - 5u);
   (void)ltr_bits_ue(&B);       /* first_mb_in_slice */
   (void)ltr_bits_ue(&B);       /* slice_type */
   (void)ltr_bits_ue(&B);       /* pic_parameter_set_id */
   (void)ltr_bits_get(&B, 8u);  /* frame_num（log2_max_frame_num_minus4 = 4） */
   if (Out->NalType == 5u)
      (void)ltr_bits_ue(&B);    /* idr_pic_id */
   /* POC 类型 2 的片头没有 pic_order_cnt_lsb：改写器把它去掉了。 */
   if (Out->NalType != 5u) {
      if (ltr_bits_bit(&B) != 0u) { /* num_ref_idx_active_override_flag */
         (void)ltr_bits_ue(&B);
         (void)ltr_bits_ue(&B);
      }
      if (ltr_bits_bit(&B) != 0u) { /* ref_pic_list_modification_flag_l0 */
         uint32_t idc = ltr_bits_ue(&B);

         while (idc != 3u && !B.Failed) {
            uint32_t num = ltr_bits_ue(&B);

            if (Out->L0ModCount == 0u) {
               Out->L0ModIdc = idc;
               Out->L0ModNum = num;
            }
            Out->L0ModCount++;
            idc = ltr_bits_ue(&B);
         }
      }
   }
   if (Out->NalType == 5u) {
      (void)ltr_bits_bit(&B);   /* no_output_of_prior_pics_flag */
      Out->LongTermReferenceFlag = ltr_bits_bit(&B);
   } else if (Out->NalRefIdc != 0u) {
      uint32_t op;

      Out->Adaptive = ltr_bits_bit(&B);
      for (op = Out->Adaptive != 0u ? ltr_bits_ue(&B) : 0u;
           op != 0u && !B.Failed; op = ltr_bits_ue(&B)) {
         if (Out->MmcoCount < 4u)
            Out->MmcoOps[Out->MmcoCount] = op;
         Out->MmcoCount++;
         if (op == 1u || op == 2u || op == 4u || op == 6u) {
            (void)ltr_bits_ue(&B);
         } else if (op == 3u) {
            (void)ltr_bits_ue(&B);
            (void)ltr_bits_ue(&B);
         } else if (op != 5u) {
            Out->BadSyntax = 1u;
            return;
         }
      }
   }
   if (B.Failed)
      Out->BadSyntax = 1u;
}

/* 等本帧的延后段做完。上一次建队列留下的组栅栏值可能比本帧的目标值更大，因此除
 * "组栅栏值不小于 want" 之外还要求假后端的变化计数走过一次，免得读到上一帧的
 * 元数据。 */
static int
wait_deferred_frame(uint64_t want)
{
   const unsigned start = d3d12_fake_backend_video_changes();
   ULONGLONG deadline = GetTickCount64() + 10000u;

   for (;;) {
      ULONGLONG now;

      /* 组栅栏值不小于 want 之外还要求这一帧执行之后假后端变过：上一个用例留下的
       * 值可能已经更大，只看栅栏会立刻返回而读到还没写的元数据。 */
      if (d3d12_fake_backend_video_changes() != start &&
          d3d12_fake_backend_video_group_fence(
             D3D12_VIDEO_FENCE_DEFERRED_DONE) >= want)
         return 1;
      now = GetTickCount64();
      if (now >= deadline)
         return 0;
      d3d12_fake_backend_video_wait_change(d3d12_fake_backend_video_changes(),
                                           (unsigned)(deadline - now));
   }
}

/*
 * 同一台设备上换分辨率重建编码器（本驱动不报 RESOLUTION_RECONFIGURATION，应用换
 * 分辨率只能重建编码器与堆；两条队列与用户序号不动）之后的 L1T2 长期参考：
 *   会话 A（1280×720）IDR → T1 非参考 P → T0 参考 P；
 *   拆编码器与堆、按 960×540 重建（一次新会话）：
 *     - 第一帧直接给 P 帧（引用长期帧索引 0）被拒（SESSION / FrameType）；
 *     - 然后 IDR → T1 → T0，逐帧读回码流：IDR 的 long_term_reference_flag = 1 且
 *       没有 MMCO、T1 片头没有 dec_ref_pic_marking、T0 是 adaptive = 1 + MMCO
 *       [4, 6]；
 *   最后：IDR 之后一帧用 MMCO 2 指向本会话没有建立的长期帧索引 1，被拒（SESSION /
 *   long_term_pic_num）。
 * 每帧另核写表 0x03C8（IDR 0x2、T1 非参考帧 0、T0 帧 0x030000C4）。
 */
static void
case_h264_ltr_resolution_rebuild(void)
{
   struct frame_inputs f;
   const struct d3d12_video_enc_block *block;
   struct d3d12_video_enc_input_layout input_layout;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0 mmco[3];
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0 mods[2];
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 ha;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 p264;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 l264;
   struct ltr_slice_fields fields;
   struct d3d12_video_list *list = (struct d3d12_video_list *)list_mem;
   uint8_t src[128], want[128];
   uint32_t half, exec, frame;

   g_h264_ltr_on = 1u;
   g_h264_cabac = 1u;
   e2e_open(D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, 0);
   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL);
   CHECK(d3d12_video_enc_heap_input_layout(
      (const struct d3d12_video_enc_heap *)enc_heap_mem, &input_layout));
   half = (uint32_t)input_layout.face_bytes;

   memset(mods, 0, sizeof(mods));
   mods[0].modification_of_pic_nums_idc = 2u;
   mods[0].long_term_pic_num = 0u;
   mods[1].modification_of_pic_nums_idc = 3u;

   /* ---- 会话 A：1280×720 的 IDR、T1 非参考 P、T0 参考 P ---------------- */
   exec = 0u;
   for (frame = 0u; frame < 3u; ++frame) {
      uint32_t src_len, want_len, mark0;
      const struct d3d12_video_enc_cmd *cmd;
      const struct d3d12_video_enc_metadata *meta;

      if (frame > 0u) {
         end_list();
         begin_list();
      }
      fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1280u, 720u, frame == 0u, 26);
      inputs_h264_poc2(&f, 4u, 5u);
      f.codec_data.h264.FrameDecodingOrderNumber = frame;
      f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
      f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
      if (frame == 0u) {
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 6u;
         mmco[1].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         mark0 = 0x00000002u;
      } else if (frame == 1u) {
         /* T1 非参考帧：recon 为空，引用长期帧索引 0，片头没有
          * dec_ref_pic_marking（应用仍给 adaptive = 1 与空 MMCO 表）。 */
         f.recon.pDrvPrivate = NULL;
         f.ref = handle_at(RES_RECON);
         inputs_h264_p(&f);
         f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_NONE;
         f.codec_data.h264.FrameDecodingOrderNumber = frame;
         f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
         f.descriptors.h264[0].IsLongTermReference = TRUE;
         f.descriptors.h264[0].LongTermPictureIdx = 0u;
         f.descriptors.h264[0].FrameDecodingOrderNumber = 0u;
         f.descriptors.h264[0].PictureOrderCountNumber = 0u;
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 1u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         f.codec_data.h264.List0RefPicModificationsCount = 2u;
         f.codec_data.h264.pList0RefPicModifications = mods;
         mark0 = 0u;
      } else {
         /* T0 参考帧：引用长期帧索引 0 并把它换成自己。 */
         f.recon = handle_at(RES_REF);
         f.ref = handle_at(RES_RECON);
         inputs_h264_p(&f);
         f.codec_data.h264.FrameDecodingOrderNumber = frame;
         f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
         f.descriptors.h264[0].IsLongTermReference = TRUE;
         f.descriptors.h264[0].LongTermPictureIdx = 0u;
         f.descriptors.h264[0].FrameDecodingOrderNumber = 0u;
         f.descriptors.h264[0].PictureOrderCountNumber = 0u;
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 4u;
         mmco[0].max_long_term_frame_idx_plus1 = 1u;
         mmco[1].memory_management_control_operation = 6u;
         mmco[1].long_term_frame_idx = 0u;
         mmco[2].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 3u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         f.codec_data.h264.List0RefPicModificationsCount = 2u;
         f.codec_data.h264.pList0RefPicModifications = mods;
         mark0 = 0x030000C4u;
      }

      src_len = build_e2e_ltr_l1t2_slice(frame, frame == 1u, 1, src,
                                         sizeof(src));
      want_len = build_e2e_ltr_l1t2_slice(frame, frame == 1u, 0, want,
                                          sizeof(want));
      memcpy(block->cpu, src, src_len);
      memset(&fake_result, 0, sizeof(fake_result));
      fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
      fake_result.Status = 1u;
      fake_result.BsBytes = src_len;
      fake_result.BsPtr = ((uint32_t)block->va32 + src_len) & ~1u;
      fake_result.QpSum = 26u * H264_720P_BLOCKS;
      fake_result.ReadOk = 1u;
      fake_result.PnumI16 = frame == 0u ? H264_720P_BLOCKS : 100u;

      record_frame(&f);
      cmd = encode_cmd_of(list);
      CHECK(cmd != NULL);
      if (cmd == NULL)
         continue;
      execute_list_on_queue(list_mem, queue_mem);
      CHECK(wait_deferred_frame((uint64_t)(exec * 2u + 1u)));
      exec++;
      CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == mark0);

      meta = metadata_of(cmd->meta_slot);
      CHECK(meta != NULL && meta->EncodeErrorFlags == 0u &&
            meta->EncodedBitstreamWrittenBytesCount == want_len);
      CHECK(memcmp((const uint8_t *)block->cpu + half, want, want_len) == 0);

      read_ltr_slice_fields((const uint8_t *)block->cpu + half, want_len,
                            &fields);
      CHECK(fields.BadSyntax == 0u);
      if (frame == 0u) {
         CHECK(fields.NalType == 5u && fields.NalRefIdc == 3u);
         CHECK(fields.LongTermReferenceFlag == 1u && fields.MmcoCount == 0u);
      } else if (frame == 1u) {
         CHECK(fields.NalType == 1u && fields.NalRefIdc == 0u);
         CHECK(fields.Adaptive == 0u && fields.MmcoCount == 0u);
         CHECK(fields.L0ModCount == 1u && fields.L0ModIdc == 2u &&
               fields.L0ModNum == 0u);
      } else {
         /* 参考帧的 nal_ref_idc 写 3（7.4.1 允许 1～3，编码核按 VENC_H264_FRAME_IS_REF 取 3）。 */
         CHECK(fields.NalType == 1u && fields.NalRefIdc == 3u);
         CHECK(fields.Adaptive == 1u && fields.MmcoCount == 2u);
         CHECK(fields.MmcoOps[0] == 4u && fields.MmcoOps[1] == 6u);
      }
   }

   /* ---- 换分辨率重建：拆编码器与堆，按 960×540 建回来 ------------------- */
   destroy_resource(RES_REF);
   destroy_resource(RES_RECON);
   destroy_resource(RES_INPUT);
   heap_destroy();
   enc_destroy();
   {
      D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 a;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 p;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 c;

      res.Width = 960u;
      res.Height = 540u;
      args_h264(&a, &p, &c);
      CHECK(enc_create(&a) == S_OK);
      heap_args_h264(&ha, &p264, &l264, &res, 1u);
      CHECK(heap_create(&ha) == S_OK);
      CHECK(create_texture(RES_INPUT, 960u, 540u, D3D12DDI_RESOURCE_FLAG_0003_NONE,
                           0) == S_OK);
      CHECK(create_texture(
               RES_RECON, 960u, 540u,
               D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY, 0) ==
            S_OK);
      CHECK(create_texture(
               RES_REF, 960u, 540u,
               D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY, 0) ==
            S_OK);
   }
   /* 新堆的 POC 类型 2 暂存块与输入副本面的尺寸都要重新取：旧堆的两块已经跟着堆
    * 一起拆掉了。 */
   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL);
   CHECK(d3d12_video_enc_heap_input_layout(
      (const struct d3d12_video_enc_heap *)enc_heap_mem, &input_layout));
   half = (uint32_t)input_layout.face_bytes;

   /* 重建后的第一帧若是 P 帧（引用长期帧索引 0）：本会话还没有 IDR，拒绝。 */
   end_list();
   begin_list();
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 960u, 540u, 0, 26);
   inputs_h264_poc2(&f, 4u, 5u);
   f.recon = handle_at(RES_REF);
   f.ref = handle_at(RES_RECON);
   inputs_h264_p(&f);
   f.codec_data.h264.FrameDecodingOrderNumber = 2u;
   f.codec_data.h264.PictureOrderCountNumber = 4u;
   f.descriptors.h264[0].IsLongTermReference = TRUE;
   f.descriptors.h264[0].LongTermPictureIdx = 0u;
   f.descriptors.h264[0].FrameDecodingOrderNumber = 0u;
   f.descriptors.h264[0].PictureOrderCountNumber = 0u;
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   memset(mmco, 0, sizeof(mmco));
   mmco[0].memory_management_control_operation = 4u;
   mmco[0].max_long_term_frame_idx_plus1 = 1u;
   mmco[1].memory_management_control_operation = 6u;
   mmco[1].long_term_frame_idx = 0u;
   mmco[2].memory_management_control_operation = 0u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 3u;
   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
   f.codec_data.h264.List0RefPicModificationsCount = 2u;
   f.codec_data.h264.pList0RefPicModifications = mods;
   sink_reset();
   record_frame(&f);
   CHECK(encode_cmd_of(list) == NULL);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(sink_contains("SESSION"));
   CHECK(sink_contains("FrameType"));

   /* ---- 新会话的 IDR、T1、T0：逐帧读回码流 ------------------------------ */
   end_list();
   begin_list();
   for (frame = 0u; frame < 3u; ++frame) {
      uint32_t src_len, want_len, mark0;
      const struct d3d12_video_enc_cmd *cmd;
      const struct d3d12_video_enc_metadata *meta;

      if (frame > 0u) {
         end_list();
         begin_list();
      }
      fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 960u, 540u, frame == 0u, 26);
      inputs_h264_poc2(&f, 4u, 5u);
      f.codec_data.h264.FrameDecodingOrderNumber = frame;
      f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
      f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
      if (frame == 0u) {
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 6u;
         mmco[1].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         mark0 = 0x00000002u;
      } else if (frame == 1u) {
         f.recon.pDrvPrivate = NULL;
         f.ref = handle_at(RES_RECON);
         inputs_h264_p(&f);
         f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_NONE;
         f.codec_data.h264.FrameDecodingOrderNumber = frame;
         f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
         f.descriptors.h264[0].IsLongTermReference = TRUE;
         f.descriptors.h264[0].LongTermPictureIdx = 0u;
         f.descriptors.h264[0].FrameDecodingOrderNumber = 0u;
         f.descriptors.h264[0].PictureOrderCountNumber = 0u;
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 1u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         f.codec_data.h264.List0RefPicModificationsCount = 2u;
         f.codec_data.h264.pList0RefPicModifications = mods;
         mark0 = 0u;
      } else {
         f.recon = handle_at(RES_REF);
         f.ref = handle_at(RES_RECON);
         inputs_h264_p(&f);
         f.codec_data.h264.FrameDecodingOrderNumber = frame;
         f.codec_data.h264.PictureOrderCountNumber = frame * 2u;
         f.descriptors.h264[0].IsLongTermReference = TRUE;
         f.descriptors.h264[0].LongTermPictureIdx = 0u;
         f.descriptors.h264[0].FrameDecodingOrderNumber = 0u;
         f.descriptors.h264[0].PictureOrderCountNumber = 0u;
         memset(mmco, 0, sizeof(mmco));
         mmco[0].memory_management_control_operation = 4u;
         mmco[0].max_long_term_frame_idx_plus1 = 1u;
         mmco[1].memory_management_control_operation = 6u;
         mmco[1].long_term_frame_idx = 0u;
         mmco[2].memory_management_control_operation = 0u;
         f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 3u;
         f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
         f.codec_data.h264.List0RefPicModificationsCount = 2u;
         f.codec_data.h264.pList0RefPicModifications = mods;
         mark0 = 0x030000C4u;
      }

      src_len = build_e2e_ltr_l1t2_slice(frame, frame == 1u, 1, src,
                                         sizeof(src));
      want_len = build_e2e_ltr_l1t2_slice(frame, frame == 1u, 0, want,
                                          sizeof(want));
      memcpy(block->cpu, src, src_len);
      memset(&fake_result, 0, sizeof(fake_result));
      fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
      fake_result.Status = 1u;
      fake_result.BsBytes = src_len;
      fake_result.BsPtr = ((uint32_t)block->va32 + src_len) & ~1u;
      fake_result.QpSum = 26u * 100u;
      fake_result.ReadOk = 1u;
      fake_result.PnumI16 = 100u;

      sink_reset();
      record_frame(&f);
      cmd = encode_cmd_of(list);
      CHECK(cmd != NULL);
      if (cmd == NULL)
         continue;
      execute_list_on_queue(list_mem, queue_mem);
      CHECK(wait_deferred_frame((uint64_t)(exec * 2u + 1u)));
      exec++;
      CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == mark0);

      meta = metadata_of(cmd->meta_slot);
      CHECK(meta != NULL && meta->EncodeErrorFlags == 0u &&
            meta->EncodedBitstreamWrittenBytesCount == want_len);
      CHECK(memcmp((const uint8_t *)block->cpu + half, want, want_len) == 0);

      read_ltr_slice_fields((const uint8_t *)block->cpu + half, want_len,
                            &fields);
      CHECK(fields.BadSyntax == 0u);
      if (frame == 0u) {
         /* 重建后的第一帧：IDR、long_term_reference_flag = 1、没有 MMCO。本会话的
          * 状态从空起（上面那一帧 P 帧被 SESSION/FrameType 拒绝就是这一点的证据），
          * 这一帧把它重设成"索引 0 上有图、MaxLongTermFrameIdx = 0"。 */
         CHECK(fields.NalType == 5u && fields.LongTermReferenceFlag == 1u);
         CHECK(fields.MmcoCount == 0u);
      } else if (frame == 1u) {
         CHECK(fields.NalType == 1u && fields.NalRefIdc == 0u);
         CHECK(fields.Adaptive == 0u && fields.MmcoCount == 0u);
         CHECK(fields.L0ModCount == 1u && fields.L0ModIdc == 2u &&
               fields.L0ModNum == 0u);
      } else {
         /* 参考帧的 nal_ref_idc 写 3（7.4.1 允许 1～3，编码核按 VENC_H264_FRAME_IS_REF 取 3）。 */
         CHECK(fields.NalType == 1u && fields.NalRefIdc == 3u);
         CHECK(fields.Adaptive == 1u && fields.MmcoCount == 2u);
         CHECK(fields.MmcoOps[0] == 4u && fields.MmcoOps[1] == 6u);
      }
   }

   /* MMCO 2 指向本会话没有建立的长期帧索引 1（IDR 只建立了索引 0）：拒绝。 */
   end_list();
   begin_list();
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 960u, 540u, 0, 26);
   inputs_h264_poc2(&f, 4u, 5u);
   f.recon = handle_at(RES_REF);
   f.ref = handle_at(RES_RECON);
   inputs_h264_p(&f);
   f.codec_data.h264.FrameDecodingOrderNumber = 1u;
   f.codec_data.h264.PictureOrderCountNumber = 2u;
   f.descriptors.h264[0].IsLongTermReference = TRUE;
   f.descriptors.h264[0].LongTermPictureIdx = 1u;
   f.descriptors.h264[0].FrameDecodingOrderNumber = 0u;
   f.descriptors.h264[0].PictureOrderCountNumber = 0u;
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   memset(mmco, 0, sizeof(mmco));
   mmco[0].memory_management_control_operation = 2u;
   mmco[0].long_term_pic_num = 1u;
   mmco[1].memory_management_control_operation = 0u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
   memset(mods, 0, sizeof(mods));
   mods[0].modification_of_pic_nums_idc = 2u;
   mods[0].long_term_pic_num = 1u;
   mods[1].modification_of_pic_nums_idc = 3u;
   f.codec_data.h264.List0RefPicModificationsCount = 2u;
   f.codec_data.h264.pList0RefPicModifications = mods;
   sink_reset();
   record_frame(&f);
   CHECK(encode_cmd_of(list) == NULL);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(sink_contains("SESSION"));
   CHECK(sink_contains("long_term_pic_num=1"));

   e2e_close();
   g_h264_ltr_on = 0u;
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   d3d12_video_facts_set_test_kmt(&fake_kmt);
   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   case_h264_poc0();
   case_h264_poc2();
   case_hevc_cbr_copy();
   case_order();
   case_hevc_cbr_reencode_e2e();
   case_h264_qpmap();
   case_h264_ltr_30frames();
   case_h264_ltr_l1t2_single_list();
   case_h264_ltr_resolution_rebuild();

   if (fails != 0) {
      fprintf(stderr, "d3d12_video_enc_e2e_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_video_enc_e2e_test: PASS (0 checks failed)\n");
   return 0;
}
