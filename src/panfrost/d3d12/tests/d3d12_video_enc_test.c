/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编码器与编码器堆的单测（meson test，套件 d3d12，名称 VID-D12V-ENC (objects)；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经视频区（d3d12_ddi_area_video）装进设备视频表之后调用，与运行时走的
 * 是同一条路：pfnCalcPrivateVideoEncoderSize、pfnCreateVideoEncoder、
 * pfnDestroyVideoEncoder、pfnCalcPrivateVideoEncoderHeapSize、
 * pfnCreateVideoEncoderHeap 与 pfnDestroyVideoEncoderHeap。设备用假后端与假运行时
 * 建出；编码能力经 d3d12_video_facts.h 的注入钩子传入假的 gdi32（节点 0
 * "Mali-G610 CSF"、1 VDPU381、2 VDPU981、3 VEPU580，0xE08 的版本 2 读数与开发板
 * 实测同形，两个编码开关按用例设）。两块内部块由假后端的内存一节与视频子表建出：
 * 核心层分配、内存导入与映射、整块 VkBuffer、32 位视频映射各记一笔；块大小与
 * 重建帧布局的期望按编码库的 layout 函数与对齐常量另算，不调用被测的布局函数。
 *
 * 用例（编号与用例表对应，另加两条布局核对）：
 *   1. mesa 建编码器的入参（H.264 HIGH、NV12、CABAC 与自适应 8×8、直接预测
 *      DISABLED、去块 0）：S_OK，对象记下的字段与入参相同。
 *   2. profile 取 HIGH_10：E_INVALIDARG，原因行写 profile 与取值 2。
 *   3. HEVC MAIN、CU 8×8～64×64、TU 4×4～32×32、深度 0/0、SAO：S_OK。
 *   4. HEVC 深度 2/2：E_INVALIDARG，原因行写 max_transform_hierarchy_depth_inter
 *      与取值 2（编码库的拒绝）。
 *   5. AV1、InputFormat P010 与 DXGI_FORMAT_UNKNOWN、NodeMask 2、运动估计精度
 *      FULL_PIXEL：五个都 E_INVALIDARG，各写字段与取值。
 *   6. 两个编码开关都关、只关被测标准的开关（H.264 关而 HEVC 开、反向各一次）：
 *      E_INVALIDARG，原因行写查过的那个开关名（VideoEncodeH264 / VideoEncodeHevc）；
 *      H.264 关的那一组另建一次 H.264 的堆，同样拒绝。
 *   7. H.264 HIGH、level 4.1、{1920×1080} 的堆：S_OK；输入副本面与 POC 类型 2
 *      暂存两块，申请字节数按库的 InputSize（行距 256 对齐）取 4096 的倍数，
 *      前者一份、后者两半；三个视图（CPU 映射、32 位地址、整块 VkBuffer）都在。
 *   8. HEVC、{1280×720, 1920×1080}：只有输入副本面一块，大小按 1920×1080。
 *   9. 分辨率 4098×2304、空清单、level 6.1（H.264 枚举 18）：三个都
 *      E_INVALIDARG。
 *  10. 重建帧一片的四块：H.264 1920×1080、HEVC 1920×1080、HEVC 4096×2304 的
 *      偏移按 4096 取整、体紧跟头，合计等于按库逐块另算的值；同一 1920×1080 上
 *      HEVC 的合计严格大于 H.264 的（HEVC 多一块同位运动矢量）。
 *  11. 元数据前 96 字节与可读布局（0083_0 加一项子区域）的字段偏移逐个相同，
 *      sizeof 是 8 的倍数。
 *  12. 第二块（POC 类型 2 暂存）的 32 位映射失败（假后端第 2 次 map32 回
 *      E_OUTOFMEMORY）：第一块被拆（一次解映射、一次释放内存），未释放计数不变。
 *
 * 另核两条：pfnCalcPrivate*Size 在参数为空时回 0，回答不小于对象的私有内存；
 * 堆对象的私有内存按编码标准给出（H.264 三份块、HEVC 一份）。
 *
 * 编码一帧的录制（pfnEncodeFrame）在文件末尾：设备用假运行时按表类型填出命令
 * 列表表与编码列表表，编码列表、池与录制器经设备核心表建出；输入、重建帧、参考
 * 三张 NV12 纹理与码流、元数据两个缓冲经 pfnCreateHeapAndResource 真实建出（视频
 * 纹理的查询与子资源由假后端的替换项按 d3d12_video_res_layout_fill 交出）。
 *   录制 1. mesa 的 H.264 IDR 帧（GOP POC 类型 2、两个长度位 4 与 5、idr_pic_id
 *      0、码流 Offset 32、CQP 30）：录一条，记录里的字段、外部参数集与编码库的
 *      结果相同，输入直读。
 *   录制 2. 其后的 P 帧（帧号 1、POC 2、参考描述符一项指向 DPB 第 0 张）：参考
 *      资源取自 hDrvTexture2Ds[0]。
 *   录制 3～7、11、12：码流 Offset 33 与 Offset 等于宽度、重建帧没有只供参考资源
 *      的标志、目标分辨率不在堆的清单里、序列标志 RESOLUTION_CHANGE、帧内刷新
 *      ROW_BASED、子区域 UNIFORM_PARTITIONING_ROWS_PER_SUBREGION、帧类型 B_FRAME、
 *      编解码数据的 DataSize 不符与指针为空、三个枚举取表外的值：都置列表错误并
 *      写原因；出错态之后的录制不追加记录。
 *   录制 8～10：输入直读的判定（四个尺寸独占一块分配、64 MiB 的堆、行距 1928），
 *      两个平面越界的分支另核。
 *   录制 补充：HEVC 的 IDR 帧录一条（CodedWidth/Height 与库的换算相同）；PPS 编号
 *      不是 0 时拒绝。
 *   录制 补充：全帧内的 GOP（GOPLength 1、PPicturePeriod 0）的 IDR 帧与 I 帧都录成
 *      记录，两种标准各一次；无限 GOP 的 PPicturePeriod 为 0 时拒绝；HEVC 的 P 帧带两条
 *      描述符时，参考纹理与参考 POC 取自 L0 的下标所指的一条；描述符表与参考纹理
 *      表的条目数不等时拒绝（两个方向各一次）。
 *   录制 补充：参考 P 帧带两条描述符与两张参考纹理（上游 Media Foundation 编码
 *      前端的填法，取值由上游 MFT 源码推出）：参考取 L0 的下标所指的描述符对应的
 *      纹理，换算结果与一条描述符时相同；L0 的下标落在表外、描述符指向参考表之外、
 *      描述符表为空时拒绝。
 *
 * 编码元数据的解析（pfnResolveEncoderOutputMetadata）在末尾另有一组：mesa 的
 * 入参录一段伴随段的 96 字节拷贝（源与目的各按自己的 Offset 相加）、HEVC 同样
 * 录一段、Offset 不按 8 对齐与可读缓冲只有 64 字节三处拒绝、AV1 与表外的编码
 * 标准、两个入参指针为空。
 *
 * 码率控制的换算（纯函数 d3d12_video_enc_rc_cfg）在文件末尾另有一组用例：CBR、
 * VBR、CQP 三种的字段、ENABLE_INITIAL_QP 与 ENABLE_QP_RANGE 两项标志、库不收
 * 的标志与码率宽度、表外的码率模式；录制路径另核 CBR 的一条记录（换算结果进了
 * 记录）与三处拒绝。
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
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"
#include "d3d12_video_caps.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_ddi_ver.h"
#include "d3d12_video_enc.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_list.h"
#include "d3d12_video_res.h"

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

/* 日志里出现 sub 的次数（同一原因只写第一次的用例按它核对）。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      ++n;
      p += strlen(sub);
   }
   return n;
}

/* ---- 假的 gdi32（写法照 d3d12_video_caps_test.c，缩成一台适配器） ----------- */

/* 编码开关的读数：用例在打开适配器之前设，事实在打开之后读一次。
 * VideoEncodeH264Ltr 缺省开，取值 -1 表示键里没有这个值（缺省，按开）、0 表示显式
 * 写 0（关）、1 表示写 1（开）。 */
static int g_h264_on = 1;
static int g_hevc_on = 1;
static int g_h264_ltr_on = -1;

/* 节点表按开发板的 C1 映射：0 是 GPU，1 VDPU381、2 VDPU981、3 VEPU580。 */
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
      if (i == 2 && g_h264_ltr_on < 0)
         return (NTSTATUS)0xC0000034L;
      info->Status = 0;
      info->OutputValueSize = 4;
      info->OutputDword = (UINT)(i == 0 ? g_h264_on
                                       : (i == 1 ? g_hevc_on
                                                 : (g_h264_ltr_on > 0 ? 1u : 0u)));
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
   /* 与开发板实测同形的 0xE08 读数（版本 2、104 字节、三个节点）。 */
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
   "d3d12videoenctest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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
static D3D12DDIARG_OPENADAPTER open_args;

/* 运行时给的私有内存：编码器对象与编码器堆对象各一块，按 16 字节对齐（运行时
 * 按对象大小的两倍以上给足；这里按模块的私有内存大小核对够用）。 */
/* 编码器对象的私有内存上限：对象里有码率控制的状态（约 8.3 KiB 的定长窗口）。
 * 单测按它分配，另一条用例核回答不小于 d3d12_video_enc_private_size()。 */
#define ENC_MEM_BYTES 12288u
#define ENC_HEAP_MEM_BYTES 8192u
static _Alignas(16) unsigned char enc_mem[ENC_MEM_BYTES];
static _Alignas(16) unsigned char heap_mem[ENC_HEAP_MEM_BYTES];

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev_mem;
   return h;
}

/* 打开一台适配器并建出设备；用例开头调，结尾调 case_close。 */
static void
case_open(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version（模块文档 loading/device/）。 */
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(open_args.hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
}

static void
case_close(void)
{
   d3d12_device_destroy(make_device());
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

/* 设备视频表经视频区装好：先填桩，再装已实现的项（与运行时同一写法）。 */
static void
setup_video_table(void)
{
   struct d3d12_ddi_tables tables;

   d3d12_ddi_stubs_video_device(&video_table);
   memset(&tables, 0, sizeof(tables));
   tables.video_device = &video_table;
   d3d12_ddi_area_video(&tables);
}

/* ---- 建立参数的小工具 ------------------------------------------------------ */

#define ALIGN4K(v)                                                           \
   (((v) + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) / D3D12_VIDEO_ENC_HEAP_ALIGN *   \
    D3D12_VIDEO_ENC_HEAP_ALIGN)
#define ALIGN256(v)                                                          \
   (((v) + D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN - 1u) /                        \
    D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN * D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN)

/* 输入副本面一份的字节数：按库的 InputSize（行距 256 对齐）取 4096 的倍数。
 * 不调用被测的 d3d12_video_enc_heap_bytes。 */
static uint64_t
h264_face_bytes(unsigned width, unsigned height)
{
   struct VENC_H264_LAYOUT layout;

   CHECK(venc_h264_layout(width, height, VENC_H264_PROFILE_HIGH,
                          ALIGN256(width), &layout, NULL) ==
         VENC_H264_LAYOUT_OK);
   return ALIGN4K(layout.InputSize);
}

static uint64_t
hevc_face_bytes(unsigned width, unsigned height)
{
   struct VENC_H265_LAYOUT layout;

   CHECK(venc_h265_layout(width, height, VENC_H265_PROFILE_MAIN,
                          ALIGN256(width), &layout, NULL) ==
         VENC_H265_LAYOUT_OK);
   return ALIGN4K(layout.InputSize);
}

/* 一片重建帧的合计：体紧跟头，缩略帧与同位运动矢量的起点按 4096 取整，末尾按
 * 同一对齐补齐。按库的四个大小另算。 */
static uint64_t
recon_total(uint64_t fbc_hdr, uint64_t fbc_bdy, uint64_t thumb, uint64_t cmv)
{
   uint64_t off = fbc_hdr + fbc_bdy;

   off = (off + thumb + D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
         D3D12_VIDEO_ENC_RECON_ALIGN * D3D12_VIDEO_ENC_RECON_ALIGN;
   return (off + cmv + D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
          D3D12_VIDEO_ENC_RECON_ALIGN * D3D12_VIDEO_ENC_RECON_ALIGN;
}

/* H.264 建编码器的入参。cfg 与 prof 由调用方持有。 */
static void
args_h264(D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *a,
          D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 *prof,
          D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 *cfg,
          D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 profile, unsigned flags,
          unsigned direct, unsigned deblock)
{
   memset(a, 0, sizeof(*a));
   memset(cfg, 0, sizeof(*cfg));
   *prof = profile;
   /* 默认按 mesa 的缺省：CABAC 与自适应 8×8 由帧的 pic_ctrl 打开，直接预测
    * DISABLED，去块 0（全部边缘仍然过滤）。 */
   cfg->ConfigurationFlags =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAGS_0080)flags;
   cfg->DirectModeConfig =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080)direct;
   cfg->DisableDeblockingFilterConfig =
      (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODES_0082_0)
         deblock;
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
          D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 *cfg,
          unsigned depth_inter, unsigned depth_intra)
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
   cfg->max_transform_hierarchy_depth_inter = (UCHAR)depth_inter;
   cfg->max_transform_hierarchy_depth_intra = (UCHAR)depth_intra;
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

/* 建编码器：每次先把私有内存写成 0xCD，失败路径上对象应已清零（销毁时什么也
 * 不做）。 */
static HRESULT
enc_create(const D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *args)
{
   D3D12DDI_HVIDEOENCODER_0080 h;

   memset(enc_mem, 0xCD, sizeof(enc_mem));
   h.pDrvPrivate = enc_mem;
   return video_table.pfnCreateVideoEncoder(make_device(), args, h);
}

static void
enc_destroy(void)
{
   D3D12DDI_HVIDEOENCODER_0080 h;

   h.pDrvPrivate = enc_mem;
   video_table.pfnDestroyVideoEncoder(make_device(), h);
}

/* 一次建编码器的替换字段：用来构造拒绝的用例。 */
static HRESULT
enc_create_av1(D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *a)
{
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 cfg;

   args_h264(a, &prof, &cfg, D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
             (unsigned)VENC_D3D12_H264_FLAG_CABAC_ENCODING, 0u, 0u);
   a->EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0095_AV1;
   return enc_create(a);
}

/* 堆的建立参数：H.264 或 HEVC，profile 与 level 由调用方给。res 由调用方持有。 */
static void
heap_args_h264(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *a,
               D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 *prof,
               D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 *lvl,
               D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 profile,
               D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 level,
               D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 *res,
               UINT count)
{
   memset(a, 0, sizeof(*a));
   *prof = profile;
   *lvl = level;
   a->NodeMask = 1;
   a->Flags = D3D12DDI_VIDEO_ENCODER_HEAP_FLAG_NONE_0080;
   a->EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   a->EncodeProfile.DataSize = sizeof(*prof);
   a->EncodeProfile.pH264Profile = prof;
   a->EncodeLevel.DataSize = sizeof(*lvl);
   a->EncodeLevel.pH264LevelSetting = lvl;
   a->ResolutionsListCount = count;
   a->pResolutionList = res;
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
   a->ResolutionsListCount = count;
   a->pResolutionList = res;
}

static HRESULT
heap_create(const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *args)
{
   D3D12DDI_HVIDEOENCODERHEAP_0080 h;

   memset(heap_mem, 0xCD, sizeof(heap_mem));
   h.pDrvPrivate = heap_mem;
   return video_table.pfnCreateVideoEncoderHeap(make_device(), args, h);
}

static void
heap_destroy(void)
{
   D3D12DDI_HVIDEOENCODERHEAP_0080 h;

   h.pDrvPrivate = heap_mem;
   video_table.pfnDestroyVideoEncoderHeap(make_device(), h);
}

/* 假后端的内存一节里某个名字的调用次数。 */
static int
memory_calls(const char *name)
{
   int i, n = 0;

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); ++i) {
      const struct d3d12_fake_backend_memory_call *c =
         d3d12_fake_backend_memory_call(i);

      if (c != NULL && c->name != NULL && strcmp(c->name, name) == 0)
         ++n;
   }
   return n;
}

/* 视频子表里某个名字的调用次数。 */
static int
video_calls(const char *name)
{
   int i, n = 0;

   for (i = 0; i < d3d12_fake_backend_video_call_count(); ++i) {
      const struct d3d12_fake_backend_video_call *c =
         d3d12_fake_backend_video_call(i);

      if (c != NULL && c->name != NULL && strcmp(c->name, name) == 0)
         ++n;
   }
   return n;
}

/* ---- 1～6：编码器的建立与拒绝 ---------------------------------------------- */

