/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲与纹理的 UAV 清除两个命令入口的单测（meson test，套件 d3d12，名称按被测
 * 模块的文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/
 * README.md）。
 *
 * 被测入口 pfnClearUnorderedAccessViewUint 与 pfnClearUnorderedAccessViewFloat
 * （命令列表表下标 5、6，d3d12_cmd_clear.c）经 d3d12_ddi_area_command_lists 装进
 * 命令列表表之后调用，与运行时走的是同一条路。设备、缓冲、纹理、描述符堆与命令
 * 池都用假后端与假运行时建出（模块文档 rk3588gpu-win/docs/d3d12/commands/uav-clear/testing.md
 * 与 rk3588gpu-win/docs/d3d12/draw/texture-uav-clear/）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：命令列表表的两项非空。
 *   2. 填充路径：原始、结构化、类型化的单字图案各一次，后端收到的缓冲、偏移、
 *      长度与图案按视图参数与矩形核对（含首元素的字节偏移）；
 *      R9G9B9E5_SHAREDEXP 的整数清除按 9/9/9/5 位打包，第四个值写进指数。
 *   3. 内部计算着色器路径：两个与三个字的图案各一次，另加视图起点不对齐的
 *      R16_UINT 视图（首元素 1）一次；内部着色器绑定、推常量（12 个双字）与
 *      派发各一次，组数按触碰的字数算。
 *   4. 浮点清除：类型化浮点格式走填充；原始与结构化视图、纯整数格式各写原因
 *      拒绝；同一会话里的两个不同原因各写一行。
 *   5. CPU 句柄找不到：空句柄与堆外的句柄各一次，后端不被调到。
 *   6. 不是 UAV：SRV 的描述符写原因拒绝。
 *   7. 空视图：纹理维度的 UAV 写在缓冲资源上（描述符写入拒绝，写成空视图参数）
 *      与没有写过的描述符各写一行原因。
 *   8. 资源与视图不符：视图的元素窗口越过另一个缓冲的 Width 时写原因拒绝；
 *      空资源与没有建出的资源也各一次。
 *   9. 矩形：0 个清整个视图；2 个各录一次；Left 越过元素个数什么也不录；
 *      Right 越过按元素个数截断；负值只跳过该项。
 *  10. 状态门：已建（没有复位）与已关闭的列表拒绝，后端不被调到。
 *  11. 内部着色器之后的派发重绑：派发一次绑定应用的着色器，清除之后的下一次
 *      派发重新绑定并重传根参数。
 *  12. 纹理视图：R32_UINT 64×64 的整张清一次 cmd_clear_color_image（清除值是
 *      0xcafebabe 的位串，子资源 mip 0、层 0+1）；同一视图带矩形时开一个以它
 *      为唯一颜色附件的小通道、通道内清一次、随即结束；4 采样 8×8 的同一视图
 *      带矩形时同样开小通道（附件视图建在 4 采样图像上，通道的采样数是 4），
 *      两个矩形里完全越界的一项只跳过该项；R8G8B8A8_UNORM 的浮点清除四个值
 *      原样交；同一格式的整数清除截断成 8 位再解码成 64/255 一类的浮点；
 *      R16G16_SINT 的整数清除截断成 16 位并符号扩展。
 *  13. 采样器反馈图：UAV 清清除值 (7, 7, 7, 7) 与一个矩形都被忽略，一次
 *      cmd_clear_color_image 清 0 级 mip 的全部 2 层、值为 0，不开通道；丢弃
 *      反馈图同样整张清零，pArgs 的子资源与矩形不参与。
 *
 * 输入说明：UAV 清除的视图参数按描述符堆写入的内容原样输入（类别、格式、标志、元素字节数、首元素、元素个数），
 * 四个值取 0、1 与几种位模式。
 */
// 文档：D12-CMD-UCLR

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_clear.h"
#include "d3d12_cmd_list.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_descriptor_heap_rules.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_texture_view.h"

/* 放行门固定放行、两个实验开关取缺省（d3d12_cmd_dispatch_test.c 同一写法）。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdcleartest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
   NULL, NULL, NULL, NULL,
};
static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志收集（拒绝原因写在断言里核对） ------------------------------------ */

static char sink_buf[16 * 1024];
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

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDIARG_OPENADAPTER open_args;

/* 运行时给的私有内存：两个缓冲与三个纹理的堆与资源、池、录制器与列表。列表内嵌
 * 根参数的两份状态，给足。 */
static uint64_t big_heap_mem[64];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t big_res_mem[96];
static uint64_t small_heap_mem[64];
static uint64_t small_res_mem[96];
static uint64_t zero_res_mem[64];
static uint64_t tex_u32_heap_mem[64];
static uint64_t tex_u32_res_mem[96];
static uint64_t tex_msaa_heap_mem[64];
static uint64_t tex_msaa_res_mem[96];
static uint64_t tex_rgba_heap_mem[64];
static uint64_t tex_rgba_res_mem[96];
static uint64_t tex_sint_heap_mem[64];
static uint64_t tex_sint_res_mem[96];
/* 反馈图（配对纹理 256×256、区域 8×8、9 级 mip、2 层）。 */
static uint64_t fb_heap_mem[64];
static uint64_t fb_res_mem[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

/* 描述符堆与三个视图对象的私有内存。 */
static unsigned char *dheap_mem;
static _Alignas(8) unsigned char rsig_mem[4096];
static _Alignas(8) unsigned char shader_mem[4096];
static _Alignas(8) unsigned char pso_mem[256];

/* 缓冲的宽度：大缓冲 64 KiB，小缓冲 16 字节（视图的元素窗口越不过它）。 */
#define BIG_WIDTH 65536u
#define SMALL_WIDTH 16u
/* 纹理的边长与假后端的图像大小（D3D12_FAKE_BACKEND_IMAGE_SIZE）。 */
#define TEX_SIZE 64u
#define TEX_HEAP_BYTES 65536u
#define DHEAP_COUNT 16u
#define TEST_RT_RESOURCE 0x40000741u

/* 清除值只对纹理有意义：缓冲带着非空清除值建出。 */
static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }

   memset(&dev_mem, 0, sizeof(dev_mem));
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
destroy_device(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_textures(&table_list);
   d3d12_ddi_area_descriptors(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
}

/* ---- 缓冲 ----------------------------------------------------------------- */

static HRESULT
create_buffer(uint64_t *heap_mem, uint64_t *res_mem, UINT64 width)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = width;
   resource_desc.Height = 1;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_UNKNOWN;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_buffer(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* ---- 纹理 ----------------------------------------------------------------- */

/* 一张带 ALLOW_UNORDERED_ACCESS 的纹理：单 mip、单层，格式、边长与采样数由
 * 调用方给。堆与资源由同一次调用一起建出（提交纹理）。 */
static HRESULT
create_texture_with_samples(uint64_t *heap_mem, uint64_t *res_mem,
                            DXGI_FORMAT format, unsigned size,
                            unsigned samples)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = TEX_HEAP_BYTES;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = size;
   resource_desc.Height = size;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = format;
   resource_desc.SampleDesc.Count = samples;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

/* 单采样的纹理：边长取 TEX_SIZE。 */
static HRESULT
create_texture(uint64_t *heap_mem, uint64_t *res_mem, DXGI_FORMAT format)
{
   return create_texture_with_samples(heap_mem, res_mem, format, TEX_SIZE, 1);
}

/* 一张采样器反馈图：配对纹理 256×256、mip 区域 8×8、9 级 mip、2 层，私有
 * R32G32_UINT 图像 35×35、1 级。堆与资源由同一次调用一起建出；假后端的图像
 * 大小取缺省的 64 KiB，堆够用。 */
static HRESULT
create_feedback(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = TEX_HEAP_BYTES;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = 256;
   resource_desc.Height = 256;
   resource_desc.DepthOrArraySize = 2;
   resource_desc.MipLevels = 9;
   resource_desc.Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                        D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   resource_desc.SamplerFeedbackMipRegion.Width = 8;
   resource_desc.SamplerFeedbackMipRegion.Height = 8;
   resource_desc.SamplerFeedbackMipRegion.Depth = 1;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

/* 纹理的 PanVK 图像句柄（记录里的整张清除要按它核对）。 */
static void *
texture_image(uint64_t *res_mem)
{
   return ((const struct d3d12_resource *)res_mem)->texture.image;
}

static D3D12DDI_HRESOURCE
resource_handle(uint64_t *res_mem)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = res_mem;
   return h;
}

/* 三个空句柄。 */
static D3D12DDI_HRESOURCE
resource_none(void)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   return h;
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
cpu_none(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE h;

   memset(&h, 0, sizeof(h));
   return h;
}

static D3D12DDI_GPU_DESCRIPTOR_HANDLE
gpu_none(void)
{
   D3D12DDI_GPU_DESCRIPTOR_HANDLE h;

   memset(&h, 0, sizeof(h));
   return h;
}

/* ---- 描述符堆与视图 -------------------------------------------------------- */

static int
create_descriptor_heap(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;

   memset(&desc, 0, sizeof(desc));
   desc.Type = D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
   desc.NumDescriptors = DHEAP_COUNT;
   desc.Flags = D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE;
   desc.NodeMask = 1;
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(), &desc);
   if (bytes == 0)
      return 0;
   dheap_mem = (unsigned char *)calloc(1, bytes);
   if (dheap_mem == NULL)
      return 0;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = dheap_mem;
   return SUCCEEDED(core_table.pfnCreateDescriptorHeap(make_device(), &desc,
                                                      hHeap));
}

static void
destroy_descriptor_heap(void)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   if (dheap_mem == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = dheap_mem;
   core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
   free(dheap_mem);
   dheap_mem = NULL;
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
cpu_at(uint32_t index)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = dheap_mem;
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(),
                                                           hHeap);
   cpu.ptr += (SIZE_T)index * D3D12_DESCRIPTOR_INCREMENT_BYTES;
   return cpu;
}

