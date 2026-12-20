/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：VID-D12V
 */

/*
 * 编码记录执行的单测（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 一台假设备、一张编码命令列表、一条编码队列：录制 pfnEncodeFrame，关闭列表，
 * 经队列表执行，等本段的延后完成栅栏，再读元数据暂存槽。0xE0A 的应答由本文件
 * 的假传输表填，kmod 设备用真的 kmod 层建出（只换 Escape）。
 *
 * 码率控制的三条用例（用例 7～9）让假 0xE0A 按一条逐帧的位数表应答，再从
 * 编码器上读回逐帧的帧 QP：60 帧的 CBR 序列与 venc_rc_test 的 S1 序列逐帧比；
 * 第 31 帧重配之后与直接用新配置初始化的一条参考序列比；失败的一帧不进模型。
 *
 * 解析的一条用例（单测第 4 行）开第二条编码队列与第二张列表：队列 A 编一帧，
 * 队列 B 录一次 pfnResolveEncoderOutputMetadata 并执行，核对 B 的伴随段拷的正是
 * A 写过的不透明缓冲、96 字节的拷贝与两段在操作串里的先后。
 *
 * POC 类型 2 的四条用例（单测第 1、2、4、5 行）让假编码核把编码库单测里的两组片
 * NAL 写进堆内暂存前半，执行后核暂存后半的字节、片与元数据两次拷贝的次序、元数据
 * 的字节数与改写被拒时的原因行；另一条（第 3 行）核 POC 类型 0 不经暂存。受谓词管
 * 的一条核目的余量放不下末字时这一帧按片没有拷成处理：片那一路不派发（应用码流
 * 缓冲保持原内容）、本帧元数据写错误位与 Reason 0x200，原因行写出剩余字节、按整字
 * 能拷的字节数与未拷的字节数。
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
#include "d3d12_video_deferred.h"
#include "d3d12_video_aux.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_cmd.h"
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

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[128 * 1024];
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

/* 日志里出现 sub 的次数（"同一原因只写第一次"的用例按它核）。 */
static unsigned
sink_count(const char *sub)
{
   const char *p = sink_buf;
   unsigned n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p++;
   }
   return n;
}

#define CHECK(cond)                                                           \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                    \
         fails++;                                                              \
      }                                                                        \
   } while (0)

/* ---- 假的 gdi32（与 d3d12_video_enc_test.c 同一份，缩成一台适配器） -------- */

static int g_h264_on = 1;
static int g_hevc_on = 1;
static int g_h264_ltr_on = 0;
/* 建 H.264 编码器时是否开 CABAC：缺省开，片头改写的 CAVLC 一组用例关掉。 */
static int g_h264_cabac = 1;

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
      for (i = 0; i < 3; ++i)
         if (wcscmp(info->ValueName, enc_switch_names[i]) == 0)
            break;
      if (i == 3)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      info->Status = 0;
      info->OutputValueSize = 4;
      info->OutputDword = (UINT)(i == 0 ? g_h264_on
                                       : (i == 1 ? g_hevc_on
                                                 : (g_h264_ltr_on ? 1u : 0u)));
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
   "d3d12videoencexectest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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
/* 编码器对象的私有内存：对象里有码率控制的状态（约 8.3 KiB 的定长窗口），单测
 * 的上限由 d3d12_video_enc_test 的一条核对（回答不小于私有内存的大小）。 */
static _Alignas(16) unsigned char enc_heap_mem[8192];

/* 池、录制器、列表与队列对象各占一块静态内存。解析用的第二条队列、池、录制器与
 * 列表用同一组大小：按内存清零的入口依这几个常量清零。 */
#define TEST_POOL_BYTES 1024u
#define TEST_RECORDER_BYTES 256u
#define TEST_LIST_BYTES 4096u
#define TEST_QUEUE_BYTES 4096u

static _Alignas(16) unsigned char pool_mem[TEST_POOL_BYTES];
static _Alignas(16) unsigned char recorder_mem[TEST_RECORDER_BYTES];
static _Alignas(16) unsigned char list_mem[TEST_LIST_BYTES];
static _Alignas(16) unsigned char queue_mem[TEST_QUEUE_BYTES];
/* 第二条编码队列与它的池、录制器、列表：解析在另一条队列上执行（mesa 的两条编码
 * 队列）。 */
static _Alignas(16) unsigned char queue2_mem[TEST_QUEUE_BYTES];
static _Alignas(16) unsigned char pool2_mem[TEST_POOL_BYTES];
static _Alignas(16) unsigned char recorder2_mem[TEST_RECORDER_BYTES];
static _Alignas(16) unsigned char list2_mem[TEST_LIST_BYTES];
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
static uint32_t fake_result_nt;
static uint32_t fake_result_status;
/* 假 0xE0A 的出参版本：0 = 版本 3 的 96 字节（缺省）；2 = 版本 2 的 64 字节。 */
static uint32_t fake_result_version;

/* 逐帧的 0xE0A 应答：不为空时第 i 次取结果用这里的字节数（位数除以 8）与 QP 和
 * （每帧的帧 QP × 块数），Verdict 与无符号位照 fake_result。码率控制的序列用例靠
 * 它给编码库每帧不同的实际位数。 */
static const uint32_t *fake_result_bytes;
static const uint32_t *fake_result_frame_qp;
static uint32_t fake_result_blocks;
static uint32_t fake_result_frame;
static uint32_t fake_result_fail_frame = 0xFFFFFFFFu;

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

   fake_result_calls++;
   in = (rkgpu_esc_video_enc_result_in *)((uint8_t *)h + RKGPU_ESC_ARGS_OFFSET);
   out = (rkgpu_video_enc_result *)((uint8_t *)h + RKGPU_ESC_ARGS_OFFSET);
   if (fake_result_nt != 0)
      return (NTSTATUS)fake_result_nt;
   if (fake_result_status != 0) {
      h->status = (int32_t)fake_result_status;
      return 0;
   }
   {
      /* 入参与出参在同一块缓冲的同一偏移：先取序号，再写出参。 */
      uint64_t seq = in->seq;

      *out = fake_result;
      if (fake_result_version == 2u) {
         out->Size = (uint32_t)RKGPU_VIDEO_ENC_RESULT_V2_SIZE;
         out->Version = 2u;
      } else {
         out->Size = (uint32_t)sizeof(*out);
         out->Version = (uint32_t)RKGPU_VIDEO_ENC_RESULT_VERSION;
      }
      out->UserSeq = seq;
      if (fake_result_bytes != NULL) {
         uint32_t frame = fake_result_frame++;

         if (frame == fake_result_fail_frame) {
            out->Verdict = (uint32_t)RKGPU_VID_ENC_RD_FAIL;
            out->Status = 0x11u;
         }
         out->BsBytes = fake_result_bytes[frame];
         out->QpSum = fake_result_frame_qp[frame] * fake_result_blocks;
      }
   }
   h->args_size = out->Size;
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
   fake_result_version = 0u;
   /* 建出物理设备之后前端不再持有 kmod 设备；单测把它放回这一项，0xE0A
    * 的执行侧按这一项取。 */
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
   /* 缺省开 CABAC（mesa 的缺省）；片头改写的两组输入里有一组是 CAVLC，由下面的
    * g_h264_cabac 关掉。 */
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
static uint64_t tex_short_plane1;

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

static HRESULT
create_resource(unsigned index, D3D12DDI_HEAP_FLAGS flags, uint64_t heap_bytes,
                const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   D3D12DDIARG_CREATEHEAP_0001 hd;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hRes;

   memset(res_heap_mem[index], 0, sizeof(res_heap_mem[index]));
   memset(res_mem[index], 0, sizeof(res_mem[index]));
   memset(&hd, 0, sizeof(hd));
   hd.ByteSize = heap_bytes;
   hd.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   hd.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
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
   return core_table.pfnCreateHeapAndResource(
      make_device(), &hd, hHeap, hRTHeap, desc, &clear_values, session, hRes);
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

   if (!d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, w, h, 1, kind,
                                    &tex_layout))
      return E_FAIL;
   d = texture_desc(w, h, flags);
   /* 正常资源按整片分配。D3D12 的堆按 64 KiB 取整，1920×1080 也装得下色度
    * 末尾，真实尺寸走不到输入副本面。short_mapping 在建成之后把纹理布局的色度
    * 起点改到映射末尾，让直读判定为假；这只是录制路径的假资源，编码核不会真的
    * 读这一份。 */
   bytes = align64k(tex_layout.total_size);
   {
      HRESULT hr = create_resource(index,
                                   D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, bytes,
                                   &d);
      struct d3d12_resource *resource =
         (struct d3d12_resource *)res_mem[index];

      if (SUCCEEDED(hr) && short_mapping &&
          d3d12_resource_is_created(resource)) {
         tex_short_plane1 = resource->texture.video.plane_offset[1];
         /* 色度起点放到"映射末尾减去 540 行"：编码核按 544 行读会越界，而拷贝
          * 只拷 540 行，正好落在映射之内。 */
         resource->texture.video.plane_offset[1] =
            d3d12_heap_byte_size(d3d12_resource_heap(resource)) -
            (uint64_t)resource->texture.video.row_pitch * (h / 2u);
      }
      return hr;
   }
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

static struct d3d12_video_list *
video_list(void)
{
   return (struct d3d12_video_list *)list_mem;
}

/* 列表的运行时句柄（私有内存是 list_mem）。 */
static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST hl;

   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list_mem;
   return hl;
}

/* 从第 base 条后端命令起，各次"cmd:dispatch"的组数依次等于 want[0..count-1]（y、z
 * 都是 1），条数也相同。不一致时把实际序列写出来。 */
static int
dispatch_groups_match(int base, const uint32_t *want, int count)
{
   int i, nth = 0, ok = 1;

   for (i = base; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call == NULL || strcmp(call->name, "cmd:dispatch") != 0)
         continue;
      if (nth >= count || call->group[0] != want[nth] ||
          call->group[1] != 1u || call->group[2] != 1u) {
         fprintf(stderr, "dispatch #%d groups %u,%u,%u, want %u,1,1\n", nth,
                 call->group[0], call->group[1], call->group[2],
                 nth < count ? want[nth] : 0u);
         ok = 0;
      }
      nth++;
   }
   if (nth != count) {
      fprintf(stderr, "%d dispatch call(s), want %d\n", nth, count);
      ok = 0;
   }
   return ok;
}

static void
execute_encode_queue(void)
{
   D3D12DDI_HCOMMANDLIST hl;
   D3D12DDI_HCOMMANDQUEUE hq;

   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list_mem;
   encode_list_table.pfnCloseCommandList(hl);
   memset(&hq, 0, sizeof(hq));
   hq.pDrvPrivate = queue_mem;
   encode_queue_table.pfnExecuteCommandLists(hq, 1, &hl);
}

/* 关闭一张列表并在指定的队列上执行：解析在另一条编码队列上走一次。 */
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

/* 关闭并复位同一张列表，供逐帧录制与执行。 */
static void
restart_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 rs;
   D3D12DDI_HCOMMANDLIST hl;

   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list_mem;
   encode_list_table.pfnCloseCommandList(hl);
   memset(&rs, 0, sizeof(rs));
   rs.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   encode_list_table.pfnResetCommandList(hl, &rs);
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

static HRESULT
create_encode_queue(void)
{
   return create_encode_queue_at(queue_mem);
}

static void
destroy_encode_queue_at(void *memory)
{
   D3D12DDI_HCOMMANDQUEUE hq;

   memset(&hq, 0, sizeof(hq));
   hq.pDrvPrivate = memory;
   core_table.pfnDestroyCommandQueue(make_device(), hq);
}

static void
destroy_encode_queue(void)
{
   destroy_encode_queue_at(queue_mem);
}

/* ---- 一帧的入参 ----------------------------------------------------------- */

struct frame_inputs {
   unsigned codec;
   D3D12DDI_HRESOURCE input, recon, ref, bitstream, metadata;
   D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_DESC_0082_0 seq;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_DESC_0082_0 pic;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_0080_2 rc;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 cqp;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 cbr;
   D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_VBR_0080 vbr;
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
   f->out.CompressedBitstream.Offset = 32u;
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
   /* 缺省的 GOP 取 POC 类型 0：编码核直接写应用的码流缓冲，写表里的 Stream 就是
    * 应用缓冲的地址。POC 类型 2 的暂存与片头改写由 inputs_h264_poc2 的几组用例
    * 单独覆盖。 */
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

/* CBR 的一帧：目标码率与帧率取上游 MFT 的缺省（2 Mbit/s、30/1），GOP 与图像
 * 控制沿用 inputs_h264 填好的字段。要在 fill_inputs 之后调（不清结构）。 */
static void
inputs_h264_cbr(struct frame_inputs *f, uint32_t target_bps)
{
   memset(&f->cqp, 0, sizeof(f->cqp));
   f->cbr.TargetBitRate = target_bps;
   f->rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
   f->rc.ConfigParams.DataSize = sizeof(f->cbr);
   f->rc.ConfigParams.pConfiguration_CBR = &f->cbr;
   f->rc.TargetFrameRate.Numerator = 30u;
   f->rc.TargetFrameRate.Denominator = 1u;
}

static void
inputs_h264_p(struct frame_inputs *f)
{   f->codec_data.h264.FrameType =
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

/* POC 类型 2 的一帧：GOP 的 pic_order_cnt_type 置 2，两个长度位取编码库单测里与
 * 本组片 NAL 相符的那一组（片头改写按它们读片头）。在 fill_inputs 之后调。 */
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

static D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 last_heap_args;
/* 堆重建用例要再调一次 heap_create：参数里指针指向的这几项放在静态区，不能是
 * setup 的局部变量。 */
static D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 heap_res;
static D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 heap_p264;
static D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 heap_l264;
static D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 heap_ph;
static D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 heap_lh;

static void
setup(unsigned codec, unsigned w, unsigned h, int short_input_mapping)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 ha;

   heap_res.Width = w;
   heap_res.Height = h;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 a;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 p;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 c;

      args_h264(&a, &p, &c);
      CHECK(enc_create(&a) == S_OK);
      heap_args_h264(&ha, &heap_p264, &heap_l264, &heap_res, 1u);
   } else {
      D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 a;
      D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 p;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 c;

      args_hevc(&a, &p, &c);
      CHECK(enc_create(&a) == S_OK);
      heap_args_hevc(&ha, &heap_ph, &heap_lh, &heap_res, 1u);
   }
   last_heap_args = ha;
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
                            BITSTREAM_BYTES, &d) == S_OK);
      d = buffer_desc(METADATA_BYTES);
      CHECK(create_resource(RES_METADATA, D3D12DDI_HEAP_FLAG_BUFFERS,
                            METADATA_BYTES, &d) == S_OK);
      CHECK(create_resource(RES_METADATA_READABLE, D3D12DDI_HEAP_FLAG_BUFFERS,
                            METADATA_BYTES, &d) == S_OK);
   }
   begin_list();
}

