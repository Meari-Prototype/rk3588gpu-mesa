/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频对象的驻留与逐出的单测（meson test，套件 d3d12；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 背景：D3D12 运行时建好视频对象之后对它调一次 pfnMakeResident（可分页对象含
 * 视频解码器、解码器堆、编码器、编码器堆、视频处理器、运动估计器与其堆）。改动
 * 之前驱动对视频种类回 E_INVALIDARG，运行时把创建当作失败并移除设备；开发板
 * 实测日志里的 Type=30 是 D3D12DDI_HT_0020_VIDEO_DECODER（WDK 头
 * d3d12umddi.h 的枚举取值）。
 *
 * 被测入口经设备核心表（d3d12_ddi_area_memory）调用；视频对象经视频区
 * （d3d12_ddi_area_video）装进的设备视频表建出。设备用假后端与假运行时建出
 * （PC 上没有本驱动的适配器）；编码与解码的开关经 d3d12_video_facts.h 的注入
 * 钩子传入假的 gdi32（四个开关名都在键里、取值 1，0xE08 的版本 2 读数与开发板
 * 实测同形；写法照 d3d12_video_enc_test.c 与 d3d12_video_dec_test.c）。
 *
 * 用例（与视频解码用例表对应）：
 *   1. 解码器（VP9 Profile 0，开发板实测 codec=3）：pfnMakeResident 与 pfnEvict
 *      都 S_OK，名下没有分配，不调核心层，栅栏值与等待位写 0。
 *   2. 未建块的解码器堆（VP9 1920×1088、NV12、DPB 17）：两个入口都 S_OK，
 *      0 个分配。
 *   3. 编码器堆（H.264 HIGH、level 4.1、{1920×1080}，三块内部块）：驻留与逐出
 *      把三块的分配交给核心层，次序与建块次序相同（输入副本面、POC 类型 2 暂存、
 *      元数据暂存），分配句柄与各块的堆一致；让出不交出视频对象，收回的丢弃
 *      结果写 FALSE。
 *   4. 表外的种类：已建出的编码器按 0 个分配成功；没有对象实现的视频处理器、
 *      运动估计器与运动矢量堆按跳过处理（不解引用句柄，四个入口同）；视频扩展
 *      命令、其余表外的枚举取值与枚举里没有的取值仍 E_INVALIDARG，原因行格式
 *      不变。
 *   另核：四种已实现对象的句柄没有建出时拒绝，原因写 "has not been created"；
 *   视频对象与普通堆混排的一批，去重与次序不变。
 * 文档：VID-D12V
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_residency.h"
#include "d3d12_video_dec.h"
#include "d3d12_video_enc.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_rules.h"

/* 0xE08 的信封与出参、KMT 的枚举与转义（假的 gdi32 按同一组原型）。 */
#include "rk3588gpu_wddm.h"
#include "rockchip/vcore/vcore_c.h"

#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif
#include <d3dkmthk.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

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

/* ---- 假的 gdi32（写法照 d3d12_video_enc_test.c，一台适配器） ---------------- */

/* 四个开关都在键里、取值 1：解码两行计划与编码能力的门槛都要过。 */
static const WCHAR *const kmt_switch_names[4] = {
   L"VideoDecodeH264", L"VideoDecodeHevc",
   L"VideoEncodeH264", L"VideoEncodeHevc",
};

/* 节点表按开发板的 C1 映射：0 是 GPU，1 VDPU381、2 VDPU981、3 VEPU580。 */
static const wchar_t *const node_names[4] = {
   L"Mali-G610 CSF", L"VDPU381", L"VDPU981", L"VEPU580",
};
static const unsigned node_engine[4] = {
   DXGK_ENGINE_TYPE_3D, DXGK_ENGINE_TYPE_VIDEO_DECODE,
   DXGK_ENGINE_TYPE_VIDEO_DECODE, DXGK_ENGINE_TYPE_VIDEO_ENCODE,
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
   /* 与开发板实测同形的 0xE08 读数（版本 2、104 字节、三个节点、视频开）。 */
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

/* ---- 设备与表 -------------------------------------------------------------- */

static const struct d3d12_policy_input accept_input = {
   "d3d12residencyvideotest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 video_table;
static D3D12DDIARG_OPENADAPTER open_args;

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev_mem;
   return h;
}

/* 打开一台适配器并建出设备（写法照 d3d12_video_enc_test.c 的 case_open）。 */
static int
open_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return 0;
   }
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version。 */
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(open_args.hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
      return 0;
   }
   return 1;
}

