/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频各表按启用的 VIDEO 特性版本换版的单测（meson test，套件 d3d12，名称
 * VID-D12V-DDI (ver)；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_video_ddi_ver.c：设备视频表 0110 的四个换型入口（建视频处理
 * 器 0106 的建参大小与建、建编码器堆 0110 的建参大小与建），处理列表 0106 与
 * 编码列表 0103 的转换（两个换型入口、一个新增项）与三张表的装表。建视频处理器
 * 的 0106 入口转调 d3d12_video_vp.c 的 _0106 实现：每路的 ConfigurationLUT 存进
 * 对象并核对（颜色空间是 CUSTOM 时必须开 ENABLE 且配置有效，其余流必须全 0），
 * 拒绝行写 field、value 与 stream。编码器堆与编码列表的入口与对应的现有入口
 * （建编码器堆 _0080_2、编码的两个录制入口）用同一组参数各调一次，核对返回值、
 * 建出的对象内容与原因行相同；新版的字段不是缺省值时核对拒绝与原因行（同一原因
 * 只写一行）。
 *
 * 处理列表的 0106 入口转调 d3d12_video_vp_record.c 的 _0106 录制入口：帧里每路的
 * LUTMode 与建处理器时存下的配置逐字段比对，开了 ENABLE 的一路再核三张表。列表
 * 未建出时基表入口与 0106 入口写出的行逐字节相同；查找表一帧的核对要建出处理器、
 * 录制态的列表与资源，本用例用本文件自备的假后端（只建池、取命令缓冲、给出子资源
 * 信息）与假资源录到"临时缓冲要后端的 buffer_create"这一处，查找表的核对在它之前
 * 完成。录制成功路径的对照由 VID-D12V-VP 与 VID-D12V-ENC 的用例覆盖，本用例核的是
 * 换算规则与拒绝规则。
 *
 * 另有一条跨模块链：经真实的扩展特性表启用 VIDEO 44（设备的适配器有视频事实
 * 即报），d3d12_adapter.c 把版本记进适配器，pfnFillDDITable 按它取 0106 与 0103
 * 的结构；再在同一适配器上启用 30，三张表回到基表的结构。
 *
 * 输入说明：处理器的取值取探针 -vproc 实际交的那一组（NV12 → B8G8R8A8、
 * 1920×1080、帧率 30、alpha 填充 OPAQUE），与 d3d12_video_vp_test.c 的用例 1
 * 同值；查找表一帧取查找表规范的"Custom to sRGB"一类（一路 R10G10B10A2 的 CUSTOM
 * 输入 64×64 → R8G8B8A8，一维表 1024 项 R10G10B10A2、三维表 17³ R10G10B10A2、
 * 三线性、三维表的输出空间 RGB 全范围 BT.709）；编码器堆的编码标准取
 * D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264，其余字段取头文件的缺省值。新字段各按
 * 缺省值（全 0）与非缺省值各输入一遍：ConfigurationLUT 与 LUTMode 取 ENABLE 与
 * NONE 两种 ConfigFlags（0 与 1）、与建处理器时相同与不同的维度码（17³ 与 33³）。
 * 编码一帧取编码单测录制用例 1 的 H.264 IDR 帧（HIGH、POC 0、idr_pic_id 0、
 * 1920×1080、码流 Offset 32）。设备对象是用例自备的零值对象：建视频处理器的现有
 * 路径不读后端，建编码器堆在能力核对之前先核设备、私有内存、节点号与堆描述，
 * 本用例的输入停在节点号这一处，两侧的答复相同即可证明换型入口原样转交了旧参数
 * （成功路径的建堆由 VID-D12V-ENC 的用例覆盖）。日志走输出钩子
 * （d3d12_log_set_sink），不写日志文件。
 * 文档：VID-D12V-DDI
 */

#include "d3d12_video_ddi_ver.h"

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_ddi_members.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_ext_features.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_present_backend.h"
#include "d3d12_resource.h"
#include "d3d12_rt_backend.h"
#include "d3d12_shader_backend.h"
#include "d3d12_sparse_backend.h"
#include "d3d12_video_enc.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_list.h"
#include "d3d12_video_vp.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同
 * d3d12_ddi_tables_test.c）。 */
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

/* 用例自备的设备对象：建视频处理器只判它非空；建编码器堆在节点号之前一直不读
 * 后端。 */
static struct d3d12_device dev;

static D3D12DDI_HDEVICE
hdevice(void)
{
   D3D12DDI_HDEVICE h;

   h.pDrvPrivate = &dev;
   return h;
}

/* ---- 建视频处理器的入参 ---------------------------------------------------- */

/* 探针 -vproc 交的格式与颜色空间（与 d3d12_video_vp_test.c 的枚举同值）。 */
enum {
   DXGI_FMT_TEST_R10G10B10A2_UNORM = 24,
   DXGI_FMT_TEST_R8G8B8A8_UNORM = 28,
   DXGI_FMT_TEST_NV12 = 103,
   DXGI_FMT_TEST_B8G8R8A8_UNORM = 87,
   DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709 = 8,
   DXGI_CS_TEST_RGB_FULL_G22_NONE_P709 = 0,
};

/* 输入颜色空间为 CUSTOM（表外值，DXGI_COLOR_SPACE_CUSTOM 同值）。 */
#define DXGI_CS_TEST_CUSTOM 0xFFFFFFFFu

/* 一路输入描述：值取自探针 -vproc 的第一路。 */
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

/* 输出描述：探针交的 alpha 填充 OPAQUE。 */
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

/* 0106 版的一路输入描述：0043 版的字段加表尾的 ConfigurationLUT（缺省全 0）。 */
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

/* 处理器的私有内存：对象的大小（建参大小入口对非空参数的回答就是它）。 */
static void *
processor_mem(void)
{
   void *mem;

   mem = HeapAlloc(GetProcessHeap(), 0, sizeof(struct d3d12_video_processor));
   if (mem != NULL)
      memset(mem, 0xCD, sizeof(struct d3d12_video_processor));
   return mem;
}

/* ---- 1. 建视频处理器：不带查找表的两条路结果相同 -------------------------- */