static void
teardown(void)
{
   end_list();
   destroy_resource(RES_METADATA_READABLE);
   destroy_resource(RES_METADATA);
   destroy_resource(RES_BITSTREAM);
   destroy_resource(RES_REF);
   destroy_resource(RES_RECON);
   destroy_resource(RES_INPUT);
   heap_destroy();
   enc_destroy();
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

/* 第 1 行：H.264 IDR 176×144，CQP 30，假 0xE0A 回开发板实测的一帧。 */
static void
case_h264_idr(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   {
      uint64_t stream_va = 0;

      CHECK(SUCCEEDED(d3d12_video_res_va32(
         &dev_mem, (struct d3d12_resource *)res_mem[RES_BITSTREAM],
         &stream_va)));
      memset(&fake_result, 0, sizeof(fake_result));
      /* 码流起点 + 本帧 233 字节；0x402C 的 bit0 是溢出位，地址字段从 bit1 起，
       * 这里把 bit0 清掉。 */
      fake_result.BsPtr = (uint32_t)(stream_va + 32u + 233u) & ~1u;
   }
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 233u;
   fake_result.QpSum = 2970u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   fake_result_nt = 0;
   fake_result_status = 0;
   record_frame(&f);
   CHECK(d3d12_video_list_record_count(video_list()) == 2u);
   rec = d3d12_video_list_first_record(video_list());
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   CHECK(d3d12_fake_backend_video_submit_bytes() ==
         (uint32_t)sizeof(RKG_VID_SUB_ENC_PRIV));
   CHECK(d3d12_fake_backend_video_submit_format() ==
         (uint32_t)RKG_VID_SUB_FMT_H264E);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 233u);
      CHECK(meta->AverageQP == 30u);
      CHECK(meta->WrittenSubregionsCount == 1u);
      CHECK(meta->SubregionSize == 233u);
      CHECK(meta->Verdict == 1u);
      CHECK(meta->UserSeq == 1u);
   }
   /* 不带图的帧不取槽：ROI 块的地址不进写表，两槽都空闲。 */
   {
      const struct d3d12_video_enc_block *roi =
         d3d12_video_enc_heap_roi_block(
            (const struct d3d12_video_enc_heap *)enc_heap_mem);

      CHECK(roi != NULL && roi->va32 != 0u);
      if (roi != NULL && roi->va32 != 0u)
         CHECK(d3d12_fake_backend_video_table_value_count((uint32_t)roi->va32) ==
               0u);
      CHECK(d3d12_video_enc_heap_roi_free(
               (struct d3d12_video_enc_heap *)enc_heap_mem) ==
            D3D12_VIDEO_ENC_ROI_SLOTS);
   }
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 操作串里第一次出现 needle 的下标；没有回 -1。 */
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

/* 与 op_index 相同，从第 from 条起找：第二条队列的操作串与第一条同名，按起点的
 * 下标分开。 */
static int
op_index_from(int from, const char *needle)
{
   int i;

   for (i = from; i < d3d12_fake_backend_video_op_count(); ++i) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op != NULL && strstr(op, needle) != NULL)
         return i;
   }
   return -1;
}

/* 从第 from 条起第 n 次缓冲拷贝（"cmd:copy_buffer"，n 从 1 起）的记录；没有回
 * NULL。一帧里的两次拷贝（POC 类型 2 的片与元数据）按它取。 */
static const struct d3d12_fake_backend_cmd_call *
copy_call_from_n(int from, unsigned n)
{
   int i;

   for (i = from; i < d3d12_fake_backend_cmd_call_count(); ++i) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && call->name != NULL &&
          strcmp(call->name, "cmd:copy_buffer") == 0) {
         if (n <= 1u)
            return call;
         n--;
      }
   }
   return NULL;
}

/* 从第 from 条起第一次缓冲拷贝（"cmd:copy_buffer"）的记录；没有回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
copy_call_from(int from)
{
   int i;

   for (i = from; i < d3d12_fake_backend_cmd_call_count(); ++i) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && call->name != NULL &&
          strcmp(call->name, "cmd:copy_buffer") == 0)
         return call;
   }
   return NULL;
}

/* 假后端记下的第 n 次缓冲拷贝（"cmd:copy_buffer"）；没有回 NULL。记录上限之外的
 * 拷贝不记（只计数），因此只用于前几帧。 */
static const struct d3d12_fake_backend_cmd_call *
copy_call(unsigned n)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); ++i) {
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

/* 第 2 行：1920×1080，短映射让直读判定为假，走真实的
 * enc_record_input_copy。第一帧源行距 2048 与副本面相同（每平面一段）；第二帧
 * 设为 1928（逐行）。记录次序都是输入拷贝伴随段、编码记录、元数据伴随段。 */
static void
case_input_copy(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd_a;
   const struct d3d12_video_enc_cmd *cmd_b;
   const struct d3d12_video_enc_metadata *meta;
   struct d3d12_resource *input =
      (struct d3d12_resource *)res_mem[RES_INPUT];
   int q, p2, w, s;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 1);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 1, 30);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 400u;
   fake_result.QpSum = 8160u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;

   /* 第一帧：源行距 2048 = 副本面行距。 */
   record_frame(&f);
   CHECK(d3d12_video_list_record_count(video_list()) == 3u);
   rec = d3d12_video_list_first_record(video_list());
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_COMPANION);
   rec = rec != NULL ? rec->next : NULL;
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   cmd_a = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd_a != NULL && !cmd_a->input_direct);

   /* 输入拷贝的两段区域：亮度从副本面的 0 起，色度从库布局的色度起点起，源侧
    * 是资源在堆里的偏移加各自平面的起点，长度是行距乘行数。 */
   {
      const struct d3d12_video_enc_block *block =
         d3d12_video_enc_heap_input_block(
            (const struct d3d12_video_enc_heap *)enc_heap_mem);
      struct d3d12_video_enc_input_layout input_layout;
      const struct d3d12_fake_backend_cmd_call *luma = copy_call(0u);
      const struct d3d12_fake_backend_cmd_call *chroma = copy_call(1u);
      uint64_t pitch = input->texture.video.row_pitch;
      uint64_t offset = d3d12_resource_offset(input);

      CHECK(d3d12_video_enc_heap_input_layout(
         (const struct d3d12_video_enc_heap *)enc_heap_mem, &input_layout));
      CHECK(luma != NULL && chroma != NULL);
      if (luma != NULL && chroma != NULL && block != NULL) {
         CHECK(luma->dst_buffer == block->buffer && luma->dst_offset == 0u);
         CHECK(luma->src_offset ==
               offset + input->texture.video.plane_offset[0]);
         CHECK(luma->size == pitch * 1080u);
         CHECK(chroma->dst_buffer == block->buffer);
         CHECK(chroma->dst_offset == input_layout.chroma_start);
         CHECK(chroma->src_offset ==
               offset + input->texture.video.plane_offset[1]);
         CHECK(chroma->size == pitch * 540u);
      }
   }

   CHECK(rec != NULL && rec->next != NULL &&
         rec->next->kind == D3D12_VIDEO_CMD_COMPANION);

   /* 第一帧执行完再录第二帧：同一张列表复位后，第二帧的输入拷贝伴随段不会
    * 复用第一帧末尾的元数据伴随段（伴随段的取用规则是"上一条记录不是伴随段才
    * 开新的一段"）。 */
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   restart_list();

   /* 第二帧：恢复色度起点、把行距设为 1928，走逐行分支。 */
   input->texture.video.plane_offset[1] = tex_short_plane1;
   input->texture.video.row_pitch = 1928u;
   record_frame(&f);
   CHECK(d3d12_video_list_record_count(video_list()) == 3u);
   rec = d3d12_video_list_first_record(video_list());
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_COMPANION);
   rec = rec != NULL ? rec->next : NULL;
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   cmd_b = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd_b != NULL && !cmd_b->input_direct);

   execute_encode_queue();
   CHECK(wait_deferred(3u));
   CHECK(fake_result_calls == 2u);

   /* 第一帧的伴随段在主上下文上等 Q ≥ 1，排在下一段信号 P = 2 之前；W 的第一
    * 条影子上下文操作是等 P ≥ 2，之后才是提交。 */
   q = op_index("MAIN wait Q>=1");
   p2 = op_index("MAIN signal P=2");
   w = op_index("SHADOW_MAIN wait P>=2");
   s = op_index("SHADOW_MAIN submit");
   CHECK(q >= 0 && p2 > q);
   CHECK(w >= 0 && s > w);

   meta = cmd_a != NULL ? metadata_of(cmd_a->meta_slot) : NULL;
   CHECK(meta != NULL && meta->UserSeq == 1u);
   meta = cmd_b != NULL ? metadata_of(cmd_b->meta_slot) : NULL;
   CHECK(meta != NULL && meta->UserSeq == 2u);
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 3 行：HEVC IDR 1280×720。 */
static void
case_hevc_idr(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_HEVC, 1280u, 720u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_HEVC, 1280u, 720u, 1, 30);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 700u;
   /* 1280×720 的 8×8 块数是 14400，QP 和取 30 × 14400，平均 QP 正好 30。 */
   fake_result.QpSum = 30u * 14400u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   CHECK(d3d12_fake_backend_video_submit_format() ==
         (uint32_t)RKG_VID_SUB_FMT_H265E);
   {
      struct d3d12_video_enc_recon_layout recon_layout;
      uint64_t recon_va = 0, cmv;

      CHECK(SUCCEEDED(d3d12_video_res_va32(
         &dev_mem, (struct d3d12_resource *)res_mem[RES_RECON], &recon_va)));
      CHECK(d3d12_video_enc_heap_recon_layout(
         (const struct d3d12_video_enc_heap *)enc_heap_mem, &recon_layout));
      cmv = recon_va + recon_layout.colocated_mv_offset;
      CHECK(cmv <= 0xFFFFFFFFull);
      CHECK(d3d12_fake_backend_video_table_value_count((uint32_t)cmv) >= 1u);
   }
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 700u);
      CHECK(meta->AverageQP == 30u);
      CHECK(meta->Verdict == 1u);
   }
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* HEVC 的 P 帧：参考 L0 第 0 条，描述符的 POC 取 ref_poc。在 fill_inputs 之后调。 */
static void
inputs_hevc_p(struct frame_inputs *f, unsigned poc, unsigned ref_poc)
{
   f->codec_data.hevc.FrameType = D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_P_FRAME;
   f->codec_data.hevc.PictureOrderCountNumber = poc;
   f->list0[0] = 0u;
   f->codec_data.hevc.List0ReferenceFramesCount = 1u;
   f->codec_data.hevc.pList0ReferenceFrames = f->list0;
   f->codec_data.hevc.ReferenceFramesReconPictureDescriptorsCount = 1u;
   f->codec_data.hevc.pReferenceFramesReconPictureDescriptors = f->descriptors.hevc;
   f->descriptors.hevc[0].ReconstructedPictureResourceIndex = 0u;
   f->descriptors.hevc[0].PictureOrderCountNumber = ref_poc;
   f->ref_textures[0] = f->ref;
   f->ref_subresources[0] = 0u;
   f->refs.NumTexture2Ds = 1u;
   f->refs.hDrvTexture2Ds = f->ref_textures;
   f->refs.pSubresources = f->ref_subresources;
}

/* 录制并执行一帧 HEVC，回这一帧元数据的错误位（取不到元数据时回 0xFFFFFFFF）。
 * want 是本帧执行完时延后段栅栏应到的值。 */
static uint32_t
hevc_run_frame(struct frame_inputs *f, uint64_t want)
{
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   restart_list();
   record_frame(f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(want));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   return meta != NULL ? (uint32_t)meta->EncodeErrorFlags : 0xFFFFFFFFu;
}

/*
 * HEVC 的参考必须还在解码图像缓冲里（H.265 8.3.2）：按执行次序 IDR（POC 0）、参考 POC 1 的 P
 *（序列里没有这张图）、参考 IDR 的 P（POC 2）。第二帧不提交硬件、元数据带错误位、日志写出参考的
 * POC 与可参考的图；第三帧仍然编成。
 */
static void
case_hevc_ref_dpb(void)
{
   struct frame_inputs f;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_HEVC, 1280u, 720u, 0);
   CHECK(create_encode_queue() == S_OK);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 700u;
   fake_result.QpSum = 30u * 14400u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   sink_reset();

   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_HEVC, 1280u, 720u, 1, 30);
   CHECK(hevc_run_frame(&f, 1u) == 0u);
   CHECK(fake_result_calls == 1u);

   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_HEVC, 1280u, 720u, 0, 30);
   inputs_hevc_p(&f, 2u, 1u);
   CHECK(hevc_run_frame(&f, 3u) != 0u);
   CHECK(fake_result_calls == 1u);
   CHECK(sink_contains("references RefPictureOrderCountNumber=1 (REF), which is no "
                       "longer in the decoded picture buffer"));

   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_HEVC, 1280u, 720u, 0, 30);
   inputs_hevc_p(&f, 2u, 0u);
   CHECK(hevc_run_frame(&f, 5u) == 0u);
   CHECK(fake_result_calls == 2u);

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 4、9 行：失败判定。 */
static void
case_failure(uint32_t verdict, uint32_t status)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = verdict;
   fake_result.Status = status;
   fake_result.BsBytes = 233u;
   fake_result.QpSum = 2970u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0x1u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 0u);
      CHECK(meta->Verdict == verdict);
      if (verdict == RKGPU_VID_ENC_RD_FAIL)
         CHECK(meta->Reason == VENC_H264_FINISH_REJ_ERROR);
   }
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 5 行：CPU 等超时。仍然发一次 0xE0A，写一行超时，元数据 Verdict 3。 */
static void
case_timeout(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_TIMEOUT;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   /* 只让这一次 CPU 等回超时；其余路径正常。 */
   d3d12_fake_backend_fail_group_cpu_wait(DXGI_ERROR_WAIT_TIMEOUT);
   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   sink_reset();
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   CHECK(sink_contains("CPU wait timed out"));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0x1u);
      CHECK(meta->Verdict == 3u);
   }
   d3d12_fake_backend_fail_group_cpu_wait(S_OK);
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 6 行：提交失败时不再发 0xE0A，设备按丢失路径标记。 */
static NTSTATUS
fail_group_submit_stub(void *group, enum d3d12_video_role role,
                       const void *table, uint32_t table_bytes, uint32_t frame,
                       const char *tag, uint64_t *out_fence)
{
   (void)group;
   (void)role;
   (void)table;
   (void)table_bytes;
   (void)frame;
   (void)tag;
   if (out_fence != NULL)
      *out_fence = 0;
   return DXGI_ERROR_DEVICE_REMOVED;
}

static void
case_submit_failure(void)
{
   struct frame_inputs f;
   struct d3d12_video_backend video_copy;
   struct d3d12_device_backend backend_copy;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   fake_result_calls = 0;
   /* 只换提交一项：其余各项照假后端。 */
   backend_copy = *dev_mem.backend;
   video_copy = *backend_copy.video;
   video_copy.group_submit = fail_group_submit_stub;
   backend_copy.video = &video_copy;
   dev_mem.backend = &backend_copy;
   record_frame(&f);
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 0u);
   CHECK(d3d12_device_is_removed(&dev_mem));
   dev_mem.backend = &test_backend;
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 7 行：逐帧执行 IDR、P、P，核用户序号、P 帧参考地址，并在重建编码器堆
 * 之后核序号继续增长。 */