/* 设备视频表经视频区装好：先填桩，再装已实现的项（与运行时同一写法）。 */
static void
setup_tables(void)
{
   struct d3d12_ddi_tables tables;

   memset(&core_table, 0, sizeof(core_table));
   memset(&video_table, 0, sizeof(video_table));
   d3d12_ddi_stubs_video_device(&video_table);
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
   d3d12_ddi_area_memory(&tables);
   tables.video_device = &video_table;
   d3d12_ddi_area_video(&tables);
   CHECK(core_table.pfnMakeResident == d3d12_residency_make_resident);
   CHECK(core_table.pfnEvict == d3d12_residency_evict);
   CHECK(core_table.pfnOfferResources == d3d12_residency_offer);
   CHECK(core_table.pfnReclaimResources == d3d12_residency_reclaim);
}

static void
reset_calls(void)
{
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_reset();
   d3d12_fake_rt_set_core_make_resident_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_evict_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_paging_fence(&rt, 0);
   d3d12_fake_rt_set_core_num_bytes_to_trim(&rt, 0);
   d3d12_fake_rt_set_core_offer_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_reclaim_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_reclaim_fence(&rt, 0);
   for (UINT i = 0; i < 4; i++)
      d3d12_fake_rt_set_reclaim_discarded(&rt, i, FALSE);
   sink_reset();
}

/* ---- 调用辅助（写法照 d3d12_residency_test.c） ----------------------------- */

static D3D12DDI_HANDLE_AND_TYPE
object(void *handle, D3D12DDI_HANDLETYPE type)
{
   D3D12DDI_HANDLE_AND_TYPE obj;

   memset(&obj, 0, sizeof(obj));
   obj.Handle = handle;
   obj.Type = type;
   return obj;
}

static D3DDDI_MAKERESIDENT_FLAGS
make_resident_flags(UINT value)
{
   D3DDDI_MAKERESIDENT_FLAGS flags;

   memset(&flags, 0, sizeof(flags));
   flags.Value = value;
   return flags;
}

static D3DDDI_EVICT_FLAGS
evict_flags(UINT value)
{
   D3DDDI_EVICT_FLAGS flags;

   memset(&flags, 0, sizeof(flags));
   flags.Value = value;
   return flags;
}

static HRESULT
make_resident(UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects,
              UINT64 *fence, UINT *wait_mask)
{
   D3D12DDIARG_MAKERESIDENT_0001 desc;
   D3D12DDI_HRTPAGINGQUEUE queue;
   HRESULT hr;

   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)0x60112233u;
   memset(&desc, 0, sizeof(desc));
   desc.NumAdapters = 1;
   desc.pRTPagingQueue = &queue;
   desc.NumObjects = num_objects;
   desc.pObjects = objects;
   desc.Flags = make_resident_flags(0);
   desc.pPagingFenceValue = fence;
   desc.WaitMask = wait_mask != NULL ? *wait_mask : 0;

   hr = core_table.pfnMakeResident(make_device(), &desc);
   if (wait_mask != NULL)
      *wait_mask = desc.WaitMask;
   return hr;
}

static HRESULT
call_evict(UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects)
{
   D3D12DDIARG_EVICT desc;

   memset(&desc, 0, sizeof(desc));
   desc.NumObjects = num_objects;
   desc.pObjects = objects;
   desc.Flags = evict_flags(0);
   return core_table.pfnEvict(make_device(), &desc);
}

static HRESULT
call_offer(UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects)
{
   D3D12DDIARG_OFFERRESOURCES desc;

   memset(&desc, 0, sizeof(desc));
   desc.NumObjects = num_objects;
   desc.pObjects = objects;
   desc.Priority = D3DDDI_OFFER_PRIORITY_NORMAL;
   return core_table.pfnOfferResources(make_device(), &desc);
}