static void
case_processor_same(void)
{
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 base_stream;
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 new_stream;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 base_args;
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 new_args;
   D3D12DDI_HVIDEOPROCESSOR_0020 h;
   void *mem_base, *mem_new;
   SIZE_T size_base, size_new;

   memset(&dev, 0, sizeof dev);
   stream_desc(&base_stream, DXGI_FMT_TEST_NV12,
               DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
   stream_desc_0106(&new_stream, DXGI_FMT_TEST_NV12,
                    DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
   output_desc(&out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);

   memset(&base_args, 0, sizeof base_args);
   base_args.NodeMask = 0;
   base_args.OutputStream = out;
   base_args.pInputStreams = &base_stream;
   base_args.NumInputStreams = 1;
   memset(&new_args, 0, sizeof new_args);
   new_args.NodeMask = 0;
   new_args.OutputStream = out;
   new_args.pInputStreams = &new_stream;
   new_args.NumInputStreams = 1;

   /* 私有内存大小：两条路相同。 */
   size_base = d3d12_video_vp_calc_private_size(hdevice(), &base_args);
   size_new = d3d12_ddi_0110_pfnCalcPrivateVideoProcessorSize(hdevice(),
                                                               &new_args);
   CHECK(size_base == size_new);
   CHECK(size_base >= sizeof(struct d3d12_video_processor));

   /* 建出的对象逐字节相同（对象里只存路数、输出描述与前两路的描述副本）。 */
   mem_base = processor_mem();
   mem_new = processor_mem();
   CHECK(mem_base != NULL);
   CHECK(mem_new != NULL);
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem_base;
   sink_reset();
   CHECK(d3d12_video_vp_create(hdevice(), &base_args, h) == S_OK);
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem_new;
   CHECK(d3d12_ddi_0110_pfnCreateVideoProcessor(hdevice(), &new_args, h) ==
         S_OK);
   CHECK(memcmp(mem_base, mem_new, size_base) == 0);

   /* 参数为空时两条路都交给现有入口的同一答复。 */
   CHECK(d3d12_ddi_0110_pfnCalcPrivateVideoProcessorSize(hdevice(), NULL) == 0);
   CHECK(d3d12_ddi_0110_pfnCreateVideoProcessor(hdevice(), NULL, h) ==
         E_INVALIDARG);
   CHECK(sink_contains("pArgs is NULL"));

   HeapFree(GetProcessHeap(), 0, mem_base);
   HeapFree(GetProcessHeap(), 0, mem_new);
}

/* ---- 2. 建视频处理器：查找表配置的核对 ------------------------------------- */

static void
case_processor_lut(void)
{
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 stream;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 out;
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 args;
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 base_args;
   D3D12DDI_HVIDEOPROCESSOR_0020 h;
   struct d3d12_video_processor *proc;
   void *mem;

   memset(&dev, 0, sizeof dev);
   stream_desc_0106(&stream, DXGI_FMT_TEST_NV12,
                    DXGI_CS_TEST_YCBCR_STUDIO_G22_LEFT_P709, 1920u, 1080u);
   stream.ConfigurationLUT.ConfigFlags =
      D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE;
   output_desc(&out, DXGI_FMT_TEST_B8G8R8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   memset(&args, 0, sizeof args);
   args.NodeMask = 0;
   args.OutputStream = out;
   args.pInputStreams = &stream;
   args.NumInputStreams = 1;

   /* 私有大小：回旧参数的大小（与 0043 版的描述同值）。 */
   memset(&base_args, 0, sizeof base_args);
   base_args.NodeMask = 0;
   base_args.OutputStream = out;
   base_args.NumInputStreams = 1;
   CHECK(d3d12_ddi_0110_pfnCalcPrivateVideoProcessorSize(hdevice(), &args) ==
         d3d12_video_vp_calc_private_size(hdevice(), &base_args));

   /* 颜色空间已定义（NV12 + BT.709）而配置开了 ENABLE：拒绝，原因短词
    * lut-flags，取值是 ConfigFlags（查找表规范的配置：颜色空间已定义时走原来的
    * CSC 一路）；私有内存清零（magic 为 0），同一原因只写一行。 */
   mem = processor_mem();
   CHECK(mem != NULL);
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = mem;
   sink_reset();
   CHECK(d3d12_ddi_0110_pfnCreateVideoProcessor(hdevice(), &args, h) ==
         E_INVALIDARG);
   proc = (struct d3d12_video_processor *)mem;
   CHECK(proc->magic == 0u);
   CHECK(sink_contains("pfnCreateVideoProcessor: reject field=lut-flags "
                       "value=0x1 stream=0"));
   CHECK(d3d12_ddi_0110_pfnCreateVideoProcessor(hdevice(), &args, h) ==
         E_INVALIDARG);
   CHECK(sink_count("reject field=lut-flags") == 1);

   /* 输入颜色空间是 CUSTOM 而配置没开 ENABLE：拒绝，原因短词 color-space；
    * 取值同时写原值 0xffffffff 与 ConfigFlags。 */
   stream_desc_0106(&stream, DXGI_FMT_TEST_R10G10B10A2_UNORM,
                    DXGI_CS_TEST_CUSTOM, 1920u, 1080u);
   sink_reset();
   CHECK(d3d12_ddi_0110_pfnCreateVideoProcessor(hdevice(), &args, h) ==
         E_INVALIDARG);
   CHECK(proc->magic == 0u);
   CHECK(sink_contains("pfnCreateVideoProcessor: reject field=color-space "
                       "value=0xffffffff ConfigFlags=0x0 stream=0"));

   HeapFree(GetProcessHeap(), 0, mem);
}

/* ---- 3. 建编码器堆：不带新字段的两条路结果相同 ---------------------------- */

/* 堆对象的私有内存：取 H.264 的固定上限（本用例只用节点号与降采样倍数两处
 * 的拒绝，最大的输入也不越界）。 */
#define TEST_HEAP_MEM_BYTES 8192u
static _Alignas(16) unsigned char heap_mem[TEST_HEAP_MEM_BYTES];

/* H.264 的堆描述：编码标准与节点号按用例改，其余取头文件的缺省值。 */
static void
heap_args_0080(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *a, UINT node_mask)
{
   memset(a, 0, sizeof *a);
   a->NodeMask = node_mask;
   a->Flags = D3D12DDI_VIDEO_ENCODER_HEAP_FLAG_NONE_0080;
   a->EncodeCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
}

static void
case_encoder_heap_same(void)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 base_args;
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0 new_args;
   D3D12DDI_HVIDEOENCODERHEAP_0080 h;

   memset(&dev, 0, sizeof dev);
   /* 节点号 2 在本驱动不接受：两条路都在建堆的同一处拒绝，答复相同即说明换型
    * 入口把旧参数原样转交（成功路径的建堆由 VID-D12V-ENC 的用例覆盖）。 */
   heap_args_0080(&base_args, 2u);
   memset(&new_args, 0, sizeof new_args);
   new_args.NodeMask = 2u;
   new_args.Flags = base_args.Flags;
   new_args.EncodeCodec = base_args.EncodeCodec;
   new_args.Pow2DownscaleFactor = 0u;

   /* 私有内存大小：两条路按同一编码标准回答。 */
   CHECK(d3d12_ddi_0110_pfnCalcPrivateVideoEncoderHeapSize(hdevice(),
                                                            &new_args) ==
         d3d12_video_enc_heap_calc_private_size(hdevice(), &base_args));

   memset(heap_mem, 0xCD, sizeof heap_mem);
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = heap_mem;
   sink_reset();
   CHECK(d3d12_video_enc_heap_create(hdevice(), &base_args, h) == E_INVALIDARG);
   CHECK(sink_contains("NodeMask=2"));
   CHECK(sink_contains("this device answers node 0 only"));

   memset(heap_mem, 0xCD, sizeof heap_mem);
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = heap_mem;
   sink_reset();
   CHECK(d3d12_ddi_0110_pfnCreateVideoEncoderHeap(hdevice(), &new_args, h) ==
         E_INVALIDARG);
   CHECK(sink_contains("NodeMask=2"));
   CHECK(sink_contains("this device answers node 0 only"));

   /* 参数为空：两条路交给现有入口的同一答复。 */
   CHECK(d3d12_ddi_0110_pfnCalcPrivateVideoEncoderHeapSize(hdevice(), NULL) ==
         d3d12_video_enc_heap_calc_private_size(hdevice(), NULL));
   CHECK(d3d12_ddi_0110_pfnCreateVideoEncoderHeap(hdevice(), NULL, h) ==
         d3d12_video_enc_heap_create(hdevice(), NULL, h));
}

/* ---- 4. 建编码器堆：降采样倍数不是 0 时拒绝 ------------------------------ */

static void
case_encoder_heap_pow2(void)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0 args;
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 base_args;
   D3D12DDI_HVIDEOENCODERHEAP_0080 h;
   SIZE_T i;
   SIZE_T cleared;

   memset(&dev, 0, sizeof dev);
   heap_args_0080(&base_args, 0u);
   memset(&args, 0, sizeof args);
   args.EncodeCodec = base_args.EncodeCodec;
   args.Pow2DownscaleFactor = 3u;

   /* 私有大小：回旧参数的大小，写一行原因，同一原因只写一次。 */
   sink_reset();
   CHECK(d3d12_ddi_0110_pfnCalcPrivateVideoEncoderHeapSize(hdevice(), &args) ==
         d3d12_video_enc_heap_calc_private_size(hdevice(), &base_args));
   CHECK(sink_contains("Pow2DownscaleFactor=3"));
   CHECK(sink_contains("the frame analysis downscale is not supported"));
   CHECK(d3d12_ddi_0110_pfnCalcPrivateVideoEncoderHeapSize(hdevice(), &args) ==
         d3d12_video_enc_heap_calc_private_size(hdevice(), &base_args));
   CHECK(sink_count("the frame analysis downscale is not supported") == 1);

   /* 建：回 E_INVALIDARG，堆对象的私有内存清零（magic 为 0）。 */
   memset(heap_mem, 0xCD, sizeof heap_mem);
   memset(&h, 0, sizeof h);
   h.pDrvPrivate = heap_mem;
   sink_reset();
   CHECK(d3d12_ddi_0110_pfnCreateVideoEncoderHeap(hdevice(), &args, h) ==
         E_INVALIDARG);
   CHECK(sink_contains("Pow2DownscaleFactor=3"));
   cleared = d3d12_video_enc_heap_calc_private_size(hdevice(), &base_args);
   CHECK(cleared <= TEST_HEAP_MEM_BYTES);
   for (i = 0; i < cleared && heap_mem[i] == 0u; i++)
      ;
   CHECK(i == cleared);
}

/* ---- 5. 装表：换型项与新增项不再是基表的项 -------------------------------- */

/* 基表按真实填法（填桩之后由视频区装上已实现的项）与新版表逐项比较。每条槽位
 * 都要非空；两个换型项与编码表的新增项装的是本文件的入口，不是基表的项。 */
static void
case_table_slots(void)
{
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 proc_base;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106 proc;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 enc_base;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103 enc;

   memset(&proc_base, 0, sizeof proc_base);
   d3d12_ddi_stubs_video_process_list(&proc_base);
   proc_base.pfnProcessFrame = d3d12_video_vp_process_frame;
   memset(&enc_base, 0, sizeof enc_base);
   d3d12_ddi_stubs_video_encode_list(&enc_base);
   enc_base.pfnEncodeFrame = d3d12_video_enc_record_frame;
   enc_base.pfnResolveEncoderOutputMetadata =
      d3d12_video_enc_record_resolve_metadata;

   memset(&proc, 0, sizeof proc);
   d3d12_video_ddi_ver_fill_process_0106(&proc, &proc_base);
   memset(&enc, 0, sizeof enc);
   d3d12_video_ddi_ver_fill_encode_0103(&enc, &enc_base);

   /* 同型项与基表同一成员相同，且非空。 */
#define CHECK_PROCESS_SAME(member, index)                                    \
   CHECK(proc.member == proc_base.member);                                   \
   CHECK(proc.member != NULL);
   D3D12_DDI_VIDEO_PROCESS_LIST_0106_SAME(CHECK_PROCESS_SAME)
#undef CHECK_PROCESS_SAME
#define CHECK_ENCODE_SAME(member, index)                                     \
   CHECK(enc.member == enc_base.member);                                     \
   CHECK(enc.member != NULL);
   D3D12_DDI_VIDEO_ENCODE_LIST_0103_SAME(CHECK_ENCODE_SAME)
#undef CHECK_ENCODE_SAME

   /* 换型项装上的是本文件的入口，与基表的项（现有的录制入口）不同。两侧的原型
    * 不同，比较前都按对象指针取值。 */
   CHECK(proc.pfnProcessFrame == d3d12_ddi_0106_pfnProcessFrame);
   CHECK((const void *)proc.pfnProcessFrame !=
         (const void *)proc_base.pfnProcessFrame);
   CHECK(proc.pfnProcessFrame != NULL);
   CHECK(enc.pfnEncodeFrame == d3d12_ddi_0103_pfnEncodeFrame);
   CHECK((const void *)enc.pfnEncodeFrame !=
         (const void *)enc_base.pfnEncodeFrame);
   CHECK(enc.pfnEncodeFrame != NULL);
   CHECK(enc.pfnResolveEncoderOutputMetadata ==
         d3d12_ddi_0103_pfnResolveEncoderOutputMetadata);
   CHECK((const void *)enc.pfnResolveEncoderOutputMetadata !=
         (const void *)enc_base.pfnResolveEncoderOutputMetadata);
   CHECK(enc.pfnResolveEncoderOutputMetadata != NULL);
   /* 新增项在基表里没有对应项，装上的是本文件的入口（不是零）。 */
   CHECK(enc.pfnResolveInputParamLayout ==
         d3d12_ddi_0103_pfnResolveInputParamLayout);
   CHECK(enc.pfnResolveInputParamLayout != NULL);
}

/* 上一段日志的副本：比较基表入口与新版入口写出的行（两侧的次序与取值应逐字节
 * 相同）。 */
static char sink_saved[64 * 1024];

static void
sink_save(void)
{
   memcpy(sink_saved, sink_buf, sink_len + 1);
}

static int
sink_matches_saved(void)
{
   return strcmp(sink_buf, sink_saved) == 0;
}

/* pfnSetCommandListErrorCb 的记录：视频列表的拒绝经它把码交给运行时。夹具的设备
 * 对象装这一个回调，用例据此核对拒绝报的码。 */
struct list_error_record {
   void *command_list;
   HRESULT hr;
};

static struct list_error_record list_errors[4];
static unsigned list_error_count;

static VOID APIENTRY CALLBACK
list_capture_error(D3D12DDI_HRTCOMMANDLIST hRTCommandList, HRESULT hr)
{
   if (list_error_count < sizeof(list_errors) / sizeof(list_errors[0])) {
      list_errors[list_error_count].command_list = hRTCommandList.handle;
      list_errors[list_error_count].hr = hr;
   }
   list_error_count++;
}

/* 取第 index 条命令列表错误回调记录；没有回 NULL。 */
static const struct list_error_record *
list_error_at(unsigned index)
{
   return index < list_error_count ? &list_errors[index] : NULL;
}

/* ---- 处理帧的参数：两个版本的入口共用 --------------------------------------- */

/* 一帧的输入参数：一路 NV12 1920×1080（探针 -vproc 那一组），另一路空着；资源
 * 句柄为 0（用例 6 不建资源，两个入口都在"列表未建出"这一处停下）。 */
static void
frame_args_0043(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *a)
{
   memset(a, 0, sizeof *a);
   a->Transform.SourceRectangle.left = 0;
   a->Transform.SourceRectangle.top = 0;
   a->Transform.SourceRectangle.right = 1920;
   a->Transform.SourceRectangle.bottom = 1080;
   a->Transform.DestinationRectangle = a->Transform.SourceRectangle;
   a->Transform.Orientation = D3D12DDI_VIDEO_PROCESS_ORIENTATION_0020_DEFAULT;
   a->Flags = D3D12DDI_VIDEO_PROCESS_INPUT_STREAM_FLAG_0020_NONE;
   a->FieldType = D3D12DDI_VIDEO_FIELD_TYPE_0020_NONE;
}

static void
frame_args_0106(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 *a)
{
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 base;

   frame_args_0043(&base);
   memset(a, 0, sizeof *a);
   memcpy(a, &base, sizeof base);
}

/* 输出参数：目标 1280×720，alpha 填充 OPAQUE。 */
static void
frame_output_0032(D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *o)
{
   memset(o, 0, sizeof *o);
   o->TargetRectangle.left = 0;
   o->TargetRectangle.top = 0;
   o->TargetRectangle.right = 1280;
   o->TargetRectangle.bottom = 720;
}

/* ---- 处理列表的夹具：一条录制态的处理列表与一个开查找表的处理器 ------------- */

/* 查找表一帧的核对要建出处理器、录制态的列表与资源。本用例的目标没有假后端的
 * 链接行，所以这里只给后端四项：建池、拆池、取命令缓冲、查询纹理子资源的信息。
 * 临时缓冲的块要后端的 buffer_create，本用例走到那里就停（核对在它之前完成）。 */
static struct d3d12_device frame_dev;
static struct d3d12_device_backend frame_backend;
static struct d3d12_cmd_backend frame_cmd;

/* 清零后逐项填的两份表（frame_backend、list_backend）用不到的四个子表：全空，表项
 * 一个也没有（后端表的五个子表指针在每份表里都非空）。 */
static const struct d3d12_shader_backend empty_shader = { NULL };
static const struct d3d12_rt_backend empty_rt = { NULL };
static const struct d3d12_sparse_backend empty_sparse = { NULL };
static const struct d3d12_present_backend empty_present = { NULL };

static HRESULT
frame_pool_create(struct d3d12_device *dev, void **out_pool)
{
   (void)dev;
   *out_pool = &frame_backend;
   return S_OK;
}

static void
frame_pool_destroy(struct d3d12_device *dev, void *pool)
{
   (void)dev;
   (void)pool;
}

static int frame_cmdbuf_marker;

static HRESULT
frame_cmdbuf_acquire(struct d3d12_device *dev, void *pool, void *reuse,
                     void **out_cmdbuf)
{
   (void)dev;
   (void)pool;
   (void)reuse;
   *out_cmdbuf = &frame_cmdbuf_marker;
   return S_OK;
}

static HRESULT
frame_image_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                        unsigned mip_level, unsigned array_layer,
                        struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   (void)image;
   (void)plane;
   (void)mip_level;
   (void)array_layer;
   memset(out_info, 0, sizeof *out_info);
   out_info->row_pitch = 256u;
   out_info->depth_pitch = 256u * 64u;
   return S_OK;
}