static void
case_sequence(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;
   uint64_t recon_va = 0;
   unsigned i;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   CHECK(SUCCEEDED(d3d12_video_res_va32(
      &dev_mem, (struct d3d12_resource *)res_mem[RES_RECON], &recon_va)));
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 233u;
   fake_result.QpSum = 2970u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;

   for (i = 0; i < 4u; ++i) {
      if (i == 3u) {
         /* 重建编码器堆：用户序号挂在工作线程上，第四次从 4 继续，不回到 1。 */
         heap_destroy();
         CHECK(heap_create(&last_heap_args) == S_OK);
      }
      fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, i == 0u, 30);
      if (i != 0u) {
         /* 参考就是上一帧的重建帧。 */
         f.ref = handle_at(RES_RECON);
         inputs_h264_p(&f);
      }
      f.codec_data.h264.FrameDecodingOrderNumber = i;
      f.codec_data.h264.PictureOrderCountNumber = i * 2u;
      record_frame(&f);
      rec = d3d12_video_list_first_record(video_list());
      CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
      execute_encode_queue();
      CHECK(wait_deferred(1u + 2u * i));
      if (i != 0u && cmd != NULL) {
         /* P 帧的参考读的地址与上一帧写的重建帧地址相同。 */
         CHECK(cmd->reference.pDrvPrivate == res_mem[RES_RECON]);
         CHECK(d3d12_fake_backend_video_table_value_count(
                  (uint32_t)recon_va) >= 2u);
      }
      meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
      CHECK(meta != NULL && meta->UserSeq == i + 1u);
      restart_list();
   }

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* ---- 第 1、2、4、5 行：POC 类型 2 的片头改写与片的拷回 --------------------- */

/* 两组片 NAL 的输入与期望，原样抄自编码库的单测
 * （src/rockchip/venc/venc_ext_test.c，源数组与期望数组相邻）：
 *   - poc2_p_cavlc_shift_src poc2_p_cavlc_shift_src、poc2_p_cavlc_shift_dst：帧号
 *     4 位、POC 5 位、CAVLC 的 P 片；去掉 5 位之后新出现两个 00 00 0x，多两个防
 *     竞争字节，19 字节变 20 字节；
 *   - poc2_idr_cabac_src 第 934 行起、poc2_idr_cabac_dst 第 939 行起：帧号 8 位、
 *     POC 9 位、CABAC 的 IDR 片，21 字节变 20 字节。
 * 两组都由编码库按 7.3.3 与 7.4.1 生成（同一文件的注释）。 */
static const uint8_t poc2_p_cavlc_shift_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEA, 0xA0, 0xDA, 0x28, 0x00, 0x00,
   0x0D, 0x60, 0x00, 0x00, 0x10, 0x00, 0x0B, 0xC0,
};

static const uint8_t poc2_p_cavlc_shift_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEA, 0x1B, 0x45, 0x00, 0x00, 0x03,
   0x01, 0xAC, 0x00, 0x00, 0x03, 0x02, 0x00, 0x01, 0x78,
};

static const uint8_t poc2_idr_cabac_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x65, 0xB8, 0x02, 0x00, 0x07, 0xFF, 0x9C,
   0x00, 0x00, 0x05, 0x31, 0x00, 0x00, 0x03, 0x00, 0x7E, 0x80,
};

static const uint8_t poc2_idr_cabac_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x65, 0xB8, 0x02, 0x0F, 0xFF, 0x9C, 0x00,
   0x00, 0x05, 0x31, 0x00, 0x00, 0x03, 0x00, 0x7E, 0x80,
};

/* 第 5 行的一份"开头不是四字节起始码"的片：CAVLC 那一组的起始码设为三字节。 */
static const uint8_t poc2_no_start_code[] = {
   0x00, 0x00, 0x01, 0x61, 0xEA, 0xA0, 0xDA, 0x28, 0x00, 0x00, 0x0D,
   0x60, 0x00, 0x00, 0x10, 0x00, 0x0B, 0xC0,
};

/* 第 1、2、4、5 行：一帧 POC 类型 2。假编码核把给定的片写进堆内暂存的前半（真
 * 编码核写的就是那里），0xE0A 报的字节数是它的长度；执行之后核暂存后半的字节、
 * 两段拷贝的次序与元数据。reject 为 0 时改写通过；非 0 时按那一组的原因码被拒
 * （应用的码流缓冲只够"改写后长度减 1"、或片开头不是起始码），reject_log 是那一
 * 行原因里必须出现的一段。
 *
 * 两个长度位与熵编码按片 NAL 所属的那一组给：log2_frame、log2_poc 是 GOP 的
 * log2_max_frame_num_minus4 与 log2_max_pic_order_cnt_lsb_minus4，cabac 是建编码器
 * 时的熵编码开关。bitstream_bytes 是应用码流缓冲的字节数。 */
static void
case_poc2_rewrite(const uint8_t *src, uint32_t src_len, const uint8_t *want,
                  uint32_t want_len, unsigned log2_frame, unsigned log2_poc,
                  int cabac, int idr, uint64_t bitstream_bytes, uint32_t reject,
                  const char *reject_log)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_block *block;
   const struct d3d12_video_enc_metadata *meta;
   struct d3d12_video_enc_input_layout input_layout;
   const struct d3d12_fake_backend_cmd_call *slice_copy, *meta_copy;
   struct d3d12_resource *bitstream =
      (struct d3d12_resource *)res_mem[RES_BITSTREAM];
   void *bitstream_buffer;
   uint64_t bitstream_base = 0;
   uint64_t capacity;
   uint32_t half = 0;
   int copies_before;

   open_device();
   install_test_backend();
   open_kmod();
   g_h264_cabac = cabac;
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   g_h264_cabac = 1;
   CHECK(create_encode_queue() == S_OK);
   if (bitstream_bytes != BITSTREAM_BYTES) {
      /* 第 4 行：换一块只够"改写后长度减 1"的码流缓冲（Offset 32 之后的余量就是
       * 改写的目的容量）。 */
      D3D12DDIARG_CREATERESOURCE_0109 d = buffer_desc(bitstream_bytes);

      destroy_resource(RES_BITSTREAM);
      CHECK(create_resource(RES_BITSTREAM, D3D12DDI_HEAP_FLAG_BUFFERS,
                            bitstream_bytes, &d) == S_OK);
      bitstream = (struct d3d12_resource *)res_mem[RES_BITSTREAM];
   }
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, idr, 30);
   inputs_h264_poc2(&f, log2_frame, log2_poc);
   if (!idr)
      inputs_h264_p(&f);

   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL);
   CHECK(d3d12_video_enc_heap_input_layout(
      (const struct d3d12_video_enc_heap *)enc_heap_mem, &input_layout));
   half = (uint32_t)input_layout.face_bytes;
   if (block != NULL && block->cpu != NULL) {
      memcpy(block->cpu, src, src_len);
      memset(&fake_result, 0, sizeof(fake_result));
      fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
      fake_result.Status = 1u;
      fake_result.BsBytes = src_len;
      /* 0x402C 的 bit0 是溢出位，地址字段从 bit1 起。 */
      fake_result.BsPtr = ((uint32_t)block->va32 + src_len) & ~1u;
      /* 176×144 的宏块数 99：QP 和取 30 × 99，平均 QP 正好 30。 */
      fake_result.QpSum = 30u * 99u;
      fake_result.ReadOk = 1u;
   }
   fake_result_calls = 0;
   fake_result_nt = 0;
   fake_result_status = 0;
   copies_before = d3d12_fake_backend_cmd_call_count();
   sink_reset();
   record_frame(&f);
   /* 输入 176×144 在两个平面读到的末尾之内（直读），因此记录是编码记录加一段
    * 伴随段：片与元数据两次拷贝录在同一段里。 */
   CHECK(d3d12_video_list_record_count(video_list()) == 2u);
   rec = d3d12_video_list_first_record(video_list());
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && cmd->ps.h264.PocType == 2u);
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);

   /* 写表里的码流地址是暂存前半，不是应用的码流缓冲。 */
   if (block != NULL)
      CHECK(d3d12_fake_backend_video_table_value_count((uint32_t)block->va32) >=
            1u);

   /* 伴随段里的两次拷贝：先是暂存后半到应用码流缓冲的片，再是元数据；两次在同一
    * 段命令缓冲里，容量取"暂存一半"与"应用余量"的较小者。假后端给每一块缓冲交
    * 同一个对象，两次拷贝的身份按源偏移分（片是暂存一半，元数据是暂存槽）。 */
   slice_copy = copy_call_from_n(copies_before, 1u);
   meta_copy = copy_call_from_n(copies_before, 2u);
   bitstream_buffer = d3d12_resource_backend_buffer(bitstream, &bitstream_base);
   capacity = bitstream_bytes - 32u;
   if (capacity > (uint64_t)half)
      capacity = (uint64_t)half;
   CHECK(slice_copy != NULL && meta_copy != NULL);
   if (slice_copy != NULL) {
      CHECK(slice_copy->src_offset == (uint64_t)half);
      CHECK(slice_copy->dst_buffer == bitstream_buffer);
      CHECK(slice_copy->dst_offset == bitstream_base + 32u);
      CHECK(slice_copy->size == capacity);
   }
   if (meta_copy != NULL && cmd != NULL) {
      CHECK(meta_copy->src_offset == cmd->meta_slot_offset);
      CHECK(meta_copy->size == sizeof(struct d3d12_video_enc_metadata));
   }
   if (slice_copy != NULL && meta_copy != NULL)
      CHECK(slice_copy->cmdbuf == meta_copy->cmdbuf);

   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (reject == 0u) {
      if (meta != NULL) {
         CHECK(meta->EncodeErrorFlags == 0u);
         CHECK(meta->EncodedBitstreamWrittenBytesCount == want_len);
         CHECK(meta->SubregionSize == want_len);
         CHECK(meta->AverageQP == 30u);
      }
      if (block != NULL && block->cpu != NULL) {
         const uint8_t *rewritten = (const uint8_t *)block->cpu + half;

         CHECK(memcmp(rewritten, want, want_len) == 0);
      }
   } else {
      CHECK(sink_contains("venc_h264_slice_poc2 failed"));
      CHECK(sink_contains(venc_h264_poc2_reason_name(reject)));
      if (reject_log != NULL)
         CHECK(sink_contains(reject_log));
      if (meta != NULL) {
         CHECK(meta->EncodeErrorFlags == 0x1u);
         CHECK(meta->EncodedBitstreamWrittenBytesCount == 0u);
         /* 片头改写的原因码放在 0x100 起的一段（与编码库的结果判定分开）。 */
         CHECK(meta->Reason == 0x100u + reject);
      }
   }

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 3 行：POC 类型 0。编码核直接写应用的码流缓冲，暂存不参与，伴随段只拷元数据。 */
static void
case_poc0_no_staging(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_block *block;
   const struct d3d12_video_enc_metadata *meta;
   const struct d3d12_fake_backend_cmd_call *meta_copy;
   struct d3d12_resource *bitstream =
      (struct d3d12_resource *)res_mem[RES_BITSTREAM];
   uint64_t stream_va = 0;
   int copies_before;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   CHECK(SUCCEEDED(d3d12_video_res_va32(&dev_mem, bitstream, &stream_va)));
   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 233u;
   fake_result.BsPtr = ((uint32_t)stream_va + 32u + 233u) & ~1u;
   fake_result.QpSum = 2970u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   copies_before = d3d12_fake_backend_cmd_call_count();
   record_frame(&f);
   CHECK(d3d12_video_list_record_count(video_list()) == 2u);
   rec = d3d12_video_list_first_record(video_list());
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && cmd->ps.h264.PocType == 0u);
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);

   /* 写表里的码流地址是应用缓冲的 Offset 处，不是暂存。 */
   CHECK(stream_va + 32u <= 0xFFFFFFFFull);
   CHECK(d3d12_fake_backend_video_table_value_count(
            (uint32_t)(stream_va + 32u)) >= 1u);

   /* 伴随段里只有一次拷贝：元数据（源是录制时取定的暂存槽）。暂存的一半没有被
    * 读或写，因此没有第二段拷贝。 */
   meta_copy = copy_call_from_n(copies_before, 1u);
   CHECK(meta_copy != NULL);
   if (meta_copy != NULL && cmd != NULL) {
      CHECK(meta_copy->src_offset == cmd->meta_slot_offset);
      CHECK(meta_copy->size == sizeof(struct d3d12_video_enc_metadata));
   }
   CHECK(copy_call_from_n(copies_before, 2u) == NULL);

   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 233u);
      CHECK(meta->AverageQP == 30u);
   }

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* ---- 用例 7～9：码率控制 -------------------------------------------------- */

/* 内容模型：照 venc_rc_test.c 的 model_bits（QP 每小 6 位数翻倍，I 帧是同复杂度
 * P 帧的 5 倍）。复杂度 5000 是那里 S1 序列用的值（1080p、CBR 2 Mbit/s、30 帧/秒、
 * GOP 60，接近每帧的预算）。 */
static const uint64_t rc_pow6[6] = { 256u, 287u, 323u, 362u, 406u, 456u };

static uint64_t
rc_model_bits(unsigned qp, int idr, uint64_t complexity)
{
   uint32_t e = 51u - qp;
   uint64_t v = (complexity * rc_pow6[e % 6u]) << (e / 6u);

   v >>= 8;
   if (idr)
      v *= 5u;
   return v;
}

/* S1 序列逐帧的帧 QP（venc_rc_test.c 的 seq_s1_qp：同一组配置与内容模型的期望
 * 值，那一组用例自己与参考模型比过）。逐帧比 QP 用它，不依赖测试时的库版本。 */
static const uint32_t rc_case_s1_qp[60] = {
   31, 31, 31, 31, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 29, 29, 30, 29, 29, 29, 29, 29,
   29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29,
   29, 29, 29, 29, 30, 30, 30, 29, 30, 30, 29, 29,
};

/* 1080p 的 16×16 块数：与编码库 frame_end 的 QpBlocks 同一取法（120 × 68）。 */
#define RC_TEST_BLOCKS 8160u

/* 一条序列的位数表：第 i 帧的字节数。假 0xE0A 只报字节数（0x4000 的读数），驱动
 * 交给编码库的实际位数是它乘 8，因此模型的位数取整到最近的整字节。取整到最近的
 * 字节与模型相差不超过 4 位；向零截断时偏差同向累积，60 帧里后六帧的 QP 会各低
 * 1，与 venc_rc_test 的 S1 序列就对不上。 */
static void
rc_case_bytes(uint32_t bytes[60], const uint32_t qp[60])
{
   unsigned i;

   for (i = 0; i < 60u; ++i)
      bytes[i] = (uint32_t)((rc_model_bits(qp[i], i == 0u, 5000u) + 4u) / 8u);
}

/* 录一帧、执行、等本段工作线程完成、复位列表。i 是本次设备内的帧号（X 的目标按
 * 它算：每帧两段）。 */