static HRESULT
call_reclaim(UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects,
             BOOL *discarded)
{
   D3D12DDIARG_RECLAIMRESOURCES_0001 desc;
   D3D12DDI_HRTPAGINGQUEUE queue;
   UINT64 fence;

   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)0x60112233u;
   memset(&desc, 0, sizeof(desc));
   desc.NumAdapters = 1;
   desc.pRTPagingQueue = &queue;
   desc.NumObjects = num_objects;
   desc.pObjects = objects;
   desc.pDiscarded = discarded;
   desc.pPagingFenceValue = &fence;
   desc.WaitMask = 0;
   return core_table.pfnReclaimResources(make_device(), &desc);
}

static const struct d3d12_fake_rt_residency *
last_residency(void)
{
   return d3d12_fake_rt_residency(&rt,
                                  d3d12_fake_rt_residency_count(&rt) - 1);
}

static unsigned
memory_call_name_count(const char *name)
{
   unsigned n = 0;
   int i, count = d3d12_fake_backend_memory_call_count();

   for (i = 0; i < count; i++) {
      const struct d3d12_fake_backend_memory_call *rec =
         d3d12_fake_backend_memory_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         n++;
   }
   return n;
}

/* ---- 建视频对象（经设备视频表，与运行时同一条路） -------------------------- */

static const GUID guid_vp9_p0 = {
   0x463707f8, 0xa1d0, 0x4585,
   { 0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e },
};
static const GUID guid_none = {
   0x1b81bed0, 0xa0c7, 0x11d3,
   { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 },
};

/* 解码器：VP9 Profile 0（开发板实测 codec=3）。 */
static struct d3d12_video_decoder *dec;

/* 解码器堆：VP9 1920×1088、NV12、DPB 17（未建块：第一次执行之前）。 */
static struct d3d12_video_decoder_heap *dec_heap;

/* 编码器与编码器堆：H.264 HIGH、level 4.1、{1920×1080}。 */
static struct d3d12_video_enc *enc;
static struct d3d12_video_enc_heap *enc_heap;