static void
case_encoder_create(void)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 args;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 cfg;
   const struct d3d12_video_enc *enc;
   const VENC_D3D12_H264_CONFIG *stored;

   case_open();
   setup_video_table();

   /* 单测 1：mesa 的入参。 */
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
             (unsigned)VENC_D3D12_H264_FLAG_CABAC_ENCODING |
                (unsigned)VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM,
             0u, 0u);
   CHECK(video_table.pfnCalcPrivateVideoEncoderSize(make_device(), &args) >=
         d3d12_video_enc_private_size());
   CHECK(d3d12_video_enc_private_size() <= ENC_MEM_BYTES);
   CHECK(enc_create(&args) == S_OK);
   enc = (const struct d3d12_video_enc *)enc_mem;
   CHECK(d3d12_video_enc_is_created(enc));
   CHECK(d3d12_video_enc_codec(enc) == D3D12_VIDEO_ENC_CODEC_H264);
   CHECK(d3d12_video_enc_profile(enc) ==
         (unsigned)D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH);
   stored = d3d12_video_enc_h264_config(enc);
   CHECK(stored != NULL);
   if (stored != NULL) {
      CHECK(stored->ConfigurationFlags ==
            ((unsigned)VENC_D3D12_H264_FLAG_CABAC_ENCODING |
             (unsigned)VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM));
      CHECK(stored->DirectModeConfig == VENC_D3D12_H264_DIRECT_DISABLED);
      CHECK(stored->DisableDeblockingFilterConfig == VENC_D3D12_H264_DEBLOCK_ALL);
      CHECK(stored->SubregionLayoutMode == VENC_D3D12_SUBREGION_FULL_FRAME);
   }
   CHECK(d3d12_video_enc_hevc_config(enc) == NULL);
   CHECK(sink_contains("encoder "));
   CHECK(sink_contains(" created: codec 0"));
   sink_reset();
   enc_destroy();
   CHECK(!d3d12_video_enc_is_created((const struct d3d12_video_enc *)enc_mem));
   CHECK(sink_contains(" destroyed: codec 0"));

   /* 参数为空：大小入口回 0 并写一行。 */
   sink_reset();
   CHECK(video_table.pfnCalcPrivateVideoEncoderSize(make_device(), NULL) == 0);
   CHECK(sink_contains("pArgs is NULL"));
   /* 失败路径上的销毁只写一行"没有建出"。 */
   sink_reset();
   enc_destroy();
   CHECK(sink_contains("was not created (magic 0x00000000)"));

   /* 单测 2：profile HIGH_10，原因行写 profile 与取值 2。 */
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH_10,
             (unsigned)VENC_D3D12_H264_FLAG_CABAC_ENCODING, 0u, 0u);
   sink_reset();
   CHECK(enc_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("profile=2"));
   CHECK(!d3d12_video_enc_is_created((const struct d3d12_video_enc *)enc_mem));

   /* 单测 3：HEVC MAIN、CU 8～64、TU 4～32、深度 0/0、SAO。 */
   {
      D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 hprof;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 hcfg;
      const VENC_D3D12_HEVC_CONFIG *hstored;

      args_hevc(&args, &hprof, &hcfg, 0u, 0u);
      CHECK(enc_create(&args) == S_OK);
      enc = (const struct d3d12_video_enc *)enc_mem;
      CHECK(d3d12_video_enc_is_created(enc));
      CHECK(d3d12_video_enc_codec(enc) == D3D12_VIDEO_ENC_CODEC_HEVC);
      hstored = d3d12_video_enc_hevc_config(enc);
      CHECK(hstored != NULL);
      if (hstored != NULL) {
         CHECK(hstored->MinLumaCodingUnitSize == VENC_D3D12_HEVC_CU_8X8);
         CHECK(hstored->MaxLumaCodingUnitSize == VENC_D3D12_HEVC_CU_64X64);
         CHECK(hstored->MinLumaTransformUnitSize == VENC_D3D12_HEVC_TU_4X4);
         CHECK(hstored->MaxLumaTransformUnitSize == VENC_D3D12_HEVC_TU_32X32);
         CHECK(hstored->MaxTransformHierarchyDepthInter == 0u);
         CHECK(hstored->MaxTransformHierarchyDepthIntra == 0u);
      }
      CHECK(d3d12_video_enc_h264_config(enc) == NULL);
      enc_destroy();

      /* 单测 4：mesa 依次试的第 5 组（CU 8～64、深度 2/2），库按
       * max_transform_hierarchy_depth_inter 拒绝，取值 2。 */
      args_hevc(&args, &hprof, &hcfg, 2u, 2u);
      sink_reset();
      CHECK(enc_create(&args) == E_INVALIDARG);
      CHECK(sink_contains("max_transform_hierarchy_depth_inter=2"));
      CHECK(!d3d12_video_enc_is_created(
         (const struct d3d12_video_enc *)enc_mem));

      /* 单测 4a：SAO 加 USE_ASYMETRIC_MOTION_PARTITION（0x14，上游 mesa 在能力答复
       * 报"支持"时按应用的选择带这一位）建成，记下的配置标志原样是 0x14。 */
      args_hevc(&args, &hprof, &hcfg, 0u, 0u);
      hcfg.ConfigurationFlags =
         (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAGS_0082_0)
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_ENABLE_SAO_FILTER |
             D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_USE_ASYMETRIC_MOTION_PARTITION);
      sink_reset();
      CHECK(enc_create(&args) == S_OK);
      enc = (const struct d3d12_video_enc *)enc_mem;
      CHECK(d3d12_video_enc_is_created(enc));
      hstored = d3d12_video_enc_hevc_config(enc);
      CHECK(hstored != NULL && hstored->ConfigurationFlags == 0x14u);
      enc_destroy();

      /* 单测 4b：只带 USE_ASYMETRIC_MOTION_PARTITION（0x10）同样建成。 */
      args_hevc(&args, &hprof, &hcfg, 0u, 0u);
      hcfg.ConfigurationFlags =
         D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_USE_ASYMETRIC_MOTION_PARTITION;
      CHECK(enc_create(&args) == S_OK);
      CHECK(d3d12_video_enc_is_created((const struct d3d12_video_enc *)enc_mem));
      enc_destroy();

      /* 单测 4c：其余未支持的位照旧拒绝——SAO 加变换跳过（0x24）按
       * ConfigurationFlags 拒绝，原因行写出取值 36（0x24）。 */
      args_hevc(&args, &hprof, &hcfg, 0u, 0u);
      hcfg.ConfigurationFlags =
         (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAGS_0082_0)
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_ENABLE_SAO_FILTER |
             D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_ENABLE_TRANSFORM_SKIPPING);
      sink_reset();
      CHECK(enc_create(&args) == E_INVALIDARG);
      CHECK(sink_contains("ConfigurationFlags=36 (0x24)"));
      CHECK(!d3d12_video_enc_is_created(
         (const struct d3d12_video_enc *)enc_mem));
   }

   /* 单测 5：AV1、InputFormat P010、NodeMask 2、运动估计精度 FULL_PIXEL。 */
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH, 0u, 0u, 0u);
   sink_reset();
   CHECK(enc_create_av1(&args) == E_INVALIDARG);
   CHECK(sink_contains("EncodeCodec=2"));
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH, 0u, 0u, 0u);
   args.InputFormat = DXGI_FORMAT_P010;
   sink_reset();
   CHECK(enc_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("InputFormat=104"));
   /* 枚举的"未定"取值：DXGI_FORMAT_UNKNOWN（0）按原样输入。 */
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH, 0u, 0u, 0u);
   args.InputFormat = DXGI_FORMAT_UNKNOWN;
   sink_reset();
   CHECK(enc_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("InputFormat=0"));
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH, 0u, 0u, 0u);
   args.NodeMask = 2u;
   sink_reset();
   CHECK(enc_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("NodeMask=2"));
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH, 0u, 0u, 0u);
   args.MaxMotionEstimationPrecision =
      D3D12DDI_VIDEO_ENCODER_MOTION_ESTIMATION_PRECISION_MODE_0080_FULL_PIXEL;
   sink_reset();
   CHECK(enc_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("MaxMotionEstimationPrecision=1"));
   /* QUARTER_PIXEL 收下。 */
   args.MaxMotionEstimationPrecision =
      D3D12DDI_VIDEO_ENCODER_MOTION_ESTIMATION_PRECISION_MODE_0080_QUARTER_PIXEL;
   CHECK(enc_create(&args) == S_OK);
   enc_destroy();

   case_close();

   /* 单测 6：两个编码开关都关，再各测"只关被测标准的开关、另一个开着"。 */
   g_h264_on = 0;
   g_hevc_on = 0;
   case_open();
   setup_video_table();
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH, 0u, 0u, 0u);
   sink_reset();
   CHECK(enc_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("VideoEncodeH264"));
   case_close();

   /* H.264 的开关关、HEVC 的开关开：建 H.264 的编码器与堆都拒绝，原因写
    * VideoEncodeH264（查的是该标准自己的开关，不是"至少一个开"）。 */
   g_h264_on = 0;
   g_hevc_on = 1;
   case_open();
   setup_video_table();
   args_h264(&args, &prof, &cfg,
             D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH, 0u, 0u, 0u);
   sink_reset();
   CHECK(enc_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("VideoEncodeH264"));
   {
      D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 hargs;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 hprof;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 hlvl;
      D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 hres;

      hres.Width = 1920u;
      hres.Height = 1080u;
      heap_args_h264(&hargs, &hprof, &hlvl,
                     D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                     D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41, &hres, 1u);
      sink_reset();
      CHECK(heap_create(&hargs) == E_INVALIDARG);
      CHECK(sink_contains("VideoEncodeH264"));
   }
   case_close();

   /* 反向：H.264 的开关开、HEVC 的开关关，建 HEVC 的编码器拒绝并写
    * VideoEncodeHevc。 */
   g_h264_on = 1;
   g_hevc_on = 0;
   case_open();
   setup_video_table();
   {
      D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 hprof;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 hcfg;

      args_hevc(&args, &hprof, &hcfg, 0u, 0u);
      sink_reset();
      CHECK(enc_create(&args) == E_INVALIDARG);
      CHECK(sink_contains("VideoEncodeHevc"));
   }
   case_close();
   g_h264_on = 1;
   g_hevc_on = 1;
}

/* ---- 7～9：编码器堆 --------------------------------------------------------- */

static void
case_encoder_heap(void)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 args;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lvl;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 hprof;
   D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 hlvl;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res[2];
   const struct d3d12_video_enc_heap *heap =
      (const struct d3d12_video_enc_heap *)heap_mem;
   const struct d3d12_video_enc_block *in;
   const struct d3d12_video_enc_block *poc2;
   const struct d3d12_video_enc_block *meta;
   const struct d3d12_video_enc_block *roi;
   struct d3d12_video_enc_recon_layout recon;
   struct d3d12_video_enc_roi_layout roi_lay;
   uint64_t face, total = 0;
   unsigned w, h;

   case_open();
   setup_video_table();

   /* 单测 7：H.264 HIGH、level 4.1、{1920×1080}。 */
   res[0].Width = 1920u;
   res[0].Height = 1080u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41, res, 1u);
   CHECK(video_table.pfnCalcPrivateVideoEncoderHeapSize(make_device(), &args) ==
         d3d12_video_enc_heap_private_size(D3D12_VIDEO_ENC_CODEC_H264));
   CHECK(d3d12_video_enc_heap_private_size(D3D12_VIDEO_ENC_CODEC_H264) <=
         ENC_HEAP_MEM_BYTES);
   CHECK(heap_create(&args) == S_OK);
   CHECK(d3d12_video_enc_heap_is_created(heap));
   CHECK(d3d12_video_enc_heap_codec(heap) == D3D12_VIDEO_ENC_CODEC_H264);
   CHECK(d3d12_video_enc_heap_profile(heap) ==
         (unsigned)D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH);
   CHECK(d3d12_video_enc_heap_level(heap) ==
         (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41);
   CHECK(d3d12_video_enc_heap_resolution_count(heap) == 1u);
   CHECK(d3d12_video_enc_heap_resolution(heap, 0u, &w, &h) && w == 1920u &&
         h == 1080u);
   CHECK(d3d12_video_enc_heap_max_resolution(heap, &w, &h) && w == 1920u &&
         h == 1080u);
   face = h264_face_bytes(1920u, 1080u);
   CHECK(d3d12_video_enc_recon_layout(D3D12_VIDEO_ENC_CODEC_H264,
                                      VENC_D3D12_H264_PROFILE_HIGH, 1920u,
                                      1080u, &recon) == 0);
   CHECK(d3d12_video_enc_heap_bytes(D3D12_VIDEO_ENC_CODEC_H264,
                                    VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                    &total) == 0);
   CHECK(d3d12_video_enc_roi_layout(D3D12_VIDEO_ENC_CODEC_H264, 1920u, 1080u,
                                    &roi_lay) == 0);
   /* 1920×1080 的 H.264 ROI 一槽：120×68 个宏块，基础块 65,280、QP 块 16,320，
    * 各按 4096 取整后一槽 81,920，两槽 163,840。 */
   CHECK(roi_lay.map_w == 120u && roi_lay.map_h == 68u);
   CHECK(roi_lay.base_bytes == 65280u && roi_lay.qp_bytes == 16320u);
   CHECK(roi_lay.base_offset == 0u && roi_lay.qp_offset == 65536u);
   CHECK(roi_lay.slot_bytes == 81920u);
   CHECK(total ==
         face * 3u +
            (uint64_t)D3D12_VIDEO_ENC_META_SLOTS *
               D3D12_VIDEO_ENC_META_SLOT_BYTES +
            recon.total_bytes +
            (uint64_t)D3D12_VIDEO_ENC_ROI_SLOTS * roi_lay.slot_bytes);
   in = d3d12_video_enc_heap_input_block(heap);
   poc2 = d3d12_video_enc_heap_poc2_block(heap);
   meta = d3d12_video_enc_heap_meta_block(heap);
   roi = d3d12_video_enc_heap_roi_block(heap);
   CHECK(in != NULL && poc2 != NULL && meta != NULL && roi != NULL);
   if (in != NULL && poc2 != NULL && meta != NULL && roi != NULL) {
      CHECK(in->requested_bytes == face);
      CHECK(poc2->requested_bytes == face * 2u);
      CHECK(meta->requested_bytes ==
            (uint64_t)D3D12_VIDEO_ENC_META_SLOTS *
                  D3D12_VIDEO_ENC_META_SLOT_BYTES +
               recon.total_bytes);
      CHECK(roi->requested_bytes ==
            (uint64_t)D3D12_VIDEO_ENC_ROI_SLOTS * roi_lay.slot_bytes);
      CHECK(in->requested_bytes + poc2->requested_bytes +
               meta->requested_bytes + roi->requested_bytes ==
            total);
      CHECK(in->allocated_bytes >= in->requested_bytes);
      CHECK(poc2->allocated_bytes >= poc2->requested_bytes);
      CHECK(in->h_heap.pDrvPrivate != NULL);
      CHECK(poc2->h_heap.pDrvPrivate != NULL);
      CHECK(in->cpu != NULL && poc2->cpu != NULL);
      CHECK(in->va32 != 0u && poc2->va32 != 0u && in->va32 != poc2->va32);
      CHECK(in->buffer != NULL && poc2->buffer != NULL);
      CHECK(roi->h_heap.pDrvPrivate != NULL && roi->cpu != NULL &&
            roi->va32 != 0u && roi->buffer != NULL);
   }
   /* 四样视图各来自一笔：四块各一次 32 位映射、各一个整块 VkBuffer、各一次
    * 映射（内嵌堆建时的映射）。 */
   CHECK(video_calls("video:map32") == 4);
   CHECK(memory_calls("buffer:create") == 4);
   CHECK(memory_calls("memory:map") == 4);

   sink_reset();
   heap_destroy();
   CHECK(!d3d12_video_enc_heap_is_created(heap));
   CHECK(sink_contains(" destroyed: codec 0"));
   CHECK(video_calls("video:unmap32") == 4);
   CHECK(memory_calls("buffer:destroy") == 4);
   CHECK(memory_calls("memory:free") == 4);

   /* 单测 8：HEVC。两项清单 {1280×720, 1920×1080} 拒绝（本驱动不报分辨率重配置，
    * 堆只收一项）；单项 {1920×1080} 建输入副本面与元数据暂存两块。 */
   res[0].Width = 1280u;
   res[0].Height = 720u;
   res[1].Width = 1920u;
   res[1].Height = 1080u;
   heap_args_hevc(&args, &hprof, &hlvl, res, 2u);
   sink_reset();
   CHECK(heap_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("ResolutionsListCount=2"));
   CHECK(sink_contains("RESOLUTION_RECONFIGURATION_AVAILABLE"));
   CHECK(!d3d12_video_enc_heap_is_created(heap));
   heap_args_hevc(&args, &hprof, &hlvl, &res[1], 1u);
   CHECK(heap_create(&args) == S_OK);
   CHECK(d3d12_video_enc_heap_is_created(heap));
   CHECK(d3d12_video_enc_heap_resolution_count(heap) == 1u);
   CHECK(d3d12_video_enc_heap_max_resolution(heap, &w, &h) && w == 1920u &&
         h == 1080u);
   face = hevc_face_bytes(1920u, 1080u);
   CHECK(d3d12_video_enc_recon_layout(D3D12_VIDEO_ENC_CODEC_HEVC,
                                      VENC_D3D12_HEVC_PROFILE_MAIN, 1920u,
                                      1080u, &recon) == 0);
   CHECK(d3d12_video_enc_heap_bytes(D3D12_VIDEO_ENC_CODEC_HEVC,
                                    VENC_D3D12_HEVC_PROFILE_MAIN, 1920u, 1080u,
                                    &total) == 0);
   CHECK(d3d12_video_enc_roi_layout(D3D12_VIDEO_ENC_CODEC_HEVC, 1920u, 1080u,
                                    &roi_lay) == 0);
   /* HEVC 1920×1080 的 ROI 一槽：30×17 个 CTU，基础块 32,640、QP 块 130,560，
    * 各按 4096 取整后一槽 163,840。 */
   CHECK(roi_lay.map_w == 120u && roi_lay.map_h == 68u);
   CHECK(roi_lay.base_bytes == 32640u && roi_lay.qp_bytes == 130560u);
   CHECK(roi_lay.slot_bytes == 163840u);
   CHECK(total ==
         face +
            (uint64_t)D3D12_VIDEO_ENC_META_SLOTS *
               D3D12_VIDEO_ENC_META_SLOT_BYTES +
            recon.total_bytes +
            (uint64_t)D3D12_VIDEO_ENC_ROI_SLOTS * roi_lay.slot_bytes);
   in = d3d12_video_enc_heap_input_block(heap);
   poc2 = d3d12_video_enc_heap_poc2_block(heap);
   meta = d3d12_video_enc_heap_meta_block(heap);
   roi = d3d12_video_enc_heap_roi_block(heap);
   CHECK(in != NULL && in->requested_bytes == face);
   CHECK(poc2 != NULL && poc2->h_heap.pDrvPrivate == NULL && poc2->cpu == NULL);
   CHECK(meta != NULL && in != NULL && roi != NULL &&
         in->requested_bytes + meta->requested_bytes + roi->requested_bytes ==
            total);
   CHECK(roi != NULL && roi->requested_bytes ==
            (uint64_t)D3D12_VIDEO_ENC_ROI_SLOTS * roi_lay.slot_bytes);
   heap_destroy();

   /* 单测 9：分辨率 4098×2304、空清单、level 6.1（H.264 枚举 18）。 */
   res[0].Width = 4098u;
   res[0].Height = 2304u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41, res, 1u);
   sink_reset();
   CHECK(heap_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("resolution=4098x2304"));
   CHECK(!d3d12_video_enc_heap_is_created(heap));

   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41, res, 0u);
   CHECK(heap_create(&args) == E_INVALIDARG);

   res[0].Width = 1920u;
   res[0].Height = 1080u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_61, res, 1u);
   sink_reset();
   CHECK(heap_create(&args) == E_INVALIDARG);
   CHECK(sink_contains("level=18"));

   /* 参数为空的大小入口回一份存储，不写日志。 */
   CHECK(video_table.pfnCalcPrivateVideoEncoderHeapSize(make_device(), NULL) ==
         d3d12_video_enc_heap_private_size(D3D12_VIDEO_ENC_CODEC_HEVC));

   case_close();
}

/* ---- 堆描述：第 39 类与建堆成对核对 ----------------------------------------- */

/* 同一份建堆参数先查第 39 类 ENCODER_HEAP_SIZE，再建堆。两处经同一核对函数，
 * 结论必须一致：第 39 类答支持时建堆成功，且堆的三块请求字节数之和等于第 39 类
 * 答的 L0 容量；答不支持时建堆回 E_INVALIDARG。第 39 类不改 HeapDesc（入参）。
 * 建成的堆随即拆掉。回第 39 类的 IsSupported，*l0 写它的 MemoryPoolL0Size。 */
static int
heap_pair(const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *a, UINT64 *l0)
{
   D3D12DDICAPS_VIDEO_ENCODER_HEAP_SIZE_DATA_0080_2 q;
   D3D12DDIARG_VIDEO_GETCAPS_0020 caps;
   const struct d3d12_video_enc_heap *heap =
      (const struct d3d12_video_enc_heap *)heap_mem;
   HRESULT hr;

   memset(&q, 0, sizeof(q));
   q.HeapDesc = *a;
   q.IsSupported = 7;
   q.MemoryPoolL0Size = 0xCDCDu;
   q.MemoryPoolL1Size = 0xCDCDu;
   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_VIDEO_0080_ENCODER_HEAP_SIZE;
   caps.pData = &q;
   caps.DataSize = (UINT)sizeof(q);
   CHECK(video_table.pfnGetCaps(make_device(), &caps) == S_OK);
   CHECK(q.HeapDesc.NodeMask == a->NodeMask);
   CHECK(q.HeapDesc.Flags == a->Flags);
   CHECK(q.HeapDesc.EncodeCodec == a->EncodeCodec);
   CHECK(q.HeapDesc.EncodeProfile.DataSize == a->EncodeProfile.DataSize);
   CHECK(q.HeapDesc.EncodeProfile.pH264Profile ==
         a->EncodeProfile.pH264Profile);
   CHECK(q.HeapDesc.EncodeLevel.DataSize == a->EncodeLevel.DataSize);
   CHECK(q.HeapDesc.EncodeLevel.pH264LevelSetting ==
         a->EncodeLevel.pH264LevelSetting);
   CHECK(q.HeapDesc.ResolutionsListCount == a->ResolutionsListCount);
   CHECK(q.HeapDesc.pResolutionList == a->pResolutionList);
   CHECK(q.IsSupported == TRUE || q.IsSupported == FALSE);
   CHECK(q.MemoryPoolL1Size == 0u);
   if (!q.IsSupported)
      CHECK(q.MemoryPoolL0Size == 0u);

   hr = heap_create(a);
   CHECK(q.IsSupported ? hr == S_OK : hr == E_INVALIDARG);
   if (hr == S_OK) {
      const struct d3d12_video_enc_block *in =
         d3d12_video_enc_heap_input_block(heap);
      const struct d3d12_video_enc_block *poc2 =
         d3d12_video_enc_heap_poc2_block(heap);
      const struct d3d12_video_enc_block *meta =
         d3d12_video_enc_heap_meta_block(heap);
      const struct d3d12_video_enc_block *roi =
         d3d12_video_enc_heap_roi_block(heap);

      CHECK(in != NULL && poc2 != NULL && meta != NULL && roi != NULL);
      if (in != NULL && poc2 != NULL && meta != NULL && roi != NULL)
         CHECK(in->requested_bytes + poc2->requested_bytes +
                  meta->requested_bytes + roi->requested_bytes ==
               q.MemoryPoolL0Size);
      heap_destroy();
   }
   *l0 = q.MemoryPoolL0Size;
   return q.IsSupported == TRUE;
}

/* 堆描述的四组输入，每组第 39 类与建堆成对核对：
 *  - 开发板实测：H.264 MAIN、级别枚举 14（5.0）、{320×240}、Flags 0，容量 774144
 *    （757760 加 ROI 配置块的两槽 2 × 8192）；同一描述 Flags=1 时两处都拒绝（WDK 头的
 *    堆标志只有 NONE）。
 *  - 多项清单 {4096×64, 64×2304}（H.264 MAIN、5.2）：本驱动不报分辨率重配置，两处
 *    都拒绝；两项单独时都支持，容量 1794048 与 2994176（1794048 = 1769472 + 2 ×
 *    12288，2994176 = 2969600 + 2 × 12288；与按本驱动堆容量公式算的脚本输出相同；
 *    按面积最大一项配容量会少配给 64×2304 一项）。
 *  - H.264 MAIN 4096×2304：级别 1.0 两处都拒绝，原因行写出最低级别 15（5.1）；5.1 与
 *    5.2 支持。帧率不参与堆的核对，所以最低是 5.1，不是 30 帧/秒时的 5.2。
 *  - HEVC MAIN 4096×2304（9437184 个样本超过 5.2 的 MaxLumaPs 8912896）：5.2 两处都
 *    拒绝，原因行写出最低级别枚举 10（6）；6 支持。 */