static void
rc_case_run(struct frame_inputs *f, unsigned i, int idr)
{
   f->codec_data.h264.FrameType =
      idr ? D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_IDR_FRAME
          : D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_P_FRAME;
   f->codec_data.h264.PictureOrderCountNumber = i * 2u;
   f->codec_data.h264.FrameDecodingOrderNumber = i;
   if (!idr) {
      f->ref = handle_at(RES_RECON);
      inputs_h264_p(f);
      f->codec_data.h264.PictureOrderCountNumber = i * 2u;
      f->codec_data.h264.FrameDecodingOrderNumber = i;
   }
   sink_reset();
   record_frame(f);
   execute_encode_queue();
   CHECK(wait_deferred(1u + 2u * i));
   restart_list();
}

/* 参考：直接调编码库运行同一条序列（init、逐帧 start/end），交出的位数与驱动交出
 * 的相同。承包第一帧是 I 帧（帧号 0 或 GOP 的整数倍）。 */
static void
rc_case_reference(const VENC_RC_CFG *cfg, unsigned first, unsigned count,
                  const uint32_t bytes[60], uint32_t out_qp[60])
{
   VENC_RC_STATE state;
   VENC_RC_FRAME frame;
   VENC_RC_RESULT result;
   unsigned i;

   CHECK(venc_rc_init(cfg, &state, NULL) == VENC_RC_OK);
   for (i = 0; i < count; ++i) {
      const unsigned index = first + i;
      const uint32_t type =
         index % 60u == 0u ? VENC_RC_FRAME_I : VENC_RC_FRAME_P;

      CHECK(venc_rc_frame_start(&state, type, &frame, NULL) == VENC_RC_OK);
      out_qp[index] = frame.Qp;
      result.FrameBits = (uint64_t)bytes[index] * 8u;
      result.QpSum = frame.Qp * RC_TEST_BLOCKS;
      result.QpBlocks = RC_TEST_BLOCKS;
      CHECK(venc_rc_frame_end(&state, &frame, &result, NULL) == VENC_RC_OK);
   }
}

/* 一帧的码率状态读回（帧数与上一帧的帧 QP）。 */
static void
rc_case_progress(unsigned *frames, unsigned *qp)
{
   CHECK(d3d12_video_enc_rc_progress((struct d3d12_video_enc *)enc_mem, frames,
                                     qp));
}

/* 同一次开设备的公共开头：1080p 的 H.264 编码器、堆与资源，CBR 2 Mbit/s。 */
static void
rc_case_setup(struct frame_inputs *f, const uint32_t bytes[60],
              const uint32_t qp[60])
{
   uint64_t stream_va = 0;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(f, D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 1, 0);
   inputs_h264_cbr(f, 2000000u);

   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   fake_result_nt = 0;
   fake_result_status = 0;
   CHECK(SUCCEEDED(d3d12_video_res_va32(
      &dev_mem, (struct d3d12_resource *)res_mem[RES_BITSTREAM], &stream_va)));
   /* 码流写指针只核溢出位（bit0）与 4 GiB 上界，地址取码流的起点，与字节数
    * 无关。 */
   fake_result.BsPtr = (uint32_t)(stream_va + 32u) & ~1u;

   fake_result_bytes = bytes;
   fake_result_frame_qp = qp;
   fake_result_blocks = RC_TEST_BLOCKS;
   fake_result_frame = 0;
   fake_result_fail_frame = 0xFFFFFFFFu;
}

static void
rc_case_teardown(void)
{
   fake_result_bytes = NULL;
   fake_result_frame_qp = NULL;
   fake_result_frame = 0;
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 7 行：CBR 60 帧 1920×1080。假 0xE0A 每帧的字节数按 S1 序列的内容模型给出，
 * 驱动交给编码库的帧 QP 与 venc_rc_test 的同一序列逐帧相同（CBR 2 Mbit/s、30 帧/
 * 秒、GOP 60、1080p，QP 范围与 I/P 差取库的缺省）。 */
static void
case_rc_sequence(void)
{
   static uint32_t bytes[60];
   struct frame_inputs f;
   unsigned i;

   rc_case_bytes(bytes, rc_case_s1_qp);
   rc_case_setup(&f, bytes, rc_case_s1_qp);
   for (i = 0; i < 60u; ++i) {
      unsigned frames = 0, qp = 0;

      rc_case_run(&f, i, i == 0u);
      rc_case_progress(&frames, &qp);
      CHECK(frames == i + 1u);
      CHECK(qp == rc_case_s1_qp[i]);
   }
   CHECK(fake_result_calls == 60u);
   rc_case_teardown();
}

/* 第 8 行：第 31 帧的记录带 RATE_CONTROL_CHANGE、码率翻倍。第 31 帧之前调一次
 * venc_rc_reinit（帧数从 1 重新累计，只保留 I 帧附加修正），之后的帧 QP 与直接用
 * 新配置初始化的一条参考序列相同：第 31～60 帧都是 P 帧，用不到附加修正。重配后的
 * 第一帧是 P 帧，库的帧开始在新状态上取 P 帧的下限（10），这是"重配按新序列重填
 * 窗口与首帧标记"的直接结果。 */
static void
case_rc_reconfig(void)
{
   static uint32_t bytes[60];
   static uint32_t want[60];
   struct frame_inputs f;
   VENC_RC_CFG new_cfg;
   unsigned i;

   rc_case_bytes(bytes, rc_case_s1_qp);
   rc_case_setup(&f, bytes, rc_case_s1_qp);
   for (i = 0; i < 30u; ++i) {
      unsigned frames = 0, qp = 0;

      rc_case_run(&f, i, i == 0u);
      rc_case_progress(&frames, &qp);
      CHECK(frames == i + 1u && qp == rc_case_s1_qp[i]);
   }

   /* 第 31 帧（帧号 30）：码率翻倍、序列标志带 RATE_CONTROL_CHANGE。 */
   f.cbr.TargetBitRate = 4000000u;
   f.seq.Flags =
      D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_FLAG_0082_0_RATE_CONTROL_CHANGE;
   {
      unsigned frames = 0, qp = 0;

      rc_case_run(&f, 30u, 0);
      rc_case_progress(&frames, &qp);
      CHECK(frames == 1u);
      /* 参考：新配置上从 P 帧开始的一条序列。 */
      memset(&new_cfg, 0, sizeof(new_cfg));
      new_cfg.Mode = VENC_RC_MODE_CBR;
      new_cfg.TargetBps = 4000000u;
      new_cfg.FpsNum = 30u;
      new_cfg.FpsDen = 1u;
      new_cfg.GopLen = 60u;
      new_cfg.QpInit = VENC_RC_QP_AUTO;
      new_cfg.QpMinI = 10u;
      new_cfg.QpMaxI = VENC_RC_QP_MAX;
      new_cfg.QpMinP = 10u;
      new_cfg.QpMaxP = VENC_RC_QP_MAX;
      new_cfg.QpDeltaIp = 2u;
      new_cfg.Width = 1920u;
      new_cfg.Height = 1080u;
      rc_case_reference(&new_cfg, 30u, 30u, bytes, want);
      CHECK(qp == want[30]);
   }

   /* 第 32 帧起：序列标志归零，配置不变，不再重配。 */
   f.seq.Flags = D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_FLAG_0082_0_NONE;
   for (i = 31u; i < 60u; ++i) {
      unsigned frames = 0, qp = 0;

      rc_case_run(&f, i, 0);
      rc_case_progress(&frames, &qp);
      CHECK(frames == i - 30u + 1u);
      CHECK(qp == want[i]);
   }
   rc_case_teardown();
}

/* 用例 9：作业失败的一帧不进码率模型（帧结束不调）。第 2 帧失败，第 3 帧的帧
 * 开始与"上一帧不存在"时相同——参考序列只传入第 1、3 帧。 */
static void
case_rc_failed_frame(void)
{
   static uint32_t bytes[3] = { 25000u, 25000u, 25000u };
   static uint32_t qp[3] = { 30u, 30u, 30u };
   static uint32_t want[3];
   struct frame_inputs f;
   VENC_RC_CFG cfg;
   unsigned frames = 0, last = 0;

   rc_case_setup(&f, bytes, qp);
   fake_result_fail_frame = 1u;

   rc_case_run(&f, 0u, 1);
   rc_case_progress(&frames, &last);
   CHECK(frames == 1u);

   rc_case_run(&f, 1u, 0);
   rc_case_progress(&frames, &last);
   CHECK(frames == 1u); /* 失败的一帧没有帧结束 */

   rc_case_run(&f, 2u, 0);
   rc_case_progress(&frames, &last);
   CHECK(frames == 2u);

   /* 参考：只有第 1、3 帧的一条序列（第 3 帧的位数与第 3 帧相同）。 */
   memset(&cfg, 0, sizeof(cfg));
   cfg.Mode = VENC_RC_MODE_CBR;
   cfg.TargetBps = 2000000u;
   cfg.FpsNum = 30u;
   cfg.FpsDen = 1u;
   cfg.GopLen = 60u;
   cfg.QpInit = VENC_RC_QP_AUTO;
   cfg.QpMinI = 10u;
   cfg.QpMaxI = VENC_RC_QP_MAX;
   cfg.QpMinP = 10u;
   cfg.QpMaxP = VENC_RC_QP_MAX;
   cfg.QpDeltaIp = 2u;
   cfg.Width = 1920u;
   cfg.Height = 1080u;
   {
      VENC_RC_STATE state;
      VENC_RC_FRAME frame;
      VENC_RC_RESULT result;

      CHECK(venc_rc_init(&cfg, &state, NULL) == VENC_RC_OK);
      CHECK(venc_rc_frame_start(&state, VENC_RC_FRAME_I, &frame, NULL) ==
            VENC_RC_OK);
      result.FrameBits = (uint64_t)bytes[0] * 8u;
      result.QpSum = frame.Qp * RC_TEST_BLOCKS;
      result.QpBlocks = RC_TEST_BLOCKS;
      CHECK(venc_rc_frame_end(&state, &frame, &result, NULL) == VENC_RC_OK);
      CHECK(venc_rc_frame_start(&state, VENC_RC_FRAME_P, &frame, NULL) ==
            VENC_RC_OK);
      want[2] = frame.Qp;
   }
   CHECK(last == want[2]);
   rc_case_teardown();
}

/* 开发板实测 d3d12probe 1920×1080 4 Mbit/s 30/1 GOP 60 的超标重编：
 * - H.264：第 0 帧 IDR 首遍返回开发板实测 1,467,872 字节、avg_qp 34，工作线程触发
 *   第二次提交（帧 QP 从 24 升至 33，分配新用户序号 2），最终元数据记录第二遍字节数
 *   855,557 与平均 QP 43；紧接 59 帧 P 帧（合计 160,480 字节）执行完 60 帧，总调用
 *   61 次 0xE0A，60 帧总位数在 8,000,000 ±10% 窗口内，全程帧 QP 不触及 51。
 * - HEVC：第 0 帧 IDR 首遍返回开发板实测 1,161,145 字节、avg_qp 35，工作线程触发
 *   第二次提交（帧 QP 从 24 升至 32，用户序号 2），最终元数据记录第二遍字节数
 *   636,594 与平均 QP 43。 */
static void
case_rc_board_reencode(void)
{
   static uint32_t h264_bytes[61];
   static uint32_t h264_qps[61];
   static const uint32_t hevc_bytes[2] = { 1161145u, 636594u };
   static const uint32_t hevc_qps[2] = { 35u, 43u };
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;
   unsigned i, frames = 0, last_qp = 0;
   uint64_t total_bytes = 23u; /* SPS + PPS */
   uint32_t syn_qp33;

   h264_bytes[0] = 1467872u;
   h264_qps[0] = 34u;
   h264_bytes[1] = 855557u;
   h264_qps[1] = 43u;
   for (i = 2u; i < 61u; ++i) {
      h264_bytes[i] = 2720u;
      h264_qps[i] = 44u;
   }

   rc_case_setup(&f, h264_bytes, h264_qps);
   {
      /* d3d12probe 在 1920×1080 下分配的码流缓冲容量为 3,211,264 字节。 */
      D3D12DDIARG_CREATERESOURCE_0109 d = buffer_desc(3211264ull);
      uint64_t stream_va = 0;

      destroy_resource(RES_BITSTREAM);
      CHECK(create_resource(RES_BITSTREAM, D3D12DDI_HEAP_FLAG_BUFFERS,
                            3211264ull, &d) == S_OK);
      CHECK(SUCCEEDED(d3d12_video_res_va32(
         &dev_mem, (struct d3d12_resource *)res_mem[RES_BITSTREAM],
         &stream_va)));
      fake_result.BsPtr = (uint32_t)(stream_va + 32u) & ~1u;
   }
   f.cbr.TargetBitRate = 4000000u;

   /* 第 0 帧 IDR：执行两次提交（首遍 QP 24，重编 QP 33）。 */
   sink_reset();
   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && cmd->rc_cfg.TargetBps == 4000000u &&
         cmd->rc_cfg.GopLen == 60u);
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 2u);

   /* 核对第二次写表里 0x0300（VENC_580_REG_SYN）写入的帧 QP 已提升至 33。 */
   syn_qp33 = (1u << 2) | (1u << 4) | (33u << 8);
   CHECK(d3d12_fake_backend_video_table_value_count(syn_qp33) >= 1u);

   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 855557u);
      CHECK(meta->SubregionSize == 855557u);
      CHECK(meta->AverageQP == 43u);
      CHECK(meta->UserSeq == 2u);
      total_bytes += meta->EncodedBitstreamWrittenBytesCount;
   }
   rc_case_progress(&frames, &last_qp);
   CHECK(frames == 1u && last_qp == 33u);
   restart_list();

   /* 后续 59 帧 P 帧：每帧一遍通过，不触发重编，帧 QP 全程低于 51。 */
   for (i = 1u; i < 60u; ++i) {
      f.codec_data.h264.FrameType =
         D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_P_FRAME;
      f.ref = handle_at(RES_RECON);
      inputs_h264_p(&f);
      f.codec_data.h264.PictureOrderCountNumber = i * 2u;
      f.codec_data.h264.FrameDecodingOrderNumber = i;
      record_frame(&f);
      rec = d3d12_video_list_first_record(video_list());
      cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
      execute_encode_queue();
      CHECK(wait_deferred(1u + 2u * i));
      meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
      CHECK(meta != NULL && meta->EncodeErrorFlags == 0u &&
            meta->EncodedBitstreamWrittenBytesCount == 2720u);
      if (meta != NULL)
         total_bytes += meta->EncodedBitstreamWrittenBytesCount;
      rc_case_progress(&frames, &last_qp);
      CHECK(frames == i + 1u && last_qp < 51u);
      restart_list();
   }
   CHECK(fake_result_calls == 61u);
   /* 2 秒 60 帧总码率在 4,000,000 ±10%（900,000～1,100,000 字节）窗口之内。 */
   CHECK(total_bytes >= 900000ull && total_bytes <= 1100000ull);
   rc_case_teardown();

   /* HEVC 第 0 帧 IDR：首遍 1,161,145 字节触发重编，帧 QP 24 -> 32。 */
   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 0);
   {
      D3D12DDIARG_CREATERESOURCE_0109 d = buffer_desc(3211264ull);

      destroy_resource(RES_BITSTREAM);
      CHECK(create_resource(RES_BITSTREAM, D3D12DDI_HEAP_FLAG_BUFFERS,
                            3211264ull, &d) == S_OK);
   }
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 1, 0);
   f.cbr.TargetBitRate = 4000000u;
   f.rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
   f.rc.ConfigParams.DataSize = sizeof(f.cbr);
   f.rc.ConfigParams.pConfiguration_CBR = &f.cbr;
   {
      uint64_t stream_va = 0;

      CHECK(SUCCEEDED(d3d12_video_res_va32(
         &dev_mem, (struct d3d12_resource *)res_mem[RES_BITSTREAM],
         &stream_va)));
      memset(&fake_result, 0, sizeof(fake_result));
      fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
      fake_result.Status = 1u;
      fake_result.ReadOk = 1u;
      fake_result.BsPtr = (uint32_t)(stream_va + 72u) & ~1u;
   }
   fake_result_calls = 0;
   fake_result_bytes = hevc_bytes;
   fake_result_frame_qp = hevc_qps;
   fake_result_blocks = 32400u;
   fake_result_frame = 0;
   fake_result_fail_frame = 0xFFFFFFFFu;

   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 2u);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 636594u);
      CHECK(meta->SubregionSize == 636594u);
      CHECK(meta->AverageQP == 43u);
      CHECK(meta->UserSeq == 2u);
   }
   rc_case_progress(&frames, &last_qp);
   CHECK(frames == 1u && last_qp == 32u);
   rc_case_teardown();
}