struct frame_list_fixture {
   void *pool_mem;
   void *recorder_mem;
   void *list_mem;
   D3D12DDI_HCOMMANDLIST list;
};

/* 建一条录制态的处理列表：池、录制器、3D 列表（处理列表由 3D 列表对象承载），
 * 复位一次取到命令缓冲。设备对象装上面三项后端与错误回调。失败时 list 为空。 */
static struct frame_list_fixture
frame_list_begin(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HCOMMANDPOOL_0040 h_pool;
   D3D12DDI_HCOMMANDRECORDER_0040 h_recorder;
   D3D12DDI_HRTCOMMANDLIST h_rt_list;
   D3D12DDI_HDEVICE h_dev;
   struct frame_list_fixture f;

   memset(&f, 0, sizeof f);
   memset(&frame_dev, 0, sizeof frame_dev);
   memset(&frame_backend, 0, sizeof frame_backend);
   memset(&frame_cmd, 0, sizeof frame_cmd);
   frame_cmd.cmd_pool_create = frame_pool_create;
   frame_cmd.cmd_pool_destroy = frame_pool_destroy;
   frame_cmd.cmdbuf_acquire = frame_cmdbuf_acquire;
   frame_backend.image_subresource = frame_image_subresource;
   frame_backend.cmd = &frame_cmd;
   frame_backend.shader = &empty_shader;
   frame_backend.rt = &empty_rt;
   frame_backend.sparse = &empty_sparse;
   frame_backend.present = &empty_present;
   frame_dev.backend = &frame_backend;
   frame_dev.um_callbacks.pfnSetCommandListErrorCb = list_capture_error;
   list_error_count = 0u;
   memset(&h_dev, 0, sizeof h_dev);
   h_dev.pDrvPrivate = &frame_dev;

   f.pool_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                          d3d12_cmd_pool_private_size());
   f.recorder_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                              d3d12_cmd_recorder_private_size());
   f.list_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                          d3d12_cmd_list_private_size());
   if (f.pool_mem == NULL || f.recorder_mem == NULL || f.list_mem == NULL)
      return f;

   memset(&pool_args, 0, sizeof pool_args);
   memset(&h_pool, 0, sizeof h_pool);
   h_pool.pDrvPrivate = f.pool_mem;
   if (d3d12_cmd_pool_create(h_dev, &pool_args, h_pool) != S_OK)
      return f;

   memset(&recorder_args, 0, sizeof recorder_args);
   recorder_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&h_recorder, 0, sizeof h_recorder);
   h_recorder.pDrvPrivate = f.recorder_mem;
   if (d3d12_cmd_recorder_create(h_dev, &recorder_args, h_recorder) != S_OK)
      return f;
   d3d12_cmd_recorder_set_command_pool_as_target(h_dev, h_recorder, h_pool);

   memset(&list_args, 0, sizeof list_args);
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   list_args.ID = 1;
   memset(&f.list, 0, sizeof f.list);
   f.list.pDrvPrivate = f.list_mem;
   memset(&h_rt_list, 0, sizeof h_rt_list);
   h_rt_list.handle = f.list_mem;
   if (d3d12_cmd_list_create(h_dev, &list_args, f.list, h_rt_list) != S_OK)
      return f;

   memset(&reset_args, 0, sizeof reset_args);
   reset_args.hDrvCommandRecorder.pDrvPrivate = f.recorder_mem;
   d3d12_cmd_list_reset(f.list, &reset_args);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)f.list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   return f;
}