/* 写一条 UAV 视图。resource 为空时写成空视图（纹理维度的用例这样写）。 */
static void
write_uav(uint32_t index, DXGI_FORMAT format, D3D12DDI_RESOURCE_DIMENSION dim,
          uint64_t first, UINT count, UINT stride, unsigned flags,
          uint64_t *res_mem)
{
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource = resource_handle(res_mem);
   desc.Format = format;
   desc.ResourceDimension = dim;
   desc.Buffer.FirstElement = first;
   desc.Buffer.NumElements = count;
   desc.Buffer.StructureByteStride = stride;
   desc.Buffer.Flags = (D3D12DDI_BUFFER_UAV_FLAGS)flags;
   core_table.pfnCreateUnorderedAccessView(make_device(), &desc,
                                           cpu_at(index));
}

/* 写一条纹理维度的 UAV 视图：mip 0、层 0 起的单层。 */
static void
write_uav_texture(uint32_t index, DXGI_FORMAT format, uint64_t *res_mem)
{
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource = resource_handle(res_mem);
   desc.Format = format;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Tex2D.MipSlice = 0;
   desc.Tex2D.FirstArraySlice = 0;
   desc.Tex2D.ArraySize = 1;
   desc.Tex2D.PlaneSlice = 0;
   core_table.pfnCreateUnorderedAccessView(make_device(), &desc,
                                           cpu_at(index));
}

/* ---- 池、录制器与列表 ------------------------------------------------------ */

static HRESULT
create_pool(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(&args, 0, sizeof(args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   return core_table.pfnCreateCommandPool(make_device(), &args, hPool);
}

static HRESULT
create_recorder(void)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   return core_table.pfnCreateCommandRecorder(make_device(), &args, hRecorder);
}

static void
set_recorder_target(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(), hRecorder,
                                                       hPool);
}

static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = list_mem;
   return h;
}

static void
create_list(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   CHECK(core_table.pfnCreateCommandList(make_device(), &args, list_handle(),
                                         hRTList) == S_OK);
}

static void
destroy_list(void)
{
   core_table.pfnDestroyCommandList(make_device(), list_handle());
}

static void
reset_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   cl_table.pfnResetCommandList(list_handle(), &args);
}

static void
close_list(void)
{
   cl_table.pfnCloseCommandList(list_handle());
}

static void
begin_recording(void)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_list();
   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   destroy_list();
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnDestroyCommandPool(make_device(), hPool);
}

/* ---- 后端调用的计数 -------------------------------------------------------- */

static int cmd_mark;
static int bind_mark;
static int draw_mark;

static void
mark_now(void)
{
   cmd_mark = d3d12_fake_backend_cmd_call_count();
   bind_mark = d3d12_fake_backend_bind_call_count();
   draw_mark = d3d12_fake_backend_draw_call_count();
}

static int
cmd_count_since(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   int count = 0;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_cmd_call *
cmd_last_since(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   const struct d3d12_fake_backend_cmd_call *found = NULL;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);
      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

/* 本组第 nth（从 0 起）条指定名字的调用：两个矩形的用例要按次序核对两条填充
 * 记录。 */
static const struct d3d12_fake_backend_cmd_call *
cmd_nth_since(const char *name, int nth)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   int seen = 0;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0) {
         if (seen == nth)
            return rec;
         seen++;
      }
   }
   return NULL;
}