/* ---- ROI 配置块（执行时） --------------------------------------------------- */

/* 一张 16×16 块的图：列 0～一半减一取 delta，其余 0（图宽左半取 delta、右半为 0）。 */
static void
fill_half_map(int8_t *map, unsigned map_w, unsigned map_h, int delta)
{
   unsigned x, y;

   for (y = 0; y < map_h; ++y)
      for (x = 0; x < map_w; ++x)
         map[y * map_w + x] = (int8_t)(x < map_w / 2u ? delta : 0);
}

/* 槽 slot 里的两块与直接调用 venc_roi_build 的结果逐字节相同；槽的两个 32 位地址
 * 在最近一次提交的写表里各出现至少一次。 */
static void
check_roi_slot(unsigned slot, unsigned roi_codec, unsigned w, unsigned h,
               const int8_t *map, unsigned count, unsigned absolute)
{
   static uint8_t want_base[65280];
   static uint8_t want_qp[130560];
   const struct d3d12_video_enc_heap *heap =
      (const struct d3d12_video_enc_heap *)enc_heap_mem;
   const struct d3d12_video_enc_block *block =
      d3d12_video_enc_heap_roi_block(heap);
   struct d3d12_video_enc_roi_layout lay;
   VENC_ROI_ERROR err;
   const uint8_t *slot_cpu;
   uint64_t slot_base;

   CHECK(block != NULL && block->cpu != NULL);
   CHECK(d3d12_video_enc_heap_roi_layout(heap, &lay));
   if (block == NULL || block->cpu == NULL || lay.base_bytes > sizeof(want_base) ||
       lay.qp_bytes > sizeof(want_qp))
      return;
   slot_cpu = (const uint8_t *)block->cpu + (size_t)slot * (size_t)lay.slot_bytes;
   slot_base = block->va32 + (uint64_t)slot * lay.slot_bytes;

   memset(&err, 0, sizeof(err));
   CHECK(venc_roi_build(roi_codec, w, h, map, count, absolute, want_base,
                        lay.base_bytes, want_qp, lay.qp_bytes, &err) ==
         VENC_ROI_OK);
   CHECK(memcmp(slot_cpu, want_base, lay.base_bytes) == 0);
   CHECK(memcmp(slot_cpu + lay.qp_offset, want_qp, lay.qp_bytes) == 0);
   CHECK(d3d12_fake_backend_video_table_value_count((uint32_t)slot_base) >= 1u);
   CHECK(d3d12_fake_backend_video_table_value_count(
            (uint32_t)(slot_base + lay.qp_offset)) >= 1u);
}

/* ROI 槽的空闲数（堆对象按单测的静态内存认）。 */
static unsigned
roi_free(void)
{
   return d3d12_video_enc_heap_roi_free(
      (struct d3d12_video_enc_heap *)enc_heap_mem);
}

/* 第 1 行：H.264 1920×1080 CQP 30、ENABLE_DELTA_QP、左半 +10 的图。执行之后写表
 * 含槽的两个地址，槽里的内容与直接调用 venc_roi_build 相同，槽空闲，平均 QP 35
 * （左半块 QP 40、右半 QP 30，QP 和 285,600 ÷ 8160 = 35）。 */
static void
case_roi_h264(void)
{
   static int8_t map[8160];
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 1, 30);
   fill_half_map(map, 120u, 68u, 10);
   f.codec_data.h264.QPMapValuesCount = 8160u;
   f.codec_data.h264.pRateControlQPMap = map;
   f.rc.Flags = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080)
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 1000u;
   fake_result.QpSum = 35u * 8160u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;

   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && cmd->qpmap_count == 8160u && cmd->qpmap_absolute == 0u &&
         cmd->qpmap_area_min == 0u && cmd->qpmap_area_max == 51u);
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->AverageQP == 35u);
   }
   check_roi_slot(0u, VENC_ROI_CODEC_H264, 1920u, 1080u, map, 8160u, 0u);
   CHECK(roi_free() == D3D12_VIDEO_ENC_ROI_SLOTS);

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 用例 2～4：元数据的帧内与帧间块数。三帧各开一次设备，八项计数按契约头的
 * 偏移填在假结果里：
 *   - H.264 IDR：I16 8000、I8 100、I4 60 → Intra 8160、Inter 0；
 *   - H.264 P：I16 100 → Intra 100、Inter 8060（宏块数 8160 减）；
 *   - HEVC IDR：I32 510 → Intra 510、Inter 0。 */
static void
case_roi_stats_h264(int idr)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u, idr, 30);
   if (!idr)
      inputs_h264_p(&f);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 1000u;
   fake_result.QpSum = 30u * 8160u;
   fake_result.ReadOk = 1u;
   /* 八个分块计数是设想值，开发板实测未取得，按契约头的字段量级推得。 */
   if (idr) {
      fake_result.PnumI16 = 8000u;
      fake_result.PnumI8 = 100u;
      fake_result.PnumI4 = 60u;
   } else {
      fake_result.PnumI16 = 100u;
   }
   fake_result_calls = 0;

   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->IntraCodingUnitsCount == (idr ? 8160u : 100u));
      CHECK(meta->InterCodingUnitsCount == (idr ? 0u : 8060u));
      CHECK(meta->SkipCodingUnitsCount == 0u);
      CHECK(meta->AverageMotionEstimationXDirection == 0u);
      CHECK(meta->AverageMotionEstimationYDirection == 0u);
   }

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

static void
case_roi_stats_hevc(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u, 1, 30);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 1000u;
   fake_result.QpSum = 30u * 32400u;
   fake_result.ReadOk = 1u;
   /* 设想值：一个 1920×1080 的 IDR 帧全部是 32×32 的帧内编码单元。 */
   fake_result.PnumI32 = 510u;
   fake_result_calls = 0;

   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->IntraCodingUnitsCount == 510u);
      CHECK(meta->InterCodingUnitsCount == 0u);
      CHECK(meta->SkipCodingUnitsCount == 0u);
      CHECK(meta->AverageMotionEstimationXDirection == 0u);
      CHECK(meta->AverageMotionEstimationYDirection == 0u);
   }

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 5、6 行：内核只回版本 2 时两项计数写 0 并写一行原因（只写第一次）；计数
 * 寄存器的杂位按有效位取（PnumI16 = 0xFFE00010 的 21 位掩码是 0x10）。两帧同一
 * 台设备，第二帧核原因行只出现一次。 */
static void
case_roi_stats_version2(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;
   unsigned i;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   fake_result_version = 2u;
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 233u;
   fake_result.QpSum = 30u * 99u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   sink_reset();

   for (i = 0; i < 2u; ++i) {
      fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, i == 0u, 30);
      if (i != 0u) {
         f.ref = handle_at(RES_RECON);
         inputs_h264_p(&f);
      }
      record_frame(&f);
      rec = d3d12_video_list_first_record(video_list());
      cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
      execute_encode_queue();
      CHECK(wait_deferred(1u + 2u * i));
      meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
      CHECK(meta != NULL);
      if (meta != NULL) {
         CHECK(meta->EncodeErrorFlags == 0u);
         CHECK(meta->IntraCodingUnitsCount == 0u);
         CHECK(meta->InterCodingUnitsCount == 0u);
      }
      restart_list();
   }
   CHECK(sink_contains("Version=2"));
   CHECK(sink_count("the eight coding unit counts need version 3") == 1u);
   fake_result_version = 0u;

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

static void
case_roi_stats_mask(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 233u;
   fake_result.QpSum = 30u * 99u;
   fake_result.ReadOk = 1u;
   /* 高位是读取时留下的杂位：按 21 位有效位取到 0x10。 */
   fake_result.PnumI16 = 0xFFE00010u;
   fake_result_calls = 0;

   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->IntraCodingUnitsCount == 0x10u);
      CHECK(meta->InterCodingUnitsCount == 99u - 0x10u);
   }

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 7 行：两槽都被占住时，带图的一帧等到上限（2500 ms），元数据置错误位并写
 * "ROI slot"原因；还回手工占的两槽之后槽数复原。 */
static void
case_roi_slot_timeout(void)
{
   static int8_t map[99];
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;
   struct d3d12_video_enc_heap *heap =
      (struct d3d12_video_enc_heap *)enc_heap_mem;
   unsigned slot0 = 0, slot1 = 0;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   CHECK(d3d12_video_enc_heap_roi_acquire(heap, &slot0, NULL, NULL, NULL, NULL,
                                         NULL));
   CHECK(d3d12_video_enc_heap_roi_acquire(heap, &slot1, NULL, NULL, NULL, NULL,
                                         NULL));
   CHECK(roi_free() == 0u);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   fill_half_map(map, 11u, 9u, 10);
   f.codec_data.h264.QPMapValuesCount = 99u;
   f.codec_data.h264.pRateControlQPMap = map;
   f.rc.Flags = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080)
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
   fake_result_calls = 0;
   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   sink_reset();
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 0u);
   CHECK(sink_contains("ROI slot"));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL)
      CHECK(meta->EncodeErrorFlags == 0x1u);
   CHECK(roi_free() == 0u);
   d3d12_video_enc_heap_roi_release(heap, slot0);
   d3d12_video_enc_heap_roi_release(heap, slot1);
   CHECK(roi_free() == D3D12_VIDEO_ENC_ROI_SLOTS);

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 第 8 行：四条失败路径之后两槽都空闲。kind：0 提交失败、1 0xE0A 失败、
 * 2 finish_ext 失败、3 venc_roi_build 失败（录制之后把记录里的图改坏）。 */
#define ROI_FAIL_SUBMIT 0
#define ROI_FAIL_RESULT 1
#define ROI_FAIL_FINISH 2
#define ROI_FAIL_BUILD  3

static void
case_roi_failure(int kind)
{
   static int8_t map[99];
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   struct d3d12_video_enc_cmd *cmd;
   struct d3d12_video_backend video_copy;
   struct d3d12_device_backend backend_copy;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   fill_half_map(map, 11u, 9u, 10);
   f.codec_data.h264.QPMapValuesCount = 99u;
   f.codec_data.h264.pRateControlQPMap = map;
   f.rc.Flags = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080)
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 233u;
   fake_result.QpSum = 30u * 99u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   if (kind == ROI_FAIL_RESULT)
      fake_result_nt = 0xC0000001u;
   if (kind == ROI_FAIL_FINISH) {
      fake_result.Verdict = RKGPU_VID_ENC_RD_FAIL;
      fake_result.Status = 0x11u;
   }
   if (kind == ROI_FAIL_SUBMIT) {
      backend_copy = *dev_mem.backend;
      video_copy = *backend_copy.video;
      video_copy.group_submit = fail_group_submit_stub;
      backend_copy.video = &video_copy;
      dev_mem.backend = &backend_copy;
   }

   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? (struct d3d12_video_enc_cmd *)d3d12_video_cmd_payload(rec)
                     : NULL;
   if (kind == ROI_FAIL_BUILD && cmd != NULL && cmd->qpmap != NULL)
      ((int8_t *)cmd->qpmap)[0] = 52;
   sink_reset();
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   if (kind == ROI_FAIL_SUBMIT) {
      CHECK(sink_contains("submit failed"));
      dev_mem.backend = &test_backend;
   } else if (kind == ROI_FAIL_RESULT) {
      CHECK(sink_contains("0xE0A result failed"));
   } else if (kind == ROI_FAIL_FINISH) {
      CHECK(sink_contains("venc_h264_finish_ext failed"));
   } else {
      CHECK(sink_contains("venc_roi_build failed"));
   }
   CHECK(roi_free() == D3D12_VIDEO_ENC_ROI_SLOTS);
   fake_result_nt = 0u;

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 用例 9：CBR 超标重编带图。两遍提交用同一槽，槽里的地址在两次写表里各出现一
 * 次；重编之后仍只取一次槽（槽数复原）。位数与帧 QP 取 CBR 重编用例的开发板实测
 * 首帧。 */
static void
case_roi_reencode(void)
{
   static int8_t map[8160];
   static uint32_t bytes[2] = { 1467872u, 855557u };
   static uint32_t qps[2] = { 34u, 43u };
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;
   uint64_t stream_va = 0;
   uint64_t slot_base;

   rc_case_setup(&f, bytes, qps);
   f.cbr.TargetBitRate = 4000000u;
   {
      D3D12DDIARG_CREATERESOURCE_0109 d = buffer_desc(3211264ull);

      destroy_resource(RES_BITSTREAM);
      CHECK(create_resource(RES_BITSTREAM, D3D12DDI_HEAP_FLAG_BUFFERS,
                            3211264ull, &d) == S_OK);
      CHECK(SUCCEEDED(d3d12_video_res_va32(
         &dev_mem, (struct d3d12_resource *)res_mem[RES_BITSTREAM],
         &stream_va)));
      fake_result.BsPtr = (uint32_t)(stream_va + 32u) & ~1u;
   }
   fill_half_map(map, 120u, 68u, 10);
   f.codec_data.h264.QPMapValuesCount = 8160u;
   f.codec_data.h264.pRateControlQPMap = map;
   f.rc.Flags = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080)
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;

   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && cmd->qpmap_count == 8160u);
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 2u);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 855557u);
      CHECK(meta->UserSeq == 2u);
   }
   {
      const struct d3d12_video_enc_block *block =
         d3d12_video_enc_heap_roi_block(
            (const struct d3d12_video_enc_heap *)enc_heap_mem);
      struct d3d12_video_enc_roi_layout lay;

      CHECK(block != NULL);
      CHECK(d3d12_video_enc_heap_roi_layout(
         (const struct d3d12_video_enc_heap *)enc_heap_mem, &lay));
      /* 第二次提交（重编）的写表里两块地址都在：第二遍与第一遍用同一槽、同一份
       * 内容（meta 的字节数 855557 与 UserSeq 2 已证明是第二遍），只取一次槽。 */
      if (block != NULL) {
         slot_base = block->va32;
         CHECK(d3d12_fake_backend_video_table_value_count(
                  (uint32_t)slot_base) >= 1u);
         CHECK(d3d12_fake_backend_video_table_value_count(
                  (uint32_t)(slot_base + lay.qp_offset)) >= 1u);
      }
   }
   check_roi_slot(0u, VENC_ROI_CODEC_H264, 1920u, 1080u, map, 8160u, 0u);
   CHECK(roi_free() == D3D12_VIDEO_ENC_ROI_SLOTS);
   rc_case_teardown();
}