static void
case_encoder_heap_desc(void)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 args;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lvl;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 hprof;
   D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 hlvl;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res[2];
   UINT64 l0 = 0;

   d3d12_video_caps_set_test_implemented(-1, -1, 1);
   case_open();
   setup_video_table();

   /* 开发板实测的堆，及其 Flags=1 的变体。 */
   res[0].Width = 320u;
   res[0].Height = 240u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_MAIN,
                  (D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080)14, res, 1u);
   CHECK(heap_pair(&args, &l0) && l0 == 774144u);
   args.Flags = (D3D12DDI_VIDEO_ENCODER_HEAP_FLAGS_0080)1;
   sink_reset();
   CHECK(!heap_pair(&args, &l0));
   CHECK(sink_contains("Type=39: encode query not supported (flags) "
                       "HeapDesc.Flags=0x1"));
   CHECK(sink_contains("pfnCreateVideoEncoderHeap: invalid argument: Flags=1"));
   args.Flags = D3D12DDI_VIDEO_ENCODER_HEAP_FLAG_NONE_0080;
   CHECK(heap_pair(&args, &l0) && l0 == 774144u);

   /* 多项清单。 */
   res[0].Width = 4096u;
   res[0].Height = 64u;
   res[1].Width = 64u;
   res[1].Height = 2304u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_MAIN,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_52, res, 2u);
   sink_reset();
   CHECK(!heap_pair(&args, &l0));
   CHECK(sink_contains("(resolution-count) ResolutionsListCount=2"));
   CHECK(sink_contains("invalid argument: ResolutionsListCount=2"));
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_MAIN,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_52, &res[0], 1u);
   CHECK(heap_pair(&args, &l0) && l0 == 1794048u);
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_MAIN,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_52, &res[1], 1u);
   CHECK(heap_pair(&args, &l0) && l0 == 2994176u);

   /* H.264 4096×2304 的级别。 */
   res[0].Width = 4096u;
   res[0].Height = 2304u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_MAIN,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_1, res, 1u);
   sink_reset();
   CHECK(!heap_pair(&args, &l0));
   CHECK(sink_contains("(level-for-resolution) Codec=0 Level=0 4096x2304, "
                       "the frame size needs level 15 or higher"));
   CHECK(sink_contains("invalid argument: EncodeLevel=0, Codec=0, "
                       "resolution=4096x2304: the frame size needs level 15"));
   /* 原因行写明帧率与码率只由综合查询核对，建堆与录制不核。 */
   CHECK(sink_contains("(frame rate and bit rate are checked only by the "
                       "support query, Type 41 and 45, not by heap creation "
                       "or EncodeFrame)"));
   lvl = D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_51;
   CHECK(heap_pair(&args, &l0) && l0 != 0u);
   lvl = D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_52;
   CHECK(heap_pair(&args, &l0) && l0 != 0u);

   /* HEVC 4096×2304 的级别。 */
   heap_args_hevc(&args, &hprof, &hlvl, res, 1u);
   hlvl.Level = D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_52;
   sink_reset();
   CHECK(!heap_pair(&args, &l0));
   CHECK(sink_contains("(level-for-resolution) Codec=1 Level=9 4096x2304, "
                       "the frame size needs level 10 or higher"));
   hlvl.Level = D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_6;
   CHECK(heap_pair(&args, &l0) && l0 != 0u);

   case_close();
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
}

/* ---- 10：重建帧一片的四块 --------------------------------------------------- */

static void
case_recon_layout(void)
{
   struct d3d12_video_enc_recon_layout lay;
   struct VENC_H264_LAYOUT h264;
   struct VENC_H265_LAYOUT h265;
   uint64_t total, h264_1080;

   CHECK(d3d12_video_enc_recon_layout(D3D12_VIDEO_ENC_CODEC_H264,
                                      VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                      &lay) == 0);
   CHECK(venc_h264_layout(1920u, 1080u, VENC_H264_PROFILE_HIGH,
                          1920u /* 16 的倍数，与布局的取法相同 */,
                          &h264, NULL) == VENC_H264_LAYOUT_OK);
   CHECK(lay.fbc_header_offset == 0u);
   CHECK(lay.fbc_body_offset == h264.FbcHdrSize);
   CHECK(lay.thumbnail_offset % D3D12_VIDEO_ENC_RECON_ALIGN == 0u);
   CHECK(lay.colocated_mv_offset % D3D12_VIDEO_ENC_RECON_ALIGN == 0u);
   CHECK(lay.colocated_mv_bytes == 0u);
   CHECK(lay.total_bytes % D3D12_VIDEO_ENC_RECON_ALIGN == 0u);
   total = recon_total(h264.FbcHdrSize, h264.FbcBdySize, h264.ThumbSize, 0u);
   CHECK(lay.total_bytes == total);
   CHECK(lay.total_bytes >= h264.RecnSize + h264.ThumbSize);
   h264_1080 = lay.total_bytes;

   CHECK(d3d12_video_enc_recon_layout(D3D12_VIDEO_ENC_CODEC_HEVC,
                                      VENC_D3D12_HEVC_PROFILE_MAIN, 1920u, 1080u,
                                      &lay) == 0);
   CHECK(venc_h265_layout(1920u, 1080u, VENC_H265_PROFILE_MAIN,
                          1920u, &h265, NULL) == VENC_H265_LAYOUT_OK);
   CHECK(lay.fbc_body_offset == h265.FbcHdrSize);
   CHECK(lay.colocated_mv_bytes == h265.CmvSize);
   CHECK(lay.total_bytes == recon_total(h265.FbcHdrSize, h265.FbcBdySize,
                                        h265.ThumbSize, h265.CmvSize));
   /* 同一 1920×1080：HEVC 的一片含同位运动矢量，严格大于 H.264 的一片。 */
   CHECK(h264_1080 < lay.total_bytes);
   {
      uint64_t hevc_1080 = lay.total_bytes;

      CHECK(d3d12_video_enc_recon_layout(D3D12_VIDEO_ENC_CODEC_HEVC,
                                         VENC_D3D12_HEVC_PROFILE_MAIN, 4096u,
                                         2304u, &lay) == 0);
      CHECK(venc_h265_layout(4096u, 2304u, VENC_H265_PROFILE_MAIN,
                             4096u, &h265, NULL) == VENC_H265_LAYOUT_OK);
      CHECK(lay.total_bytes == recon_total(h265.FbcHdrSize, h265.FbcBdySize,
                                           h265.ThumbSize, h265.CmvSize));
      CHECK(lay.total_bytes > hevc_1080);
   }
}

/* ---- 11：元数据的字段偏移 --------------------------------------------------- */

static void
case_metadata_layout(void)
{
   CHECK(offsetof(struct d3d12_video_enc_metadata, EncodeErrorFlags) == 0u);
   CHECK(offsetof(struct d3d12_video_enc_metadata, AverageQP) == 8u);
   CHECK(offsetof(struct d3d12_video_enc_metadata, EncodedBitstreamWrittenBytesCount)
            == 56u);
   CHECK(offsetof(struct d3d12_video_enc_metadata, WrittenSubregionsCount) == 64u);
   CHECK(offsetof(struct d3d12_video_enc_metadata, SubregionSize) == 72u);
   CHECK(offsetof(struct d3d12_video_enc_metadata, SubregionStartOffset) == 80u);
   CHECK(offsetof(struct d3d12_video_enc_metadata, SubregionHeaderSize) == 88u);
   CHECK(offsetof(struct d3d12_video_enc_metadata, Verdict) == 96u);
   CHECK(offsetof(struct d3d12_video_enc_metadata, UserSeq) % 8u == 0u);
   CHECK(sizeof(struct d3d12_video_enc_metadata) % 8u == 0u);
   CHECK(sizeof(struct d3d12_video_enc_metadata) >= 96u);
}

/* ---- 12：第二块建失败 ------------------------------------------------------- */

static void
case_second_block_failure(void)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 args;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lvl;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
   const struct d3d12_video_enc_heap *heap =
      (const struct d3d12_video_enc_heap *)heap_mem;
   struct d3d12_device_live_counts before, after;
   HRESULT hr;

   case_open();
   setup_video_table();
   res.Width = 1920u;
   res.Height = 1080u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41, &res, 1u);

   /* 第 2 次 32 位映射失败：第二块（POC 类型 2 暂存）无法创建。 */
   d3d12_fake_backend_fail_video_map32(2, E_OUTOFMEMORY);
   d3d12_device_live_objects(&dev_mem, &before);
   sink_reset();
   hr = heap_create(&args);
   CHECK(hr == E_OUTOFMEMORY);
   CHECK(sink_contains("POC type 2 staging"));
   CHECK(!d3d12_video_enc_heap_is_created(heap));
   d3d12_device_live_objects(&dev_mem, &after);
   CHECK(after.allocations == before.allocations);
   /* 第一块已建全、第二块停在校验地址之后：两块的内嵌堆各导入与释放一次，
    * 只有第一块建了 VkBuffer 并映射过 32 位地址。 */
   CHECK(video_calls("video:map32") == 2);
   CHECK(video_calls("video:unmap32") == 1);
   CHECK(memory_calls("buffer:create") == 1);
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 2);

   d3d12_fake_backend_fail_video_map32(0, 0);
   case_close();
}

/* ---- 12b：第四块（ROI 配置块）的大小与建堆失败 --------------------------------- */

/* 三份堆描述下 ROI 一块的大小（两槽）与第 39 类容量的口径。按基础块与 QP 块各
 * 按 4096 取整之后相加：H.264 1920×1080 一槽 81,920；HEVC 1280×720 一槽 77,824；
 * HEVC 4096×2304 一槽 737,280。 */
static void
case_encoder_heap_roi(void)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 args;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lvl;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 hprof;
   D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 hlvl;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
   const struct d3d12_video_enc_heap *heap =
      (const struct d3d12_video_enc_heap *)heap_mem;
   const struct d3d12_video_enc_block *roi;
   struct d3d12_video_enc_roi_layout lay;
   uint64_t bytes = 0;
   UINT64 l0 = 0;

   case_open();
   setup_video_table();

   /* H.264 1920×1080：一槽 81,920，两槽 163,840。 */
   res.Width = 1920u;
   res.Height = 1080u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41, &res, 1u);
   CHECK(heap_pair(&args, &l0));
   CHECK(d3d12_video_enc_heap_bytes(D3D12_VIDEO_ENC_CODEC_H264,
                                    VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                    &bytes) == 0);
   CHECK(l0 == bytes);
   CHECK(heap_create(&args) == S_OK);
   roi = d3d12_video_enc_heap_roi_block(heap);
   CHECK(roi != NULL && roi->requested_bytes == 163840u);
   CHECK(d3d12_video_enc_heap_roi_layout(heap, &lay));
   CHECK(lay.slot_bytes == 81920u && lay.map_w == 120u && lay.map_h == 68u);
   heap_destroy();

   /* HEVC 1280×720：一槽 77,824，两槽 155,648。 */
   res.Width = 1280u;
   res.Height = 720u;
   heap_args_hevc(&args, &hprof, &hlvl, &res, 1u);
   CHECK(heap_pair(&args, &l0));
   CHECK(d3d12_video_enc_heap_bytes(D3D12_VIDEO_ENC_CODEC_HEVC,
                                    VENC_D3D12_HEVC_PROFILE_MAIN, 1280u, 720u,
                                    &bytes) == 0);
   CHECK(l0 == bytes);
   CHECK(heap_create(&args) == S_OK);
   roi = d3d12_video_enc_heap_roi_block(heap);
   CHECK(roi != NULL && roi->requested_bytes == 155648u);
   CHECK(d3d12_video_enc_heap_roi_layout(heap, &lay));
   CHECK(lay.slot_bytes == 77824u && lay.map_w == 80u && lay.map_h == 45u);
   heap_destroy();

   /* HEVC 4096×2304：一槽 737,280，两槽 1,474,560。 */
   res.Width = 4096u;
   res.Height = 2304u;
   hlvl.Level = D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_6;
   CHECK(heap_pair(&args, &l0));
   CHECK(d3d12_video_enc_heap_bytes(D3D12_VIDEO_ENC_CODEC_HEVC,
                                    VENC_D3D12_HEVC_PROFILE_MAIN, 4096u, 2304u,
                                    &bytes) == 0);
   CHECK(l0 == bytes);
   CHECK(heap_create(&args) == S_OK);
   roi = d3d12_video_enc_heap_roi_block(heap);
   CHECK(roi != NULL && roi->requested_bytes == 1474560u);
   CHECK(d3d12_video_enc_heap_roi_layout(heap, &lay));
   CHECK(lay.slot_bytes == 737280u && lay.map_w == 256u && lay.map_h == 144u);
   heap_destroy();

   case_close();
}

/* 第四块（ROI 配置块）无法创建：前三块按相反次序拆掉、容量视图复原、返回失败并写
 * 原因。H.264 的四块依次是副本面、POC 类型 2 暂存、元数据暂存与 ROI 配置块，
 * 第 4 次 32 位映射失败即第四块停在取地址之后。 */
static void
case_fourth_block_failure(void)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 args;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
   D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 lvl;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;
   const struct d3d12_video_enc_heap *heap =
      (const struct d3d12_video_enc_heap *)heap_mem;
   struct d3d12_device_live_counts before, after;
   HRESULT hr;

   case_open();
   setup_video_table();
   res.Width = 1920u;
   res.Height = 1080u;
   heap_args_h264(&args, &prof, &lvl,
                  D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                  D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41, &res, 1u);

   d3d12_fake_backend_fail_video_map32(4, E_OUTOFMEMORY);
   d3d12_device_live_objects(&dev_mem, &before);
   sink_reset();
   hr = heap_create(&args);
   CHECK(hr == E_OUTOFMEMORY);
   CHECK(sink_contains("ROI configuration"));
   CHECK(!d3d12_video_enc_heap_is_created(heap));
   d3d12_device_live_objects(&dev_mem, &after);
   CHECK(after.allocations == before.allocations);
   /* 前三块已建全（各一个 VkBuffer、各一次映射），第四块的映射失败；四块的内嵌
    * 堆各导入与释放一次，三块各解一次 32 位映射、各拆一个 VkBuffer。 */
   CHECK(video_calls("video:map32") == 4);
   CHECK(video_calls("video:unmap32") == 3);
   CHECK(memory_calls("buffer:create") == 3);
   CHECK(memory_calls("buffer:destroy") == 3);
   CHECK(memory_calls("memory:free") == 4);

   d3d12_fake_backend_fail_video_map32(0, 0);
   case_close();
}

/* ---- 编码一帧的录制 -------------------------------------------------------- */

/* 录制一帧要设备核心表（池、录制器、列表、资源）、编码列表表与设备视频表。编码
 * 列表表由运行时的填表入口装（与运行时同一条路），设备视频表与建对象的用例同一
 * 写法。资源与列表各用一块静态内存，下标见下面五个。 */
#define FRAME_RES_INPUT 0u
#define FRAME_RES_RECON 1u
#define FRAME_RES_REF 2u
#define FRAME_RES_BITSTREAM 3u
#define FRAME_RES_METADATA 4u
#define FRAME_RES_METADATA_READABLE 5u
#define FRAME_RES_COUNT 6u

#define FRAME_HEAP_BYTES 4096u
#define FRAME_RES_BYTES 1024u
#define FRAME_BITSTREAM_BYTES 1048576ull
#define FRAME_METADATA_BYTES 65536ull
/* 解析目标缓冲的字节数：96 字节的可读布局之外留出余量，够放一条放不下的用例
 * （宽度 64）。 */
#define FRAME_METADATA_READABLE_BYTES 4096ull
#define FRAME_TABLE_HANDLE_3D ((void *)0xA11CE5u)
#define FRAME_TABLE_HANDLE_ENCODE ((void *)0xA11CE40u)

static D3D12DDI_DEVICE_FUNCS_CORE_0109 frame_core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 frame_cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 frame_queue_table;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 frame_encode_table;

static _Alignas(16) unsigned char frame_pool_mem[1024];
static _Alignas(16) unsigned char frame_recorder_mem[256];
static _Alignas(16) unsigned char frame_list_mem[4096];
static _Alignas(16) unsigned char frame_heap_mem[FRAME_RES_COUNT][FRAME_HEAP_BYTES];
static _Alignas(16) unsigned char frame_res_mem[FRAME_RES_COUNT][FRAME_RES_BYTES];

static const D3D12DDI_CLEAR_VALUES frame_clear_values = {
   .Format = DXGI_FORMAT_NV12,
   .Color = { 0.0f, 0.0f, 0.0f, 0.0f },
};

/* 视频纹理的公共层布局：算建堆的字节数用。 */
static struct d3d12_video_res_layout frame_tex_layout;

static struct d3d12_device_backend frame_backend;

/* 打开适配器、按运行时的填表入口填命令列表表与编码列表表、建设备，再装设备核心
 * 与视频两张表。 */
static void
frame_open(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HRTTABLE hrt;
   struct d3d12_ddi_tables tables;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }

   memset(&frame_cl_table, 0, sizeof(frame_cl_table));
   memset(&frame_encode_table, 0, sizeof(frame_encode_table));
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = FRAME_TABLE_HANDLE_3D;
   CHECK(SUCCEEDED(rt.funcs.pfnFillDDITable(
      open_args.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &frame_cl_table,
      sizeof(frame_cl_table), 0, hrt)));
   hrt.handle = FRAME_TABLE_HANDLE_ENCODE;
   CHECK(SUCCEEDED(rt.funcs.pfnFillDDITable(
      open_args.hAdapter, D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE,
      &frame_encode_table, sizeof(frame_encode_table), 0, hrt)));

   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(SUCCEEDED(d3d12_device_create(open_args.hAdapter, &args)));

   memset(&frame_core_table, 0, sizeof(frame_core_table));
   memset(&frame_queue_table, 0, sizeof(frame_queue_table));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &frame_core_table;
   tables.command_list = &frame_cl_table;
   tables.command_queue = &frame_queue_table;
   d3d12_ddi_area_memory(&tables);
   d3d12_ddi_area_command_lists(&tables);
   d3d12_ddi_area_queues(&tables);

   d3d12_ddi_stubs_video_device(&video_table);
   memset(&tables, 0, sizeof(tables));
   tables.video_device = &video_table;
   d3d12_ddi_area_video(&tables);

   /* 视频纹理的查询、建立与子资源按建图像参数回答。 */
   frame_backend = *d3d12_fake_backend_table();
   d3d12_fake_backend_video_images(&frame_backend);
   dev_mem.backend = &frame_backend;
}

static void
frame_close(void)
{
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_device_destroy(make_device());
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

static uint64_t
align64k(uint64_t bytes)
{
   return (bytes + 65535u) / 65536u * 65536u;
}

static D3D12DDIARG_CREATERESOURCE_0109
frame_texture_desc(DXGI_FORMAT format, unsigned width, unsigned height,
                   D3D12DDI_RESOURCE_FLAGS_0003 flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

static D3D12DDIARG_CREATERESOURCE_0109
frame_buffer_desc(UINT64 width)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = width;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

/* 建一块堆与一个资源（提交资源），堆与资源的内存按 index 取静态块。 */
static HRESULT
frame_create_resource(unsigned index, D3D12DDI_HEAP_FLAGS heap_flags,
                      uint64_t heap_bytes,
                      const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   if (index >= FRAME_RES_COUNT || desc == NULL)
      return E_INVALIDARG;
   memset(frame_heap_mem[index], 0, sizeof(frame_heap_mem[index]));
   memset(frame_res_mem[index], 0, sizeof(frame_res_mem[index]));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = heap_bytes;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = heap_flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = frame_heap_mem[index];
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   hRTHeap.handle = (void *)(uintptr_t)(0x40000700u + index);
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = frame_res_mem[index];
   return frame_core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, desc, &frame_clear_values,
      session, hResource);
}

static void
frame_destroy_resource(unsigned index)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = frame_heap_mem[index];
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = frame_res_mem[index];
   frame_core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 建一张视频纹理：布局按同一份函数算（读出编码只供参考资源的重建帧区），堆按
 * 布局的总大小取 64 KiB 的倍数。 */
static HRESULT
frame_create_texture(unsigned index, unsigned width, unsigned height,
                     D3D12DDI_RESOURCE_FLAGS_0003 flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned kind = ((uint64_t)flags &
                    (uint64_t)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) !=
                      0u
                      ? D3D12_VIDEO_RES_KIND_ENCODE_REF
                      : D3D12_VIDEO_RES_KIND_PLAIN;

   if (!d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, width, height, 1, kind,
                                    &frame_tex_layout))
      return E_FAIL;
   desc = frame_texture_desc(DXGI_FORMAT_NV12, width, height, flags);
   return frame_create_resource(index, D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                                align64k(frame_tex_layout.total_size), &desc);
}

static HRESULT
frame_create_buffer(unsigned index, UINT64 width)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = frame_buffer_desc(width);

   return frame_create_resource(index, D3D12DDI_HEAP_FLAG_BUFFERS, width, &desc);
}