static int
bind_count_since(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   int count = 0;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_bind_call *
bind_last_since(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   const struct d3d12_fake_backend_bind_call *found = NULL;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

/* 绘制一节的调用条数与最近一条指定名字的调用：整张清除与通道内清附件记在
 * 绘制一节的记录里（"draw:clear_color_image"、"draw:clear_attachments" 等）。 */
static int
draw_count_since(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;
   int count = 0;

   for (i = draw_mark; i < n; i++) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_draw_call *
draw_last_since(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;
   const struct d3d12_fake_backend_draw_call *found = NULL;

   for (i = draw_mark; i < n; i++) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

/* 列表错误回调收到的错误条数（选表回调的记录 table 非空、hr 为 S_OK，不计入）。 */
static int
list_error_count(void)
{
   int n = d3d12_fake_rt_cmdlist_count(&rt);
   int i;
   int count = 0;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_rt_cmdlist_cb *rec = d3d12_fake_rt_cmdlist(&rt, i);

      if (rec != NULL && rec->table == NULL && rec->hr != S_OK)
         count++;
   }
   return count;
}

/* ---- 视图与包次 ------------------------------------------------------------- */

/* 视图的分配：0 原始、1 类型化 R32_UINT、2 类型化 R32_FLOAT、
 * 3 结构化 16 字节、4 类型化 R32G32_FLOAT、5 类型化 R32G32B32_FLOAT、
 * 6 SRV 原始、7 纹理维度的 UAV（写成空视图）、8 没有写过的描述符、
 * 9 类型化 R16_UINT（首元素 1，视图起点不对齐）、10 类型化
 * R9G9B9E5_SHAREDEXP（首元素 2，4 个元素）、11 纹理 UAV R32_UINT 64×64、
 * 12 纹理 UAV R8G8B8A8_UNORM 64×64、13 纹理 UAV R16G16_SINT 64×64、
 * 14 纹理 UAV R32_UINT 8×8 四采样、15 采样器反馈图的 UAV（反馈图入口写）。 */
#define VIEW_RAW 0u
#define VIEW_U32 1u
#define VIEW_F32 2u
#define VIEW_STRUCTURED 3u
#define VIEW_RG32F 4u
#define VIEW_RGB32F 5u
#define VIEW_SRV 6u
#define VIEW_TEXTURE 7u
#define VIEW_UNWRITTEN 8u
#define VIEW_R16U 9u
#define VIEW_R9E5 10u
#define VIEW_TEX_U32 11u
#define VIEW_TEX_RGBA 12u
#define VIEW_TEX_SINT 13u
#define VIEW_TEX_MSAA 14u
#define VIEW_FEEDBACK 15u

static void
write_views(void)
{
   write_uav(VIEW_RAW, DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_BUFFER, 0, 16, 0,
             1, big_res_mem);
   write_uav(VIEW_U32, DXGI_FORMAT_R32_UINT, D3D12DDI_RD_BUFFER, 4, 8, 0, 0,
             big_res_mem);
   write_uav(VIEW_F32, DXGI_FORMAT_R32_FLOAT, D3D12DDI_RD_BUFFER, 2, 4, 0, 0,
             big_res_mem);
   write_uav(VIEW_STRUCTURED, DXGI_FORMAT_UNKNOWN, D3D12DDI_RD_BUFFER, 0, 4,
             16, 0, big_res_mem);
   write_uav(VIEW_RG32F, DXGI_FORMAT_R32G32_FLOAT, D3D12DDI_RD_BUFFER, 0, 4, 0,
             0, big_res_mem);
   write_uav(VIEW_RGB32F, DXGI_FORMAT_R32G32B32_FLOAT, D3D12DDI_RD_BUFFER, 0,
             2, 0, 0, big_res_mem);
   write_uav(VIEW_TEXTURE, DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RD_TEXTURE2D, 0,
             0, 0, 0, big_res_mem);
   write_uav(VIEW_R16U, DXGI_FORMAT_R16_UINT, D3D12DDI_RD_BUFFER, 1, 4, 0, 0,
             big_res_mem);
   write_uav(VIEW_R9E5, DXGI_FORMAT_R9G9B9E5_SHAREDEXP, D3D12DDI_RD_BUFFER, 2, 4,
             0, 0, big_res_mem);
   /* SRV 的类别由 pfnCreateShaderResourceView 写。 */
   {
      D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 desc;

      memset(&desc, 0, sizeof(desc));
      desc.hDrvResource = resource_handle(big_res_mem);
      desc.Format = DXGI_FORMAT_R32_TYPELESS;
      desc.ResourceDimension = D3D12DDI_RD_BUFFER;
      desc.Buffer.FirstElement = 0;
      desc.Buffer.NumElements = 16;
      desc.Buffer.StructureByteStride = 0;
      desc.Buffer.Flags = D3D12DDI_BUFFER_SRV_FLAG_RAW;
      desc.Shader4ComponentMapping = D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      core_table.pfnCreateShaderResourceView(make_device(), &desc,
                                             cpu_at(VIEW_SRV));
   }
   /* 三条纹理维度的 UAV 视图。 */
   write_uav_texture(VIEW_TEX_U32, DXGI_FORMAT_R32_UINT, tex_u32_res_mem);
   write_uav_texture(VIEW_TEX_RGBA, DXGI_FORMAT_R8G8B8A8_UNORM,
                     tex_rgba_res_mem);
   write_uav_texture(VIEW_TEX_SINT, DXGI_FORMAT_R16G16_SINT, tex_sint_res_mem);
   write_uav_texture(VIEW_TEX_MSAA, DXGI_FORMAT_R32_UINT, tex_msaa_res_mem);
   /* 反馈图的 UAV 由反馈图入口写（私有 R32G32_UINT、mip 0 一级、层 0 起、
    * 层数取数组大小）。配对资源这一入口只判空，这里用反馈图自身作配对资源，
    * 不另建纹理。 */
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), resource_handle(fb_res_mem), resource_handle(fb_res_mem),
      cpu_at(VIEW_FEEDBACK));
}

/* ---- 2. 填充路径 ----------------------------------------------------------- */

static void
expect_fill_record(const struct d3d12_fake_backend_cmd_call *rec,
                   const void *buffer, uint64_t offset, uint64_t size,
                   uint32_t value, int line)
{
   if (rec == NULL || rec->dst_buffer != buffer || rec->offset != offset ||
       rec->size != size || rec->value != value) {
      fprintf(stderr,
              "line %d: fill expected buffer %p offset %llu size %llu value "
              "0x%08x, actual buffer %p offset %llu size %llu value 0x%08x\n",
              line, buffer, (unsigned long long)offset, (unsigned long long)size,
              (unsigned)value, rec == NULL ? NULL : rec->dst_buffer,
              rec == NULL ? 0ull : (unsigned long long)rec->offset,
              rec == NULL ? 0ull : (unsigned long long)rec->size,
              rec == NULL ? 0u : (unsigned)rec->value);
   }
   CHECK(rec != NULL && rec->dst_buffer == buffer && rec->offset == offset &&
         rec->size == size && rec->value == value);
}

static void
expect_fill(const void *buffer, uint64_t offset, uint64_t size, uint32_t value,
            int line)
{
   expect_fill_record(cmd_last_since("cmd:fill_buffer"), buffer, offset, size,
                      value, line);
}

#define EXPECT_FILL(buffer, offset, size, value)                             \
   expect_fill(buffer, offset, size, value, __LINE__)

static void
case_fill(uint64_t *res_mem)
{
   const UINT uint_values[4] = { 0xaabbccdd, 1, 2, 3 };
   const UINT other_values[4] = { 0x55667788, 0, 0, 0 };
   void *buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)res_mem, NULL);

   /* 每组用例的调用记录从零开始数：假后端的记录数组有限，累计的调用会超出
    * 上限（超出的只计数、不再记录）。 */
   d3d12_fake_backend_reset();

   /* 原始视图：整个视图 16 个 4 字节元素，第一个值按 R32_UINT 填。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_RAW),
      resource_handle(res_mem), uint_values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   EXPECT_FILL(buffer, 0, 64, 0xaabbccdd);
   end_recording();

   /* 类型化 R32_UINT：首元素 4，8 个元素；偏移是首元素的字节偏移。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), uint_values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 1);
   EXPECT_FILL(buffer, 16, 32, 0xaabbccdd);
   end_recording();

   /* 结构化（步长 16）：整个步长填一个 32 位字，4 个元素共 64 字节。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(),
      cpu_at(VIEW_STRUCTURED), resource_handle(res_mem), other_values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 1);
   EXPECT_FILL(buffer, 0, 64, 0x55667788);
   end_recording();

   /* 浮点清除落在类型化 R32_FLOAT：1.0 的位模式 0x3f800000。 */
   begin_recording();
   mark_now();
   {
      const FLOAT float_values[4] = { 1.0f, 0.0f, 0.0f, 0.0f };

      cl_table.pfnClearUnorderedAccessViewFloat(
         list_handle(), gpu_none(), cpu_at(VIEW_F32),
         resource_handle(res_mem), float_values, 0, NULL);
   }
   CHECK(cmd_count_since("cmd:fill_buffer") == 1);
   EXPECT_FILL(buffer, 8, 16, 0x3f800000);
   end_recording();

   /* 共享指数格式：四个值按 9/9/9/5 位打包（与 vkd3d-proton 相同），第四个值
    * 写进指数字段：0xdd | 1 << 9 | 2 << 18 | 3 << 27 = 0x180802dd。首元素 2，
    * 偏移 8、长度 16。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_R9E5),
      resource_handle(res_mem), uint_values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 1);
   EXPECT_FILL(buffer, 8, 16, 0x180802ddu);
   end_recording();

   /* 视图起点不对齐：R16_UINT 的元素是 2 字节、首元素 1，整个视图是资源里的
    * [2, 10)，首尾都不在 4 字节边界上，走内部计算着色器而不填。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_R16U),
      resource_handle(res_mem), uint_values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   end_recording();
}

/* ---- 3. 内部计算着色器路径 ------------------------------------------------- */