/* 第 8、9 行：kmod 出参核对与 Verdict 的未定取值。 */
static void
case_result_check(void)
{
   rkgpu_video_enc_result r;
   const char *field = NULL;
   uint64_t value = 0;

   memset(&r, 0, sizeof(r));
   r.Size = 60u;
   r.Version = RKGPU_VIDEO_ENC_RESULT_VERSION;
   r.UserSeq = 7u;
   CHECK(!pan_wddm_kmod_video_enc_result_check(&r, 7u, &field, &value));
   CHECK(strcmp(field, "Size") == 0 && value == 60u);

   r.Size = (uint32_t)sizeof(r);
   r.Version = 1u;
   CHECK(!pan_wddm_kmod_video_enc_result_check(&r, 7u, &field, &value));
   CHECK(strcmp(field, "Version") == 0 && value == 1u);

   r.Version = RKGPU_VIDEO_ENC_RESULT_VERSION;
   r.UserSeq = 8u;
   CHECK(!pan_wddm_kmod_video_enc_result_check(&r, 7u, &field, &value));
   CHECK(strcmp(field, "UserSeq") == 0 && value == 8u);
}

/* 第 4 行：编码队列 A 编一帧、编码队列 B 解析（mesa 的两条编码队列：A 执行
 * EncodeFrame 之后信号 LastSlice，B 等它再执行 ResolveEncoderOutputMetadata）。
 * 两个队列各有自己的上下文组与段号，B 的伴随段拷的是 A 写过的不透明缓冲；两个
 * 队列之间由应用提交的栅栏保证先后，本用例按"先交 A 的整批、再录与交 B"复现。 */
static void
case_resolve_metadata(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_cmd_companion *segment;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 out;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 profile;
   struct d3d12_resource *opaque =
      (struct d3d12_resource *)res_mem[RES_METADATA];
   struct d3d12_resource *readable =
      (struct d3d12_resource *)res_mem[RES_METADATA_READABLE];
   const struct d3d12_fake_backend_cmd_call *copy;
   D3D12DDI_HCOMMANDLIST hl;
   int a_q, ops_before, copies_before, b_wait, b_q;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   CHECK(create_encode_queue_at(queue2_mem) == S_OK);

   /* 队列 A：编一帧 IDR。假 0xE0A 回一帧完成，元数据写进暂存槽。 */
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 30);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 233u;
   fake_result.QpSum = 2970u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;
   record_frame(&f);
   CHECK(d3d12_video_list_record_count(video_list()) == 2u);
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   /* A 的整批已走完：第二段（元数据伴随段）在主上下文上等到 Q ≥ 2。 */
   a_q = op_index("MAIN wait Q>=2");
   CHECK(a_q >= 0);

   /* 队列 B：录一次解析（mesa 的入参，H.264 1920×1080 的分辨率与 profile 只进
    * 日志，本例按 176×144 的编码器给同一组字段）。 */
   begin_list_at(pool2_mem, recorder2_mem, list2_mem);
   memset(&in, 0, sizeof(in));
   memset(&profile, 0, sizeof(profile));
   profile = D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
   in.EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   in.EncoderProfile.DataSize = sizeof(profile);
   in.EncoderProfile.pH264Profile = &profile;
   in.EncoderInputFormat = DXGI_FORMAT_NV12;
   in.EncodedPictureEffectiveResolution.Width = 176u;
   in.EncodedPictureEffectiveResolution.Height = 144u;
   in.HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer = handle_at(RES_METADATA);
   memset(&out, 0, sizeof(out));
   out.ResolvedLayoutEncoderMetadataDrvBuffer.hDrvBuffer =
      handle_at(RES_METADATA_READABLE);
   copies_before = d3d12_fake_backend_cmd_call_count();
   memset(&hl, 0, sizeof(hl));
   hl.pDrvPrivate = list2_mem;
   encode_list_table.pfnResolveEncoderOutputMetadata(hl, &in, &out);
   CHECK(d3d12_video_list_state((struct d3d12_video_list *)list2_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(
            (struct d3d12_video_list *)list2_mem) == 1u);
   rec = d3d12_video_list_first_record((struct d3d12_video_list *)list2_mem);
   CHECK(rec != NULL && rec->kind == D3D12_VIDEO_CMD_COMPANION);
   segment = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(segment != NULL && segment->count == 1u && segment->cmdbufs[0] != NULL);

   /* B 的拷贝：源是 A 写过的不透明缓冲（这一资源在队列 A 上由元数据伴随段写入），
    * 目的可读缓冲，96 字节，两侧偏移都是 0 加资源在堆里的起点。 */
   copy = copy_call_from(copies_before);
   CHECK(copy != NULL);
   if (copy != NULL) {
      CHECK(copy->src_buffer == d3d12_resource_backend_buffer(opaque, NULL));
      CHECK(copy->src_offset == d3d12_resource_offset(opaque));
      CHECK(copy->dst_buffer == d3d12_resource_backend_buffer(readable, NULL));
      CHECK(copy->dst_offset == d3d12_resource_offset(readable));
      CHECK(copy->size == D3D12_VIDEO_ENC_METADATA_READABLE_BYTES);
   }

   /* 交 B：A 的整批已交完（它的最后一步是等 Q ≥ 2），B 的操作串从这之后开始。 */
   ops_before = d3d12_fake_backend_video_op_count();
   execute_list_on_queue(list2_mem, queue2_mem);
   b_wait = op_index_from(ops_before, "COMPANION wait P>=1");
   b_q = op_index_from(ops_before, "MAIN wait Q>=1");
   CHECK(b_wait >= 0);
   CHECK(b_q > b_wait);
   CHECK(a_q < ops_before);
   /* B 的伴随段在 B 的组栅栏 Q 上信号了 1：主上下文等到的就是它。 */
   CHECK(d3d12_fake_backend_video_group_fence(
            D3D12_VIDEO_FENCE_COMPANION_DONE) >= 1u);

   end_list_at(pool2_mem, recorder2_mem, list2_mem);
   destroy_encode_queue_at(queue2_mem);
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 谓词用例：受谓词管的一帧由工作线程先判定。跳过时不提交、不做元数据与 POC 类型 2
 * 的片两段拷贝；不跳过时提交一次，两段拷贝在 W 专用队列上按整字拷（组数 = 字数：片
 * 按容量算、元数据 sizeof 152 字节 38 个字），解析的受管拷贝同样在判定之后做（96
 * 字节 24 个字）。每段用例重开一次环境：假后端的命令调用记录上限 32 条，四段共用
 * 一份记录会溢出。 */
static void
predicate_env_open(struct frame_inputs *f)
{
   const struct d3d12_video_enc_block *block;

   open_device();
   install_test_backend();
   open_kmod();
   g_h264_cabac = 0;
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   g_h264_cabac = 1;
   CHECK(create_encode_queue() == S_OK);
   fill_inputs(f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0, 30);
   inputs_h264_poc2(f, 0u, 1u);
   inputs_h264_p(f);

   /* 假编码核写进暂存前半的片：与 POC 类型 2 的现有用例同一组字节。 */
   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL);
   if (block != NULL && block->cpu != NULL) {
      memcpy(block->cpu, poc2_p_cavlc_shift_src,
             sizeof(poc2_p_cavlc_shift_src));
      memset(&fake_result, 0, sizeof(fake_result));
      fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
      fake_result.Status = 1u;
      fake_result.BsBytes = (uint32_t)sizeof(poc2_p_cavlc_shift_src);
      fake_result.BsPtr =
         ((uint32_t)block->va32 + (uint32_t)sizeof(poc2_p_cavlc_shift_src)) &
         ~1u;
      fake_result.QpSum = 30u * 99u;
      fake_result.ReadOk = 1u;
   }
   fake_result_calls = 0;
}