static HRESULT
frame_create_buffer_readback(unsigned index, UINT64 width)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = frame_buffer_desc(width);
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(frame_heap_mem[index], 0, sizeof(frame_heap_mem[index]));
   memset(frame_res_mem[index], 0, sizeof(frame_res_mem[index]));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = width;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = frame_heap_mem[index];
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   hRTHeap.handle = (void *)(uintptr_t)(0x40000700u + index);
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = frame_res_mem[index];
   return frame_core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &desc, &frame_clear_values,
      session, hResource);
}

/* 建池、录制器（编码队列）与一张编码列表，复位进入录制态。 */
static void
frame_begin_list(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(frame_pool_mem, 0, sizeof(frame_pool_mem));
   memset(frame_recorder_mem, 0, sizeof(frame_recorder_mem));
   memset(frame_list_mem, 0, sizeof(frame_list_mem));
   memset(&pool_args, 0, sizeof(pool_args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = frame_pool_mem;
   CHECK(frame_core_table.pfnCreateCommandPool(make_device(), &pool_args,
                                               hPool) == S_OK);

   memset(&recorder_args, 0, sizeof(recorder_args));
   recorder_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = frame_recorder_mem;
   CHECK(frame_core_table.pfnCreateCommandRecorder(make_device(), &recorder_args,
                                                   hRecorder) == S_OK);
   frame_core_table.pfnCommandRecorderSetCommandPoolAsTarget(
      make_device(), hRecorder, hPool);

   memset(&list_args, 0, sizeof(list_args));
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   CHECK(frame_core_table.pfnCreateCommandList(make_device(), &list_args, hList,
                                               hRTList) == S_OK);

   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder.pDrvPrivate = frame_recorder_mem;
   frame_encode_table.pfnResetCommandList(hList, &reset_args);
}

/* 关闭并重新开始录制：上一次置了列表错误时也要经已关闭态才能复位（转换表）。 */
static void
frame_restart_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;
   frame_encode_table.pfnCloseCommandList(hList);
   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder.pDrvPrivate = frame_recorder_mem;
   frame_encode_table.pfnResetCommandList(hList, &reset_args);
}

static void
frame_end_list(void)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;
   frame_core_table.pfnDestroyCommandList(make_device(), hList);
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = frame_recorder_mem;
   frame_core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = frame_pool_mem;
   frame_core_table.pfnDestroyCommandPool(make_device(), hPool);
}

/* 一帧编码的入参：各结构与指针由本结构持有，apply 时串进 in/out。 */
struct frame_inputs {
   unsigned codec;
   D3D12DDI_HRESOURCE input;
   D3D12DDI_HRESOURCE recon;
   D3D12DDI_HRESOURCE ref;
   D3D12DDI_HRESOURCE bitstream;
   D3D12DDI_HRESOURCE metadata;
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
      D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080 h264[2];
      D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_HEVC_0082_0 hevc[2];
   } descriptors;
   UINT list0[2];
   UINT ref_subresources[2];
   D3D12DDI_HRESOURCE ref_textures[2];
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 in;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 out;
};

/* 把各部分串进 in/out。码流 Offset 32、元数据 Offset 0、输入子资源 0 是单测的
 * 缺省；要换的用例在 apply 之后改 in/out。 */
static void
frame_inputs_apply(struct frame_inputs *f)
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

/* mesa 的 H.264 IDR 帧（单测第 1 行）：HIGH、GOP POC 类型 2、两个长度位 4 与 5
 * （[MF] reference_frames_tracker_h264.cpp 的缺省）、idr_pic_id 0、CQP 30
 * （d3d12_video_enc_h264.cpp 的缺省码率参数）、1920×1080。 */
static void
frame_inputs_h264_idr(struct frame_inputs *f)
{
   memset(f, 0, sizeof(*f));
   f->codec = D3D12_VIDEO_ENC_CODEC_H264;
   f->gop.h264.GOPLength = 60u;
   f->gop.h264.PPicturePeriod = 1u;
   f->gop.h264.pic_order_cnt_type = 2u;
   f->gop.h264.log2_max_frame_num_minus4 = 4u;
   f->gop.h264.log2_max_pic_order_cnt_lsb_minus4 = 5u;

   f->rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
   f->cqp.ConstantQP_FullIntracodedFrame = 30u;
   f->cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = 30u;
   f->cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = 30u;
   f->rc.ConfigParams.DataSize = sizeof(f->cqp);
   f->rc.ConfigParams.pConfiguration_CQP = &f->cqp;
   f->rc.TargetFrameRate.Numerator = 30u;
   f->rc.TargetFrameRate.Denominator = 1u;

   f->seq.IntraRefreshConfig.Mode =
      D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   f->seq.PictureTargetResolution.Width = 1920u;
   f->seq.PictureTargetResolution.Height = 1080u;
   f->seq.SelectedLayoutMode =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;

   f->codec_data.h264.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_IDR_FRAME;
   f->codec_data.h264.pic_parameter_set_id = 0u;
   f->codec_data.h264.idr_pic_id = 0u;
   f->codec_data.h264.PictureOrderCountNumber = 0u;
   f->codec_data.h264.FrameDecodingOrderNumber = 0u;
   f->codec_data.h264.TemporalLayerIndex = 0u;
   f->pic.Flags =
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE;
}

/* HEVC 的 IDR 帧：GOP 60/1、CQP 30、1920×1080。 */
static void
frame_inputs_hevc_idr(struct frame_inputs *f)
{
   memset(f, 0, sizeof(*f));
   f->codec = D3D12_VIDEO_ENC_CODEC_HEVC;
   f->gop.hevc.GOPLength = 60u;
   f->gop.hevc.PPicturePeriod = 1u;
   f->gop.hevc.log2_max_pic_order_cnt_lsb_minus4 = 5u;
   f->rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
   f->cqp.ConstantQP_FullIntracodedFrame = 30u;
   f->cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = 30u;
   f->cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = 30u;
   f->rc.ConfigParams.DataSize = sizeof(f->cqp);
   f->rc.ConfigParams.pConfiguration_CQP = &f->cqp;
   f->rc.TargetFrameRate.Numerator = 30u;
   f->rc.TargetFrameRate.Denominator = 1u;
   f->seq.IntraRefreshConfig.Mode =
      D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;
   f->seq.PictureTargetResolution.Width = 1920u;
   f->seq.PictureTargetResolution.Height = 1080u;
   f->seq.SelectedLayoutMode =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;
   f->codec_data.hevc.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_IDR_FRAME;
   f->codec_data.hevc.slice_pic_parameter_set_id = 0u;
   f->codec_data.hevc.PictureOrderCountNumber = 0u;
   f->codec_data.hevc.TemporalLayerIndex = 0u;
   f->pic.Flags =
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE;
}

/* H.264 的 P 帧：解码顺序 1、POC 2、列表 0 一项、描述符一项指向 DPB 第 0 张。 */
static void
frame_inputs_h264_p(struct frame_inputs *f)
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

/* 上游前端一次会话的 GOP 与 CQP。取值由上游 MFT 源码推出：GOP 30/1、POC 类型 2、
 * 两个长度位 4 与 5；首帧 IDR 时码率状态里只有帧内 QP 有值，P 与 B 的 QP 是 0。 */
static void
frame_inputs_h264_upstream_sequence(struct frame_inputs *f)
{
   f->gop.h264.GOPLength = 30u;
   f->gop.h264.PPicturePeriod = 1u;
   f->gop.h264.pic_order_cnt_type = 2u;
   f->gop.h264.log2_max_frame_num_minus4 = 4u;
   f->gop.h264.log2_max_pic_order_cnt_lsb_minus4 = 5u;
   f->cqp.ConstantQP_FullIntracodedFrame = 26u;
   f->cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = 0u;
   f->cqp.ConstantQP_InterPredictedFrame_BiDirectionalRef = 0u;
}

/* 参考 P 帧带两条描述符与两张参考纹理。取值由上游 MFT 源码推出：上游前端的 DPB
 * 快照是之前的帧与本帧两条，L0 一项指向之前的帧；每张参考是一个独立的纹理，
 * pSubresources 为空；首个 P 帧的 P QP 由 0 变为 26，序列标志带
 * RATE_CONTROL_CHANGE。order 为 0 时之前的帧在表的第 0 条，为 1 时在第 1 条；本帧
 * 的重建帧是表里的另一条。调用前先 frame_inputs_h264_idr 与五个资源的赋值。 */
static void
frame_inputs_h264_p_two(struct frame_inputs *f, unsigned order)
{
   const unsigned prev = order & 1u;
   const unsigned cur = 1u - prev;

   f->codec_data.h264.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_P_FRAME;
   f->codec_data.h264.PictureOrderCountNumber = 2u;
   f->codec_data.h264.FrameDecodingOrderNumber = 1u;
   f->list0[0] = prev;
   f->codec_data.h264.List0ReferenceFramesCount = 1u;
   f->codec_data.h264.pList0ReferenceFrames = f->list0;
   f->codec_data.h264.ReferenceFramesReconPictureDescriptorsCount = 2u;
   f->codec_data.h264.pReferenceFramesReconPictureDescriptors =
      f->descriptors.h264;
   f->descriptors.h264[prev].ReconstructedPictureResourceIndex = prev;
   f->descriptors.h264[prev].PictureOrderCountNumber = 0u;
   f->descriptors.h264[prev].FrameDecodingOrderNumber = 0u;
   f->descriptors.h264[cur].ReconstructedPictureResourceIndex = cur;
   f->descriptors.h264[cur].PictureOrderCountNumber = 2u;
   f->descriptors.h264[cur].FrameDecodingOrderNumber = 1u;
   f->ref_textures[prev] = f->ref;
   f->ref_textures[cur] = f->recon;
   f->refs.NumTexture2Ds = 2u;
   f->refs.hDrvTexture2Ds = f->ref_textures;
   f->refs.pSubresources = NULL;
   f->cqp.ConstantQP_InterPredictedFrame_PrevRefOnly = 26u;
   f->seq.Flags =
      D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_FLAG_0082_0_RATE_CONTROL_CHANGE;
}

/* 调 pfnEncodeFrame（用已经串好的 in/out）。 */
static void
frame_record_as_is(const struct frame_inputs *f)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HVIDEOENCODER_0080 hEnc;
   D3D12DDI_HVIDEOENCODERHEAP_0080 hHeap;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;
   memset(&hEnc, 0, sizeof(hEnc));
   hEnc.pDrvPrivate = enc_mem;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   frame_encode_table.pfnEncodeFrame(hList, hEnc, hHeap, &f->in, &f->out);
}

static void
frame_record(struct frame_inputs *f)
{
   frame_inputs_apply(f);
   frame_record_as_is(f);
}

static struct d3d12_video_list *
frame_list(void)
{
   return (struct d3d12_video_list *)frame_list_mem;
}

/* 一次录制的拒绝：关闭并重新开始录制、清日志、录一条，核对列表进入出错态、没有
 * 录下记录、日志含 needle。 */
static void
expect_reject_after_apply(struct frame_inputs *f, const char *needle)
{
   frame_restart_list();
   sink_reset();
   frame_record_as_is(f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0);
   CHECK(sink_contains(needle));
}

static void
expect_reject(struct frame_inputs *f, const char *needle)
{
   frame_inputs_apply(f);
   expect_reject_after_apply(f, needle);
}

/* 建编码器、堆、五个资源与一张编码列表：1920×1080，输入与重建帧、参考都是
 * NV12，后两张带只供参考资源的标志。codec 取 D3D12_VIDEO_ENC_CODEC_*：H.264 取
 * HIGH 与 level 4.1，HEVC 取 MAIN 与 level 4.1。 */
static D3D12DDI_HRESOURCE
frame_handle(unsigned index)
{
   D3D12DDI_HRESOURCE handle;

   memset(&handle, 0, sizeof(handle));
   handle.pDrvPrivate = frame_res_mem[index];
   return handle;
}

/* 建编码器、编码器堆与一帧的资源，开一张录制中的列表。HEVC 的编码器取
 * args_hevc 的配置，hevc_flags 不为 0 时把配置标志换成它。 */
static void
frame_setup_flags(unsigned codec, unsigned hevc_flags)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 heap_args;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 res;

   frame_open();
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 args;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 prof;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 cfg;
      D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 heap_prof;
      D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080 heap_level;

      args_h264(&args, &prof, &cfg, D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                (unsigned)VENC_D3D12_H264_FLAG_CABAC_ENCODING |
                   (unsigned)VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM,
                0u, 0u);
      CHECK(enc_create(&args) == S_OK);
      res.Width = 1920u;
      res.Height = 1080u;
      heap_args_h264(&heap_args, &heap_prof, &heap_level,
                     D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH,
                     D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41, &res, 1u);
      CHECK(heap_create(&heap_args) == S_OK);
   } else {
      D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 args;
      D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 prof;
      D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 cfg;
      D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 heap_prof;
      D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080 heap_level;

      args_hevc(&args, &prof, &cfg, 0u, 0u);
      if (hevc_flags != 0u)
         cfg.ConfigurationFlags =
            (D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAGS_0082_0)hevc_flags;
      CHECK(enc_create(&args) == S_OK);
      res.Width = 1920u;
      res.Height = 1080u;
      heap_args_hevc(&heap_args, &heap_prof, &heap_level, &res, 1u);
      CHECK(heap_create(&heap_args) == S_OK);
   }

   CHECK(frame_create_texture(FRAME_RES_INPUT, 1920u, 1080u,
                              D3D12DDI_RESOURCE_FLAG_0003_NONE) == S_OK);
   CHECK(frame_create_texture(
            FRAME_RES_RECON, 1920u, 1080u,
            D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) == S_OK);
   CHECK(frame_create_texture(
            FRAME_RES_REF, 1920u, 1080u,
            D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) == S_OK);
   CHECK(frame_create_buffer(FRAME_RES_BITSTREAM, FRAME_BITSTREAM_BYTES) == S_OK);
   CHECK(frame_create_buffer(FRAME_RES_METADATA, FRAME_METADATA_BYTES) == S_OK);
   CHECK(frame_create_buffer(FRAME_RES_METADATA_READABLE,
                             FRAME_METADATA_READABLE_BYTES) == S_OK);
   frame_begin_list();
}

static void
frame_setup(unsigned codec)
{
   frame_setup_flags(codec, 0u);
}

static void
frame_teardown(void)
{
   frame_end_list();
   frame_destroy_resource(FRAME_RES_METADATA_READABLE);
   frame_destroy_resource(FRAME_RES_METADATA);
   frame_destroy_resource(FRAME_RES_BITSTREAM);
   frame_destroy_resource(FRAME_RES_REF);
   frame_destroy_resource(FRAME_RES_RECON);
   frame_destroy_resource(FRAME_RES_INPUT);
   heap_destroy();
   enc_destroy();
   frame_close();
}

/* 第 1、2 行：IDR 与 P 帧的录制（成功路径与记录内容）。 */
static void
case_encode_frame_record(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_enc_cmd *cmd;
   const VENC_D3D12_H264_CONFIG *stored;
   VENC_D3D12_H264_CONFIG expect_cfg;
   VENC_H264_EXT_PS expect_ps;
   struct frame_inputs f;

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);

   /* 第 1 行：mesa 的 IDR 帧（GOP POC 类型 2、两个长度位 4 与 5、idr_pic_id 0、
    * 码流 Offset 32）。 */
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(frame_list()) == 2u);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      CHECK(record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      CHECK(record->bytes == sizeof(struct d3d12_video_enc_cmd));
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->enc == (const struct d3d12_video_enc *)enc_mem);
      CHECK(cmd->heap == (const struct d3d12_video_enc_heap *)heap_mem);
      CHECK(cmd->codec == D3D12_VIDEO_ENC_CODEC_H264);
      CHECK(cmd->target_width == 1920u && cmd->target_height == 1080u);
      CHECK(cmd->seq_flags == 0u);
      CHECK(cmd->subregion_mode == VENC_D3D12_SUBREGION_FULL_FRAME);
      CHECK(cmd->gop.length == 60u);
      CHECK(cmd->gop.p_picture_period == 1u);
      CHECK(cmd->gop.pic_order_cnt_type == 2u);
      CHECK(cmd->gop.log2_max_frame_num_minus4 == 4u);
      CHECK(cmd->gop.log2_max_poc_lsb_minus4 == 5u);
      CHECK(cmd->rc.mode == VENC_D3D12_RC_CQP);
      CHECK(cmd->rc.cqp_intra == 30u && cmd->rc.cqp_inter == 30u &&
            cmd->rc.cqp_bidir == 30u);
      CHECK(cmd->frame_type ==
            (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_IDR_FRAME);
      CHECK(cmd->used_as_reference == 1u);
      CHECK(cmd->frame.h264.FrameType == VENC_H264_FRAME_IDR);
      CHECK(cmd->frame.h264.NonRef == 0u);
      CHECK(cmd->frame.h264.FrameNum == 0u);
      CHECK(cmd->frame.h264.Poc == 0u);
      CHECK(cmd->frame.h264.IdrPicId == 0u);
      CHECK(cmd->list0_count == 0u && cmd->descriptor_count == 0u);
      CHECK(cmd->reference.pDrvPrivate == NULL);
      CHECK(cmd->input.pDrvPrivate == frame_res_mem[FRAME_RES_INPUT]);
      CHECK(cmd->recon.pDrvPrivate == frame_res_mem[FRAME_RES_RECON]);
      CHECK(cmd->bitstream.pDrvPrivate == frame_res_mem[FRAME_RES_BITSTREAM]);
      CHECK(cmd->metadata.pDrvPrivate == frame_res_mem[FRAME_RES_METADATA]);
      CHECK(cmd->bitstream_offset == 32u);
      CHECK(cmd->metadata_offset == 0u);
      CHECK(cmd->predicate.active == 0u);
      /* 输入的布局与直读判定：D3D12 的对齐高度是 align(高, 64)，编码核读的对齐
       * 高度不大于它，两个平面读到的末尾都不越过片大小。 */
      CHECK(cmd->input_layout.row_pitch == 2048u);
      CHECK(cmd->input_layout.aligned_height == 1088u);
      CHECK(cmd->input_direct);
      CHECK(cmd->input_map_bytes >= cmd->input_layout.slice_size);

      /* 外部参数集字段与编码库在同一组配置上的结果逐项相同。 */
      stored = d3d12_video_enc_h264_config(
         (const struct d3d12_video_enc *)enc_mem);
      CHECK(stored != NULL);
      if (stored != NULL) {
         expect_cfg = *stored;
         expect_cfg.SubregionLayoutMode = VENC_D3D12_SUBREGION_FULL_FRAME;
         expect_cfg.GOPLength = 60u;
         expect_cfg.PPicturePeriod = 1u;
         expect_cfg.PicOrderCntType = 2u;
         expect_cfg.Log2MaxFrameNumMinus4 = 4u;
         expect_cfg.Log2MaxPocLsbMinus4 = 5u;
         expect_cfg.PpsId = 0u;
         CHECK(venc_d3d12_h264_ps(&expect_cfg, &expect_ps, NULL) ==
               VENC_D3D12_OK);
         CHECK(memcmp(&cmd->ps.h264, &expect_ps, sizeof(expect_ps)) == 0);
      }
   }

   /* 第 2 行：第 1 行之后的 P 帧（帧号 1、POC 2、参考描述符一项指向 DPB 第 0 张，
    * 参考表里那一张就是重建帧）。 */
   frame_restart_list();
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   frame_inputs_h264_p(&f);
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(frame_list()) == 2u);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      CHECK(record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->frame_type ==
            (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_P_FRAME);
      CHECK(cmd->frame.h264.FrameType == VENC_H264_FRAME_P);
      CHECK(cmd->frame.h264.FrameNum == 1u);
      CHECK(cmd->frame.h264.Poc == 2u);
      CHECK(cmd->frame.h264.IdrPicId == 0u);
      CHECK(cmd->frame.h264.RefDescriptorIndex == 0u);
      CHECK(cmd->list0_count == 1u && cmd->descriptor_count == 1u);
      CHECK(cmd->ref_descriptor_index == 0u);
      CHECK(cmd->ref_resource_index == 0u);
      CHECK(cmd->reference.pDrvPrivate == frame_res_mem[FRAME_RES_REF]);
      CHECK(cmd->reference_subresource == 0u);
   }

   /* CBR 的一帧：换算出的配置进记录（执行时按它推进码率模型），CQP 的字段
    * 为空、rc_enabled 置 1。入参取 mesa 的填法：2 Mbit/s、30/1、GOP 60。 */
   frame_restart_list();
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   memset(&f.cqp, 0, sizeof(f.cqp));
   f.cbr.TargetBitRate = 2000000u;
   f.rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
   f.rc.ConfigParams.DataSize = sizeof(f.cbr);
   f.rc.ConfigParams.pConfiguration_CBR = &f.cbr;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      CHECK(record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->rc_enabled == 1u);
      CHECK(cmd->rc.mode == VENC_D3D12_RC_CBR);
      CHECK(cmd->rc_cfg.Mode == VENC_RC_MODE_CBR);
      CHECK(cmd->rc_cfg.TargetBps == 2000000u && cmd->rc_cfg.PeakBps == 0u);
      CHECK(cmd->rc_cfg.FpsNum == 30u && cmd->rc_cfg.FpsDen == 1u);
      CHECK(cmd->rc_cfg.GopLen == 60u);
      CHECK(cmd->rc_cfg.QpInit == VENC_RC_QP_AUTO);
      CHECK(cmd->rc_cfg.Width == 1920u && cmd->rc_cfg.Height == 1080u);
   }

   /* VBR 的一帧：峰值为峰值受限模式的字段。 */
   frame_restart_list();
   memset(&f.cbr, 0, sizeof(f.cbr));
   f.vbr.TargetAvgBitRate = 4000000u;
   f.vbr.PeakBitRate = 6000000u;
   f.rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_VBR;
   f.rc.ConfigParams.DataSize = sizeof(f.vbr);
   f.rc.ConfigParams.pConfiguration_VBR = &f.vbr;
   frame_record(&f);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->rc_enabled == 1u);
      CHECK(cmd->rc_cfg.Mode == VENC_RC_MODE_PEAK_VBR);
      CHECK(cmd->rc_cfg.TargetBps == 4000000u && cmd->rc_cfg.PeakBps == 6000000u);
   }

   /* 探针与规范的三种资源形态：
    * 1) 每帧单独纹理时 ReferenceFrames.pSubresources 传 NULL（规范 6.1.12：取子资源 0）；
    * 2) venc_nonref 的非参考 P 帧：未置 USED_AS_REFERENCE_PICTURE 且 pReconstructedPicture 为空；
    * 3) 未置 USED_AS_REFERENCE_PICTURE 的 IDR 帧：同样允许 pReconstructedPicture 为空。 */
   frame_restart_list();
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   frame_inputs_h264_p(&f);
   f.refs.pSubresources = NULL;
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->reference.pDrvPrivate == frame_res_mem[FRAME_RES_REF]);
      CHECK(cmd->reference_subresource == 0u);
   }

   frame_restart_list();
   f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_NONE;
   f.recon.pDrvPrivate = NULL;
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->used_as_reference == 0u);
      CHECK(cmd->frame.h264.NonRef == 1u);
      CHECK(cmd->recon.pDrvPrivate == NULL);
   }

   /* 置有 USED_AS_REFERENCE_PICTURE 的 P 帧未传入 pReconstructedPicture 时必须拒绝。 */
   f.pic.Flags =
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE;
   expect_reject(&f, "the reconstructed picture was not created");

   /* 未置 USED_AS_REFERENCE_PICTURE 的 IDR 帧允许 pReconstructedPicture 为空；
    * 置有 USED_AS_REFERENCE_PICTURE 的 IDR 帧传空则拒绝。 */
   frame_restart_list();
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon.pDrvPrivate = NULL;
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_NONE;
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->used_as_reference == 0u);
      CHECK(cmd->recon.pDrvPrivate == NULL);
   }

   f.pic.Flags =
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE;
   expect_reject(&f, "the reconstructed picture was not created");

   frame_teardown();
}