static void
expect_shader(uint32_t words, int line)
{
   const struct d3d12_fake_backend_cmd_call *rec = cmd_last_since("cmd:dispatch");
   const struct d3d12_fake_backend_bind_call *push =
      bind_last_since("bind:cmd_push_root");
   uint32_t groups = (words + 63u) / 64u;

   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   /* clear_buffer 的推常量块 48 字节，共 12 个双字。 */
   CHECK(push != NULL && push->dwords == 12);
   if (rec == NULL || rec->group[0] != groups || rec->group[1] != 1 ||
       rec->group[2] != 1) {
      fprintf(stderr, "line %d: dispatch expected groups %u 1 1, actual %u %u %u\n",
              line, (unsigned)groups, rec == NULL ? 0u : rec->group[0],
              rec == NULL ? 0u : rec->group[1], rec == NULL ? 0u : rec->group[2]);
   }
   CHECK(rec != NULL && rec->group[0] == groups && rec->group[1] == 1 &&
         rec->group[2] == 1);
}

static void
case_shader(uint64_t *res_mem)
{
   /* R32G32_FLOAT：8 字节元素，两个字不同，4 个元素共 8 个字。 */
   d3d12_fake_backend_reset();
   begin_recording();
   mark_now();
   {
      const FLOAT values[4] = { 1.0f, 2.0f, 0.0f, 0.0f };

      cl_table.pfnClearUnorderedAccessViewFloat(
         list_handle(), gpu_none(), cpu_at(VIEW_RG32F),
         resource_handle(res_mem), values, 0, NULL);
   }
   expect_shader(8, __LINE__);
   /* 内部着色器之后重绑的记账清空。 */
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)list_mem) ==
         NULL);
   end_recording();

   /* R32G32B32_FLOAT：12 字节元素，三个字不同，2 个元素共 6 个字。 */
   begin_recording();
   mark_now();
   {
      const FLOAT values[4] = { 1.0f, 2.0f, 3.0f, 0.0f };

      cl_table.pfnClearUnorderedAccessViewFloat(
         list_handle(), gpu_none(), cpu_at(VIEW_RGB32F),
         resource_handle(res_mem), values, 0, NULL);
   }
   expect_shader(6, __LINE__);
   end_recording();
}

/* ---- 4. 浮点清除的拒绝 ----------------------------------------------------- */

/* 同一会话里的两个不同原因各写一行：键按原因区分时两行都在，键按拒绝点给一个
 * 固定的串时第二行只计数。两次调用之间不复位日志。 */
static void
case_distinct_reasons(uint64_t *res_mem)
{
   const FLOAT values[4] = { 1.0f, 2.0f, 3.0f, 4.0f };

   d3d12_fake_backend_reset();

   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewFloat(
      list_handle(), gpu_none(), cpu_at(VIEW_RAW),
      resource_handle(res_mem), values, 0, NULL);
   cl_table.pfnClearUnorderedAccessViewFloat(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(sink_contains("has no format, a float clear needs a typed buffer view"));
   CHECK(sink_contains("is an integer format, a float clear needs a float"));
   end_recording();
}

static void
case_float_rejections(uint64_t *res_mem)
{
   const FLOAT values[4] = { 1.0f, 2.0f, 3.0f, 4.0f };

   d3d12_fake_backend_reset();

   /* 原始视图没有格式。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewFloat(
      list_handle(), gpu_none(), cpu_at(VIEW_RAW),
      resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(sink_contains("has no format, a float clear needs a typed buffer view"));
   end_recording();

   /* 结构化视图没有格式。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewFloat(
      list_handle(), gpu_none(),
      cpu_at(VIEW_STRUCTURED), resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("a float clear needs a typed buffer view"));
   end_recording();

   /* 纯整数格式的浮点清除。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewFloat(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("is an integer format, a float clear needs a float"));
   end_recording();
}

/* ---- 5～8. 视图、资源与句柄的拒绝 ------------------------------------------ */

static void
case_rejections(uint64_t *res_mem, uint64_t *small_res_mem)
{
   const UINT values[4] = { 1, 2, 3, 4 };
   D3D12DDI_CPU_DESCRIPTOR_HANDLE outside;

   /* 一段可读的内存当成句柄：记录里的所属堆地址读出来是 0，找不到堆。堆区之后
    * 的地址不能当句柄用——那里读到的是别的字节，会被当成堆指针解引用。 */
   memset(&outside, 0, sizeof(outside));
   outside.ptr = (SIZE_T)(uintptr_t)zero_res_mem;

   d3d12_fake_backend_reset();

   /* 空句柄。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(),
      cpu_none(), resource_handle(res_mem), values, 0,
      NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(sink_contains("is not a descriptor in a CBV_SRV_UAV heap"));
   end_recording();

   /* 堆外的句柄。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), outside,
      resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("is not a descriptor in a CBV_SRV_UAV heap"));
   end_recording();

   /* SRV 的描述符不是 UAV。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_SRV),
      resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("SRV_RAW) is not a UAV view"));
   end_recording();

   /* 纹理视图（写成空视图参数）与没有写过的描述符。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_TEXTURE),
      resource_handle(res_mem), values, 0, NULL);
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(),
      cpu_at(VIEW_UNWRITTEN), resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("the view parameters are empty"));
   end_recording();

   /* 资源与视图不符：视图（首元素 4、8 个元素）要 48 字节，交下来的小缓冲
    * 只有 16 字节。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(small_res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("the resource is not the one the view was created from"));
   end_recording();

   /* 空资源句柄与没有建出的资源。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_none(), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("the resource handle is NULL"));
   end_recording();

   memset(zero_res_mem, 0, sizeof(zero_res_mem));
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(zero_res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("is not a created resource"));
   end_recording();

   /* 矩形指针为空而个数非 0。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 2, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("NumRects=2 but pRects=NULL"));
   end_recording();
}

/* ---- 9. 矩形 --------------------------------------------------------------- */

static void
case_rects(uint64_t *res_mem)
{
   const UINT values[4] = { 0x11223344, 0, 0, 0 };
   const RECT two[2] = {
      { 0, 0, 4, 1 },
      { 4, 0, 8, 1 },
   };
   /* Right 越过元素个数：按元素个数截断，填 8 个元素中的后 4 个（16 字节）。 */
   const RECT right_past_end = { 4, 0, 100, 1 };
   /* Left 不小于元素个数：区间为空，什么也不录。 */
   const RECT left_past_end = { 8, 0, 100, 1 };
   const RECT negative = { -1, 0, 4, 1 };
   void *buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)res_mem, NULL);

   d3d12_fake_backend_reset();

   /* 两个矩形：各 4 个元素，各 16 字节。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 2, two);
   CHECK(cmd_count_since("cmd:fill_buffer") == 2);
   expect_fill_record(cmd_nth_since("cmd:fill_buffer", 0), buffer, 16, 16,
                      0x11223344, __LINE__);
   expect_fill_record(cmd_nth_since("cmd:fill_buffer", 1), buffer, 32, 16,
                      0x11223344, __LINE__);
   end_recording();

   /* Right 越过元素个数（100 > 8）：截断到 8，填第 4～8 个元素。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 1, &right_past_end);
   CHECK(cmd_count_since("cmd:fill_buffer") == 1);
   EXPECT_FILL(buffer, 32, 16, 0x11223344);
   end_recording();

   /* Left 不小于元素个数：区间为空，什么也不录。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 1, &left_past_end);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   end_recording();

   /* 负值只跳过该项。 */
   begin_recording();
   mark_now();
   sink_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 1, &negative);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(sink_contains("has a negative Left or Right"));
   end_recording();
}