static void
create_video_objects(void)
{
   D3D12DDIARG_CREATE_VIDEO_DECODER_0072 dargs;
   D3D12DDIARG_CREATE_VIDEO_DECODER_HEAP_0072 dhargs;
   D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 eargs;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 eprof;
   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 ecfg;
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 ehargs;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 ehprof;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 ehlvl;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res[1];
   D3D12DDI_HVIDEODECODER_0020 hd;
   D3D12DDI_HVIDEODECODERHEAP_0032 hdh;
   D3D12DDI_HVIDEOENCODER_0080 he;
   D3D12DDI_HVIDEOENCODERHEAP_0080 heh;
   SIZE_T bytes;
   void *mem;

   /* 解码器：私有内存按 pfnCalc 的回答分配，运行时给的私有内存不清零。 */
   memset(&dargs, 0, sizeof(dargs));
   dargs.Configuration.DecodeProfile = guid_vp9_p0;
   dargs.Configuration.BitstreamEncryption = guid_none;
   bytes = video_table.pfnCalcPrivateVideoDecoderSize(make_device(), &dargs);
   CHECK(bytes == sizeof(struct d3d12_video_decoder));
   mem = malloc(bytes);
   CHECK(mem != NULL);
   memset(mem, 0xCD, bytes);
   memset(&hd, 0, sizeof(hd));
   hd.pDrvPrivate = mem;
   CHECK(video_table.pfnCreateVideoDecoder(make_device(), &dargs, hd) == S_OK);
   dec = (struct d3d12_video_decoder *)mem;
   CHECK(dec->magic == D3D12_VIDEO_DECODER_MAGIC);
   CHECK(dec->codec == (uint32_t)VCORE_C_CODEC_VP9_PROFILE0);

   /* 解码器堆：建堆把整段私有区清零。 */
   memset(&dhargs, 0, sizeof(dhargs));
   dhargs.Configuration.DecodeProfile = guid_vp9_p0;
   dhargs.Configuration.BitstreamEncryption = guid_none;
   dhargs.DecodeWidth = 1920;
   dhargs.DecodeHeight = 1088;
   dhargs.Format = DXGI_FORMAT_NV12;
   dhargs.MaxDecodePictureBufferCount = 17;
   bytes = video_table.pfnCalcPrivateVideoDecoderHeapSize(make_device(),
                                                          &dhargs);
   CHECK(bytes > sizeof(struct d3d12_video_decoder_heap));
   mem = malloc(bytes);
   CHECK(mem != NULL);
   memset(mem, 0xCD, bytes);
   memset(&hdh, 0, sizeof(hdh));
   hdh.pDrvPrivate = mem;
   CHECK(video_table.pfnCreateVideoDecoderHeap(make_device(), &dhargs,
                                               hdh) == S_OK);
   dec_heap = (struct d3d12_video_decoder_heap *)mem;
   CHECK(dec_heap->magic == D3D12_VIDEO_DECODER_HEAP_MAGIC);
   CHECK(dec_heap->built == 0);

   /* 编码器：mesa 的缺省配置（H.264 HIGH、NV12、CABAC）。 */
   memset(&eargs, 0, sizeof(eargs));
   memset(&ecfg, 0, sizeof(ecfg));
   eprof = D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
   eargs.NodeMask = 1;
   eargs.Flags = D3D12DDI_VIDEO_ENCODER_FLAG_0080_NONE;
   eargs.EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   eargs.EncodeProfile.DataSize = sizeof(eprof);
   eargs.EncodeProfile.pH264Profile = &eprof;
   eargs.InputFormat = DXGI_FORMAT_NV12;
   eargs.CodecConfiguration.DataSize = sizeof(ecfg);
   eargs.CodecConfiguration.pH264Config = &ecfg;
   eargs.MaxMotionEstimationPrecision =
      D3D12DDI_VIDEO_ENCODER_MOTION_ESTIMATION_PRECISION_MODE_0080_MAXIMUM;
   bytes = video_table.pfnCalcPrivateVideoEncoderSize(make_device(), &eargs);
   CHECK(bytes >= d3d12_video_enc_private_size());
   mem = malloc(bytes);
   CHECK(mem != NULL);
   memset(mem, 0xCD, bytes);
   memset(&he, 0, sizeof(he));
   he.pDrvPrivate = mem;
   CHECK(video_table.pfnCreateVideoEncoder(make_device(), &eargs, he) == S_OK);
   enc = (struct d3d12_video_enc *)mem;
   CHECK(d3d12_video_enc_is_created(enc));

   /* 编码器堆：H.264 HIGH、level 4.1、{1920×1080}，三块内部块。 */
   memset(&ehargs, 0, sizeof(ehargs));
   ehprof = D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
   ehlvl = D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41;
   res[0].Width = 1920u;
   res[0].Height = 1080u;
   ehargs.NodeMask = 1;
   ehargs.Flags = D3D12DDI_VIDEO_ENCODER_HEAP_FLAG_NONE_0080;
   ehargs.EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   ehargs.EncodeProfile.DataSize = sizeof(ehprof);
   ehargs.EncodeProfile.pH264Profile = &ehprof;
   ehargs.EncodeLevel.DataSize = sizeof(ehlvl);
   ehargs.EncodeLevel.pH264LevelSetting = &ehlvl;
   ehargs.ResolutionsListCount = 1;
   ehargs.pResolutionList = res;
   bytes = video_table.pfnCalcPrivateVideoEncoderHeapSize(make_device(),
                                                          &ehargs);
   CHECK(bytes >= d3d12_video_enc_heap_private_size(
                     D3D12_VIDEO_ENC_CODEC_H264));
   mem = malloc(bytes);
   CHECK(mem != NULL);
   memset(mem, 0xCD, bytes);
   memset(&heh, 0, sizeof(heh));
   heh.pDrvPrivate = mem;
   CHECK(video_table.pfnCreateVideoEncoderHeap(make_device(), &ehargs,
                                               heh) == S_OK);
   enc_heap = (struct d3d12_video_enc_heap *)mem;
   CHECK(d3d12_video_enc_heap_is_created(enc_heap));
}