/* 参考 P 帧带两条描述符与两张参考纹理（上游 Media Foundation 编码前端的填法，由上
 * 游 MFT 源码推出）：录制的参考是 L0 的下标所指的描述符对应的纹理，换算结果与一条
 * 描述符时逐项相同；L0 的下标落在描述符表外、描述符指向参考表之外、P 帧的描述符表
 * 为空时拒绝。 */
static void
case_encode_frame_two_descriptors(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_enc_cmd *cmd;
   VENC_D3D12_H264_FRAME frame_one;
   VENC_H264_EXT_PS ps_one;
   VENC_D3D12_H264_FRAME frame_two;
   struct frame_inputs f;
   unsigned order;

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);

   /* 上游会话的首帧 IDR：L0、描述符与参考表都为空。 */
   frame_inputs_h264_idr(&f);
   frame_inputs_h264_upstream_sequence(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->frame.h264.FrameType == VENC_H264_FRAME_IDR);
      CHECK(cmd->descriptor_count == 0u && cmd->list0_count == 0u);
      CHECK(cmd->reference.pDrvPrivate == NULL);
      CHECK(cmd->rc.cqp_intra == 26u && cmd->rc.cqp_inter == 0u);
      CHECK(cmd->ps.h264.PocType == 2u);
   }
   frame_restart_list();

   /* 一条描述符的 P 帧：换算结果留作对照。 */
   frame_inputs_h264_idr(&f);
   frame_inputs_h264_upstream_sequence(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   frame_inputs_h264_p(&f);
   frame_record(&f);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   memset(&frame_one, 0, sizeof(frame_one));
   memset(&ps_one, 0, sizeof(ps_one));
   if (record != NULL) {
      CHECK(record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      cmd = d3d12_video_cmd_payload(record);
      frame_one = cmd->frame.h264;
      ps_one = cmd->ps.h264;
   }

   /* 两条描述符：之前的帧在表的第 0 条或第 1 条。参考纹理是之前的帧，重建帧是本
    * 帧的，两个都不随表里的次序改变。 */
   for (order = 0u; order <= 1u; ++order) {
      frame_restart_list();
      frame_inputs_h264_idr(&f);
      frame_inputs_h264_upstream_sequence(&f);
      f.input = frame_handle(FRAME_RES_INPUT);
      f.recon = frame_handle(FRAME_RES_RECON);
      f.ref = frame_handle(FRAME_RES_REF);
      f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
      f.metadata = frame_handle(FRAME_RES_METADATA);
      frame_inputs_h264_p_two(&f, order);
      sink_reset();
      frame_record(&f);
      CHECK(d3d12_video_list_state(frame_list()) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      CHECK(d3d12_video_list_record_count(frame_list()) == 2u);
      record = d3d12_video_list_first_record(frame_list());
      CHECK(record != NULL);
      if (record == NULL)
         continue;
      CHECK(record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->frame_type ==
            (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_P_FRAME);
      CHECK(cmd->list0_count == 1u && cmd->list1_count == 0u);
      CHECK(cmd->descriptor_count == 2u);
      CHECK(cmd->ref_descriptor_index == order);
      CHECK(cmd->ref_resource_index == order);
      CHECK(cmd->rc.cqp_inter == 26u);
      CHECK(cmd->reference.pDrvPrivate == frame_res_mem[FRAME_RES_REF]);
      CHECK(cmd->reference_subresource == 0u);
      CHECK(cmd->recon.pDrvPrivate == frame_res_mem[FRAME_RES_RECON]);
      /* 参考在描述符表里的下标随表里的次序，其余字段与一条描述符时相同。 */
      frame_two = cmd->frame.h264;
      frame_two.RefDescriptorIndex = frame_one.RefDescriptorIndex;
      CHECK(memcmp(&frame_two, &frame_one, sizeof(frame_one)) == 0);
      CHECK(memcmp(&cmd->ps.h264, &ps_one, sizeof(ps_one)) == 0);
   }

   /* L0 的下标落在描述符表外：编码库按 REF 拒绝（下标的规则只在库里判）。 */
   frame_inputs_h264_p_two(&f, 0u);
   f.list0[0] = 2u;
   expect_reject(&f, "List0ReferenceFrame=2 (0x2): the encoder library rejects "
                     "the picture control of this frame (REF, code 15)");

   /* 描述符指向参考表之外：拒绝。 */
   frame_inputs_h264_p_two(&f, 0u);
   f.descriptors.h264[0].ReconstructedPictureResourceIndex = 2u;
   expect_reject(&f, "ReconstructedPictureResourceIndex=");

   /* P 帧的描述符表为空：编码库拒绝。 */
   frame_inputs_h264_p_two(&f, 0u);
   f.codec_data.h264.ReferenceFramesReconPictureDescriptorsCount = 0u;
   f.codec_data.h264.pReferenceFramesReconPictureDescriptors = NULL;
   expect_reject(&f, "ReferenceFramesReconPictureDescriptorsCount=0");

   /* 描述符多于纹理：2 条描述符配 1 张参考纹理。 */
   frame_inputs_h264_p_two(&f, 0u);
   f.refs.NumTexture2Ds = 1u;
   expect_reject(&f, "ReferenceFramesReconPictureDescriptorsCount=2, "
                     "PictureControlDesc.ReferenceFrames.NumTexture2Ds=1");

   /* 纹理多于描述符：2 张参考纹理配 1 条描述符。 */
   frame_inputs_h264_p_two(&f, 0u);
   f.codec_data.h264.ReferenceFramesReconPictureDescriptorsCount = 1u;
   expect_reject(&f, "ReferenceFramesReconPictureDescriptorsCount=1, "
                     "PictureControlDesc.ReferenceFrames.NumTexture2Ds=2");

   /* 表里本帧那一条换成不带只供参考标志的纹理：本帧不引用它，仍然录制，参考仍是
    * 之前的帧。 */
   frame_restart_list();
   frame_inputs_h264_p_two(&f, 0u);
   f.ref_textures[1] = frame_handle(FRAME_RES_INPUT);
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->descriptor_count == 2u);
      CHECK(cmd->reference.pDrvPrivate == frame_res_mem[FRAME_RES_REF]);
      CHECK(cmd->recon.pDrvPrivate == frame_res_mem[FRAME_RES_RECON]);
   }

   frame_teardown();
}

/* 全帧内的 GOP（GOPLength 1、PPicturePeriod 0，开发板实测的探测输入里的 GOP）：
 * 两种标准各录一帧 IDR 与一帧非 IDR 的帧内帧（I），都录成记录；I 帧不要参考
 *（参考的两个下标为 0、参考纹理表为空也收），库的帧类型是 I。GOPLength 0 的无限
 * GOP 配 PPicturePeriod 0 按 PPicturePeriod 拒绝（规范要求无限 GOP 的 PPicturePeriod
 * 大于 0）。
 *
 * HEVC 的参考 P 帧带两条描述符：参考纹理与参考 POC 都取自 L0 的下标所指的一条，
 * 与它在表里的位置无关。描述符表与参考纹理表的条目数不等时拒绝（两个方向各一次）。 */
static void
case_encode_frame_gop_and_hevc_refs(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_enc_cmd *cmd;
   struct frame_inputs f;
   unsigned order;

   for (order = 0u; order <= 1u; ++order) {
      frame_setup(D3D12_VIDEO_ENC_CODEC_H264);
      frame_inputs_h264_idr(&f);
      f.gop.h264.GOPLength = 1u;
      f.gop.h264.PPicturePeriod = 0u;
      f.gop.h264.pic_order_cnt_type = 0u;
      f.gop.h264.log2_max_frame_num_minus4 = 0u;
      f.gop.h264.log2_max_pic_order_cnt_lsb_minus4 = 0u;
      f.input = frame_handle(FRAME_RES_INPUT);
      f.recon = frame_handle(FRAME_RES_RECON);
      f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
      f.metadata = frame_handle(FRAME_RES_METADATA);
      if (order == 1u) {
         f.codec_data.h264.FrameType =
            D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_I_FRAME;
         f.codec_data.h264.FrameDecodingOrderNumber = 1u;
         f.codec_data.h264.PictureOrderCountNumber = 2u;
      }
      frame_record(&f);
      CHECK(d3d12_video_list_state(frame_list()) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      record = d3d12_video_list_first_record(frame_list());
      CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      if (record != NULL) {
         cmd = d3d12_video_cmd_payload(record);
         CHECK(cmd->frame.h264.FrameType ==
               (order == 1u ? VENC_H264_FRAME_I : VENC_H264_FRAME_IDR));
         CHECK(cmd->frame.h264.FrameNum == order);
         CHECK(cmd->ref_descriptor_index == 0u && cmd->ref_resource_index == 0u);
         CHECK(cmd->reference.pDrvPrivate == NULL);
      }
      frame_teardown();
   }

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);
   frame_inputs_h264_idr(&f);
   f.gop.h264.GOPLength = 0u;
   f.gop.h264.PPicturePeriod = 0u;
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   expect_reject(&f, "PPicturePeriod=0");
   frame_teardown();

   for (order = 0u; order <= 1u; ++order) {
      frame_setup(D3D12_VIDEO_ENC_CODEC_HEVC);
      frame_inputs_hevc_idr(&f);
      f.gop.hevc.GOPLength = 1u;
      f.gop.hevc.PPicturePeriod = 0u;
      f.input = frame_handle(FRAME_RES_INPUT);
      f.recon = frame_handle(FRAME_RES_RECON);
      f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
      f.metadata = frame_handle(FRAME_RES_METADATA);
      if (order == 1u) {
         f.codec_data.hevc.FrameType =
            D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_I_FRAME;
         f.codec_data.hevc.PictureOrderCountNumber = 1u;
      }
      frame_record(&f);
      CHECK(d3d12_video_list_state(frame_list()) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      record = d3d12_video_list_first_record(frame_list());
      CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      if (record != NULL) {
         cmd = d3d12_video_cmd_payload(record);
         CHECK(cmd->frame.hevc.FrameType ==
               (order == 1u ? VENC_H265_FRAME_I : VENC_H265_FRAME_IDR));
         CHECK(cmd->frame.hevc.Poc == order);
         CHECK(cmd->frame.hevc.RefPoc == 0u && cmd->ref_poc == 0u);
         CHECK(cmd->reference.pDrvPrivate == NULL);
      }
      frame_teardown();
   }

   frame_setup(D3D12_VIDEO_ENC_CODEC_HEVC);
   frame_inputs_hevc_idr(&f);
   f.gop.hevc.GOPLength = 0u;
   f.gop.hevc.PPicturePeriod = 0u;
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   expect_reject(&f, "PPicturePeriod=0");
   frame_teardown();

   frame_setup(D3D12_VIDEO_ENC_CODEC_HEVC);
   for (order = 0u; order <= 1u; ++order) {
      const unsigned prev = order;
      const unsigned cur = 1u - order;

      frame_restart_list();
      frame_inputs_hevc_idr(&f);
      f.input = frame_handle(FRAME_RES_INPUT);
      f.recon = frame_handle(FRAME_RES_RECON);
      f.ref = frame_handle(FRAME_RES_REF);
      f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
      f.metadata = frame_handle(FRAME_RES_METADATA);
      f.codec_data.hevc.FrameType =
         D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_P_FRAME;
      f.codec_data.hevc.PictureOrderCountNumber = 8u;
      f.list0[0] = prev;
      f.codec_data.hevc.List0ReferenceFramesCount = 1u;
      f.codec_data.hevc.pList0ReferenceFrames = f.list0;
      f.codec_data.hevc.ReferenceFramesReconPictureDescriptorsCount = 2u;
      f.codec_data.hevc.pReferenceFramesReconPictureDescriptors =
         f.descriptors.hevc;
      f.descriptors.hevc[prev].ReconstructedPictureResourceIndex = prev;
      f.descriptors.hevc[prev].PictureOrderCountNumber = 7u;
      f.descriptors.hevc[cur].ReconstructedPictureResourceIndex = cur;
      f.descriptors.hevc[cur].PictureOrderCountNumber = 8u;
      f.ref_textures[prev] = f.ref;
      f.ref_textures[cur] = f.recon;
      f.refs.NumTexture2Ds = 2u;
      f.refs.hDrvTexture2Ds = f.ref_textures;
      frame_record(&f);
      CHECK(d3d12_video_list_state(frame_list()) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      record = d3d12_video_list_first_record(frame_list());
      CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      if (record != NULL) {
         cmd = d3d12_video_cmd_payload(record);
         CHECK(cmd->ref_descriptor_index == prev);
         CHECK(cmd->ref_resource_index == prev);
         CHECK(cmd->ref_poc == 7u && cmd->frame.hevc.RefPoc == 7u);
         CHECK(cmd->reference.pDrvPrivate == frame_res_mem[FRAME_RES_REF]);
         CHECK(cmd->recon.pDrvPrivate == frame_res_mem[FRAME_RES_RECON]);
      }
   }

   /* 描述符多于纹理：2 条描述符配 1 张参考纹理。 */
   frame_restart_list();
   frame_inputs_hevc_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.codec_data.hevc.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_P_FRAME;
   f.codec_data.hevc.PictureOrderCountNumber = 8u;
   f.list0[0] = 0u;
   f.codec_data.hevc.List0ReferenceFramesCount = 1u;
   f.codec_data.hevc.pList0ReferenceFrames = f.list0;
   f.codec_data.hevc.ReferenceFramesReconPictureDescriptorsCount = 2u;
   f.codec_data.hevc.pReferenceFramesReconPictureDescriptors = f.descriptors.hevc;
   f.descriptors.hevc[0].ReconstructedPictureResourceIndex = 0u;
   f.descriptors.hevc[0].PictureOrderCountNumber = 7u;
   f.ref_textures[0] = f.ref;
   f.refs.NumTexture2Ds = 1u;
   f.refs.hDrvTexture2Ds = f.ref_textures;
   frame_inputs_apply(&f);
   expect_reject_after_apply(
      &f, "ReferenceFramesReconPictureDescriptorsCount=2, "
          "PictureControlDesc.ReferenceFrames.NumTexture2Ds=1");

   /* 纹理多于描述符：2 张参考纹理配 1 条描述符。 */
   frame_restart_list();
   frame_inputs_hevc_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.codec_data.hevc.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_P_FRAME;
   f.codec_data.hevc.PictureOrderCountNumber = 8u;
   f.list0[0] = 0u;
   f.codec_data.hevc.List0ReferenceFramesCount = 1u;
   f.codec_data.hevc.pList0ReferenceFrames = f.list0;
   f.codec_data.hevc.ReferenceFramesReconPictureDescriptorsCount = 1u;
   f.codec_data.hevc.pReferenceFramesReconPictureDescriptors = f.descriptors.hevc;
   f.descriptors.hevc[0].ReconstructedPictureResourceIndex = 0u;
   f.descriptors.hevc[0].PictureOrderCountNumber = 7u;
   f.ref_textures[0] = f.ref;
   f.ref_textures[1] = f.recon;
   f.refs.NumTexture2Ds = 2u;
   f.refs.hDrvTexture2Ds = f.ref_textures;
   frame_inputs_apply(&f);
   expect_reject_after_apply(
      &f, "ReferenceFramesReconPictureDescriptorsCount=1, "
          "PictureControlDesc.ReferenceFrames.NumTexture2Ds=2");

   frame_teardown();
}

/* 用例 3～7、11、12：录制时的拒绝。 */
static void
case_encode_frame_reject(void)
{
   struct frame_inputs f;
   char expect[160];

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);

   /* 第 3 行：码流 Offset 33（不是 8 的倍数）；Offset 等于缓冲宽度（余量 0）。 */
   frame_inputs_apply(&f);
   f.out.CompressedBitstream.Offset = 33u;
   expect_reject_after_apply(&f, "CompressedBitstream.Offset=33");
   CHECK(sink_contains("the bitstream offset is a multiple of 8 bytes"));

   frame_inputs_apply(&f);
   f.out.CompressedBitstream.Offset = FRAME_BITSTREAM_BYTES;
   expect_reject_after_apply(&f, "CompressedBitstream.Offset=1048576");
   CHECK(sink_contains("the remaining capacity is 0"));

   /* 第 4 行：重建帧没有只供参考资源的标志。原因写资源指针与标志值。 */
   frame_destroy_resource(FRAME_RES_RECON);
   CHECK(frame_create_texture(FRAME_RES_RECON, 1920u, 1080u,
                              D3D12DDI_RESOURCE_FLAG_0003_NONE) == S_OK);
   snprintf(expect, sizeof(expect), "reconstructed picture %p: Flags=0",
            (void *)frame_res_mem[FRAME_RES_RECON]);
   expect_reject(&f, expect);
   CHECK(sink_contains("is not VIDEO_ENCODE_REFERENCE_ONLY"));
   frame_destroy_resource(FRAME_RES_RECON);
   CHECK(frame_create_texture(
            FRAME_RES_RECON, 1920u, 1080u,
            D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) == S_OK);

   /* 输入纹理带只供参考资源的标志（编码规范：输入帧不得带此标志）：在格式与尺寸
    * 核对之前拒绝，原因写资源指针与标志原值 0x1000。开发板实测的输入纹理
    * Flags=0x10 仍然录下一帧。 */
   frame_destroy_resource(FRAME_RES_INPUT);
   CHECK(frame_create_texture(
            FRAME_RES_INPUT, 1920u, 1080u,
            D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) == S_OK);
   snprintf(expect, sizeof(expect), "input texture %p: Flags=4096 (0x1000)",
            (void *)frame_res_mem[FRAME_RES_INPUT]);
   expect_reject(&f, expect);
   CHECK(sink_contains("the input frame must not be "
                       "VIDEO_ENCODE_REFERENCE_ONLY"));
   frame_destroy_resource(FRAME_RES_INPUT);
   CHECK(frame_create_texture(FRAME_RES_INPUT, 1920u, 1080u,
                              (D3D12DDI_RESOURCE_FLAGS_0003)0x10) == S_OK);
   frame_restart_list();
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(frame_list()) != 0);

   /* 第 5 行：目标分辨率 1280×720，堆只有 1920×1080。 */
   f.seq.PictureTargetResolution.Width = 1280u;
   f.seq.PictureTargetResolution.Height = 720u;
   expect_reject(&f,
                 "the resolution is not in the encoder heap resolution list");
   f.seq.PictureTargetResolution.Width = 1920u;
   f.seq.PictureTargetResolution.Height = 1080u;

   /* 第 6 行：序列标志 RESOLUTION_CHANGE、帧内刷新 ROW_BASED、子区域方式
    * UNIFORM_PARTITIONING_ROWS_PER_SUBREGION。 */
   f.seq.Flags = D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_FLAG_0082_0_RESOLUTION_CHANGE;
   expect_reject(&f, "SequenceControlDesc.Flags=1");
   f.seq.Flags = D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_FLAG_0082_0_NONE;

   f.seq.IntraRefreshConfig.Mode =
      D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_ROW_BASED_0080;
   expect_reject(&f, "IntraRefreshConfig.Mode=1");
   f.seq.IntraRefreshConfig.Mode =
      D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080;

   f.seq.SelectedLayoutMode = (D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080)3;
   expect_reject(&f, "SelectedLayoutMode=3");
   f.seq.SelectedLayoutMode =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;

   /* 第 7 行：帧类型 B_FRAME（本库不编 B 帧），编码库按 FRAME_TYPE 拒绝。非 IDR 的
    * 帧内帧（I_FRAME）收下，见 case_encode_frame_gop_and_hevc_refs。 */
   f.codec_data.h264.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_B_FRAME;
   expect_reject(&f, "FRAME_TYPE");
   CHECK(sink_contains("FrameType=2"));
   f.codec_data.h264.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_IDR_FRAME;

   /* 第 11 行：编解码数据的 DataSize 与编码标准不符；指针为空。 */
   frame_inputs_apply(&f);
   f.in.PictureControlDesc.PictureControlCodecData.DataSize = 0u;
   expect_reject_after_apply(&f, "PictureControlCodecData.DataSize=0");

   frame_inputs_apply(&f);
   f.in.PictureControlDesc.PictureControlCodecData.pH264PicData = NULL;
   expect_reject_after_apply(&f,
                             "the H.264 picture control data pointer is NULL");

   /* 第 12 行：帧类型、子区域方式、码率模式各取枚举之外的一个值。 */
   f.codec_data.h264.FrameType =
      (D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080)4;
   expect_reject(&f, "FrameType=4");
   CHECK(sink_contains("FRAME_TYPE"));
   f.codec_data.h264.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_IDR_FRAME;

   f.seq.SelectedLayoutMode =
      (D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080)7;
   expect_reject(&f, "SelectedLayoutMode=7");
   f.seq.SelectedLayoutMode =
      D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME;

   f.rc.Mode = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080)5;
   expect_reject(&f, "RateControlMode=5");
   CHECK(sink_contains("RC_MODE"));

   /* 码率参数的三处拒绝（换算的同一份）：VBV 容量没有支持位、帧率分母 0、
    * 2^33 的码率超过 32 位。入参取 CBR 的 mesa 填法。 */
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.cbr.TargetBitRate = 2000000u;
   f.rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR;
   f.rc.ConfigParams.DataSize = sizeof(f.cbr);
   f.rc.ConfigParams.pConfiguration_CBR = &f.cbr;
   f.rc.Flags = (D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080)
      D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_1_ENABLE_VBV_SIZES;
   expect_reject(&f, "RateControl.Flags=32");
   CHECK(sink_contains("the rate control parameters are not usable"));

   f.rc.Flags = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_NONE;
   f.rc.TargetFrameRate.Denominator = 0u;
   expect_reject(&f, "fps_den=0");
   CHECK(sink_contains("FPS"));

   f.rc.TargetFrameRate.Denominator = 1u;
   f.cbr.TargetBitRate = 1ull << 33;
   expect_reject(&f, "TargetBitRate=8589934592");
   CHECK(sink_contains("RATE"));
   f.cbr.TargetBitRate = 2000000u;

   /* 出错态之后的录制入口按"忽略"接受：再录一次不追加记录，列表不再报错。 */
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0);

   frame_teardown();
}