/* ---- 12. 纹理视图的清除 ---------------------------------------------------- */

/* 整张清除记录里的一个分量按浮点读（清除值按四个 32 位字记，浮点与规格化格式
 * 的四个字是 float32 的位）。 */
static float
clear_image_float(const struct d3d12_fake_backend_draw_call *rec, int i)
{
   float value;

   memcpy(&value, &rec->clear_image_value[i], sizeof(value));
   return value;
}

/* 整张清除记录里的一个分量按有符号整数读。 */
static int32_t
clear_image_int(const struct d3d12_fake_backend_draw_call *rec, int i)
{
   int32_t value;

   memcpy(&value, &rec->clear_image_value[i], sizeof(value));
   return value;
}

/* 一张纹理视图的清除值与子资源范围的核对：整张清除一次、范围是 mip 0 的
 * 一层，四个字按传进来的值核对。 */
static void
expect_clear_image(const void *image, const uint32_t value[4], int line)
{
   const struct d3d12_fake_backend_draw_call *rec =
      draw_last_since("draw:clear_color_image");

   if (rec == NULL) {
      fprintf(stderr, "line %d: no whole-image clear was recorded\n", line);
      CHECK(rec != NULL);
      return;
   }
   if (rec->clear_image != image || rec->clear_image_value[0] != value[0] ||
       rec->clear_image_value[1] != value[1] ||
       rec->clear_image_value[2] != value[2] ||
       rec->clear_image_value[3] != value[3] ||
       rec->clear_image_range_count != 1 ||
       rec->clear_image_range[0][0] != D3D12_IMAGE_ASPECT_COLOR ||
       rec->clear_image_range[0][1] != 0 ||
       rec->clear_image_range[0][2] != 1 ||
       rec->clear_image_range[0][3] != 0 ||
       rec->clear_image_range[0][4] != 1) {
      fprintf(stderr,
              "line %d: clear image expected %p value 0x%08x 0x%08x 0x%08x "
              "0x%08x range COLOR 0+1 layers 0+1, actual %p value 0x%08x 0x%08x "
              "0x%08x 0x%08x range 0x%x %u+%u layers %u+%u\n",
              line, image, value[0], value[1], value[2], value[3],
              rec->clear_image, rec->clear_image_value[0],
              rec->clear_image_value[1], rec->clear_image_value[2],
              rec->clear_image_value[3], rec->clear_image_range[0][0],
              rec->clear_image_range[0][1], rec->clear_image_range[0][2],
              rec->clear_image_range[0][3], rec->clear_image_range[0][4]);
   }
   CHECK(rec->clear_image == image);
   CHECK(rec->clear_image_layout == D3D12_DRAW_IMAGE_LAYOUT_GENERAL);
   for (int i = 0; i < 4; i++)
      CHECK(rec->clear_image_value[i] == value[i]);
   CHECK(rec->clear_image_range_count == 1);
   CHECK(rec->clear_image_range[0][0] == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(rec->clear_image_range[0][1] == 0);
   CHECK(rec->clear_image_range[0][2] == 1);
   CHECK(rec->clear_image_range[0][3] == 0);
   CHECK(rec->clear_image_range[0][4] == 1);
}

/* 反馈图整张清除的核对：图像、四个 0、范围是 0 级 mip 的全部层。 */
static void
expect_feedback_clear(const void *image, unsigned layers, int line)
{
   const struct d3d12_fake_backend_draw_call *rec =
      draw_last_since("draw:clear_color_image");

   if (rec == NULL) {
      fprintf(stderr, "line %d: no whole-image clear was recorded\n", line);
      CHECK(rec != NULL);
      return;
   }
   if (rec->clear_image != image || rec->clear_image_value[0] != 0 ||
       rec->clear_image_value[1] != 0 || rec->clear_image_value[2] != 0 ||
       rec->clear_image_value[3] != 0 || rec->clear_image_range_count != 1 ||
       rec->clear_image_range[0][0] != D3D12_IMAGE_ASPECT_COLOR ||
       rec->clear_image_range[0][1] != 0 ||
       rec->clear_image_range[0][2] != 1 ||
       rec->clear_image_range[0][3] != 0 ||
       rec->clear_image_range[0][4] != layers) {
      fprintf(stderr,
              "line %d: feedback clear expected %p value 0 range COLOR 0+1 "
              "layers 0+%u, actual %p value 0x%08x 0x%08x 0x%08x 0x%08x range "
              "0x%x %u+%u layers %u+%u\n",
              line, image, layers, rec->clear_image,
              rec->clear_image_value[0], rec->clear_image_value[1],
              rec->clear_image_value[2], rec->clear_image_value[3],
              rec->clear_image_range[0][0], rec->clear_image_range[0][1],
              rec->clear_image_range[0][2], rec->clear_image_range[0][3],
              rec->clear_image_range[0][4]);
   }
   CHECK(rec->clear_image == image);
   CHECK(rec->clear_image_layout == D3D12_DRAW_IMAGE_LAYOUT_GENERAL);
   for (int i = 0; i < 4; i++)
      CHECK(rec->clear_image_value[i] == 0);
   CHECK(rec->clear_image_range_count == 1);
   CHECK(rec->clear_image_range[0][0] == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(rec->clear_image_range[0][1] == 0);
   CHECK(rec->clear_image_range[0][2] == 1);
   CHECK(rec->clear_image_range[0][3] == 0);
   CHECK(rec->clear_image_range[0][4] == layers);
}

static void
case_texture_clear(void)
{
   const UINT uint_values[4] = { 0xcafebabe, 0, 0, 0 };
   const UINT rect_values[4] = { 0xfeedface, 0, 0, 0 };
   const UINT rgba_values[4] = { 0x140, 0x80, 0xbf, 0xff };
   const UINT sint_values[4] = { 0xffff8000, 0x7fff, 0, 0 };
   const UINT msaa_values[4] = { 7, 0, 0, 0 };
   const FLOAT float_values[4] = { 64.0f / 255.0f, 128.0f / 255.0f,
                                   191.0f / 255.0f, 1.0f };
   const RECT middle = { 16, 16, 48, 48 };
   const struct d3d12_fake_backend_draw_call *rec;
   uint32_t expected[4];
   uint32_t color_bits;

   d3d12_fake_backend_reset();

   /* R32_UINT 64×64 的整张清：一次 cmd_clear_color_image，清除值是第一个值的
    * 位串，不开通道、不填充。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_TEX_U32),
      resource_handle(tex_u32_res_mem), uint_values, 0, NULL);
   CHECK(draw_count_since("draw:clear_color_image") == 1);
   CHECK(draw_count_since("draw:begin_rendering") == 0);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   expected[0] = 0xcafebabe;
   expected[1] = 0;
   expected[2] = 0;
   expected[3] = 0;
   expect_clear_image(texture_image(tex_u32_res_mem), expected, __LINE__);
   end_recording();

   /* 采样器反馈图：清除值 (7, 7, 7, 7) 与一个矩形都被忽略，私有 R32G32_UINT
    * 图像按 0 级 mip、全部 2 层清为 (0, 0)，不开通道。 */
   {
      const UINT feedback_values[4] = { 7, 7, 7, 7 };

      begin_recording();
      mark_now();
      cl_table.pfnClearUnorderedAccessViewUint(
         list_handle(), gpu_none(), cpu_at(VIEW_FEEDBACK),
         resource_handle(fb_res_mem), feedback_values, 1, &middle);
      CHECK(draw_count_since("draw:clear_color_image") == 1);
      CHECK(draw_count_since("draw:begin_rendering") == 0);
      expect_feedback_clear(texture_image(fb_res_mem), 2, __LINE__);
      CHECK(sink_contains("the whole map is cleared to zero"));
      end_recording();
   }

   /* 同一视图带一个矩形：开一个以该视图为唯一颜色附件的小通道，通道内按矩形
    * 清一次，随即结束。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_TEX_U32),
      resource_handle(tex_u32_res_mem), rect_values, 1, &middle);
   CHECK(draw_count_since("draw:clear_color_image") == 0);
   CHECK(draw_count_since("draw:begin_rendering") == 1);
   CHECK(draw_count_since("draw:clear_attachments") == 1);
   CHECK(draw_count_since("draw:end_rendering") == 1);
   rec = draw_last_since("draw:clear_attachments");
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(rec->attachment_count == 1);
      CHECK(rec->aspects[0] == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(rec->clear_slots[0] == 0);
      /* 颜色值是四个 32 位字按位存的，整数字段照位核对。 */
      memcpy(&color_bits, &rec->clear_colors[0][0], sizeof(color_bits));
      CHECK(color_bits == 0xfeedface);
      memcpy(&color_bits, &rec->clear_colors[0][1], sizeof(color_bits));
      CHECK(color_bits == 0);
      CHECK(rec->rect_count == 1);
      CHECK(rec->rects[0][0] == 16);
      CHECK(rec->rects[0][1] == 16);
      CHECK(rec->rects[0][2] == 32);
      CHECK(rec->rects[0][3] == 32);
      CHECK(rec->rects[0][4] == 0);
      CHECK(rec->rects[0][5] == 1);
   }
   rec = draw_last_since("draw:begin_rendering");
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(rec->color_count == 1);
      CHECK(rec->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
      CHECK(rec->area_width == TEX_SIZE);
      CHECK(rec->area_height == TEX_SIZE);
      CHECK(rec->layers == 1);
   }
   end_recording();

   /* R8G8B8A8_UNORM 的浮点清除：四个值按浮点原样交。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewFloat(
      list_handle(), gpu_none(), cpu_at(VIEW_TEX_RGBA),
      resource_handle(tex_rgba_res_mem), float_values, 0, NULL);
   CHECK(draw_count_since("draw:clear_color_image") == 1);
   rec = draw_last_since("draw:clear_color_image");
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(rec->clear_image == texture_image(tex_rgba_res_mem));
      for (int i = 0; i < 4; i++)
         CHECK(clear_image_float(rec, i) == float_values[i]);
   }
   end_recording();

   /* R8G8B8A8_UNORM 的整数清除：四个值截断成 8 位再解码成浮点（64/255、
    * 128/255、191/255 与 1）。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_TEX_RGBA),
      resource_handle(tex_rgba_res_mem), rgba_values, 0, NULL);
   CHECK(draw_count_since("draw:clear_color_image") == 1);
   rec = draw_last_since("draw:clear_color_image");
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(clear_image_float(rec, 0) == 64.0f / 255.0f);
      CHECK(clear_image_float(rec, 1) == 128.0f / 255.0f);
      CHECK(clear_image_float(rec, 2) == 191.0f / 255.0f);
      CHECK(clear_image_float(rec, 3) == 1.0f);
   }
   end_recording();

   /* R16G16_SINT 的整数清除：截断成 16 位、符号扩展成 int32。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_TEX_SINT),
      resource_handle(tex_sint_res_mem), sint_values, 0, NULL);
   CHECK(draw_count_since("draw:clear_color_image") == 1);
   rec = draw_last_since("draw:clear_color_image");
   CHECK(rec != NULL);
   if (rec != NULL) {
      CHECK(clear_image_int(rec, 0) == -32768);
      CHECK(clear_image_int(rec, 1) == 32767);
      CHECK(clear_image_int(rec, 2) == 0);
      CHECK(clear_image_int(rec, 3) == 0);
   }
   end_recording();

   /* 4 采样 R32_UINT 的 UAV：整张清除同样一次 cmd_clear_color_image，子资源范围
    * 是 mip 0 与视图的层范围。Vulkan 的整张清除覆盖这个范围的每一个采样，四个
    * 采样都是 7（读回要真后端，主机上只核调用路径）。 */
   begin_recording();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_TEX_MSAA),
      resource_handle(tex_msaa_res_mem), msaa_values, 0, NULL);
   CHECK(draw_count_since("draw:clear_color_image") == 1);
   CHECK(draw_count_since("draw:begin_rendering") == 0);
   expected[0] = 7;
   expected[1] = 0;
   expected[2] = 0;
   expected[3] = 0;
   expect_clear_image(texture_image(tex_msaa_res_mem), expected, __LINE__);
   end_recording();

   /* 同一视图带一个矩形：与非多重采样同一条路——开一个以该视图为唯一颜色附件的
    * 小通道，通道内清一次，随即结束。附件视图建在这张 4 采样 8×8 图像上（视图
    * 缓存里已有的同一个），通道的采样数因此是 4，cmd_clear_attachments 清掉矩形
    * 内每个采样。 */
   {
      const RECT inner = { 2, 2, 6, 5 };
      const RECT both[2] = { { 2, 2, 6, 5 }, { 9, 9, 12, 12 } };
      const RECT corner[2] = { { 2, 2, 6, 5 }, { 5, 6, 8, 8 } };
      const UINT msaa_rect_values[4] = { 0xabcd, 0, 0, 0 };
      const struct d3d12_resource *msaa =
         (const struct d3d12_resource *)tex_msaa_res_mem;
      struct d3d12_texture_view_params key;
      struct d3d12_image_view_params image_params;
      struct d3d12_texture_view view;

      /* 资源的采样数、清除路径取的那张视图与通道的附件三者一致。视图的键与清除
       * 路径的同一组（描述符的 mip 0 一级、层 0 起一层）。 */
      CHECK(d3d12_resource_desc(msaa)->SampleDesc.Count == 4);
      memset(&key, 0, sizeof(key));
      key.resource = msaa;
      key.view_class = D3D12_TEXTURE_VIEW_CLASS_UAV;
      key.format = DXGI_FORMAT_R32_UINT;
      key.dimension = D3D12DDI_RD_TEXTURE2D;
      key.base_mip = 0;
      key.mip_count = 1;
      key.base_layer = 0;
      key.layer_count = 1;
      CHECK(d3d12_texture_view_image_params(&key, msaa, &image_params));
      CHECK(image_params.image == texture_image(tex_msaa_res_mem));
      CHECK(d3d12_texture_view_get(
         &dev_mem, (struct d3d12_texture_view_table *)&msaa->texture.views, &key,
         &image_params, &view));

      begin_recording();
      mark_now();
      cl_table.pfnClearUnorderedAccessViewUint(
         list_handle(), gpu_none(), cpu_at(VIEW_TEX_MSAA),
         resource_handle(tex_msaa_res_mem), msaa_rect_values, 1, &inner);
      CHECK(!sink_contains("a rect clear of a multisampled texture is not "
                           "supported"));
      CHECK(draw_count_since("draw:clear_color_image") == 0);
      CHECK(draw_count_since("draw:begin_rendering") == 1);
      CHECK(draw_count_since("draw:clear_attachments") == 1);
      CHECK(draw_count_since("draw:end_rendering") == 1);
      rec = draw_last_since("draw:begin_rendering");
      CHECK(rec != NULL);
      if (rec != NULL) {
         CHECK(rec->color_count == 1);
         CHECK(rec->color_views[0] == view.view);
         CHECK(rec->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
         CHECK(rec->area_width == 8);
         CHECK(rec->area_height == 8);
         CHECK(rec->layers == 1);
      }
      rec = draw_last_since("draw:clear_attachments");
      CHECK(rec != NULL);
      if (rec != NULL) {
         CHECK(rec->attachment_count == 1);
         CHECK(rec->aspects[0] == D3D12_IMAGE_ASPECT_COLOR);
         CHECK(rec->clear_slots[0] == 0);
         memcpy(&color_bits, &rec->clear_colors[0][0], sizeof(color_bits));
         CHECK(color_bits == 0xabcd);
         CHECK(rec->rect_count == 1);
         CHECK(rec->rects[0][0] == 2);
         CHECK(rec->rects[0][1] == 2);
         CHECK(rec->rects[0][2] == 4);
         CHECK(rec->rects[0][3] == 3);
         CHECK(rec->rects[0][4] == 0);
         CHECK(rec->rects[0][5] == 1);
      }
      end_recording();

      /* 两个矩形，第二个完全在 8×8 之外：只交第一个。 */
      begin_recording();
      mark_now();
      cl_table.pfnClearUnorderedAccessViewUint(
         list_handle(), gpu_none(), cpu_at(VIEW_TEX_MSAA),
         resource_handle(tex_msaa_res_mem), msaa_rect_values, 2, both);
      CHECK(draw_count_since("draw:clear_color_image") == 0);
      CHECK(draw_count_since("draw:begin_rendering") == 1);
      CHECK(draw_count_since("draw:clear_attachments") == 1);
      rec = draw_last_since("draw:clear_attachments");
      CHECK(rec != NULL);
      if (rec != NULL) {
         CHECK(rec->rect_count == 1);
         CHECK(rec->rects[0][0] == 2);
         CHECK(rec->rects[0][1] == 2);
         CHECK(rec->rects[0][2] == 4);
         CHECK(rec->rects[0][3] == 3);
      }
      end_recording();

      /* 第二个矩形换成贴着右下角的一个：两个都交。 */
      begin_recording();
      mark_now();
      cl_table.pfnClearUnorderedAccessViewUint(
         list_handle(), gpu_none(), cpu_at(VIEW_TEX_MSAA),
         resource_handle(tex_msaa_res_mem), msaa_rect_values, 2, corner);
      CHECK(draw_count_since("draw:clear_attachments") == 1);
      rec = draw_last_since("draw:clear_attachments");
      CHECK(rec != NULL);
      if (rec != NULL) {
         CHECK(rec->rect_count == 2);
         CHECK(rec->rects[0][2] == 4);
         CHECK(rec->rects[1][0] == 5);
         CHECK(rec->rects[1][1] == 6);
         CHECK(rec->rects[1][2] == 3);
         CHECK(rec->rects[1][3] == 2);
      }
      end_recording();
   }
}