static void
predicate_env_close(void)
{
   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 一条受谓词管的解析记录：入参与 d3d12_video_enc_test.c 解析用例同一组字段（分辨率
 * 只进日志），源是 RES_METADATA、目的是 RES_METADATA_READABLE，两侧偏移都是 0。 */
static void
predicate_resolve_record(D3D12DDI_HCOMMANDLIST hl)
{
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 out;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 profile;

   memset(&in, 0, sizeof(in));
   memset(&profile, 0, sizeof(profile));
   profile = D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
   in.EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   in.EncoderProfile.DataSize = sizeof(profile);
   in.EncoderProfile.pH264Profile = &profile;
   in.EncoderInputFormat = DXGI_FORMAT_NV12;
   in.EncodedPictureEffectiveResolution.Width = 176u;
   in.EncodedPictureEffectiveResolution.Height = 144u;
   in.HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer = handle_at(RES_METADATA);
   memset(&out, 0, sizeof(out));
   out.ResolvedLayoutEncoderMetadataDrvBuffer.hDrvBuffer =
      handle_at(RES_METADATA_READABLE);
   encode_list_table.pfnResolveEncoderOutputMetadata(hl, &in, &out);
}


static void
case_predicate(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   D3D12DDI_HCOMMANDLIST hl;
   D3D12DDI_HRESOURCE predicate;
   int base;

   memset(&predicate, 0, sizeof(predicate));
   predicate.pDrvPrivate = res_mem[RES_METADATA];

   /* 跳过：值 0、EQUAL_ZERO。不提交（0xE0A 不被调），两段拷贝也不做；只有把 8 字节
    * 谓词值拷进暂存格的那一次派发（2 个字）。 */
   {
      static const uint64_t values[1] = { 0u };
      static const uint32_t want[1] = { 2u };

      predicate_env_open(&f);
      d3d12_video_aux_set_test_predicate_value(values, 1u);
      encode_list_table.pfnSetPredication(
         list_handle(), predicate, 0u, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
      record_frame(&f);
      CHECK(d3d12_video_list_record_count(video_list()) == 3u);
      rec = d3d12_video_list_first_record(video_list());
      while (rec != NULL && rec->kind != D3D12_VIDEO_CMD_ENCODE_FRAME)
         rec = rec->next;
      cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
      CHECK(cmd != NULL && cmd->predicate.active == 1u);
      base = d3d12_fake_backend_cmd_call_count();
      execute_encode_queue();
      /* 设谓词占一段伴随段（k=1），这一帧是 k=2。 */
      CHECK(wait_deferred(2u));
      CHECK(fake_result_calls == 0u);
      CHECK(dispatch_groups_match(base, want, 1));
      d3d12_video_aux_set_test_predicate_value(NULL, 0u);
      predicate_env_close();
   }

   /* 不跳过：值 5、EQUAL_ZERO。提交一次；谓词值、片、元数据三次派发，组数依次为
    * 2、片按容量算的字数、38。 */
   {
      static const uint64_t values[1] = { 5u };
      uint32_t want[3];

      predicate_env_open(&f);
      d3d12_video_aux_set_test_predicate_value(values, 1u);
      encode_list_table.pfnSetPredication(
         list_handle(), predicate, 0u, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
      record_frame(&f);
      rec = d3d12_video_list_first_record(video_list());
      while (rec != NULL && rec->kind != D3D12_VIDEO_CMD_ENCODE_FRAME)
         rec = rec->next;
      cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
      CHECK(cmd != NULL && cmd->predicate.active == 1u);
      want[0] = 2u;
      want[1] = cmd != NULL ? d3d12_video_aux_copy_words(cmd->poc2_copy_bytes)
                            : 1u;
      want[2] = 38u;
      CHECK(want[1] > 0u);
      base = d3d12_fake_backend_cmd_call_count();
      execute_encode_queue();
      CHECK(wait_deferred(2u));
      CHECK(fake_result_calls == 1u);
      CHECK(dispatch_groups_match(base, want, 3));
      CHECK(!d3d12_device_is_removed(&dev_mem));
      d3d12_video_aux_set_test_predicate_value(NULL, 0u);
      predicate_env_close();
   }

   /* 受谓词管的解析：跳过时不拷（只有谓词值那一次派发）。 */
   {
      static const uint64_t values[1] = { 0u };
      static const uint32_t want[1] = { 2u };

      predicate_env_open(&f);
      d3d12_video_aux_set_test_predicate_value(values, 1u);
      encode_list_table.pfnSetPredication(
         list_handle(), predicate, 0u, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
      memset(&hl, 0, sizeof(hl));
      hl.pDrvPrivate = list_mem;
      predicate_resolve_record(hl);
      CHECK(d3d12_video_list_record_count(video_list()) == 3u);
      base = d3d12_fake_backend_cmd_call_count();
      execute_encode_queue();
      CHECK(wait_deferred(2u));
      CHECK(dispatch_groups_match(base, want, 1));
      d3d12_video_aux_set_test_predicate_value(NULL, 0u);
      predicate_env_close();
   }

   /* 受谓词管的解析，不跳过：谓词值 2 个字，然后解析的 96 字节（24 个字）。 */
   {
      static const uint64_t values[1] = { 1u };
      static const uint32_t want[2] = { 2u, 24u };

      predicate_env_open(&f);
      d3d12_video_aux_set_test_predicate_value(values, 1u);
      encode_list_table.pfnSetPredication(
         list_handle(), predicate, 0u, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
      memset(&hl, 0, sizeof(hl));
      hl.pDrvPrivate = list_mem;
      predicate_resolve_record(hl);
      CHECK(d3d12_video_list_record_count(video_list()) == 3u);
      base = d3d12_fake_backend_cmd_call_count();
      execute_encode_queue();
      CHECK(wait_deferred(2u));
      CHECK(dispatch_groups_match(base, want, 2));
      CHECK(!d3d12_device_is_removed(&dev_mem));
      d3d12_video_aux_set_test_predicate_value(NULL, 0u);
      predicate_env_close();
   }
}

/* 受谓词管的 POC 类型 2 片拷贝的末字放不进目的余量：目的码流缓冲宽 101 字节、偏移
 * 32，剩 69 字节；片容量（输入副本面）大于这 69 字节，这一路要拷的就是这 69 字节。
 * 按整字进位是 18 个字（72 字节），越过目的余量，录制时向下取整到 17 个字（68 字节）。
 * 整字拷写不了末尾那 1 字节，因此这一帧按片没有拷成处理：片那一路不派发（应用码流
 * 缓冲保持原内容）、本帧元数据写错误位 0x1 与 Reason 0x200 并照旧拷出。执行时帧不
 * 跳过（谓词值 5），W 专用队列上的派发只有谓词值（2 组）与元数据（38 组）两次。 */
static void
case_predicate_slice_margin(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;
   D3D12DDI_HRESOURCE predicate;
   static const uint64_t values[1] = { 5u };
   uint32_t want[2];
   int base;

   memset(&predicate, 0, sizeof(predicate));
   predicate.pDrvPrivate = res_mem[RES_METADATA];

   predicate_env_open(&f);
   {
      D3D12DDIARG_CREATERESOURCE_0109 d = buffer_desc(101u);

      destroy_resource(RES_BITSTREAM);
      CHECK(create_resource(RES_BITSTREAM, D3D12DDI_HEAP_FLAG_BUFFERS, 101u,
                            &d) == S_OK);
   }

   d3d12_video_aux_set_test_predicate_value(values, 1u);
   encode_list_table.pfnSetPredication(
      list_handle(), predicate, 0u, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   sink_reset();
   record_frame(&f);
   /* 录制时的原因行写出剩余字节（69）与按整字取整后不拷的字节数（1）。 */
   CHECK(sink_contains("has 69 byte(s) left"));
   CHECK(sink_contains("the last 1 byte(s) do not fit the rounding"));

   rec = d3d12_video_list_first_record(video_list());
   while (rec != NULL && rec->kind != D3D12_VIDEO_CMD_ENCODE_FRAME)
      rec = rec->next;
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && cmd->predicate.active == 1u);
   /* 录制时按容量算出的字数：17 个字、68 字节；末尾那 1 字节不在拷贝范围之内。 */
   CHECK(cmd != NULL && cmd->poc2_copy_bytes == 68u);

   /* 执行：片那一路没有派发，应用码流缓冲保持原内容，元数据照旧拷出（38 组）。 */
   want[0] = 2u;
   want[1] = 38u;
   base = d3d12_fake_backend_cmd_call_count();
   sink_reset();
   execute_encode_queue();
   CHECK(wait_deferred(2u));
   CHECK(fake_result_calls == 1u);
   CHECK(dispatch_groups_match(base, want, 2));
   /* 执行时的原因行写出目的余量、按整字能拷的字节数与未拷的字节数。 */
   CHECK(sink_contains("has 69 byte(s) left and the whole word copy covers 68"));
   CHECK(sink_contains("the last 1 byte(s) of the slice do not fit"));
   /* 片没有拷成而元数据仍然拷出：暂存槽里本帧的元数据是错误的那一份。 */
   CHECK(sink_contains("does not hold this frame's slice"));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0x1u);
      CHECK(meta->Reason == 0x200u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 0u);
      CHECK(meta->Verdict == RKGPU_VID_ENC_RD_DONE);
   }
   d3d12_video_aux_set_test_predicate_value(NULL, 0u);
   predicate_env_close();
}

/* 受谓词管的拷贝失败：应用的缓冲里留着上一次的内容，不能当作本次的结果交出。
 * 编码的片没有拷成时本帧的元数据改为出错（错误位 0x1、Reason 0x200、字节数 0）
 * 并仍然拷出；元数据或解析的可读元数据没有拷成时置设备移除。每行重开一次环境。
 *
 * 注入的位置（帧不跳过，谓词值 5）：W 专用队列上的提交依次是谓词值、片（只有编码
 * 有）、元数据，第 nth 次提交或等待按行里的码失败；命令缓冲建立失败时谓词值也读
 * 不到，按"没有谓词"执行这一条，之后的拷贝同样取不到命令缓冲。 */
enum copy_fail_inject {
   COPY_FAIL_SLICE_DISPATCH, /* 片的目的地址不按 4 字节对齐，派发拒绝 */
   COPY_FAIL_ADDRESS,        /* 编码：元数据资源为空；解析：目的地址为 0 */
   COPY_FAIL_CMDBUF,         /* 取命令缓冲失败（E_OUTOFMEMORY） */
   COPY_FAIL_SUBMIT,         /* 第 nth 次 W 专用队列提交失败 */
   COPY_FAIL_WAIT,           /* 第 nth 次 W 专用队列等待失败 */
};

struct copy_fail_row {
   int resolve;                 /* 0 编码一帧，1 解析 */
   enum copy_fail_inject inject;
   int nth;
   long hr;
   int removed;                 /* 期望设备移除 */
   long removed_hr;             /* 期望的移除码；0 表示不核 */
   const char *line;            /* 原因行里要有的一段 */
};

static void
case_predicate_copy_fail(void)
{
   static const struct copy_fail_row rows[] = {
      { 0, COPY_FAIL_SLICE_DISPATCH, 0, 0, 0, 0,
        "copy of the POC type 2 slice failed at the dispatch step" },
      { 0, COPY_FAIL_SUBMIT, 2, E_OUTOFMEMORY, 0, 0,
        "copy of the POC type 2 slice failed at the submit and wait step" },
      { 0, COPY_FAIL_ADDRESS, 0, 0, 1, DXGI_ERROR_DRIVER_INTERNAL_ERROR,
        "copy of the encoder metadata failed at the address step" },
      { 0, COPY_FAIL_CMDBUF, 0, E_OUTOFMEMORY, 1,
        DXGI_ERROR_DRIVER_INTERNAL_ERROR,
        "copy of the encoder metadata failed at the command buffer step" },
      { 0, COPY_FAIL_SUBMIT, 3, E_OUTOFMEMORY, 1,
        DXGI_ERROR_DRIVER_INTERNAL_ERROR,
        "copy of the encoder metadata failed at the submit and wait step" },
      { 0, COPY_FAIL_WAIT, 3, DXGI_ERROR_WAIT_TIMEOUT, 1, 0,
        "copy of the encoder metadata failed at the submit and wait step" },
      { 1, COPY_FAIL_ADDRESS, 0, 0, 1, DXGI_ERROR_DRIVER_INTERNAL_ERROR,
        "copy of the resolved encoder metadata failed at the address step" },
      { 1, COPY_FAIL_CMDBUF, 0, E_OUTOFMEMORY, 1,
        DXGI_ERROR_DRIVER_INTERNAL_ERROR,
        "copy of the resolved encoder metadata failed at the command buffer "
        "step" },
      { 1, COPY_FAIL_SUBMIT, 2, E_OUTOFMEMORY, 1,
        DXGI_ERROR_DRIVER_INTERNAL_ERROR,
        "copy of the resolved encoder metadata failed at the submit and wait "
        "step" },
      { 1, COPY_FAIL_WAIT, 2, DXGI_ERROR_WAIT_TIMEOUT, 1, 0,
        "copy of the resolved encoder metadata failed at the submit and wait "
        "step" },
   };
   static const uint64_t values[1] = { 5u };
   unsigned i;

   for (i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
      const struct copy_fail_row *row = &rows[i];
      struct frame_inputs f;
      const struct d3d12_video_cmd_record *rec;
      struct d3d12_video_enc_cmd *cmd = NULL;
      struct d3d12_video_enc_resolve_cmd *resolve = NULL;
      const struct d3d12_video_enc_metadata *meta;
      D3D12DDI_HCOMMANDLIST hl;
      D3D12DDI_HRESOURCE predicate;
      int fails_before = fails;

      memset(&predicate, 0, sizeof(predicate));
      predicate.pDrvPrivate = res_mem[RES_METADATA];
      predicate_env_open(&f);
      d3d12_video_aux_set_test_predicate_value(values, 1u);
      encode_list_table.pfnSetPredication(
         list_handle(), predicate, 0u, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
      if (row->resolve) {
         memset(&hl, 0, sizeof(hl));
         hl.pDrvPrivate = list_mem;
         predicate_resolve_record(hl);
      } else {
         record_frame(&f);
      }
      for (rec = d3d12_video_list_first_record(video_list()); rec != NULL;
           rec = rec->next) {
         if (rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME)
            cmd = d3d12_video_cmd_payload(rec);
         else if (rec->kind == D3D12_VIDEO_CMD_RESOLVE_ENCODER_METADATA)
            resolve = d3d12_video_cmd_payload(rec);
      }
      CHECK(row->resolve ? resolve != NULL : cmd != NULL);
      CHECK(cmd == NULL || cmd->poc2_copy_bytes != 0u);

      /* 录制之后、执行之前注入：执行时工作线程取的是这里改过的记录。 */
      switch (row->inject) {
      case COPY_FAIL_SLICE_DISPATCH:
         if (cmd != NULL)
            cmd->bitstream_offset += 2u;
         break;
      case COPY_FAIL_ADDRESS:
         if (cmd != NULL)
            cmd->metadata.pDrvPrivate = NULL;
         if (resolve != NULL)
            resolve->dst_va = 0u;
         break;
      case COPY_FAIL_CMDBUF:
         d3d12_fake_backend_fail_cmdbuf_acquire(row->hr);
         break;
      case COPY_FAIL_SUBMIT:
         d3d12_fake_backend_fail_video_worker_submit(row->nth, row->hr);
         break;
      case COPY_FAIL_WAIT:
         d3d12_fake_backend_fail_video_worker_wait(row->nth, row->hr);
         break;
      }

      sink_reset();
      execute_encode_queue();
      CHECK(wait_deferred(2u));
      if (!row->resolve)
         CHECK(fake_result_calls == 1u);
      CHECK(sink_contains(row->line));
      CHECK(d3d12_device_is_removed(&dev_mem) == (row->removed != 0));
      if (row->removed_hr != 0)
         CHECK(dev_mem.removed_hr == (HRESULT)row->removed_hr);

      /* 片没有拷成而元数据仍然拷出：暂存槽里本帧的元数据是错误的那一份，判定与
       * 原值保留。 */
      if (!row->resolve && !row->removed) {
         meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
         CHECK(meta != NULL);
         if (meta != NULL) {
            CHECK(meta->EncodeErrorFlags == 0x1u);
            CHECK(meta->Reason == 0x200u);
            CHECK(meta->EncodedBitstreamWrittenBytesCount == 0u);
            CHECK(meta->SubregionSize == 0u);
            CHECK(meta->AverageQP == 0u);
            CHECK(meta->Verdict == RKGPU_VID_ENC_RD_DONE);
         }
         CHECK(sink_contains("does not hold this frame's slice"));
      }
      if (fails != fails_before)
         fprintf(stderr, "case_predicate_copy_fail row %u failed\n", i);

      d3d12_fake_backend_fail_cmdbuf_acquire(0);
      d3d12_fake_backend_fail_video_worker_submit(0, 0);
      d3d12_fake_backend_fail_video_worker_wait(0, 0);
      d3d12_video_aux_set_test_predicate_value(NULL, 0u);
      predicate_env_close();
   }
}

/* 受谓词管的一帧编码本身已失败（结果判定 RKGPU_VID_ENC_RD_FAIL、状态 0x11，元数据
 * 写了编码库的原因码 VENC_H264_FINISH_REJ_ERROR），随后片的拷贝也失败（目的地址不
 * 按 4 字节对齐，派发拒绝）：元数据仍是出错的那一份，Reason 保留编码失败的原因，
 * 不是片拷贝失败的 0x200；设备不移除。 */
static void
case_predicate_copy_fail_keeps_reason(void)
{
   static const uint64_t values[1] = { 5u };
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   struct d3d12_video_enc_cmd *cmd = NULL;
   const struct d3d12_video_enc_metadata *meta;
   D3D12DDI_HRESOURCE predicate;

   memset(&predicate, 0, sizeof(predicate));
   predicate.pDrvPrivate = res_mem[RES_METADATA];
   predicate_env_open(&f);
   fake_result.Verdict = RKGPU_VID_ENC_RD_FAIL;
   fake_result.Status = 0x11u;
   d3d12_video_aux_set_test_predicate_value(values, 1u);
   encode_list_table.pfnSetPredication(
      list_handle(), predicate, 0u, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   record_frame(&f);
   for (rec = d3d12_video_list_first_record(video_list()); rec != NULL;
        rec = rec->next) {
      if (rec->kind == D3D12_VIDEO_CMD_ENCODE_FRAME)
         cmd = d3d12_video_cmd_payload(rec);
   }
   CHECK(cmd != NULL && cmd->poc2_copy_bytes != 0u);
   if (cmd != NULL)
      cmd->bitstream_offset += 2u;

   sink_reset();
   execute_encode_queue();
   CHECK(wait_deferred(2u));
   CHECK(fake_result_calls == 1u);
   CHECK(sink_contains("copy of the POC type 2 slice failed at the dispatch "
                       "step"));
   CHECK(sink_contains("does not hold this frame's slice"));
   CHECK(!d3d12_device_is_removed(&dev_mem));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0x1u);
      CHECK(meta->Reason == VENC_H264_FINISH_REJ_ERROR);
      CHECK(meta->Reason != 0x200u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 0u);
      CHECK(meta->Verdict == RKGPU_VID_ENC_RD_FAIL);
   }

   d3d12_video_aux_set_test_predicate_value(NULL, 0u);
   predicate_env_close();
}

/* 未置 USED_AS_REFERENCE_PICTURE 的 P 帧与 IDR 帧执行：不传重建帧纹理（P 帧参考
 * pSubresources 传 NULL），编码写表使用堆内临时重建帧地址完成。 */
static void
case_nonref_null_recon(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_metadata *meta;
   struct d3d12_resource *bitstream;
   uint64_t stream_va = 0, scratch_va = 0;

   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 352u, 288u, 0);
   CHECK(create_encode_queue() == S_OK);
   CHECK(d3d12_video_enc_heap_scratch_recon_va(
      (const struct d3d12_video_enc_heap *)enc_heap_mem, &scratch_va));
   CHECK(scratch_va != 0u && scratch_va <= 0xFFFFFFFFull);

   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 352u, 288u, 0, 26);
   inputs_h264_p(&f);
   f.refs.pSubresources = NULL;
   f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_NONE;
   f.recon.pDrvPrivate = NULL;

   bitstream = (struct d3d12_resource *)res_mem[RES_BITSTREAM];
   CHECK(SUCCEEDED(d3d12_video_res_va32(&dev_mem, bitstream, &stream_va)));
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = 61u;
   fake_result.BsPtr = ((uint32_t)stream_va + 32u + 61u) & ~1u;
   fake_result.QpSum = 26u * 396u;
   fake_result.ReadOk = 1u;
   fake_result_calls = 0;

   record_frame(&f);
   CHECK(d3d12_video_list_state(video_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && cmd->used_as_reference == 0u &&
         cmd->recon.pDrvPrivate == NULL);

   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(fake_result_calls == 1u);
   CHECK(d3d12_fake_backend_video_table_value_count((uint32_t)scratch_va) >= 1u);

   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 61u);
      CHECK(meta->AverageQP == 26u);
   }

   /* 未置 USED_AS_REFERENCE_PICTURE 的 IDR 帧同样使用堆内临时重建帧区执行通过。 */
   restart_list();
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 352u, 288u, 1, 26);
   f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_NONE;
   f.recon.pDrvPrivate = NULL;
   record_frame(&f);
   CHECK(d3d12_video_list_state(video_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   CHECK(cmd != NULL && cmd->used_as_reference == 0u &&
         cmd->recon.pDrvPrivate == NULL);

   execute_encode_queue();
   CHECK(wait_deferred(3u));
   CHECK(fake_result_calls == 2u);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL);
   if (meta != NULL) {
      CHECK(meta->EncodeErrorFlags == 0u);
      CHECK(meta->EncodedBitstreamWrittenBytesCount == 61u);
   }

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
}