static void
destroy_video_objects(void)
{
   D3D12DDI_HVIDEODECODER_0020 hd;
   D3D12DDI_HVIDEODECODERHEAP_0032 hdh;
   D3D12DDI_HVIDEOENCODER_0080 he;
   D3D12DDI_HVIDEOENCODERHEAP_0080 heh;

   memset(&hd, 0, sizeof(hd));
   hd.pDrvPrivate = dec;
   video_table.pfnDestroyVideoDecoder(make_device(), hd);
   memset(&hdh, 0, sizeof(hdh));
   hdh.pDrvPrivate = dec_heap;
   video_table.pfnDestroyVideoDecoderHeap(make_device(), hdh);
   memset(&he, 0, sizeof(he));
   he.pDrvPrivate = enc;
   video_table.pfnDestroyVideoEncoder(make_device(), he);
   memset(&heh, 0, sizeof(heh));
   heh.pDrvPrivate = enc_heap;
   video_table.pfnDestroyVideoEncoderHeap(make_device(), heh);
   free(dec);
   free(dec_heap);
   free(enc);
   free(enc_heap);
}

/* ---- 普通堆（混排用，写法照 d3d12_residency_test.c） ----------------------- */

static uint64_t plain_heap_mem[128];
static D3DKMT_HANDLE plain_heap_allocation;

static void
create_plain_heap(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = 65536;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = plain_heap_mem;
   hRTHeap.handle = (void *)0x40000751u;
   CHECK(core_table.pfnCreateHeapAndResource(
            make_device(), &desc, hHeap, hRTHeap, NULL, NULL, session,
            hResource) == S_OK);
   plain_heap_allocation = d3d12_heap_allocation((const struct d3d12_heap *)
                                                    plain_heap_mem);
   CHECK(plain_heap_allocation != 0);
}