/* 用例 8～10：输入直读的判定（纯函数，不需要设备）。 */
static void
case_input_direct(void)
{
   static const unsigned sizes[4][2] = {
      {1920u, 1080u}, {1280u, 720u}, {352u, 288u}, {4096u, 2304u},
   };
   struct d3d12_video_res_layout layout;
   struct d3d12_video_enc_direct direct;
   unsigned i;

   /* 第 8 行：四个尺寸、资源独占一块分配（映射大小等于片大小）。D3D12 的 NV12
    * 按对齐高度 align(高, 64) 排（vfmtComputeD3d12Layout），色度起点是行距乘这个
    * 对齐高度；编码库的对齐高度（两个标准都是按 16 对齐）不大于它，两个平面读到
    * 的末尾都不越过片大小，四个尺寸都直读。HEVC 一列同判（编码库的对齐高度取
    * venc_h265_layout 的）。 */
   for (i = 0; i < 4u; ++i) {
      unsigned w = sizes[i][0], h = sizes[i][1];

      CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, w, h, 1u,
                                        D3D12_VIDEO_RES_KIND_PLAIN, &layout));
      sink_reset();
      CHECK(d3d12_video_enc_input_direct(
         D3D12_VIDEO_ENC_CODEC_H264, VENC_D3D12_H264_PROFILE_HIGH, w, h,
         &layout, 0u, layout.slice_size, &direct));
      CHECK(direct.reason == D3D12_VIDEO_ENC_DIRECT_OK);
      CHECK(direct.luma_end <= layout.slice_size);
      CHECK(direct.chroma_end <= layout.slice_size);
      CHECK(d3d12_video_enc_input_direct(
         D3D12_VIDEO_ENC_CODEC_HEVC, VENC_D3D12_HEVC_PROFILE_MAIN, w, h,
         &layout, 0u, layout.slice_size, &direct));
      CHECK(direct.reason == D3D12_VIDEO_ENC_DIRECT_OK);
      CHECK(direct.chroma_end <= layout.slice_size);
   }

   /* 用例 9：同一 1920×1080 放在 64 MiB 的堆里偏移 0 处。 */
   CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 1920u, 1080u, 1u,
                                     D3D12_VIDEO_RES_KIND_PLAIN, &layout));
   sink_reset();
   CHECK(d3d12_video_enc_input_direct(D3D12_VIDEO_ENC_CODEC_H264,
                                      VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                      &layout, 0u, 64ull << 20, &direct));
   CHECK(direct.direct && direct.reason == D3D12_VIDEO_ENC_DIRECT_OK);

   /* 第 10 行：行距 1928 不是编码库对齐（16）的倍数。日志写行距。 */
   memset(&layout, 0, sizeof(layout));
   layout.format = DXGI_FORMAT_NV12;
   layout.width = 1920u;
   layout.height = 1080u;
   layout.layers = 1u;
   layout.kind = D3D12_VIDEO_RES_KIND_PLAIN;
   layout.row_pitch = 1928u;
   layout.aligned_height = 1088u;
   layout.plane_offset[0] = 0u;
   layout.plane_offset[1] = 1928ull * 1088u;
   layout.slice_size = 1928ull * 1088u * 3u / 2u;
   layout.total_size = layout.slice_size;
   sink_reset();
   CHECK(!d3d12_video_enc_input_direct(D3D12_VIDEO_ENC_CODEC_H264,
                                       VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                       &layout, 0u, 64ull << 20, &direct));
   CHECK(direct.reason == D3D12_VIDEO_ENC_DIRECT_STRIDE_ALIGN);
   CHECK(!direct.direct);
   CHECK(sink_contains("row pitch 1928"));
   CHECK(sink_contains("not a multiple of the codec stride alignment"));

   /* 补充：映射比编码核读到的末尾短时按平面给原因（亮度、色度各一条）。这是执行
    * 时走输入副本面的分支条件，正常的堆里不会出现（资源整片都在分配之内）。 */
   CHECK(d3d12_video_res_layout_fill(DXGI_FORMAT_NV12, 1920u, 1080u, 1u,
                                     D3D12_VIDEO_RES_KIND_PLAIN, &layout));
   sink_reset();
   CHECK(!d3d12_video_enc_input_direct(D3D12_VIDEO_ENC_CODEC_H264,
                                       VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                       &layout, 0u, 2000000u, &direct));
   CHECK(direct.reason == D3D12_VIDEO_ENC_DIRECT_LUMA_OVERRUN);
   sink_reset();
   CHECK(!d3d12_video_enc_input_direct(D3D12_VIDEO_ENC_CODEC_H264,
                                       VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                       &layout, 0u, layout.slice_size - 1u,
                                       &direct));
   CHECK(direct.reason == D3D12_VIDEO_ENC_DIRECT_CHROMA_OVERRUN);
   CHECK(sink_contains("the chroma plane ends past the mapping"));

   /* 补充：硬件编码 MFT 的 D3D11 输入拷贝面（上游前端 encode.cpp 在 D3D11 设备上另建、
    * 本驱动打开的 NV12，开发板实测 1920×1080、行距 2048、色度起点 2048×1080、
    * 3317760 字节）。布局按创建方记下的值填（d3d12_video_res_layout_recorded），
    * 编码核按对齐高度 1088 读亮度、544 行读色度：映射是整块分配（64 KiB 取整，
    * 3342336 字节）时两个平面都在映射之内、直读；映射只到资源末尾时色度越界、
    * 走输入副本面，拷贝区域同样按行距 2048 换算。行距记成 0（打开方没有视频
    * 布局时编码输入按 0 读，读到的全是 0）时布局一步就拒绝。 */
   CHECK(d3d12_video_res_layout_recorded(DXGI_FORMAT_NV12, 1920u, 1080u, 1u,
                                         2048u, 2048u * 1080u, 0u, 3317760u,
                                         &layout));
   sink_reset();
   CHECK(d3d12_video_enc_input_direct(D3D12_VIDEO_ENC_CODEC_H264,
                                      VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                      &layout, 0u, 3342336u, &direct));
   CHECK(direct.reason == D3D12_VIDEO_ENC_DIRECT_OK);
   CHECK(direct.aligned_height == 1088u);
   CHECK(direct.luma_end == 2048ull * 1088u);
   CHECK(direct.chroma_end == 2048ull * 1080u + 2048ull * 544u);
   sink_reset();
   CHECK(!d3d12_video_enc_input_direct(D3D12_VIDEO_ENC_CODEC_H264,
                                       VENC_D3D12_H264_PROFILE_HIGH, 1920u, 1080u,
                                       &layout, 0u, 3317760u, &direct));
   CHECK(direct.reason == D3D12_VIDEO_ENC_DIRECT_CHROMA_OVERRUN);
   CHECK(sink_contains("row pitch 2048"));
   CHECK(!d3d12_video_res_layout_recorded(DXGI_FORMAT_NV12, 1920u, 1080u, 1u,
                                          0u, 2048u * 1080u, 0u, 3317760u,
                                          &layout));
}

/* 补充：HEVC 的 IDR 帧录一条（与 H.264 同一组入参，编码标准与 GOP 结构不同）。 */
static void
case_encode_frame_hevc(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_enc_cmd *cmd;
   struct frame_inputs f;

   frame_setup(D3D12_VIDEO_ENC_CODEC_HEVC);

   frame_inputs_hevc_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);

   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(frame_list()) == 2u);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      CHECK(record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->codec == D3D12_VIDEO_ENC_CODEC_HEVC);
      CHECK(cmd->target_width == 1920u && cmd->target_height == 1080u);
      CHECK(cmd->gop.length == 60u && cmd->gop.p_picture_period == 1u);
      CHECK(cmd->gop.log2_max_poc_lsb_minus4 == 5u);
      CHECK(cmd->frame_type ==
            (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_IDR_FRAME);
      CHECK(cmd->frame.hevc.FrameType == VENC_H265_FRAME_IDR);
      CHECK(cmd->frame.hevc.Poc == 0u);
      CHECK(cmd->frame.hevc.NonRef == 0u);
      CHECK(cmd->ps.hevc.Profile == VENC_H265_PROFILE_MAIN);
      CHECK(cmd->ps.hevc.CodedWidth == 1920u);
      CHECK(cmd->ps.hevc.CodedHeight == 1080u);
      CHECK(cmd->ps.hevc.SaoEnabled == 1u);
      CHECK(cmd->ps.hevc.MaxTrDepthInter == 0u);
      CHECK(cmd->ps.hevc.MaxTrDepthIntra == 0u);
      CHECK(cmd->input_direct);
   }

   /* 补充：行的 PPS 编号只能是 0——库的片头固定写 0，应用声明别的编号时码流与
    * 参数集对不上。 */
   frame_restart_list();
   f.codec_data.hevc.slice_pic_parameter_set_id = 5u;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(sink_contains("slice_pic_parameter_set_id=5"));

   frame_teardown();

   /* 补充：编码器带 SAO 与 USE_ASYMETRIC_MOTION_PARTITION（0x14）时 IDR 帧同样录成，
    * 配置标志原样交给编码库，换算出的外部参数集 SAO 1、AmpEnabled 1，其余字段与
    * 不带这一位时相同。AmpEnabled 不改硬件的分割方式：硬件的帧间 CU 只用
    * PART_2Nx2N，amp_enabled_flag 在调用方写的 SPS 里，驱动只写片 NAL。 */
   frame_setup_flags(
      D3D12_VIDEO_ENC_CODEC_HEVC,
      (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_ENABLE_SAO_FILTER |
         (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_USE_ASYMETRIC_MOTION_PARTITION);
   frame_inputs_hevc_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(frame_list()) == 2u);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->codec == D3D12_VIDEO_ENC_CODEC_HEVC);
      CHECK(cmd->ps.hevc.SaoEnabled == 1u);
      CHECK(cmd->ps.hevc.AmpEnabled == 1u);
      CHECK(cmd->ps.hevc.MaxTrDepthInter == 0u);
      CHECK(cmd->ps.hevc.MaxTrDepthIntra == 0u);
   }
   frame_teardown();
}

/* 码率控制的换算（单测 1～6）：纯函数 d3d12_video_enc_rc_cfg。入参取 mesa 与上游
 * MFT 的填法（CBR 2 Mbit/s、30/1、GOP 60 是 MFT 的缺省，CQP 的三个 QP 是
 * d3d12_video_enc_h264.cpp 的缺省）。 */
/* ---- 11b：QP 图的录制（相对、绝对、四处拒绝与不使用） ----------------------- */

/* mesa 的填法（d3d12_video_enc.cpp）：1920×1080 的图按
 * QPMapRegionPixelsSize 16 向上取整成 120×68 = 8160 项，左半列 +10、右半列 0。 */
static void
case_qpmap_record(void)
{
   /* 图的最大项数（4096×2304 的图块数）：本用例用 1920×1080 的 8160 项。 */
   static int8_t map[D3D12_VIDEO_ENC_QPMAP_MAX_VALUES];
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_enc_cmd *cmd;
   struct frame_inputs f;
   unsigned x, y;

   memset(map, 0, sizeof map);
   for (y = 0; y < 68u; ++y)
      for (x = 0; x < 120u; ++x)
         if (x < 60u)
            map[y * 120u + x] = 10;

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);

   /* 6：CQP 30 带 ENABLE_DELTA_QP 与 8160 项的图。记录里图长 8160、相对、
    * 上下限 0～51，图的内容与应用的相同（拷进记录之后执行不读应用的内存）。 */
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.rc.Flags = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
   f.codec_data.h264.QPMapValuesCount = 8160u;
   f.codec_data.h264.pRateControlQPMap = map;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      CHECK(record->bytes ==
            sizeof(struct d3d12_video_enc_cmd) + (size_t)8160);
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->qpmap_count == 8160u);
      CHECK(cmd->qpmap_absolute == 0u);
      CHECK(cmd->qpmap_area_min == 0u && cmd->qpmap_area_max == 51u);
      CHECK(cmd->rc_enabled == 0u);
      CHECK(cmd->frame.h264.FrameType == VENC_H264_FRAME_IDR);
      CHECK(cmd->qpmap != NULL && cmd->qpmap != map &&
            memcmp(cmd->qpmap, map, 8160u) == 0);
   }

   /* 7a：项数 8159（比期望少一项）。 */
   frame_restart_list();
   f.codec_data.h264.QPMapValuesCount = 8159u;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0u);
   CHECK(sink_contains("QPMapValuesCount=8159"));
   CHECK(sink_contains("= 8160 entries"));

   /* 7b：项数对、指针为空。 */
   frame_restart_list();
   f.codec_data.h264.QPMapValuesCount = 8160u;
   f.codec_data.h264.pRateControlQPMap = NULL;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(sink_contains("pRateControlQPMap=NULL"));

   /* 7c：第 100 项取 52（相对模式的上界是 51）。 */
   frame_restart_list();
   f.codec_data.h264.pRateControlQPMap = map;
   map[100] = 52;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0u);
   CHECK(sink_contains("pRateControlQPMap[100]=52"));
   CHECK(sink_contains("the relative QP map takes -51..51"));
   map[100] = 0;

   /* 9：ABSOLUTE_QP_MAP、图全 34。记录里是绝对图，帧 QP 取全部取值的均值 34；
    * 入参没有参数结构（DataSize 0）。 */
   frame_restart_list();
   memset(map, 34, sizeof map);
   f.rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_ABSOLUTE_QP_MAP;
   f.rc.ConfigParams.DataSize = 0u;
   f.rc.ConfigParams.pConfiguration_AbsoluteQPMap = NULL;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->qpmap_count == 8160u && cmd->qpmap_absolute == 1u);
      CHECK(cmd->qpmap_frame_qp == 34u);
      CHECK(cmd->qpmap_area_min == 0u && cmd->qpmap_area_max == 51u);
      CHECK(cmd->qpmap != NULL && cmd->qpmap[0] == 34 && cmd->qpmap[8159] == 34);
   }

   /* 9b：开发板实测的参数描述——码率标志不含 ENABLE_EXTENSION1_SUPPORT 时运行时
    * 照抄 DataSize 4、指针传空，照样收下；指针非空而 DataSize 8 时拒。 */
   frame_restart_list();
   f.rc.ConfigParams.DataSize = 4u;
   f.rc.ConfigParams.pConfiguration_AbsoluteQPMap = NULL;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   {
      static const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_ABSOLUTE_QP_MAP_0096
         abs_params = { 0u };

      frame_restart_list();
      f.rc.ConfigParams.DataSize = 8u;
      f.rc.ConfigParams.pConfiguration_AbsoluteQPMap = &abs_params;
      sink_reset();
      frame_record(&f);
      CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
      CHECK(sink_contains("RateControl.ConfigParams.DataSize=8"));
   }
   f.rc.ConfigParams.DataSize = 0u;
   f.rc.ConfigParams.pConfiguration_AbsoluteQPMap = NULL;

   /* 10：ABSOLUTE_QP_MAP 而项数为 0（这一模式的块 QP 全由图给，不能没有图）。 */
   frame_restart_list();
   f.codec_data.h264.QPMapValuesCount = 0u;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(sink_contains("QPMapValuesCount=0"));
   CHECK(sink_contains("= 8160 entries"));

   /* 8：CQP 不带 ENABLE_DELTA_QP 却带了图：不置错误、记录里不带图，写一行原因，
    * 第二次不再写。 */
   frame_restart_list();
   f.rc.Mode = D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP;
   f.rc.ConfigParams.DataSize = sizeof(f.cqp);
   f.rc.ConfigParams.pConfiguration_CQP = &f.cqp;
   f.rc.Flags = 0u;
   f.codec_data.h264.QPMapValuesCount = 8160u;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      CHECK(record->bytes == sizeof(struct d3d12_video_enc_cmd));
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->qpmap_count == 0u && cmd->qpmap == NULL);
      CHECK(cmd->qpmap_area_min == 0u && cmd->qpmap_area_max == 0u);
   }
   CHECK(sink_count("is not used") == 1);

   /* 8b：同一路径而项数与期望不等（8159）：交给编码库的 QPMapValuesCount 是记录里
    * 的图项数 0，库因此不按 QP 图拒绝；记录里同样不带图，原因行不再写。 */
   frame_restart_list();
   f.codec_data.h264.QPMapValuesCount = 8159u;
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_ENCODE_FRAME);
   if (record != NULL) {
      CHECK(record->bytes == sizeof(struct d3d12_video_enc_cmd));
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->qpmap_count == 0u && cmd->qpmap == NULL);
   }
   CHECK(sink_count("is not used") == 1);
   f.codec_data.h264.QPMapValuesCount = 8160u;

   frame_restart_list();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_count("is not used") == 1);

   frame_teardown();
}