static void
frame_list_end(struct frame_list_fixture *f)
{
   HeapFree(GetProcessHeap(), 0, f->list_mem);
   HeapFree(GetProcessHeap(), 0, f->recorder_mem);
   HeapFree(GetProcessHeap(), 0, f->pool_mem);
}

/* 一张录制一侧读得到的假纹理：图像句柄非空（资源算建出）、描述副本与 GPU 地址
 * 按参数填。查找表的三维表也是这样的一张。 */
static void
fake_texture_res(struct d3d12_resource *res, D3D12DDI_RESOURCE_TYPE type,
                 unsigned format, unsigned width, unsigned height,
                 unsigned depth, uint64_t address)
{
   memset(res, 0, sizeof *res);
   res->type = type;
   res->texture.image = (void *)(uintptr_t)1;
   res->texture.format = (DXGI_FORMAT)format;
   res->texture.layout = D3D12_IMAGE_LAYOUT_LINEAR;
   res->texture.subresource_count = 1u;
   res->desc.ResourceType = type;
   res->desc.Format = (DXGI_FORMAT)format;
   res->desc.Width = width;
   res->desc.Height = height;
   res->desc.MipLevels = 1;
   res->desc.DepthOrArraySize = depth;
   res->address = address;
   res->size = 64u * 1024u * 1024u;
}

/* 建处理器与每帧的查找表配置取同一组取值：一维表与三维表都是 R10G10B10A2，
 * 三维表的输出空间是 RGB 全范围 BT.709，三线性。 */