static void
destroy_plain_heap(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = plain_heap_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* ---- 1. 解码器（VP9 Profile 0，开发板实测 Type=30） ------------------------ */

static void
case_decoder(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[1];
   BOOL discarded[1];
   UINT64 fence;
   UINT mask;

   objects[0] = object(dec, D3D12DDI_HT_0020_VIDEO_DECODER);

   /* 驻留：S_OK，名下没有分配，不调核心层，栅栏值与等待位写 0。 */
   reset_calls();
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));
   CHECK(!sink_contains("invalid argument: object"));

   /* 逐出：同一口径。 */
   reset_calls();
   CHECK(call_evict(1, objects) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   /* 让出与收回：视频对象按跳过处理，不交出分配。 */
   reset_calls();
   CHECK(call_offer(1, objects) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(memory_call_name_count("memory:offer") == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   discarded[0] = 0xA5;
   CHECK(call_reclaim(1, objects, discarded) == S_OK);
   CHECK(discarded[0] == FALSE);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
}

/* ---- 2. 未建块的解码器堆 --------------------------------------------------- */

static void
case_decoder_heap(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[1];
   UINT64 fence;
   UINT mask;

   objects[0] = object(dec_heap, D3D12DDI_HT_0032_VIDEO_DECODER_HEAP);

   /* 驻留与逐出：还没有建块（built 为 0，紧凑参考面表全空），按 0 个分配
    * 成功。 */
   reset_calls();
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   CHECK(call_evict(1, objects) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   /* 让出与收回同一口径。 */
   reset_calls();
   CHECK(call_offer(1, objects) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
}

/* ---- 3. 编码器堆（三块内部块进入驻留路径） --------------------------------- */

static void
case_encoder_heap(void)
{
   const struct d3d12_video_enc_block *input;
   const struct d3d12_video_enc_block *poc2;
   const struct d3d12_video_enc_block *meta;
   D3DKMT_HANDLE a_input;
   D3DKMT_HANDLE a_poc2;
   D3DKMT_HANDLE a_meta;
   D3D12DDI_HANDLE_AND_TYPE objects[1];
   BOOL discarded[1];
   UINT64 fence;
   UINT mask;
   const struct d3d12_fake_rt_residency *rec;

   input = d3d12_video_enc_heap_input_block(enc_heap);
   poc2 = d3d12_video_enc_heap_poc2_block(enc_heap);
   meta = d3d12_video_enc_heap_meta_block(enc_heap);
   CHECK(input != NULL && poc2 != NULL && meta != NULL);
   CHECK(input->h_heap.pDrvPrivate != NULL);
   CHECK(poc2->h_heap.pDrvPrivate != NULL);
   CHECK(meta->h_heap.pDrvPrivate != NULL);
   a_input = d3d12_heap_allocation(
      (const struct d3d12_heap *)input->h_heap.pDrvPrivate);
   a_poc2 = d3d12_heap_allocation(
      (const struct d3d12_heap *)poc2->h_heap.pDrvPrivate);
   a_meta = d3d12_heap_allocation(
      (const struct d3d12_heap *)meta->h_heap.pDrvPrivate);
   CHECK(a_input != 0 && a_poc2 != 0 && a_meta != 0);
   CHECK(a_input != a_poc2 && a_input != a_meta && a_poc2 != a_meta);

   /* 驻留：三块的分配交给核心层，次序与建块次序相同（输入副本面、POC 类型 2
    * 暂存、元数据暂存）；栅栏值照核心层的回答写回。 */
   reset_calls();
   d3d12_fake_rt_set_core_paging_fence(&rt, 0x1122334455667788ull);
   fence = 0;
   mask = 0;
   objects[0] = object(enc_heap, D3D12DDI_HT_0080_VIDEO_ENCODER_HEAP);
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 1);
   rec = last_residency();
   CHECK(rec != NULL && rec->num_allocations == 3);
   CHECK(rec != NULL && rec->allocations[0] == a_input);
   CHECK(rec != NULL && rec->allocations[1] == a_poc2);
   CHECK(rec != NULL && rec->allocations[2] == a_meta);
   CHECK(fence == 0x1122334455667788ull);
   CHECK(mask == 0);

   /* 逐出：同样的三个分配。 */
   reset_calls();
   CHECK(call_evict(1, objects) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 1);
   rec = last_residency();
   CHECK(rec != NULL && rec->num_allocations == 3);
   CHECK(rec != NULL && rec->allocations[0] == a_input);
   CHECK(rec != NULL && rec->allocations[1] == a_poc2);
   CHECK(rec != NULL && rec->allocations[2] == a_meta);

   /* 让出：不交出视频对象（内部块的 CPU 映射常驻），不调核心层与后端。 */
   reset_calls();
   CHECK(call_offer(1, objects) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(memory_call_name_count("memory:offer") == 0);
   CHECK(sink_contains("map to 0 allocations"));

   /* 收回：丢弃结果写 FALSE，不调核心层。 */
   reset_calls();
   discarded[0] = 0xA5;
   CHECK(call_reclaim(1, objects, discarded) == S_OK);
   CHECK(discarded[0] == FALSE);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
}

/* ---- 4. 已建出的编码器与没有对象实现的种类 --------------------------------- */

/* 不透明的非空块：跳过的种类不解引用句柄。 */
static uint64_t opaque_mem[16];

static void
case_skip_types(void)
{
   static const D3D12DDI_HANDLETYPE skipped[] = {
      D3D12DDI_HT_0020_VIDEO_PROCESSOR,
      D3D12DDI_HT_0053_VIDEO_MOTION_ESTIMATOR,
      D3D12DDI_HT_0053_VIDEO_MOTION_VECTOR_HEAP,
   };
   D3D12DDI_HANDLE_AND_TYPE objects[1];
   BOOL discarded[1];
   UINT64 fence;
   UINT mask;
   unsigned i;

   /* 已建出的编码器：名下没有块，按 0 个分配成功。 */
   objects[0] = object(enc, D3D12DDI_HT_0080_VIDEO_ENCODER);
   reset_calls();
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(fence == 0 && mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));
   reset_calls();
   CHECK(call_evict(1, objects) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

   /* 视频处理器、运动估计器与运动矢量堆：本驱动没有对象实现，四个入口都按
    * 跳过处理，不解引用句柄。 */
   for (i = 0; i < sizeof(skipped) / sizeof(skipped[0]); i++) {
      objects[0] = object(opaque_mem, skipped[i]);

      reset_calls();
      fence = 0xDEADBEEFDEADBEEFull;
      mask = 0x5;
      CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
      CHECK(fence == 0 && mask == 0);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains("map to 0 allocations"));

      reset_calls();
      CHECK(call_evict(1, objects) == S_OK);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

      reset_calls();
      CHECK(call_offer(1, objects) == S_OK);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(memory_call_name_count("memory:offer") == 0);

      reset_calls();
      discarded[0] = 0xA5;
      CHECK(call_reclaim(1, objects, discarded) == S_OK);
      CHECK(discarded[0] == FALSE);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   }
}

/* ---- 5. 表外的种类仍拒绝，原因行格式不变 ----------------------------------- */

static void
case_unknown_types(void)
{
   /* 枚举里有的表外取值（视频扩展命令与其余尚未实现的对象）与枚举里没有的
    * 取值（0、26、31、33 与 50 以后）。 */
   static const D3D12DDI_HANDLETYPE rejected[] = {
      D3D12DDI_HT_0061_VIDEO_EXTENSION_COMMAND,
      D3D12DDI_HT_COMMAND_QUEUE,
      D3D12DDI_HT_COMMAND_LIST,
      D3D12DDI_HT_0010_PIPELINE_LIBRARY,
      D3D12DDI_HT_PASS,
      D3D12DDI_HT_0030_CRYPTOSESSION,
      D3D12DDI_HT_0030_CRYPTOSESSIONPOLICY,
      D3D12DDI_HT_0030_PROTECTEDRESOURCESESSION,
      D3D12DDI_HT_0040_COMMAND_RECORDER,
      D3D12DDI_HT_0054_STATE_OBJECT,
      D3D12DDI_HT_METACOMMAND,
      D3D12DDI_HT_0050_SCHEDULINGGROUP,
      (D3D12DDI_HANDLETYPE)0,
      (D3D12DDI_HANDLETYPE)26,
      (D3D12DDI_HANDLETYPE)31,
      (D3D12DDI_HANDLETYPE)33,
      (D3D12DDI_HANDLETYPE)50,
      (D3D12DDI_HANDLETYPE)4294967295u,
   };
   D3D12DDI_HANDLE_AND_TYPE objects[1];
   UINT64 fence;
   UINT mask;
   unsigned i;

   for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      char text[32];

      objects[0] = object(dec, rejected[i]);
      snprintf(text, sizeof(text), "object 0 Type=%u", (unsigned)rejected[i]);

      reset_calls();
      fence = 0;
      mask = 0;
      CHECK(make_resident(1, objects, &fence, &mask) == E_INVALIDARG);
      CHECK(fence == 0 && mask == 0);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains(text));
      CHECK(sink_contains("unhandled type"));
      CHECK(sink_contains("is not a heap, a resource, a descriptor heap, a "
                          "fence, a query heap, a command allocator, a "
                          "pipeline state or a command signature"));

      reset_calls();
      CHECK(call_evict(1, objects) == E_INVALIDARG);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

      reset_calls();
      CHECK(call_offer(1, objects) == E_INVALIDARG);
      CHECK(memory_call_name_count("memory:offer") == 0);
   }
}

/* ---- 6. 没建出的视频对象句柄 ----------------------------------------------- */

static void
case_not_created(void)
{
   static const D3D12DDI_HANDLETYPE types[] = {
      D3D12DDI_HT_0020_VIDEO_DECODER,
      D3D12DDI_HT_0032_VIDEO_DECODER_HEAP,
      D3D12DDI_HT_0080_VIDEO_ENCODER,
      D3D12DDI_HT_0080_VIDEO_ENCODER_HEAP,
   };
   static uint64_t empty_mem[512];
   D3D12DDI_HANDLE_AND_TYPE objects[1];
   UINT64 fence;
   UINT mask;
   unsigned i;

   memset(empty_mem, 0, sizeof(empty_mem));
   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      objects[0] = object(empty_mem, types[i]);

      reset_calls();
      fence = 0;
      mask = 0;
      CHECK(make_resident(1, objects, &fence, &mask) == E_INVALIDARG);
      CHECK(fence == 0 && mask == 0);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains("has not been created"));

      reset_calls();
      CHECK(call_evict(1, objects) == E_INVALIDARG);
      CHECK(sink_contains("has not been created"));
   }
}