static void
case_rc_cfg(void)
{
   struct d3d12_video_enc_cmd_rc rc;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;

   /* 1：缺省的 CBR。目标码率取 MFT 的 2 Mbit/s，帧率 30/1，GOP 60；没有标志时
    * 起始 QP 自动、QP 范围与 I/P 差取库的缺省。 */
   memset(&rc, 0, sizeof(rc));
   rc.mode = VENC_D3D12_RC_CBR;
   rc.target_bit_rate = 2000000u;
   rc.frame_rate_numerator = 30u;
   rc.frame_rate_denominator = 1u;
   memset(&cfg, 0xAA, sizeof(cfg));
   memset(&err, 0xAA, sizeof(err));
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_CONFIGURED);
   CHECK(err.Code == VENC_RC_OK && err.Field == NULL);
   CHECK(cfg.Mode == VENC_RC_MODE_CBR);
   CHECK(cfg.TargetBps == 2000000u && cfg.PeakBps == 0u);
   CHECK(cfg.FpsNum == 30u && cfg.FpsDen == 1u && cfg.GopLen == 60u);
   CHECK(cfg.QpInit == VENC_RC_QP_AUTO);
   CHECK(cfg.QpMinI == 10u && cfg.QpMaxI == VENC_RC_QP_MAX);
   CHECK(cfg.QpMinP == 10u && cfg.QpMaxP == VENC_RC_QP_MAX);
   CHECK(cfg.QpDeltaIp == 2u);
   CHECK(cfg.Width == 1920u && cfg.Height == 1080u);
   CHECK(venc_rc_check_config(&cfg, NULL) == VENC_RC_OK);

   /* 1b：开发板实测 d3d12probe venc_h264_cbr / venc_hevc_cbr 传入的参数：
    * 1920×1080、CBR 4,000,000 bit/s、帧率 30/1、GOP 60、Flags = NONE。
    * 核对换算出的全部字段及首帧 IDR 的初始预算（1,159,420 位）与起始帧 QP（24）。 */
   memset(&rc, 0, sizeof(rc));
   rc.mode = VENC_D3D12_RC_CBR;
   rc.flags = 0u;
   rc.target_bit_rate = 4000000u;
   rc.frame_rate_numerator = 30u;
   rc.frame_rate_denominator = 1u;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_CONFIGURED);
   CHECK(cfg.Mode == VENC_RC_MODE_CBR && cfg.TargetBps == 4000000u &&
         cfg.PeakBps == 0u);
   CHECK(cfg.FpsNum == 30u && cfg.FpsDen == 1u && cfg.GopLen == 60u);
   CHECK(cfg.QpInit == VENC_RC_QP_AUTO);
   CHECK(cfg.QpMinI == 10u && cfg.QpMaxI == 51u &&
         cfg.QpMinP == 10u && cfg.QpMaxP == 51u && cfg.QpDeltaIp == 2u);
   CHECK(cfg.Width == 1920u && cfg.Height == 1080u);
   {
      static VENC_RC_STATE st;
      VENC_RC_FRAME f0;

      CHECK(venc_rc_init(&cfg, &st, NULL) == VENC_RC_OK);
      CHECK(venc_rc_frame_start(&st, VENC_RC_FRAME_I, &f0, NULL) == VENC_RC_OK);
      CHECK(f0.TargetBits == 1159420 && f0.Qp == 24u &&
            f0.QpMin == 10u && f0.QpMax == 51u && f0.RcEnable == 1u);
   }

   /* 2：带 ENABLE_INITIAL_QP（30）与 ENABLE_QP_RANGE（20～40）。 */
   rc.flags = (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_INITIAL_QP |
              (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_QP_RANGE;
   rc.initial_qp = 30u;
   rc.min_qp = 20u;
   rc.max_qp = 40u;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_CONFIGURED);
   CHECK(cfg.QpInit == 30);
   CHECK(cfg.QpMinI == 20u && cfg.QpMaxI == 40u);
   CHECK(cfg.QpMinP == 20u && cfg.QpMaxP == 40u);
   CHECK(venc_rc_check_config(&cfg, NULL) == VENC_RC_OK);

   /* 3：VBR 4 Mbit/s 平均、6 Mbit/s 峰值。 */
   memset(&rc, 0, sizeof(rc));
   rc.mode = VENC_D3D12_RC_VBR;
   rc.target_bit_rate = 4000000u;
   rc.peak_bit_rate = 6000000u;
   rc.frame_rate_numerator = 30u;
   rc.frame_rate_denominator = 1u;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1280u, 720u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_CONFIGURED);
   CHECK(cfg.Mode == VENC_RC_MODE_PEAK_VBR);
   CHECK(cfg.TargetBps == 4000000u && cfg.PeakBps == 6000000u);
   CHECK(cfg.Width == 1280u && cfg.Height == 720u);
   CHECK(venc_rc_check_config(&cfg, NULL) == VENC_RC_OK);

   /* 4：CQP 22/26/30 不进码率控制，出参不动（执行时 I 帧取 22、P 帧取 26）。 */
   memset(&rc, 0, sizeof(rc));
   rc.mode = VENC_D3D12_RC_CQP;
   rc.cqp_intra = 22u;
   rc.cqp_inter = 26u;
   rc.cqp_bidir = 30u;
   rc.frame_rate_numerator = 30u;
   rc.frame_rate_denominator = 1u;
   memset(&cfg, 0xAA, sizeof(cfg));
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_FIXED_QP);
   CHECK(cfg.Mode == 0xAAAAAAAAu);

   /* 5：四个拒绝。VBV 容量与 QP 图没有报支持位；帧率分母 0 与 2^33 的码率由
    * 编码库与 32 位宽度分别拒绝。 */
   memset(&rc, 0, sizeof(rc));
   rc.mode = VENC_D3D12_RC_CBR;
   rc.target_bit_rate = 2000000u;
   rc.frame_rate_numerator = 30u;
   rc.frame_rate_denominator = 1u;
   rc.flags = (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_1_ENABLE_VBV_SIZES;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_REJ_FLAGS);
   CHECK(err.Code == D3D12_VIDEO_ENC_RC_REJ_FLAGS);
   CHECK(strcmp(err.Field, "RateControl.Flags") == 0 && err.Value == 0x20u);

   rc.flags = (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_FRAME_ANALYSIS;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_REJ_FLAGS);
   CHECK(err.Value == 0x2u);

   /* 逐块 QP 调整是报出支持位的一项：CQP 带它通过。 */
   rc.flags = (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_DELTA_QP;
   rc.mode = VENC_D3D12_RC_CQP;
   rc.cqp_intra = rc.cqp_inter = rc.cqp_bidir = 30u;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_FIXED_QP);
   rc.mode = VENC_D3D12_RC_CBR;
   rc.flags = 0u;
   rc.frame_rate_denominator = 0u;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_REJ_CONFIG);
   CHECK(err.Code == VENC_RC_REJ_FPS);
   CHECK(strcmp(err.Field, "fps_den") == 0 && err.Value == 0u);

   rc.frame_rate_denominator = 1u;
   rc.target_bit_rate = 1ull << 33;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_REJ_RATE);
   CHECK(strcmp(err.Field,
                "RateControl.ConfigParams.pConfiguration_CBR->TargetBitRate") == 0);
   CHECK(err.Value == (1ull << 33));

   /* 起始 QP 是 32 位无符号数，编码库的字段是有符号数：带 ENABLE_INITIAL_QP 时
    * 0xFFFFFFFF 不能当成自动（-1）。 */
   rc.target_bit_rate = 2000000u;
   rc.flags = (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAG_0080_ENABLE_INITIAL_QP;
   rc.initial_qp = 0xFFFFFFFFu;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_REJ_CONFIG);
   CHECK(err.Code == VENC_RC_REJ_QP);
   CHECK(strcmp(err.Field,
                "RateControl.ConfigParams.pConfiguration_CBR->InitialQP") == 0);
   CHECK(err.Value == 0xFFFFFFFFu);
   rc.flags = 0u;
   rc.initial_qp = 0u;

   /* 6：绝对 QP 图（0）换固定 QP 结论；QVBR 4 与枚举外的 5 仍拒绝。 */
   rc.target_bit_rate = 2000000u;
   rc.mode = VENC_D3D12_RC_ABSOLUTE_QP_MAP;
   rc.flags = 0u;
   memset(&cfg, 0xAA, sizeof(cfg));
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_QP_MAP_ABS);
   CHECK(cfg.Mode == 0xAAAAAAAAu);
   rc.mode = VENC_D3D12_RC_QVBR;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_REJ_MODE);
   CHECK(err.Value == 4u);
   rc.mode = 5u;
   CHECK(d3d12_video_enc_rc_cfg(&rc, 1920u, 1080u, 60u, &cfg, &err) ==
         D3D12_VIDEO_ENC_RC_REJ_MODE);
   CHECK(err.Value == 5u);
}

/* ---- 编码元数据的解析 ------------------------------------------------------ */

/* 假后端记下的第 n 次缓冲拷贝（"cmd:copy_buffer"）；没有回 NULL。记录上限之外的
 * 拷贝不记（只计数），因此只用于前几次。 */
static const struct d3d12_fake_backend_cmd_call *
resolve_copy_call(unsigned n)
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

/* 解析的入参：mesa 在第二条编码队列上的那一组（编码标准、profile、输入格式、
 * 分辨率、不透明缓冲）。profile 与分辨率由解析入口只进日志，仍按 mesa 的填法
 * 给全。 */
static void
resolve_inputs_h264(
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 *in,
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 *profile, D3D12DDI_HRESOURCE opaque)
{
   memset(in, 0, sizeof(*in));
   *profile = D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
   in->EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   in->EncoderProfile.DataSize = sizeof(*profile);
   in->EncoderProfile.pH264Profile = profile;
   in->EncoderInputFormat = DXGI_FORMAT_NV12;
   in->EncodedPictureEffectiveResolution.Width = 1920u;
   in->EncodedPictureEffectiveResolution.Height = 1080u;
   in->HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer = opaque;
   in->HWLayoutEncoderMetadataDrvBuffer.Offset = 0u;
}

/* 调一次 pfnResolveEncoderOutputMetadata。 */
static void
resolve_record(
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 *in,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 *out)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;
   frame_encode_table.pfnResolveEncoderOutputMetadata(hList, in, out);
}

/* 一次解析录制的拒绝：关闭并重新开始录制、清日志、调一次解析，核对列表进入出错
 * 态、没有录下记录、日志含 needle。 */
static void
expect_resolve_reject(
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 *in,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 *out,
   const char *needle)
{
   frame_restart_list();
   sink_reset();
   resolve_record(in, out);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0);
   CHECK(sink_contains(needle));
}

/* 用例 1～4：解析的录制（记录内容、96 字节的拷贝、三处拒绝）。 */
static void
case_resolve_metadata_record(void)
{
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 out;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 profile_h264;
   D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080 profile_hevc;
   struct d3d12_resource *opaque =
      (struct d3d12_resource *)frame_res_mem[FRAME_RES_METADATA];
   struct d3d12_resource *readable =
      (struct d3d12_resource *)frame_res_mem[FRAME_RES_METADATA_READABLE];
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_cmd_companion *segment;
   const struct d3d12_fake_backend_cmd_call *copy;
   D3D12DDI_HRESOURCE h_opaque, h_readable;
   uint64_t opaque_base, readable_base;

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);
   CHECK(frame_encode_table.pfnResolveEncoderOutputMetadata != NULL);
   h_opaque = frame_handle(FRAME_RES_METADATA);
   memset(&h_readable, 0, sizeof(h_readable));
   h_readable.pDrvPrivate = frame_res_mem[FRAME_RES_METADATA_READABLE];
   opaque_base = d3d12_resource_offset(opaque);
   readable_base = d3d12_resource_offset(readable);

   /* 第 1 行：mesa 的解析入参（H.264 1920×1080、两个 Offset 0）。录成的是这一段
    * 伴随段：一条记录、一条命令缓冲。 */
   resolve_inputs_h264(&in, &profile_h264, h_opaque);
   memset(&out, 0, sizeof(out));
   out.ResolvedLayoutEncoderMetadataDrvBuffer.hDrvBuffer = h_readable;
   sink_reset();
   resolve_record(&in, &out);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(frame_list()) == 1u);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   segment = record != NULL ? d3d12_video_cmd_payload(record) : NULL;
   CHECK(segment != NULL && segment->count == 1u &&
         segment->cmdbufs[0] != NULL);

   /* 拷贝的内容：96 字节，源是不透明缓冲、目的是可读缓冲，两侧的偏移都相对所在
    * 堆的整块 VkBuffer。 */
   CHECK(D3D12_VIDEO_ENC_METADATA_READABLE_BYTES == 96u);
   copy = resolve_copy_call(0u);
   CHECK(copy != NULL);
   if (copy != NULL) {
      CHECK(copy->src_buffer == d3d12_resource_backend_buffer(opaque, NULL));
      CHECK(copy->src_offset == opaque_base);
      CHECK(copy->dst_buffer == d3d12_resource_backend_buffer(readable, NULL));
      CHECK(copy->dst_offset == readable_base);
      CHECK(copy->size == D3D12_VIDEO_ENC_METADATA_READABLE_BYTES);
   }

   /* 两个 Offset 都不是 0 时，拷贝的源偏移与目的偏移各加上自己的 Offset。 */
   frame_restart_list();
   in.HWLayoutEncoderMetadataDrvBuffer.Offset = 8u;
   out.ResolvedLayoutEncoderMetadataDrvBuffer.Offset = 16u;
   resolve_record(&in, &out);
   CHECK(d3d12_video_list_record_count(frame_list()) == 1u);
   copy = resolve_copy_call(1u);
   CHECK(copy != NULL);
   if (copy != NULL) {
      CHECK(copy->src_offset == opaque_base + 8u);
      CHECK(copy->dst_offset == readable_base + 16u);
      CHECK(copy->size == D3D12_VIDEO_ENC_METADATA_READABLE_BYTES);
   }

   /* 第 2 行：不透明一侧的 Offset 不按 8 对齐。 */
   in.HWLayoutEncoderMetadataDrvBuffer.Offset = 4u;
   out.ResolvedLayoutEncoderMetadataDrvBuffer.Offset = 0u;
   expect_resolve_reject(&in, &out, "HWLayoutEncoderMetadataDrvBuffer");
   CHECK(sink_contains("Offset=4"));

   /* 第 2 行后半：可读缓冲只有 64 字节，放不下 96 字节的布局。 */
   frame_destroy_resource(FRAME_RES_METADATA_READABLE);
   CHECK(frame_create_buffer(FRAME_RES_METADATA_READABLE, 64u) == S_OK);
   in.HWLayoutEncoderMetadataDrvBuffer.Offset = 0u;
   expect_resolve_reject(&in, &out, "ResolvedLayoutEncoderMetadataDrvBuffer");
   CHECK(sink_contains("the buffer is 64 bytes wide"));
   frame_destroy_resource(FRAME_RES_METADATA_READABLE);
   CHECK(frame_create_buffer(FRAME_RES_METADATA_READABLE,
                             FRAME_METADATA_READABLE_BYTES) == S_OK);

   /* 第 3 行：AV1 与表外的编码标准各有一次拒绝，原因行写出取值。 */
   in.EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0095_AV1;
   expect_resolve_reject(&in, &out, "EncoderCodec=2");
   in.EncoderCodec = (D3D12DDI_VIDEO_ENCODER_CODEC_0080)7;
   expect_resolve_reject(&in, &out, "EncoderCodec=7");

   /* 两个入参指针为空。 */
   in.EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   expect_resolve_reject(NULL, &out, "pInputArguments=NULL");
   expect_resolve_reject(&in, NULL, "pOutputArguments=NULL");

   /* HEVC 同样录一段：解析只搬字节，不按编码标准分支。 */
   frame_restart_list();
   memset(&in, 0, sizeof(in));
   memset(&profile_hevc, 0, sizeof(profile_hevc));
   profile_hevc = D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080_MAIN;
   in.EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_HEVC;
   in.EncoderProfile.DataSize = sizeof(profile_hevc);
   in.EncoderProfile.pHEVCProfile = &profile_hevc;
   in.EncoderInputFormat = DXGI_FORMAT_NV12;
   in.EncodedPictureEffectiveResolution.Width = 1920u;
   in.EncodedPictureEffectiveResolution.Height = 1080u;
   in.HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer = h_opaque;
   memset(&out, 0, sizeof(out));
   out.ResolvedLayoutEncoderMetadataDrvBuffer.hDrvBuffer = h_readable;
   resolve_record(&in, &out);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(frame_list()) == 1u);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);

   frame_teardown();
}

/* ---- 0103 与 0102 版编码入口的对照 ------------------------------------------ */

/* 一条编码记录的对照副本：记录种类、载荷字节数与载荷（编码记录的元数据暂存槽
 * 按次录制各取一个，四次比较前清零），以及紧随其后的伴随段的条数。 */
struct enc_record_copy {
   int kind;
   size_t bytes;
   struct d3d12_video_enc_cmd cmd;
   int saw_companion;
   uint32_t companion_count;
};

/* 取列表里的第一条编码记录（与紧随的伴随段）。没有记录或种类不对时 saw_companion
 * 为 0，调用方按字段核对。 */
static void
enc_record_capture(struct enc_record_copy *copy)
{
   const struct d3d12_video_cmd_record *record;

   memset(copy, 0, sizeof(*copy));
   record = d3d12_video_list_first_record(frame_list());
   if (record == NULL)
      return;
   copy->kind = (int)record->kind;
   copy->bytes = record->bytes;
   if (record->kind != D3D12_VIDEO_CMD_ENCODE_FRAME ||
       record->bytes != sizeof(struct d3d12_video_enc_cmd))
      return;
   memcpy(&copy->cmd, d3d12_video_cmd_payload(record), sizeof(copy->cmd));
   /* 元数据暂存槽按次录制各取一个（槽号、槽内偏移、CPU 指针与整块缓冲都不同），
    * 比较前清零。 */
   copy->cmd.meta_slot = 0u;
   copy->cmd.meta_slot_offset = 0u;
   copy->cmd.meta_slot_cpu = NULL;
   copy->cmd.meta_slot_buffer = NULL;

   record = record->next;
   if (record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION &&
       record->bytes == sizeof(struct d3d12_video_cmd_companion)) {
      const struct d3d12_video_cmd_companion *segment =
         d3d12_video_cmd_payload(record);

      copy->saw_companion = 1;
      copy->companion_count = segment->count;
   }
}

/* 从 0082_0 版的编码入参串出 0103 版的入参：图像控制描述的四项（含编解码数据的
 * 指针）、输入纹理与两个子资源字段，可选元数据为 NONE；新版另有运动矢量、脏区
 * 域、纹理 QP 图与帧分析四项，都取缺省值。 */
static void
enc_input_0103(
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0 *out,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 *in)
{
   memset(out, 0, sizeof(*out));
   out->SequenceControlDesc = in->SequenceControlDesc;
   out->PictureControlDesc.IntraRefreshFrameIndex =
      in->PictureControlDesc.IntraRefreshFrameIndex;
   out->PictureControlDesc.Flags = in->PictureControlDesc.Flags;
   out->PictureControlDesc.PictureControlCodecData.DataSize =
      in->PictureControlDesc.PictureControlCodecData.DataSize;
   out->PictureControlDesc.PictureControlCodecData.pH264PicData =
      in->PictureControlDesc.PictureControlCodecData.pH264PicData;
   out->PictureControlDesc.ReferenceFrames =
      in->PictureControlDesc.ReferenceFrames;
   out->hDrvInputTexture2D = in->hDrvInputTexture2D;
   out->InputFrameSubresource = in->InputFrameSubresource;
   out->CurrentFrameBitstreamMetadataSize =
      in->CurrentFrameBitstreamMetadataSize;
   out->OptionalMetadata =
      D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE;
}

/* 从 0080_2 版的输出参数串出 0102 版的输出参数：第一项的整帧通知与码流缓冲、
 * 重建帧与不透明元数据缓冲；新加的帧分析重建帧取缺省值。 */
static void
enc_output_0102(
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0 *out,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 *in)
{
   memset(out, 0, sizeof(*out));
   out->CompressedBitstream.NotificationMode =
      D3D12DDI_VIDEO_ENCODER_COMPRESSED_BITSTREAM_NOTIFICATION_MODE_0102_FULL_FRAME;
   out->CompressedBitstream.FrameOutputBuffer = in->CompressedBitstream;
   out->ReconstructedPicture = in->ReconstructedPicture;
   out->HWLayoutEncoderMetadataDrvBuffer =
      in->HWLayoutEncoderMetadataDrvBuffer;
}

/* 调一次 0103 版的 pfnEncodeFrame。 */
static void
enc_frame_record_0103(
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0 *in,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0 *out)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HVIDEOENCODER_0080 hEnc;
   D3D12DDI_HVIDEOENCODERHEAP_0080 hHeap;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;
   memset(&hEnc, 0, sizeof(hEnc));
   hEnc.pDrvPrivate = enc_mem;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   d3d12_ddi_0103_pfnEncodeFrame(hList, hEnc, hHeap, in, out);
}

/* 调的这几次拒绝经 pfnSetCommandListErrorCb 报给运行时的码：取假运行时记下的
 * 命令列表错误回调条数，核对最后一条的目标与码。 */