/* 构造带参考列表修改与 MMCO 的测试片 NAL（POC0 或 POC2）。 */
static uint32_t
build_ltr_test_slice(int cabac, uint32_t nal_ref_idc, uint32_t nal_type,
                     uint32_t slice_type, uint32_t frame_num, uint32_t poc_lsb,
                     int include_poc_lsb, const VENC_H264_REFMARK *rm,
                     uint8_t *out, uint32_t cap)
{
   static const uint8_t payload[] = { 0x11u, 0x22u, 0x00u, 0x00u, 0x02u, 0x99u };
   VENC_BITS b;
   uint32_t i;

   venc_bits_init(&b, out, cap);
   venc_bits_start_nal(&b);
   venc_bits_put_bits(&b, (nal_ref_idc << 5) | nal_type, 8u);
   venc_bits_put_ue(&b, 0u);
   venc_bits_put_ue(&b, slice_type);
   venc_bits_put_ue(&b, 0u);                 /* pps_id */
   venc_bits_put_bits(&b, frame_num, 8u);    /* log2_max_frame_num_minus4 = 4 */
   if (nal_type == 5u)
      venc_bits_put_ue(&b, 0u);              /* idr_pic_id */
   if (include_poc_lsb)
      venc_bits_put_bits(&b, poc_lsb, 9u);   /* log2_max_poc_lsb_minus4 = 5 */
   if (slice_type == 0u) {
      venc_bits_put_bits(&b, 0u, 1u);        /* num_ref_idx_active_override_flag */
      if (rm != NULL && rm->L0Mod.Flag != 0u) {
         venc_bits_put_bits(&b, 1u, 1u);
         venc_bits_put_ue(&b, rm->L0Mod.Idc);
         venc_bits_put_ue(&b, rm->L0Mod.Num);
         venc_bits_put_ue(&b, 3u);
      } else {
         venc_bits_put_bits(&b, 0u, 1u);
      }
   }
   if (nal_ref_idc != 0u) {
      if (nal_type == 5u) {
         venc_bits_put_bits(&b, rm != NULL ? rm->NoOutputOfPriorPics : 0u, 1u);
         venc_bits_put_bits(&b, rm != NULL ? rm->LongTermReferenceFlag : 0u, 1u);
      } else if (rm != NULL && rm->Adaptive != 0u) {
         venc_bits_put_bits(&b, 1u, 1u);
         for (i = 0u; i < rm->MmcoCount; i++) {
            uint32_t op = rm->Mmco[i].Op;

            venc_bits_put_ue(&b, op);
            if (op == 1u || op == 2u || op == 4u || op == 6u) {
               venc_bits_put_ue(&b, rm->Mmco[i].Param);
            } else if (op == 3u) {
               venc_bits_put_ue(&b, rm->Mmco[i].Param);
               venc_bits_put_ue(&b, rm->Mmco[i].LtIdx);
            }
         }
         venc_bits_put_ue(&b, 0u);
      } else {
         venc_bits_put_bits(&b, 0u, 1u);
      }
   }
   if (cabac && slice_type == 0u)
      venc_bits_put_ue(&b, 0u);
   venc_bits_put_se(&b, 0);
   venc_bits_put_ue(&b, 0u);
   venc_bits_put_se(&b, 0);
   venc_bits_put_se(&b, 0);
   if (cabac) {
      while (b.AccBits != 0u)
         venc_bits_put_bits(&b, 1u, 1u);
   }
   for (i = 0u; i < sizeof(payload); i++)
      venc_bits_put_bits(&b, payload[i], 8u);
   venc_bits_rbsp_trailing(&b);
   CHECK(venc_bits_ok(&b) == 1);
   return (uint32_t)venc_bits_len(&b);
}

/*
 * H.264 长期参考与 MMCO 执行路径：
 * 1) L1T1 IDR（long_term_reference_flag=1）：写表 0x03C8=0x00000002、POC2 改写通过；
 * 2) L1T1 P（{idc=2,num=0} + MMCO [4:1, 6:0]）：写表 0x03C4=0x00000006、
 *    0x03C8=0x030000C4、POC2 改写通过且与独立期望逐字节相同；
 * 3) 硬件码流片头与请求不符（硬件未写 Adaptive=1）：POC2 按 REJ_REFMARK 拒绝，
 *    EncodeErrorFlags=1、Reason=0x100+VENC_H264_POC2_REJ_REFMARK、日志写出
 *    REFMARK / expected / actual。
 */
static void
case_poc2_refmark_exec(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *rec;
   const struct d3d12_video_enc_cmd *cmd;
   const struct d3d12_video_enc_block *block;
   const struct d3d12_video_enc_metadata *meta;
   struct d3d12_video_enc_input_layout input_layout;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0 mmco[3];
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0 mods[2];
   VENC_H264_REFMARK rm_idr, rm_p, rm_wrong;
   uint8_t src[128], want[128];
   uint32_t src_len, want_len, half = 0u;

   g_h264_ltr_on = 1;
   open_device();
   install_test_backend();
   open_kmod();
   setup(D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0);
   CHECK(create_encode_queue() == S_OK);
   block = d3d12_video_enc_heap_poc2_block(
      (const struct d3d12_video_enc_heap *)enc_heap_mem);
   CHECK(block != NULL && block->cpu != NULL);
   CHECK(d3d12_video_enc_heap_input_layout(
      (const struct d3d12_video_enc_heap *)enc_heap_mem, &input_layout));
   half = (uint32_t)input_layout.face_bytes;

   /* 1. L1T1 IDR */
   memset(&rm_idr, 0, sizeof(rm_idr));
   rm_idr.LongTermReferenceFlag = 1u;
   src_len = build_ltr_test_slice(1, 3u, 5u, 2u, 0u, 0u, 1, &rm_idr, src, sizeof(src));
   want_len = build_ltr_test_slice(1, 3u, 5u, 2u, 0u, 0u, 0, &rm_idr, want, sizeof(want));
   memset(mmco, 0, sizeof(mmco));
   mmco[0].memory_management_control_operation = 6u;
   mmco[1].memory_management_control_operation = 0u;
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 1, 26);
   inputs_h264_poc2(&f, 4u, 5u);
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
   memcpy(block->cpu, src, src_len);
   memset(&fake_result, 0, sizeof(fake_result));
   fake_result.Verdict = RKGPU_VID_ENC_RD_DONE;
   fake_result.Status = 1u;
   fake_result.BsBytes = src_len;
   fake_result.BsPtr = ((uint32_t)block->va32 + src_len) & ~1u;
   fake_result.QpSum = 26u * 99u;
   fake_result.ReadOk = 1u;
   sink_reset();
   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   CHECK(wait_deferred(1u));
   CHECK(d3d12_fake_backend_video_submit_reg(0x03C4u / 4u) == 0u);
   CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == 0x00000002u);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL && meta->EncodeErrorFlags == 0u &&
         meta->EncodedBitstreamWrittenBytesCount == want_len);
   CHECK(memcmp((const uint8_t *)block->cpu + half, want, want_len) == 0);

   /* 2. L1T1 P：成功 */
   memset(&rm_p, 0, sizeof(rm_p));
   rm_p.L0Mod.Flag = 1u; rm_p.L0Mod.Idc = 2u; rm_p.L0Mod.Num = 0u;
   rm_p.Adaptive = 1u; rm_p.MmcoCount = 2u;
   rm_p.Mmco[0].Op = 4u; rm_p.Mmco[0].Param = 1u;
   rm_p.Mmco[1].Op = 6u; rm_p.Mmco[1].Param = 0u;
   src_len = build_ltr_test_slice(1, 3u, 1u, 0u, 1u, 2u, 1, &rm_p, src, sizeof(src));
   want_len = build_ltr_test_slice(1, 3u, 1u, 0u, 1u, 2u, 0, &rm_p, want, sizeof(want));
   memset(mmco, 0, sizeof(mmco));
   mmco[0].memory_management_control_operation = 4u;
   mmco[0].max_long_term_frame_idx_plus1 = 1u;
   mmco[1].memory_management_control_operation = 6u;
   mmco[1].long_term_frame_idx = 0u;
   mmco[2].memory_management_control_operation = 0u;
   memset(mods, 0, sizeof(mods));
   mods[0].modification_of_pic_nums_idc = 2u;
   mods[0].long_term_pic_num = 0u;
   mods[1].modification_of_pic_nums_idc = 3u;
   restart_list();
   fill_inputs(&f, D3D12_VIDEO_ENC_CODEC_H264, 176u, 144u, 0, 26);
   inputs_h264_poc2(&f, 4u, 5u);
   inputs_h264_p(&f);
   f.descriptors.h264[0].IsLongTermReference = TRUE;
   f.descriptors.h264[0].LongTermPictureIdx = 0u;
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 3u;
   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
   f.codec_data.h264.List0RefPicModificationsCount = 2u;
   f.codec_data.h264.pList0RefPicModifications = mods;
   memcpy(block->cpu, src, src_len);
   fake_result.BsBytes = src_len;
   fake_result.BsPtr = ((uint32_t)block->va32 + src_len) & ~1u;
   sink_reset();
   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   /* 每帧占两段（编码延后段 + 伴随拷贝段）：第 2 帧的延后段号为 3。 */
   CHECK(wait_deferred(3u));
   CHECK(d3d12_fake_backend_video_submit_reg(0x03C4u / 4u) == 0x00000006u);
   CHECK(d3d12_fake_backend_video_submit_reg(0x03C8u / 4u) == 0x030000C4u);
   CHECK(d3d12_fake_backend_video_submit_reg(0x03CCu / 4u) == 0u);
   CHECK(d3d12_fake_backend_video_submit_reg(0x03D0u / 4u) == 0u);
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL && meta->EncodeErrorFlags == 0u &&
         meta->EncodedBitstreamWrittenBytesCount == want_len);
   CHECK(memcmp((const uint8_t *)block->cpu + half, want, want_len) == 0);

   /* 3. 硬件写出的片头与请求不符（缺少 MMCO，Adaptive=0）：REJ_REFMARK 拒绝并打日志。 */
   rm_wrong = rm_p;
   rm_wrong.Adaptive = 0u;
   rm_wrong.MmcoCount = 0u;
   src_len = build_ltr_test_slice(1, 3u, 1u, 0u, 2u, 4u, 1, &rm_wrong, src, sizeof(src));
   restart_list();
   f.codec_data.h264.FrameDecodingOrderNumber = 2u;
   f.codec_data.h264.PictureOrderCountNumber = 4u;
   memcpy(block->cpu, src, src_len);
   fake_result.BsBytes = src_len;
   fake_result.BsPtr = ((uint32_t)block->va32 + src_len) & ~1u;
   sink_reset();
   record_frame(&f);
   rec = d3d12_video_list_first_record(video_list());
   cmd = rec != NULL ? d3d12_video_cmd_payload(rec) : NULL;
   execute_encode_queue();
   /* 第 3 帧的延后段号为 5。 */
   CHECK(wait_deferred(5u));
   meta = cmd != NULL ? metadata_of(cmd->meta_slot) : NULL;
   CHECK(meta != NULL && meta->EncodeErrorFlags == 0x1u &&
         meta->EncodedBitstreamWrittenBytesCount == 0u &&
         meta->Reason == 0x100u + VENC_H264_POC2_REJ_REFMARK);
   CHECK(sink_contains("venc_h264_slice_poc2 failed"));
   CHECK(sink_contains("REFMARK"));
   CHECK(sink_contains("adaptive_ref_pic_marking_mode_flag"));
   CHECK(sink_contains("expected 1 actual 0"));

   destroy_encode_queue();
   teardown();
   close_kmod();
   close_device();
   g_h264_ltr_on = 0;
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

   case_h264_idr();
   case_input_copy();
   case_hevc_idr();
   case_hevc_ref_dpb();
   case_failure(RKGPU_VID_ENC_RD_FAIL, 0x11u);
   case_timeout();
   case_failure(0u, 0u);
   case_failure(5u, 0u);
   case_submit_failure();
   case_sequence();
   /* 第 1、2 行：POC 类型 2 的 P 片（CAVLC，19 字节变 20）与 IDR 片（CABAC，
    * 21 字节变 20）。 */
   case_poc2_rewrite(poc2_p_cavlc_shift_src,
                     (uint32_t)sizeof(poc2_p_cavlc_shift_src),
                     poc2_p_cavlc_shift_dst,
                     (uint32_t)sizeof(poc2_p_cavlc_shift_dst), 0u, 1u, 0, 0,
                     BITSTREAM_BYTES, 0u, NULL);
   case_poc2_rewrite(poc2_idr_cabac_src,
                     (uint32_t)sizeof(poc2_idr_cabac_src), poc2_idr_cabac_dst,
                     (uint32_t)sizeof(poc2_idr_cabac_dst), 4u, 5u, 1, 1,
                     BITSTREAM_BYTES, 0u, NULL);
   /* 第 4 行：应用余量 19 字节，改写要 20 字节，按 BUFFER 拒绝。 */
   case_poc2_rewrite(poc2_p_cavlc_shift_src,
                     (uint32_t)sizeof(poc2_p_cavlc_shift_src),
                     poc2_p_cavlc_shift_dst,
                     (uint32_t)sizeof(poc2_p_cavlc_shift_dst), 0u, 1u, 0, 0,
                     32u + 19u, VENC_H264_POC2_REJ_BUFFER, "value 20");
   /* 第 5 行：片开头是三字节起始码，按 START_CODE 拒绝。 */
   case_poc2_rewrite(poc2_no_start_code,
                     (uint32_t)sizeof(poc2_no_start_code),
                     poc2_p_cavlc_shift_dst,
                     (uint32_t)sizeof(poc2_p_cavlc_shift_dst), 0u, 1u, 0, 0,
                     BITSTREAM_BYTES, VENC_H264_POC2_REJ_START_CODE, "value 0");
   /* 第 3 行：POC 类型 0 不经暂存。 */
   case_poc0_no_staging();
   case_poc2_refmark_exec();
   case_rc_sequence();
   case_rc_reconfig();
   case_rc_failed_frame();
   case_rc_board_reencode();
   case_roi_h264();
   case_roi_stats_h264(1);
   case_roi_stats_h264(0);
   case_roi_stats_hevc();
   case_roi_stats_version2();
   case_roi_stats_mask();
   case_roi_slot_timeout();
   case_roi_failure(ROI_FAIL_SUBMIT);
   case_roi_failure(ROI_FAIL_RESULT);
   case_roi_failure(ROI_FAIL_FINISH);
   case_roi_failure(ROI_FAIL_BUILD);
   case_roi_reencode();
   case_result_check();
   case_resolve_metadata();
   case_predicate();
   case_predicate_slice_margin();
   case_predicate_copy_fail();
   case_predicate_copy_fail_keeps_reason();
   case_nonref_null_recon();

   if (fails != 0) {
      fprintf(stderr, "d3d12_video_enc_exec_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_video_enc_exec_test: PASS (0 checks failed)\n");
   return 0;
}