/* ---- 7. 混排：视频对象与普通堆 --------------------------------------------- */

static void
case_mixed(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[4];
   const struct d3d12_video_enc_block *input;
   const struct d3d12_video_enc_block *poc2;
   const struct d3d12_video_enc_block *meta;
   BOOL discarded[4];
   UINT64 fence;
   UINT mask;
   const struct d3d12_fake_rt_residency *rec;

   input = d3d12_video_enc_heap_input_block(enc_heap);
   poc2 = d3d12_video_enc_heap_poc2_block(enc_heap);
   meta = d3d12_video_enc_heap_meta_block(enc_heap);

   /* 解码器（0 个分配）、编码器堆（3 个）、普通堆（1 个）、视频处理器
    * （跳过）：驻留按次序交四个分配。 */
   objects[0] = object(dec, D3D12DDI_HT_0020_VIDEO_DECODER);
   objects[1] = object(enc_heap, D3D12DDI_HT_0080_VIDEO_ENCODER_HEAP);
   objects[2] = object(plain_heap_mem, D3D12DDI_HT_HEAP);
   objects[3] = object(opaque_mem, D3D12DDI_HT_0020_VIDEO_PROCESSOR);

   reset_calls();
   fence = 0;
   mask = 0;
   CHECK(make_resident(4, objects, &fence, &mask) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 1);
   rec = last_residency();
   CHECK(rec != NULL && rec->num_allocations == 4);
   CHECK(rec != NULL &&
         rec->allocations[0] ==
            d3d12_heap_allocation(
               (const struct d3d12_heap *)input->h_heap.pDrvPrivate));
   CHECK(rec != NULL &&
         rec->allocations[1] ==
            d3d12_heap_allocation(
               (const struct d3d12_heap *)poc2->h_heap.pDrvPrivate));
   CHECK(rec != NULL &&
         rec->allocations[2] ==
            d3d12_heap_allocation(
               (const struct d3d12_heap *)meta->h_heap.pDrvPrivate));
   CHECK(rec != NULL && rec->allocations[3] == plain_heap_allocation);

   /* 让出：只交出普通堆；收回把它的丢弃结果照核心层回填，视频对象写 FALSE。 */
   reset_calls();
   CHECK(call_offer(4, objects) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 1);
   rec = last_residency();
   CHECK(rec != NULL && rec->num_allocations == 1);
   CHECK(rec != NULL && rec->allocations[0] == plain_heap_allocation);
   CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)plain_heap_mem));

   reset_calls();
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, TRUE);
   for (UINT k = 0; k < 4; k++)
      discarded[k] = 0xA5;
   CHECK(call_reclaim(4, objects, discarded) == S_OK);
   CHECK(discarded[0] == FALSE);
   CHECK(discarded[1] == FALSE);
   CHECK(discarded[2] == TRUE);
   CHECK(discarded[3] == FALSE);
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)plain_heap_mem));
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, FALSE);
}

/* ---- 主函数 ---------------------------------------------------------------- */

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   d3d12_fake_rt_init(&rt);
   /* 设备的后端表换成本测试的假后端：kmod 设备与内部块都走假实现（PC 上没有
    * 本驱动的适配器）。 */
   d3d12_fake_backend_install();
   d3d12_video_facts_set_test_kmt(&fake_kmt);
   d3d12_video_facts_set_test_video_caps_env("");

   setup_tables();
   if (open_device()) {
      create_video_objects();
      create_plain_heap();

      case_decoder();
      case_decoder_heap();
      case_encoder_heap();
      case_skip_types();
      case_unknown_types();
      case_not_created();
      case_mixed();

      destroy_plain_heap();
      destroy_video_objects();
      d3d12_device_destroy(make_device());
      rt.funcs.pfnCloseAdapter(open_args.hAdapter);
      CHECK(sink_contains("unreleased after teardown: allocations=0, "
                          "contexts=0, sync objects=0"));
   }
   CHECK(d3d12_device_live_count() == 0);

   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_residency_video_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