static void
check_error_reported(HRESULT hr)
{
   int n = d3d12_fake_rt_cmdlist_count(&rt);
   const struct d3d12_fake_rt_cmdlist_cb *rec =
      n > 0 ? d3d12_fake_rt_cmdlist(&rt, n - 1) : NULL;

   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(rec->hr == hr);
      CHECK(rec->command_list != NULL);
   }
}

/* 同一帧（mesa 的 H.264 IDR，1920×1080）经 0082_0 基表入口与 0103 版入口：
 * 录下的记录与载荷逐字节相同（元数据暂存槽除外）。 */
static void
case_encode_0103_same(void)
{
   struct frame_inputs f;
   struct enc_record_copy base, new;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0 in6;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0 out6;

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);

   /* 基表入口（0082_0）：一条编码记录与一段伴随段。 */
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   enc_record_capture(&base);

   /* 0103 版入口：同一帧，参数由 0082_0 版串出。 */
   frame_restart_list();
   enc_input_0103(&in6, &f.in);
   enc_output_0102(&out6, &f.out);
   sink_reset();
   enc_frame_record_0103(&in6, &out6);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   enc_record_capture(&new);

   /* 记录种类、字节数与载荷（换算出的编码库入参、资源句柄与输入直读判定）逐字节
    * 相同，伴随段的条数也相同。 */
   CHECK(base.kind == (int)D3D12_VIDEO_CMD_ENCODE_FRAME);
   CHECK(base.kind == new.kind);
   CHECK(base.bytes == sizeof(struct d3d12_video_enc_cmd));
   CHECK(base.bytes == new.bytes);
   CHECK(memcmp(&base.cmd, &new.cmd, sizeof(base.cmd)) == 0);
   CHECK(base.saw_companion && new.saw_companion);
   CHECK(base.companion_count == 1u && new.companion_count == 1u);
   CHECK(!sink_contains("reject"));

   frame_teardown();
}

/* 0102 版 pfnResolveEncoderOutputMetadata：与 0082_0 版录下的同一段伴随拷贝相同。 */
static void
case_resolve_0102_same(void)
{
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 out;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0102_0 in6;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0102_0 out6;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 profile;
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_cmd_companion *segment;
   const struct d3d12_fake_backend_cmd_call *copy_a, *copy_b;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRESOURCE h_opaque, h_readable;

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);
   h_opaque = frame_handle(FRAME_RES_METADATA);
   memset(&h_readable, 0, sizeof(h_readable));
   h_readable.pDrvPrivate = frame_res_mem[FRAME_RES_METADATA_READABLE];
   resolve_inputs_h264(&in, &profile, h_opaque);
   memset(&out, 0, sizeof(out));
   out.ResolvedLayoutEncoderMetadataDrvBuffer.hDrvBuffer = h_readable;

   /* 基表入口（0080_2）：一段伴随段与一次 96 字节的拷贝。 */
   sink_reset();
   resolve_record(&in, &out);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   segment = record != NULL ? d3d12_video_cmd_payload(record) : NULL;
   CHECK(segment != NULL && segment->count == 1u);
   copy_a = resolve_copy_call(0u);

   /* 0102 版入口：同样的输入输出（可选元数据 NONE）。 */
   frame_restart_list();
   memset(&in6, 0, sizeof(in6));
   in6.EncoderCodec = in.EncoderCodec;
   in6.EncoderProfile = in.EncoderProfile;
   in6.EncoderInputFormat = in.EncoderInputFormat;
   in6.EncodedPictureEffectiveResolution =
      in.EncodedPictureEffectiveResolution;
   in6.HWLayoutEncoderMetadataDrvBuffer = in.HWLayoutEncoderMetadataDrvBuffer;
   in6.OptionalMetadata =
      D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE;
   memset(&out6, 0, sizeof(out6));
   out6.ResolvedLayoutEncoderMetadataDrvBuffer =
      out.ResolvedLayoutEncoderMetadataDrvBuffer;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;
   sink_reset();
   d3d12_ddi_0103_pfnResolveEncoderOutputMetadata(hList, &in6, &out6);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   segment = record != NULL ? d3d12_video_cmd_payload(record) : NULL;
   CHECK(segment != NULL && segment->count == 1u);

   /* 两次录下的拷贝逐项相同：源、目的、两侧偏移与 96 字节。 */
   copy_b = resolve_copy_call(1u);
   CHECK(copy_a != NULL && copy_b != NULL);
   if (copy_a != NULL && copy_b != NULL) {
      CHECK(copy_a->name != NULL && copy_b->name != NULL &&
            strcmp(copy_a->name, copy_b->name) == 0);
      CHECK(copy_a->src_buffer == copy_b->src_buffer);
      CHECK(copy_a->dst_buffer == copy_b->dst_buffer);
      CHECK(copy_a->src_offset == copy_b->src_offset);
      CHECK(copy_a->dst_offset == copy_b->dst_offset);
      CHECK(copy_a->size == copy_b->size);
      CHECK(copy_a->size == D3D12_VIDEO_ENC_METADATA_READABLE_BYTES);
   }

   /* 可选元数据开一位（SATD）：拒绝，列表进入出错态，经 pfnSetCommandListErrorCb
    * 报 E_INVALIDARG，没有录下记录。 */
   frame_restart_list();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   in6.OptionalMetadata =
      D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_SATD_MAP;
   d3d12_ddi_0103_pfnResolveEncoderOutputMetadata(hList, &in6, &out6);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0u);
   CHECK(sink_contains("OptionalMetadata=0x2 is not the default"));
   CHECK(sink_contains("the optional metadata is not supported by this driver"));
   check_error_reported(E_INVALIDARG);

   frame_teardown();
}

/* 0103 版的拒绝：纹理 QP 图给出缓冲时拒绝（真实列表、置出错态并经
 * pfnSetCommandListErrorCb 报 E_INVALIDARG），新增项 pfnResolveInputParamLayout
 * 写原因并报 E_NOTIMPL。 */
static void
case_encode_0103_reject(void)
{
   struct frame_inputs f;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0 in6;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0 out6;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_INPUT_ARGUMENTS_0103_0 lin;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_OUTPUT_ARGUMENTS_0103_0
      lout;
   D3D12DDI_HCOMMANDLIST hList;

   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   frame_inputs_apply(&f);
   enc_input_0103(&in6, &f.in);
   enc_output_0102(&out6, &f.out);

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;

   /* 纹理 QP 图不是空句柄。 */
   frame_restart_list();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   in6.PictureControlDesc.QuantizationTextureMap.hDrvOpaqueLayoutBuffer =
      frame_handle(FRAME_RES_INPUT);
   enc_frame_record_0103(&in6, &out6);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0u);
   CHECK(sink_contains("PictureControlDesc.QuantizationTextureMap="));
   CHECK(sink_contains("quantization texture maps are not supported"));
   check_error_reported(E_INVALIDARG);

   /* 可选元数据开一位（QPMap）。 */
   memset(&in6.PictureControlDesc.QuantizationTextureMap, 0,
          sizeof in6.PictureControlDesc.QuantizationTextureMap);
   frame_restart_list();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   in6.OptionalMetadata =
      D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_QP_MAP;
   enc_frame_record_0103(&in6, &out6);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0u);
   CHECK(sink_contains("OptionalMetadata=0x1 is not the default"));
   check_error_reported(E_INVALIDARG);

   /* 新增项 pfnResolveInputParamLayout：原因行与实现一致，报 E_NOTIMPL。 */
   frame_restart_list();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(&lin, 0, sizeof(lin));
   memset(&lout, 0, sizeof(lout));
   d3d12_ddi_0103_pfnResolveInputParamLayout(hList, &lin, &lout);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(frame_list()) == 0u);
   CHECK(sink_contains("pfnResolveInputParamLayout: input map resolve is not "
                       "supported (D3D12DDICAPS_TYPE_VIDEO 51 "
                       "IsSupported=FALSE)"));
   CHECK(!sink_contains("the command is not recorded"));
   check_error_reported(E_NOTIMPL);

   frame_teardown();
}

/*
 * H.264 长期参考与 MMCO / L0 修改的录制：
 * - VideoEncodeH264Ltr 键里没有这个值（缺省开）、写 1（开）：L1T1 IDR、L1T1 P、
 *   L1T2 T1 非参考 P 录下规范化的 RefMark，空指针伴非零条数与超上限按字段拒绝；
 * - VideoEncodeH264Ltr 显式写 0（关）：拒收 adaptive / MMCO / L0 修改。
 */
static void
case_encode_frame_h264_ltr(void)
{
   struct frame_inputs f;
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_enc_cmd *cmd;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0 mmco[4];
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0 mods[2];

   /* 1. 开关关：MMCO 与 L0 修改仍拒收。 */
   g_h264_ltr_on = 0;
   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);
   memset(mmco, 0, sizeof(mmco));
   mmco[0].memory_management_control_operation = 6u;
   mmco[1].memory_management_control_operation = 0u;
   memset(mods, 0, sizeof(mods));
   mods[0].modification_of_pic_nums_idc = 2u;
   mods[1].modification_of_pic_nums_idc = 3u;

   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
   expect_reject(&f, "adaptive_ref_pic_marking_mode_flag");

   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   frame_inputs_h264_p(&f);
   f.codec_data.h264.List0RefPicModificationsCount = 2u;
   f.codec_data.h264.pList0RefPicModifications = mods;
   expect_reject(&f, "List0RefPicModificationsCount");
   frame_teardown();

   /* 2. 键里没有这个值（缺省）：这个开关缺省开，IDR 的长期参考标记照写。 */
   g_h264_ltr_on = -1;
   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);

   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   sink_reset();
   frame_record(&f);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->frame.h264.RefMark.LongTermReferenceFlag == 1u);
      CHECK(cmd->frame.h264.RefMark.Adaptive == 0u);
   }
   frame_teardown();

   /* 3. 开关开：L1T1 IDR、L1T1 P、L1T2 T1 非参考 P 录制成功并带出 RefMark。 */
   g_h264_ltr_on = 1;
   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);

   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->frame.h264.RefMark.LongTermReferenceFlag == 1u);
      CHECK(cmd->frame.h264.RefMark.Adaptive == 0u);
      CHECK(cmd->frame.h264.RefMark.MmcoCount == 0u);
   }

   /* L1T1 P：[{4,1},{6,0},{0}] + L0 mod [{2,0},{3}] + LTR 描述符。 */
   frame_restart_list();
   memset(mmco, 0, sizeof(mmco));
   mmco[0].memory_management_control_operation = 4u;
   mmco[0].max_long_term_frame_idx_plus1 = 1u;
   mmco[1].memory_management_control_operation = 6u;
   mmco[1].long_term_frame_idx = 0u;
   mmco[2].memory_management_control_operation = 0u;
   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   frame_inputs_h264_p(&f);
   f.descriptors.h264[0].IsLongTermReference = TRUE;
   f.descriptors.h264[0].LongTermPictureIdx = 0u;
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 3u;
   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
   f.codec_data.h264.List0RefPicModificationsCount = 2u;
   f.codec_data.h264.pList0RefPicModifications = mods;
   sink_reset();
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->frame.h264.RefMark.L0Mod.Flag == 1u &&
            cmd->frame.h264.RefMark.L0Mod.Idc == 2u &&
            cmd->frame.h264.RefMark.L0Mod.Num == 0u);
      CHECK(cmd->frame.h264.RefMark.Adaptive == 1u &&
            cmd->frame.h264.RefMark.MmcoCount == 2u);
      CHECK(cmd->frame.h264.RefMark.Mmco[0].Op == 4u &&
            cmd->frame.h264.RefMark.Mmco[0].Param == 1u);
      CHECK(cmd->frame.h264.RefMark.Mmco[1].Op == 6u &&
            cmd->frame.h264.RefMark.Mmco[1].Param == 0u);
   }

   /* L1T2 T1 非参考 P：Flags=NONE + adaptive=1 + [{0}] + L0 mod [{2,0},{3}]。 */
   frame_restart_list();
   f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_NONE;
   f.recon.pDrvPrivate = NULL;
   mmco[0].memory_management_control_operation = 0u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 1u;
   frame_record(&f);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   record = d3d12_video_list_first_record(frame_list());
   CHECK(record != NULL);
   if (record != NULL) {
      cmd = d3d12_video_cmd_payload(record);
      CHECK(cmd->frame.h264.NonRef == 1u);
      CHECK(cmd->frame.h264.RefMark.Adaptive == 0u);
      CHECK(cmd->frame.h264.RefMark.MmcoCount == 0u);
      CHECK(cmd->frame.h264.RefMark.L0Mod.Flag == 1u);
   }

   /* 空指针伴非零条数与 4 条实操作 MMCO 拒绝。 */
   f.pic.Flags = D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE;
   f.recon = frame_handle(FRAME_RES_RECON);
   f.codec_data.h264.pRefPicMarkingOperationsCommands = NULL;
   expect_reject(&f, "pRefPicMarkingOperationsCommands");

   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;
   f.codec_data.h264.pList0RefPicModifications = NULL;
   expect_reject(&f, "pList0RefPicModifications");

   f.codec_data.h264.pList0RefPicModifications = mods;
   mmco[0].memory_management_control_operation = 1u;
   mmco[1].memory_management_control_operation = 2u;
   mmco[2].memory_management_control_operation = 4u;
   mmco[3].memory_management_control_operation = 6u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 4u;
   expect_reject(&f, "RefPicMarkingOperationsCommandsCount");

   frame_teardown();
   g_h264_ltr_on = -1;
}


/* Edge/Chromium D3D12VideoEncoderWrapper 的单列表编码加解析路径：
 * 码流与解析输出建在 READBACK（L0 + WRITE_BACK）堆上，同一张编码命令列表依次录
 * EncodeFrame（POC2 + LTR IDR）→ ResourceBarrier(opaque metadata WRITE->READ) →
 * ResolveEncoderOutputMetadata。复用同一伴随命令缓冲时必须在元数据写入与解析拷贝之间
 * 插入 TRANSFER_WRITE -> TRANSFER_READ 屏障，避免 Mali CSF 计算拷贝 RAW 竞争；单独在
 * 另一张空列表上录解析时不插多余屏障；后端屏障失败时列表置错。 */
static void
case_encode_resolve_same_list(void)
{
   struct frame_inputs f;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0 mmco[2];
   D3D12DDIARG_RESOURCE_BARRIER_0022 barrier;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 rin;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 rout;
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 profile_h264;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRESOURCE h_opaque, h_readable;
   struct d3d12_resource *bs_res, *opaque_res, *readable_res;
   void *bs_buf, *opaque_buf, *readable_buf;
   int start, end, i;
   int seen_poc2 = -1, seen_meta = -1, seen_barrier = -1, seen_resolve = -1;
   int standalone_barriers = 0;

   g_h264_ltr_on = 1;
   frame_setup(D3D12_VIDEO_ENC_CODEC_H264);

   /* 码流与解析输出换成 READBACK 堆（L0 + WRITE_BACK），与 Edge 158 一致。 */
   frame_destroy_resource(FRAME_RES_BITSTREAM);
   frame_destroy_resource(FRAME_RES_METADATA_READABLE);
   CHECK(frame_create_buffer_readback(FRAME_RES_BITSTREAM,
                                      FRAME_BITSTREAM_BYTES) == S_OK);
   CHECK(frame_create_buffer_readback(FRAME_RES_METADATA_READABLE,
                                      FRAME_METADATA_READABLE_BYTES) == S_OK);

   bs_res = (struct d3d12_resource *)frame_res_mem[FRAME_RES_BITSTREAM];
   opaque_res = (struct d3d12_resource *)frame_res_mem[FRAME_RES_METADATA];
   readable_res =
      (struct d3d12_resource *)frame_res_mem[FRAME_RES_METADATA_READABLE];
   bs_buf = d3d12_resource_backend_buffer(bs_res, NULL);
   opaque_buf = d3d12_resource_backend_buffer(opaque_res, NULL);
   readable_buf = d3d12_resource_backend_buffer(readable_res, NULL);
   CHECK(bs_buf != NULL && opaque_buf != NULL && readable_buf != NULL);

   h_opaque = frame_handle(FRAME_RES_METADATA);
   memset(&h_readable, 0, sizeof(h_readable));
   h_readable.pDrvPrivate = frame_res_mem[FRAME_RES_METADATA_READABLE];

   frame_inputs_h264_idr(&f);
   f.input = frame_handle(FRAME_RES_INPUT);
   f.recon = frame_handle(FRAME_RES_RECON);
   f.ref = frame_handle(FRAME_RES_REF);
   f.bitstream = frame_handle(FRAME_RES_BITSTREAM);
   f.metadata = frame_handle(FRAME_RES_METADATA);
   f.gop.h264.pic_order_cnt_type = 2u;
   f.gop.h264.log2_max_pic_order_cnt_lsb_minus4 = 0u;
   f.codec_data.h264.adaptive_ref_pic_marking_mode_flag = 1u;
   memset(mmco, 0, sizeof(mmco));
   mmco[0].memory_management_control_operation = 6u;
   mmco[1].memory_management_control_operation = 0u;
   f.codec_data.h264.RefPicMarkingOperationsCommandsCount = 2u;
   f.codec_data.h264.pRefPicMarkingOperationsCommands = mmco;

   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Transition.hResource = h_opaque;
   barrier.Transition.Subresource = 0xFFFFFFFFu;
   barrier.Transition.StateBefore =
      D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_WRITE;
   barrier.Transition.StateAfter =
      D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_READ;

   resolve_inputs_h264(&rin, &profile_h264, h_opaque);
   memset(&rout, 0, sizeof(rout));
   rout.ResolvedLayoutEncoderMetadataDrvBuffer.hDrvBuffer = h_readable;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = frame_list_mem;

   sink_reset();
   start = d3d12_fake_backend_cmd_call_count();
   frame_record(&f);
   frame_encode_table.pfnResourceBarrier(hList, 1u, &barrier);
   resolve_record(&rin, &rout);
   end = d3d12_fake_backend_cmd_call_count();

   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   for (i = start; i < end; ++i) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c == NULL || c->name == NULL)
         continue;
      if (strcmp(c->name, "cmd:copy_buffer") == 0) {
         if (c->dst_buffer == bs_buf && seen_poc2 < 0)
            seen_poc2 = i;
         else if (c->dst_buffer == opaque_buf && seen_meta < 0)
            seen_meta = i;
         else if (c->src_buffer == opaque_buf && c->dst_buffer == readable_buf &&
                  seen_resolve < 0)
            seen_resolve = i;
      } else if (strcmp(c->name, "cmd:barrier") == 0 && seen_meta >= 0 &&
                 seen_resolve < 0 && seen_barrier < 0) {
         CHECK(c->src_stages == D3D12_CMD_STAGE_ALL_TRANSFER);
         CHECK(c->src_access == D3D12_CMD_ACCESS_TRANSFER_WRITE);
         CHECK(c->dst_stages == D3D12_CMD_STAGE_ALL_TRANSFER);
         CHECK(c->dst_access == D3D12_CMD_ACCESS_TRANSFER_READ);
         seen_barrier = i;
      }
   }
   CHECK(seen_poc2 >= 0 && seen_meta > seen_poc2 &&
         seen_barrier > seen_meta && seen_resolve > seen_barrier);

   /* 后端 cmd_barrier 失败时单列表解析置错。 */
   frame_restart_list();
   frame_record(&f);
   d3d12_fake_backend_fail_cmd_barrier(E_OUTOFMEMORY);
   resolve_record(&rin, &rout);
   d3d12_fake_backend_fail_cmd_barrier(S_OK);
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_ERROR);

   /* 独立空列表上单独录解析（HMFT / d3d12probe 双队列模式）不插多余屏障。 */
   frame_restart_list();
   start = d3d12_fake_backend_cmd_call_count();
   resolve_record(&rin, &rout);
   end = d3d12_fake_backend_cmd_call_count();
   CHECK(d3d12_video_list_state(frame_list()) == D3D12_CMD_LIST_STATE_RECORDING);
   for (i = start; i < end; ++i) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && c->name != NULL && strcmp(c->name, "cmd:barrier") == 0)
         standalone_barriers++;
   }
   CHECK(standalone_barriers == 0);

   frame_teardown();
   g_h264_ltr_on = -1;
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

   case_encoder_create();
   case_encoder_heap();
   case_encoder_heap_desc();
   case_recon_layout();
   case_metadata_layout();
   case_second_block_failure();
   case_encoder_heap_roi();
   case_fourth_block_failure();
   case_qpmap_record();
   case_encode_frame_record();
   case_encode_frame_two_descriptors();
   case_encode_frame_gop_and_hevc_refs();
   case_encode_frame_reject();
   case_input_direct();
   case_encode_frame_hevc();
   case_rc_cfg();
   case_resolve_metadata_record();
   case_encode_0103_same();
   case_resolve_0102_same();
   case_encode_0103_reject();
   case_encode_frame_h264_ltr();
   case_encode_resolve_same_list();

   if (fails != 0) {
      fprintf(stderr, "d3d12_video_enc_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_video_enc_test: PASS (0 checks failed)\n");
   return 0;
}