/* ---- 丢弃反馈图（pfnDiscardResource 的下标 9 入口） ------------------------- */

/* 反馈图的丢弃按整张清零处理：pArgs 选的子资源与矩形不参与，同样经
 * cmd_clear_color_image 清 0 级 mip 的全部层。 */
static void
case_discard_feedback(void)
{
   D3D12DDIARG_DISCARD_RESOURCE_0003 args;
   RECT rect = { 0, 0, 16, 16 };

   d3d12_fake_backend_reset();

   begin_recording();
   mark_now();
   memset(&args, 0, sizeof(args));
   args.NumRects = 1;
   args.pRects = &rect;
   args.FirstSubresource = 1;
   args.NumSubresources = 1;
   cl_table.pfnDiscardResource(list_handle(), resource_handle(fb_res_mem),
                               &args);
   CHECK(draw_count_since("draw:clear_color_image") == 1);
   CHECK(draw_count_since("draw:begin_rendering") == 0);
   expect_feedback_clear(texture_image(fb_res_mem), 2, __LINE__);
   CHECK(sink_contains("are ignored, the whole map is cleared to zero"));
   end_recording();

   /* 不传 pArgs：同样是整张清零。 */
   begin_recording();
   mark_now();
   cl_table.pfnDiscardResource(list_handle(), resource_handle(fb_res_mem),
                               NULL);
   CHECK(draw_count_since("draw:clear_color_image") == 1);
   expect_feedback_clear(texture_image(fb_res_mem), 2, __LINE__);
   end_recording();
}