static void
lut_config_fill(D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0 *cfg,
                unsigned config_flags, unsigned dimension)
{
   memset(cfg, 0, sizeof *cfg);
   cfg->ConfigFlags =
      (D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAGS_0111_0)
         config_flags;
   cfg->UpsampledChromaInput =
      (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
   cfg->Format1DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   cfg->Format3DLUT = (DXGI_FORMAT)DXGI_FMT_TEST_R10G10B10A2_UNORM;
   cfg->ColorSpace3DLUTOutput =
      (DXGI_COLOR_SPACE_TYPE)DXGI_CS_TEST_RGB_FULL_G22_NONE_P709;
   cfg->Interpolation3DLUT =
      D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TRILINEAR;
   cfg->Dimension3DLUT =
      (D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106)dimension;
}

/* 一帧的输入参数：一路 R10G10B10A2 64×64，源矩形与目标矩形都是整面；第 0 路的
 * LUTMode 按配置与三张表填，CSC 取单位阵。 */
static void
frame_args_lut(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 *a,
               const D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0
                  *cfg,
               struct d3d12_resource *in_res, struct d3d12_resource *table1d,
               struct d3d12_resource *table3d)
{
   frame_args_0106(a);
   a->Transform.SourceRectangle.left = 0;
   a->Transform.SourceRectangle.top = 0;
   a->Transform.SourceRectangle.right = 64;
   a->Transform.SourceRectangle.bottom = 64;
   a->Transform.DestinationRectangle = a->Transform.SourceRectangle;
   a->InputStream[0].hDrvInputTexture.pDrvPrivate = in_res;
   a->InputStream[0].Subresource = 0;
   a->LUTMode.Configuration = *cfg;
   a->LUTMode.pCSCMatrix[0][0] = 1.0f;
   a->LUTMode.pCSCMatrix[1][1] = 1.0f;
   a->LUTMode.pCSCMatrix[2][2] = 1.0f;
   a->LUTMode.hDrv1DLUTtransform.pDrvPrivate = table1d;
   a->LUTMode.Subresource1DLUT = 0;
   a->LUTMode.hDrv3DLUTTransform.pDrvPrivate = table3d;
}

/* 输出参数：目标 64×64。 */
static void
frame_output_64(D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *o)
{
   frame_output_0032(o);
   o->TargetRectangle.right = 64;
   o->TargetRectangle.bottom = 64;
}

/* ---- 6. 处理列表：同一帧经基表入口与 0106 版入口，日志相同 ----------------- */

static void
case_process_frame_same(void)
{
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 old_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 new_args;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDI_HCOMMANDLIST h_list;
   D3D12DDI_HVIDEOPROCESSOR_0020 h_proc;

   memset(&dev, 0, sizeof dev);
   frame_args_0043(&old_args);
   frame_args_0106(&new_args);
   frame_output_0032(&out);
   memset(&h_list, 0, sizeof h_list);
   memset(&h_proc, 0, sizeof h_proc);

   sink_reset();
   d3d12_video_vp_process_frame(h_list, h_proc, &out, &old_args, 1);
   sink_save();

   sink_reset();
   d3d12_ddi_0106_pfnProcessFrame(h_list, h_proc, &out, &new_args, 1);
   CHECK(sink_matches_saved());
   CHECK(!sink_contains("LUTMode"));
}

/* ---- 7. 处理列表：每路的查找表配置与三张表 -------------------------------- */

/* 一路 R10G10B10A2 的 CUSTOM 输入（查找表规范的"Custom to sRGB"一类）：建
 * 处理器时配置开 ENABLE，一维表与三维表都是 R10G10B10A2，三维表的输出空间是
 * RGB 全范围 BT.709，三线性、17³；输出 R8G8B8A8 同一空间。 */
static void
lut_stream_desc(D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 *s)
{
   stream_desc_0106(s, DXGI_FMT_TEST_R10G10B10A2_UNORM, DXGI_CS_TEST_CUSTOM,
                    64u, 64u);
   lut_config_fill(&s->ConfigurationLUT,
                   D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE,
                   D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17);
}

static void
case_process_frame_lut(void)
{
   static struct d3d12_video_processor proc;
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106 stream;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 proc_out;
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 proc_args;
   D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0 cfg;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 args;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out;
   D3D12DDI_HVIDEOPROCESSOR_0020 h_proc;
   struct d3d12_resource in_res;
   struct d3d12_resource out_res;
   struct d3d12_resource table1d;
   struct d3d12_resource table3d;
   struct frame_list_fixture f;

   memset(&dev, 0, sizeof dev);
   memset(&proc, 0xCD, sizeof proc);
   lut_stream_desc(&stream);
   output_desc(&proc_out, DXGI_FMT_TEST_R8G8B8A8_UNORM,
               DXGI_CS_TEST_RGB_FULL_G22_NONE_P709);
   memset(&proc_args, 0, sizeof proc_args);
   proc_args.NodeMask = 0;
   proc_args.OutputStream = proc_out;
   proc_args.pInputStreams = &stream;
   proc_args.NumInputStreams = 1;
   memset(&h_proc, 0, sizeof h_proc);
   h_proc.pDrvPrivate = &proc;
   sink_reset();
   CHECK(d3d12_ddi_0110_pfnCreateVideoProcessor(hdevice(), &proc_args, h_proc) ==
         S_OK);

   /* 这一帧的四张假资源：输入与输出各一面 64×64，一维表 1024 项，三维表 17³。 */
   fake_texture_res(&in_res, D3D12DDI_RT_TEXTURE2D,
                    DXGI_FMT_TEST_R10G10B10A2_UNORM, 64, 64, 1, 0x1000u);
   fake_texture_res(&out_res, D3D12DDI_RT_TEXTURE2D,
                    DXGI_FMT_TEST_R8G8B8A8_UNORM, 64, 64, 1, 0x2000u);
   fake_texture_res(&table1d, D3D12DDI_RT_TEXTURE1D,
                    DXGI_FMT_TEST_R10G10B10A2_UNORM, 1024, 1, 1, 0x3000u);
   fake_texture_res(&table3d, D3D12DDI_RT_TEXTURE3D,
                    DXGI_FMT_TEST_R10G10B10A2_UNORM, 17, 17, 17, 0x4000u);

   frame_output_64(&out);
   out.OutputStream[0].hDrvTexture2D.pDrvPrivate = &out_res;

   /* 帧里的维度码与建处理器时的 17³ 不同：接在每帧核对之后的第一处拒绝，
    * 原因短词 lut-config，取值写字段名、帧里的码与建时的码。 */
   f = frame_list_begin();
   CHECK(f.list.pDrvPrivate != NULL);
   sink_reset();
   lut_config_fill(&cfg,
                   D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE,
                   D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_33x33x33);
   frame_args_lut(&args, &cfg, &in_res, &table1d, &table3d);
   d3d12_ddi_0106_pfnProcessFrame(f.list, h_proc, &out, &args, 1);
   CHECK(sink_contains("pfnProcessFrame: reject field=lut-config "
                       "value=Dimension3DLUT=1 described=0 stream=0"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)f.list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(list_error_at(0u) != NULL);
   if (list_error_at(0u) != NULL) {
      CHECK(list_error_at(0u)->hr == E_INVALIDARG);
      CHECK(list_error_at(0u)->command_list == f.list_mem);
   }
   frame_list_end(&f);

   /* 帧里的 ConfigFlags 是 NONE 而建处理器时开了 ENABLE：同样在第一处拒绝，
    * 取值写 ConfigFlags 的两个值（这一路给了三张表也先在这里停）。 */
   f = frame_list_begin();
   CHECK(f.list.pDrvPrivate != NULL);
   sink_reset();
   lut_config_fill(&cfg,
                   D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_NONE,
                   D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17);
   frame_args_lut(&args, &cfg, &in_res, &table1d, &table3d);
   d3d12_ddi_0106_pfnProcessFrame(f.list, h_proc, &out, &args, 1);
   CHECK(sink_contains("pfnProcessFrame: reject field=lut-config "
                       "value=ConfigFlags=0 described=1 stream=0"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)f.list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(list_error_at(0u) != NULL && list_error_at(0u)->hr == E_INVALIDARG);
   frame_list_end(&f);

   /* 配置与三张表都对：核对通过，帧进入录制并写出查找表的关键行（输入格式码
    * 8 = R10G10B10A2，两张表的格式码 8、17³、三线性、无间隔曲线）。录制在本用
    * 例的后端上停在临时缓冲这一处（池给的块要后端的 buffer_create），它已在核对
    * 之后。 */
   f = frame_list_begin();
   CHECK(f.list.pDrvPrivate != NULL);
   sink_reset();
   lut_config_fill(&cfg,
                   D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE,
                   D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17);
   frame_args_lut(&args, &cfg, &in_res, &table1d, &table3d);
   d3d12_ddi_0106_pfnProcessFrame(f.list, h_proc, &out, &args, 1);
   CHECK(sink_contains("video: ProcessFrame lut in=8 fmt1d=8 fmt3d=8 n=17 "
                       "interp=tri spacing=0 cs3d=0"));
   CHECK(!sink_contains("reject field="));
   CHECK(sink_contains("could not provide"));
   CHECK(sink_contains("for the 1D table of stream 0"));
   CHECK(list_error_at(0u) != NULL && list_error_at(0u)->hr == E_FAIL);
   frame_list_end(&f);
}

/* ---- 编码列表的夹具：一条录制态的编码列表 ---------------------------------- */

/* 本用例的目标没有假运行时与假后端的链接行。录制态的编码列表只需要池、录制器与
 * 列表三个对象（视频列表复位时不取命令缓冲），所以这里给一张只够建池的后端表：
 * cmd_pool_create 交回一个标记、cmd_pool_destroy 什么也不做。设备对象只用来装
 * 这张后端表与列表的指针，建设备的其余步骤不在本用例里走。 */

static struct d3d12_device list_dev;
static struct d3d12_device_backend list_backend;
static struct d3d12_cmd_backend list_cmd;

static HRESULT
test_cmd_pool_create(struct d3d12_device *dev, void **out_pool)
{
   (void)dev;
   *out_pool = &list_dev;
   return S_OK;
}

static void
test_cmd_pool_destroy(struct d3d12_device *dev, void *pool)
{
   (void)dev;
   (void)pool;
}

struct enc_list_fixture {
   void *pool_mem;
   void *recorder_mem;
   void *list_mem;
};

/* 建一条录制态的编码列表：池、编码录制器（目标池指到池）、列表，复位一次。失败
 * 时回空句柄（各步自己写原因）。 */
static D3D12DDI_HCOMMANDLIST
enc_list_begin(struct enc_list_fixture *f)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HCOMMANDPOOL_0040 h_pool;
   D3D12DDI_HCOMMANDRECORDER_0040 h_recorder;
   D3D12DDI_HCOMMANDLIST h_list;
   D3D12DDI_HRTCOMMANDLIST h_rt_list;
   D3D12DDI_HDEVICE h_dev;

   memset(&h_list, 0, sizeof h_list);
   memset(&list_dev, 0, sizeof list_dev);
   memset(&list_backend, 0, sizeof list_backend);
   memset(&list_cmd, 0, sizeof list_cmd);
   list_cmd.cmd_pool_create = test_cmd_pool_create;
   list_cmd.cmd_pool_destroy = test_cmd_pool_destroy;
   list_backend.cmd = &list_cmd;
   list_backend.shader = &empty_shader;
   list_backend.rt = &empty_rt;
   list_backend.sparse = &empty_sparse;
   list_backend.present = &empty_present;
   list_dev.backend = &list_backend;
   list_dev.um_callbacks.pfnSetCommandListErrorCb = list_capture_error;
   list_error_count = 0u;
   memset(&h_dev, 0, sizeof h_dev);
   h_dev.pDrvPrivate = &list_dev;

   f->pool_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                           d3d12_cmd_pool_private_size());
   f->recorder_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                               d3d12_cmd_recorder_private_size());
   f->list_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                           d3d12_video_list_private_size());
   if (f->pool_mem == NULL || f->recorder_mem == NULL || f->list_mem == NULL)
      return h_list;

   memset(&pool_args, 0, sizeof pool_args);
   memset(&h_pool, 0, sizeof h_pool);
   h_pool.pDrvPrivate = f->pool_mem;
   if (d3d12_cmd_pool_create(h_dev, &pool_args, h_pool) != S_OK)
      return h_list;

   memset(&recorder_args, 0, sizeof recorder_args);
   recorder_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
   memset(&h_recorder, 0, sizeof h_recorder);
   h_recorder.pDrvPrivate = f->recorder_mem;
   if (d3d12_cmd_recorder_create(h_dev, &recorder_args, h_recorder) != S_OK)
      return h_list;
   d3d12_cmd_recorder_set_command_pool_as_target(h_dev, h_recorder, h_pool);

   memset(&list_args, 0, sizeof list_args);
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
   list_args.ID = 1;
   h_list.pDrvPrivate = f->list_mem;
   memset(&h_rt_list, 0, sizeof h_rt_list);
   h_rt_list.handle = f->list_mem;
   if (d3d12_video_list_create(h_dev, &list_args, h_list, h_rt_list) != S_OK)
      return h_list;

   memset(&reset_args, 0, sizeof reset_args);
   reset_args.hDrvCommandRecorder.pDrvPrivate = f->recorder_mem;
   d3d12_video_list_reset(h_list, &reset_args);
   CHECK(d3d12_video_list_state((struct d3d12_video_list *)f->list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   return h_list;
}

static void
enc_list_end(struct enc_list_fixture *f)
{
   HeapFree(GetProcessHeap(), 0, f->list_mem);
   HeapFree(GetProcessHeap(), 0, f->recorder_mem);
   HeapFree(GetProcessHeap(), 0, f->pool_mem);
}

/* 一条原因行里的原因段：拒绝行由 d3d12_video_list_fail 写出，行内有列表指针
 * （两条列表的指针不同），只比较 "entered the error state: " 到 ", HRESULT" 之间
 * 的原因文字。 */
static void
sink_take_reason(char *out, size_t cap)
{
   const char *p = strstr(sink_buf, "entered the error state: ");
   const char *e;
   size_t n;

   out[0] = '\0';
   if (p == NULL)
      return;
   p += strlen("entered the error state: ");
   e = strstr(p, ", HRESULT");
   n = e != NULL ? (size_t)(e - p) : strlen(p);
   if (n >= cap)
      n = cap - 1;
   memcpy(out, p, n);
   out[n] = '\0';
}

/* ---- 8. 编码列表：同一帧经基表入口与 0103 版入口，原因相同 ----------------- */

/* 编码器与堆的对象不在这里建（建它们要假后端与真设备）：两个入口都在"编码器
 * 未建出"这一处拒绝。输入取编码单测录制用例 1 的 H.264 IDR 帧（HIGH、POC 0、
 * idr_pic_id 0、1920×1080），码流 Offset 32。 */
static D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080 enc_h264_profile =
   D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH;
static D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_0082_0 enc_h264_pic;

static void
enc_h264_pic_init(void)
{
   memset(&enc_h264_pic, 0, sizeof enc_h264_pic);
   enc_h264_pic.Flags =
      D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_FLAG_0080_NONE;
   enc_h264_pic.FrameType =
      D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_IDR_FRAME;
   enc_h264_pic.pic_parameter_set_id = 0;
   enc_h264_pic.idr_pic_id = 0;
   enc_h264_pic.PictureOrderCountNumber = 0;
   enc_h264_pic.FrameDecodingOrderNumber = 0;
}

static void
enc_frame_input_0082(
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 *in)
{
   memset(in, 0, sizeof *in);
   in->SequenceControlDesc.PictureTargetResolution.Width = 1920;
   in->SequenceControlDesc.PictureTargetResolution.Height = 1080;
   in->PictureControlDesc.PictureControlCodecData.DataSize =
      (UINT)sizeof enc_h264_pic;
   in->PictureControlDesc.PictureControlCodecData.pH264PicData = &enc_h264_pic;
   in->InputFrameSubresource = 0;
   in->CurrentFrameBitstreamMetadataSize = 96;
}

static void
enc_frame_input_0103(
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0 *in)
{
   memset(in, 0, sizeof *in);
   in->SequenceControlDesc.PictureTargetResolution.Width = 1920;
   in->SequenceControlDesc.PictureTargetResolution.Height = 1080;
   in->PictureControlDesc.PictureControlCodecData.DataSize =
      (UINT)sizeof enc_h264_pic;
   in->PictureControlDesc.PictureControlCodecData.pH264PicData = &enc_h264_pic;
   in->InputFrameSubresource = 0;
   in->CurrentFrameBitstreamMetadataSize = 96;
   in->OptionalMetadata =
      D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE;
}

static void
enc_frame_output_0080(
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 *out)
{
   memset(out, 0, sizeof *out);
   out->CompressedBitstream.Offset = 32;
   out->HWLayoutEncoderMetadataDrvBuffer.Offset = 0;
}

static void
enc_frame_output_0102(
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0 *out)
{
   memset(out, 0, sizeof *out);
   out->CompressedBitstream.NotificationMode =
      D3D12DDI_VIDEO_ENCODER_COMPRESSED_BITSTREAM_NOTIFICATION_MODE_0102_FULL_FRAME;
   out->CompressedBitstream.FrameOutputBuffer.Offset = 32;
   out->HWLayoutEncoderMetadataDrvBuffer.Offset = 0;
}

static void
case_encode_frame_same(void)
{
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 old_in;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0 new_in;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 old_out;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0 new_out;
   struct enc_list_fixture f1, f2;
   D3D12DDI_HCOMMANDLIST h1, h2;
   D3D12DDI_HVIDEOENCODER_0080 h_enc;
   D3D12DDI_HVIDEOENCODERHEAP_0080 h_heap;
   char reason_base[256];
   char reason_new[256];

   enc_h264_pic_init();
   enc_frame_input_0082(&old_in);
   enc_frame_input_0103(&new_in);
   enc_frame_output_0080(&old_out);
   enc_frame_output_0102(&new_out);
   memset(&h_enc, 0, sizeof h_enc);
   memset(&h_heap, 0, sizeof h_heap);

   /* 两条列表各用一次（第一次拒绝即把列表置为出错态，此后本条被忽略）。 */
   h1 = enc_list_begin(&f1);
   h2 = enc_list_begin(&f2);
   CHECK(h1.pDrvPrivate != NULL);
   CHECK(h2.pDrvPrivate != NULL);
   if (h1.pDrvPrivate == NULL || h2.pDrvPrivate == NULL)
      return;

   sink_reset();
   d3d12_video_enc_record_frame(h1, h_enc, h_heap, &old_in, &old_out);
   sink_take_reason(reason_base, sizeof reason_base);

   sink_reset();
   d3d12_ddi_0103_pfnEncodeFrame(h2, h_enc, h_heap, &new_in, &new_out);
   sink_take_reason(reason_new, sizeof reason_new);

   CHECK(reason_base[0] != '\0');
   CHECK(strcmp(reason_base, reason_new) == 0);
   CHECK(!sink_contains("is not the default"));

   enc_list_end(&f1);
   enc_list_end(&f2);
}

/* ---- 9. 编码列表：0103 的新字段不是缺省值时拒绝 ---------------------------- */

/* 每个新字段各输入一次不是缺省值的取值：可选元数据开一位、运动矢量给出 GPU
 * 纹理、脏区域给出 GPU 纹理、纹理 QP 图给出缓冲、帧分析给出降采样帧、HEVC 0108
 * 的 num_ref_idx_l0_active_minus1 为 1、编解码数据的大小不认识、压缩码流改子区域
 * 通知、输出的帧分析重建帧给出纹理。每个案例各建一条列表（拒绝即置出错态），并
 * 核列表进入出错态。 */
static void
case_encode_frame_reject(void)
{
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0 in;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0 out;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC2_0108_0 hevc;
   struct enc_list_fixture f;
   D3D12DDI_HCOMMANDLIST h_list;
   D3D12DDI_HVIDEOENCODER_0080 h_enc;
   D3D12DDI_HVIDEOENCODERHEAP_0080 h_heap;

   enc_h264_pic_init();
   memset(&h_enc, 0, sizeof h_enc);
   memset(&h_heap, 0, sizeof h_heap);

#define REJECT_BEGIN()                                                       \
   h_list = enc_list_begin(&f);                                              \
   CHECK(h_list.pDrvPrivate != NULL);                                        \
   sink_reset();

#define REJECT_END(key)                                                      \
   CHECK(sink_contains(key));                                                \
   CHECK(d3d12_video_list_state((struct d3d12_video_list *)f.list_mem) ==    \
         D3D12_CMD_LIST_STATE_ERROR);                                        \
   enc_list_end(&f);

   /* 可选元数据开一位：拒绝，写出掩码；同一列表上再调一次不再写（已出错）。 */
   enc_frame_input_0103(&in);
   enc_frame_output_0102(&out);
   in.OptionalMetadata =
      D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_QP_MAP;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   CHECK(sink_contains("OptionalMetadata=0x1 is not the default"));
   CHECK(sink_contains("the optional metadata is not supported by this driver"));
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   CHECK(sink_count("the optional metadata is not supported by this driver") ==
         1);
   REJECT_END("the optional metadata is not supported by this driver")

   /* 运动矢量与脏区域各给出一个来源。 */
   enc_frame_input_0103(&in);
   in.PictureControlDesc.MotionVectors.MapSource =
      D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_GPU_TEXTURE;
   in.PictureControlDesc.MotionVectors.hDrvOpaqueLayoutBuffer.pDrvPrivate =
      &list_dev;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   REJECT_END("PictureControlDesc.MotionVectors=MapSource=1")

   enc_frame_input_0103(&in);
   in.PictureControlDesc.DirtyRects.MapSource =
      D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_GPU_TEXTURE;
   in.PictureControlDesc.DirtyRects.hDrvOpaqueLayoutBuffer.pDrvPrivate =
      &list_dev;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   REJECT_END("PictureControlDesc.DirtyRects=MapSource=1")

   /* 纹理 QP 图与帧分析给出缓冲。 */
   enc_frame_input_0103(&in);
   in.PictureControlDesc.QuantizationTextureMap.hDrvOpaqueLayoutBuffer
      .pDrvPrivate = &list_dev;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   REJECT_END("quantization texture maps are not supported")

   enc_frame_input_0103(&in);
   in.PictureControlDesc.FrameAnalysis.hDrvDownscaledFrame.pDrvPrivate =
      &list_dev;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   REJECT_END("the frame analysis downscale is not supported")

   /* HEVC 0108 的十个新字段不是 0。 */
   enc_frame_input_0103(&in);
   memset(&hevc, 0, sizeof hevc);
   hevc.FrameType = D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_IDR_FRAME;
   hevc.num_ref_idx_l0_active_minus1 = 1;
   in.PictureControlDesc.PictureControlCodecData.DataSize = (UINT)sizeof hevc;
   in.PictureControlDesc.PictureControlCodecData.pHEVCPicData = &hevc;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   CHECK(sink_contains("num_ref_idx_l0_active_minus1=1"));
   REJECT_END("the HEVC 0108 picture control fields are not supported")

   /* 编解码数据的大小既不是 H.264 也不是 HEVC 0108 的结构。 */
   enc_frame_input_0103(&in);
   in.PictureControlDesc.PictureControlCodecData.DataSize = 48;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   CHECK(sink_contains(
      "PictureControlCodecData.DataSize=48"));
   REJECT_END("the codec data is neither the H.264 nor the HEVC 0108 structure")

   /* 输出的压缩码流改成子区域通知。 */
   enc_frame_input_0103(&in);
   enc_frame_output_0102(&out);
   out.CompressedBitstream.NotificationMode =
      D3D12DDI_VIDEO_ENCODER_COMPRESSED_BITSTREAM_NOTIFICATION_MODE_0102_SUBREGIONS;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   CHECK(sink_contains("CompressedBitstream.NotificationMode=1"));
   REJECT_END("the subregion compressed bitstream notification is not "
              "supported")

   /* 输出的帧分析重建帧给出纹理。 */
   enc_frame_output_0102(&out);
   out.FrameAnalysisReconstructedPicture.hDrvTexture2D.pDrvPrivate = &list_dev;
   REJECT_BEGIN()
   d3d12_ddi_0103_pfnEncodeFrame(h_list, h_enc, h_heap, &in, &out);
   CHECK(sink_contains("FrameAnalysisReconstructedPicture=hDrvTexture2D="));
   REJECT_END("the frame analysis downscale is not supported")

#undef REJECT_BEGIN
#undef REJECT_END
}

/* ---- 10. 编码列表：解析元数据的 0102 版入口 --------------------------------- */

static void
case_resolve_metadata(void)
{
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 old_in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 old_out;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0102_0 new_in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0102_0 new_out;
   struct enc_list_fixture f1, f2, f3;
   D3D12DDI_HCOMMANDLIST h1, h2, h3;
   char reason_base[256];
   char reason_new[256];

   memset(&old_in, 0, sizeof old_in);
   old_in.EncoderCodec = D3D12DDI_VIDEO_ENCODER_CODEC_0080_H264;
   old_in.EncoderProfile.DataSize =
      (UINT)sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080);
   old_in.EncoderProfile.pH264Profile = &enc_h264_profile;
   old_in.EncoderInputFormat = (DXGI_FORMAT)103; /* NV12 */
   old_in.EncodedPictureEffectiveResolution.Width = 1920;
   old_in.EncodedPictureEffectiveResolution.Height = 1080;
   old_in.HWLayoutEncoderMetadataDrvBuffer.Offset = 0;
   memset(&old_out, 0, sizeof old_out);
   old_out.ResolvedLayoutEncoderMetadataDrvBuffer.Offset = 96;

   memset(&new_in, 0, sizeof new_in);
   new_in.EncoderCodec = old_in.EncoderCodec;
   new_in.EncoderProfile = old_in.EncoderProfile;
   new_in.EncoderInputFormat = old_in.EncoderInputFormat;
   new_in.EncodedPictureEffectiveResolution =
      old_in.EncodedPictureEffectiveResolution;
   new_in.HWLayoutEncoderMetadataDrvBuffer =
      old_in.HWLayoutEncoderMetadataDrvBuffer;
   new_in.OptionalMetadata =
      D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE;
   memset(&new_out, 0, sizeof new_out);
   new_out.ResolvedLayoutEncoderMetadataDrvBuffer =
      old_out.ResolvedLayoutEncoderMetadataDrvBuffer;

   h1 = enc_list_begin(&f1);
   h2 = enc_list_begin(&f2);
   CHECK(h1.pDrvPrivate != NULL);
   CHECK(h2.pDrvPrivate != NULL);
   if (h1.pDrvPrivate == NULL || h2.pDrvPrivate == NULL)
      return;

   /* 可选元数据为 NONE：两个入口的答复相同（都在"元数据缓冲未建出"这一处
    * 拒绝，原因逐字相同）。 */
   sink_reset();
   d3d12_video_enc_record_resolve_metadata(h1, &old_in, &old_out);
   sink_take_reason(reason_base, sizeof reason_base);
   sink_reset();
   d3d12_ddi_0103_pfnResolveEncoderOutputMetadata(h2, &new_in, &new_out);
   sink_take_reason(reason_new, sizeof reason_new);
   CHECK(reason_base[0] != '\0');
   CHECK(strcmp(reason_base, reason_new) == 0);
   enc_list_end(&f1);

   /* 可选元数据开一位（SATD）：不转调，写原因并把列表置为出错态。上一条已
    * 把 h2 的列表置为出错态，这里另建一条。 */
   new_in.OptionalMetadata =
      D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_SATD_MAP;
   h3 = enc_list_begin(&f3);
   CHECK(h3.pDrvPrivate != NULL);
   sink_reset();
   d3d12_ddi_0103_pfnResolveEncoderOutputMetadata(h3, &new_in, &new_out);
   CHECK(sink_contains("OptionalMetadata=0x2 is not the default"));
   CHECK(sink_contains("the optional metadata is not supported by this driver"));
   CHECK(d3d12_video_list_state((struct d3d12_video_list *)f3.list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(list_error_at(0u) != NULL);
   if (list_error_at(0u) != NULL) {
      CHECK(list_error_at(0u)->hr == E_INVALIDARG);
      CHECK(list_error_at(0u)->command_list == f3.list_mem);
   }
   enc_list_end(&f3);
   enc_list_end(&f2);
}

/* ---- 11. 编码列表：pfnResolveInputParamLayout 写原因拒绝 ------------------- */

static void
case_resolve_input_layout(void)
{
   D3D12DDI_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_INPUT_ARGUMENTS_0103_0 in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_OUTPUT_ARGUMENTS_0103_0
      out;
   struct enc_list_fixture f;
   D3D12DDI_HCOMMANDLIST h_list;

   memset(&in, 0, sizeof in);
   memset(&out, 0, sizeof out);
   h_list = enc_list_begin(&f);
   CHECK(h_list.pDrvPrivate != NULL);
   if (h_list.pDrvPrivate == NULL)
      return;
   sink_reset();
   d3d12_ddi_0103_pfnResolveInputParamLayout(h_list, &in, &out);
   CHECK(sink_contains("pfnResolveInputParamLayout: input map resolve is not "
                       "supported (D3D12DDICAPS_TYPE_VIDEO 51 "
                       "IsSupported=FALSE)"));
   CHECK(sink_contains("HRESULT 0x80004001"));
   CHECK(!sink_contains("the command is not recorded"));
   CHECK(d3d12_video_list_state((struct d3d12_video_list *)f.list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(list_error_at(0u) != NULL);
   if (list_error_at(0u) != NULL) {
      CHECK(list_error_at(0u)->hr == E_NOTIMPL);
      CHECK(list_error_at(0u)->command_list == f.list_mem);
   }
   d3d12_ddi_0103_pfnResolveInputParamLayout(h_list, &in, &out);
   CHECK(sink_count("input map resolve is not supported") == 1);
   enc_list_end(&f);
}

/* ---- 12. 跨模块：启用 VIDEO 44 → 适配器记下 → 填表按 44 取结构 ------------- */

/* 适配器的私有信息回调：本用例不读内核事实，直接回失败（与 PC 上没有本 GPU 的
 * 情形相同）。OpenAdapter12 只要求这一项非空。 */
static HRESULT APIENTRY
chain_query_adapter_info_cb(HANDLE hAdapter,
                            CONST D3DDDICB_QUERYADAPTERINFO *pInfo)
{
   (void)hAdapter;
   (void)pInfo;
   return E_FAIL;
}

static void
case_video_44_chain(void)
{
   static const struct d3d12_video_facts_kmt no_kmt;
   static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };
   D3DDDI_ADAPTERCALLBACKS cbs;
   D3D12DDI_ADAPTERFUNCS funcs;
   D3D12DDIARG_OPENADAPTER open_args;
   D3D12DDI_HADAPTER h_adapter;
   D3D12DDI_HDEVICE h_dev;
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 ext;
   struct d3d12_device chain_dev;
   static D3D12DDI_DEVICE_FUNCS_VIDEO_0110 video_device;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106 process_list;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103 encode_list;
   D3D12DDI_HRTTABLE h_table;
   char expected[64];

   /* 两份注入：gdi32 的四个导出都没有（读事实停在 "kmt-resolve"，不碰真 gdi32），
    * 能力与日志开关按缺省。VIDEO 报不报取三类判定：处理"已实现"常量为 1，因此
    * 有适配器的设备报出 VIDEO，启用 44 成功。 */
   d3d12_video_facts_set_test_kmt(&no_kmt);
   d3d12_video_facts_set_test_video_caps_env("");
   d3d12_caps_set_test_switches(&caps_defaults);

   memset(&cbs, 0, sizeof cbs);
   cbs.pfnQueryAdapterInfoCb = chain_query_adapter_info_cb;
   memset(&funcs, 0, sizeof funcs);
   memset(&open_args, 0, sizeof open_args);
   open_args.hRTAdapter.handle = &chain_dev;
   open_args.pAdapterCallbacks = &cbs;
   open_args.pAdapterFuncs = &funcs;
   sink_reset();
   CHECK(OpenAdapter12(&open_args) == S_OK);
   h_adapter = open_args.hAdapter;
   CHECK(h_adapter.pDrvPrivate != NULL);

   /* 设备对象只用适配器一项：启用的版本经 d3d12_adapter.c 记进适配器。 */
   memset(&chain_dev, 0, sizeof chain_dev);
   chain_dev.adapter = h_adapter.pDrvPrivate;
   memset(&h_dev, 0, sizeof h_dev);
   h_dev.pDrvPrivate = &chain_dev;

   d3d12_ext_features_install(&ext);
   CHECK(ext.pfnEnableExtendedFeature(h_dev, D3D12DDI_FEATURE_0020_VIDEO,
                                      D3D12DDI_FEATURE_VERSION_VIDEO_0113_0) ==
         S_OK);
   CHECK(sink_contains("video feature (2) version 44 enabled"));

   /* 填表按记下的 44 取新版结构。设备视频表两版同大小（208 字节），按第 7 项认
    * 版本：44 时装本文件的 0110 入口，30 时装基表的现有函数。 */
   memset(&h_table, 0, sizeof h_table);
   memset(&video_device, 0, sizeof video_device);
   CHECK(funcs.pfnFillDDITable(h_adapter, D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO,
                               &video_device, sizeof(video_device), 0,
                               h_table) == S_OK);
   CHECK(video_device.pfnCalcPrivateVideoProcessorSize ==
         d3d12_ddi_0110_pfnCalcPrivateVideoProcessorSize);
   CHECK(video_device.pfnCreateVideoEncoderHeap ==
         d3d12_ddi_0110_pfnCreateVideoEncoderHeap);

   /* 处理列表两版同大小（120 字节），按第 9 项认版本。 */
   memset(&process_list, 0, sizeof process_list);
   CHECK(funcs.pfnFillDDITable(
            h_adapter, D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS,
            &process_list, sizeof(process_list), 0, h_table) == S_OK);
   CHECK(process_list.pfnProcessFrame == d3d12_ddi_0106_pfnProcessFrame);

   /* 编码列表两版大小不同（152 与 144 字节）：0103 大小通过，基表的 0094 大小
    * 拒绝并写出期望的大小。 */
   memset(&encode_list, 0, sizeof encode_list);
   CHECK(funcs.pfnFillDDITable(
            h_adapter, D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE,
            &encode_list, sizeof(encode_list), 0, h_table) == S_OK);
   CHECK(encode_list.pfnEncodeFrame == d3d12_ddi_0103_pfnEncodeFrame);
   CHECK(encode_list.pfnResolveEncoderOutputMetadata ==
         d3d12_ddi_0103_pfnResolveEncoderOutputMetadata);
   CHECK(encode_list.pfnResolveInputParamLayout ==
         d3d12_ddi_0103_pfnResolveInputParamLayout);
   CHECK(encode_list.pfnResolveInputParamLayout != NULL);
   snprintf(expected, sizeof expected, "Expected=%llu",
            (unsigned long long)sizeof(
               D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103));
   CHECK(funcs.pfnFillDDITable(
            h_adapter, D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE,
            &encode_list,
            sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094), 0,
            h_table) == E_INVALIDARG);
   CHECK(sink_contains(expected));

   /* 在同一个适配器上再启用 30：三张表回到基表的结构，编码列表的期望大小换成
    * 0094 的 144 字节。大小不符的行每个表类型只写第一次，先清日志。 */
   sink_reset();
   CHECK(ext.pfnEnableExtendedFeature(h_dev, D3D12DDI_FEATURE_0020_VIDEO,
                                      D3D12DDI_FEATURE_VERSION_VIDEO_0099_0) ==
         S_OK);
   memset(&process_list, 0, sizeof process_list);
   CHECK(funcs.pfnFillDDITable(
            h_adapter, D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS,
            &process_list, sizeof(process_list), 0, h_table) == S_OK);
   CHECK((const void *)process_list.pfnProcessFrame ==
         (const void *)d3d12_video_vp_process_frame);
   memset(&video_device, 0, sizeof video_device);
   CHECK(funcs.pfnFillDDITable(h_adapter, D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO,
                               &video_device, sizeof(video_device), 0,
                               h_table) == S_OK);
   CHECK((const void *)video_device.pfnCalcPrivateVideoProcessorSize ==
         (const void *)d3d12_video_vp_calc_private_size);
   snprintf(expected, sizeof expected, "Expected=%llu",
            (unsigned long long)sizeof(
               D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094));
   CHECK(funcs.pfnFillDDITable(
            h_adapter, D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE,
            &encode_list, sizeof(encode_list), 0, h_table) == E_INVALIDARG);
   CHECK(sink_contains(expected));

   funcs.pfnCloseAdapter(h_adapter);
   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
   d3d12_caps_set_test_switches(NULL);
}

int
main(void)
{   static const struct d3d12_policy_input accept_input = {
      "d3d12videoverdtest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };

   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);

   case_processor_same();
   case_processor_lut();
   case_encoder_heap_same();
   case_encoder_heap_pow2();
   case_table_slots();
   case_process_frame_same();
   case_process_frame_lut();
   case_encode_frame_same();
   case_encode_frame_reject();
   case_resolve_metadata();
   case_resolve_input_layout();
   case_video_44_chain();

   d3d12_policy_set_test_input(NULL);
   d3d12_ext_features_set_rows_for_test(NULL, 0);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_video_ddi_ver_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}