/* ---- 10. 状态门 ------------------------------------------------------------ */

static void
case_state_gates(uint64_t *res_mem)
{
   const UINT values[4] = { 1, 2, 3, 4 };

   d3d12_fake_backend_reset();

   /* 已建（没有复位）：没有命令缓冲，拒绝。 */
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_list();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   CHECK(list_error_count() == 0);
   end_recording();

   /* 已关闭：拒绝。 */
   begin_recording();
   close_list();
   mark_now();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), gpu_none(), cpu_at(VIEW_U32),
      resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 0);
   end_recording();
}

/* ---- 11. 内部着色器之后的派发重绑 ------------------------------------------ */

static void
root_constants_param(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT reg, UINT space,
                     UINT dwords)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Constants.ShaderRegister = reg;
   param->Constants.RegisterSpace = space;
   param->Constants.Num32BitValues = dwords;
}

static void
root_descriptor_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
                      D3D12DDI_ROOT_PARAMETER_TYPE type, UINT reg, UINT space)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = type;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Descriptor.ShaderRegister = reg;
   param->Descriptor.RegisterSpace = space;
   param->Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
}

static D3D12DDI_HROOTSIGNATURE
create_root_signature(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE h;

   root_constants_param(&params[0], 0, 0, 4);
   root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 2;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   memset(rsig_mem, 0, sizeof(rsig_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rsig_mem;
   CHECK(d3d12_root_signature_create(make_device(), &args, h) == S_OK);
   return h;
}

static D3D12DDI_HPIPELINESTATE
create_pipeline(D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   D3D12DDIARG_CREATE_SHADER_0026 shader_args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   const struct d3d12_dxil_corpus_entry *entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS];

   memset(&sig, 0, sizeof(sig));
   memset(&shader_args, 0, sizeof(shader_args));
   shader_args.pShaderCode = (const UINT *)entry->code;
   shader_args.IOSignatures.Standard = &sig;
   shader_args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memset(shader_mem, 0, sizeof(shader_mem));
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = shader_mem;
   /* 着色器入口没有返回值：建成与否由随后的管线状态建立看出来。 */
   d3d12_shader_create_compute(make_device(), &shader_args, hShader);

   memset(&args, 0, sizeof(args));
   args.hComputeShader = hShader;
   args.hRootSignature = hRootSignature;
   args.SampleMask = 0xffffffff;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(pso_mem, 0, sizeof(pso_mem));
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

static void
destroy_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rsig_mem;
   d3d12_root_signature_destroy(make_device(), h);
}

static void
destroy_pipeline(void)
{
   D3D12DDI_HPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pso_mem;
   d3d12_pipeline_destroy(make_device(), h);
}

static void
destroy_shader(void)
{
   D3D12DDI_HSHADER h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = shader_mem;
   d3d12_shader_destroy(make_device(), h);
}

static void
case_dispatch_rebind(D3D12DDI_HROOTSIGNATURE hRsig,
                     D3D12DDI_HPIPELINESTATE hPso, uint64_t *res_mem)
{
   const UINT constants[4] = { 5, 6, 7, 8 };
   const FLOAT values[4] = { 1.0f, 2.0f, 0.0f, 0.0f };

   d3d12_fake_backend_reset();

   begin_recording();
   cl_table.pfnSetPipelineState(list_handle(), hPso);
   cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);
   cl_table.pfnSetComputeRoot32BitConstants(list_handle(), 0, 4, constants, 0);

   /* 第一次派发：绑定应用的着色器并上传根参数。 */
   mark_now();
   cl_table.pfnDispatch(list_handle(), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)list_mem) ==
         (const void *)pso_mem);

   /* 内部着色器清除：绑定内部着色器、推常量、派发，之后记账清空、根参数作废。 */
   mark_now();
   cl_table.pfnClearUnorderedAccessViewFloat(
      list_handle(), gpu_none(), cpu_at(VIEW_RG32F),
      resource_handle(res_mem), values, 0, NULL);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)list_mem) ==
         NULL);

   /* 再派发：重绑应用的着色器并重传根参数。 */
   mark_now();
   cl_table.pfnDispatch(list_handle(), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)list_mem) ==
         (const void *)pso_mem);
   end_recording();
}

/* ---- 用例表 ---------------------------------------------------------------- */

int
main(void)
{
   D3D12DDI_HROOTSIGNATURE hRsig;
   D3D12DDI_HPIPELINESTATE hPso;

   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();

   /* 按区填表：两个入口装进命令列表表。 */
   CHECK(cl_table.pfnClearUnorderedAccessViewUint ==
         d3d12_cmd_list_clear_unordered_access_view_uint);
   CHECK(cl_table.pfnClearUnorderedAccessViewFloat ==
         d3d12_cmd_list_clear_unordered_access_view_float);

   CHECK(create_buffer(big_heap_mem, big_res_mem, BIG_WIDTH) == S_OK);
   CHECK(create_buffer(small_heap_mem, small_res_mem, SMALL_WIDTH) == S_OK);
   CHECK(create_texture(tex_u32_heap_mem, tex_u32_res_mem,
                        DXGI_FORMAT_R32_UINT) == S_OK);
   CHECK(create_texture_with_samples(tex_msaa_heap_mem, tex_msaa_res_mem,
                                     DXGI_FORMAT_R32_UINT, 8, 4) == S_OK);
   CHECK(create_texture(tex_rgba_heap_mem, tex_rgba_res_mem,
                        DXGI_FORMAT_R8G8B8A8_UNORM) == S_OK);
   CHECK(create_texture(tex_sint_heap_mem, tex_sint_res_mem,
                        DXGI_FORMAT_R16G16_SINT) == S_OK);
   CHECK(create_feedback(fb_heap_mem, fb_res_mem) == S_OK);
   if (!create_descriptor_heap()) {
      fprintf(stderr, "FAIL: cannot create the descriptor heap\n");
      fails++;
   }
   write_views();

   case_fill(big_res_mem);
   case_shader(big_res_mem);
   case_distinct_reasons(big_res_mem);
   case_float_rejections(big_res_mem);
   case_rejections(big_res_mem, small_res_mem);
   case_rects(big_res_mem);
   case_texture_clear();
   case_discard_feedback();
   case_state_gates(big_res_mem);

   hRsig = create_root_signature();
   hPso = create_pipeline(hRsig);
   case_dispatch_rebind(hRsig, hPso, big_res_mem);
   destroy_pipeline();
   destroy_shader();
   destroy_root_signature();

   destroy_descriptor_heap();
   destroy_buffer(tex_msaa_heap_mem, tex_msaa_res_mem);
   destroy_buffer(fb_heap_mem, fb_res_mem);
   destroy_buffer(tex_sint_heap_mem, tex_sint_res_mem);
   destroy_buffer(tex_rgba_heap_mem, tex_rgba_res_mem);
   destroy_buffer(tex_u32_heap_mem, tex_u32_res_mem);
   destroy_buffer(small_heap_mem, small_res_mem);
   destroy_buffer(big_heap_mem, big_res_mem);
   destroy_device();

   /* 建拆配平：设备上的着色器、管线状态与根签名计数归零。 */
   CHECK(dev_mem.live[D3D12_DEVICE_LIVE_SHADER] == 0);
   CHECK(dev_mem.live[D3D12_DEVICE_LIVE_PIPELINE_STATE] == 0);
   CHECK(d3d12_root_signature_live_count() == 0);

   if (fails != 0) {
      fprintf(stderr, "d3d12_cmd_clear_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_cmd_clear_test: ok\n");
   return 0;
}
