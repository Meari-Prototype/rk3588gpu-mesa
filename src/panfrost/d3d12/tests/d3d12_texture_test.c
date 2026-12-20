/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 纹理对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_memory 装进设备核心表之后调用，与运行时走的是同一
 * 条路：pfnCalcPrivateHeapAndResourceSizes 的资源部分、pfnCreateHeapAndResource
 * 的提交纹理与放置纹理、pfnDestroyHeapAndResource 的纹理分支。设备用假后端与
 * 假运行时的核心层分配回调建出：PC 上没有本驱动的适配器，真的 kmod 设备与 PanVK
 * 图像无法创建（模块文档 docs/d3d12/textures/texture-resources/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表与对象大小：memory 一区的入口非空；资源部分回答纹理对象的大小。
 *   2. 提交纹理：先建堆（核心层分配、导入），再在偏移 0 建纹理；后端次序是查询
 *      后建立；建图像参数（类型、格式、宽高、深或层、mip、采样数、用途位、建立
 *      标志位与布局类别掩码）原样交到后端；地址等于堆地址加偏移。
 *   3. 维度与标志：一维、二维数组（立方兼容）、三维（UAV 的 2D 数组兼容）、带
 *      mip、BC1、4 采样渲染目标与深度模板各建拆一次。
 *   4. 放置：偏移取 0 与 65536；偏移不对齐、越过堆尾、堆的类别位不合格各拒绝
 *      一次；放置失败不改变已有的堆。
 *   4b. 别名与按掩码取最大：提交与放置、带与不带 RT 的四种组合的布局类别与
 *      大小；同一偏移上的两张纹理；纹理与缓冲重叠；分配信息在三种掩码里取最大。
 *   5. 失败注入：描述校验失败、后端查询失败、后端建图像失败各一次，核对收尾
 *      次序、私有内存为零值、核心层分配与释放配平；拆除入口不重复动作。
 *   6. 驻留与逐出：同一个纹理对象经 pfnMakeResident 与 pfnEvict 换成所在堆的
 *      分配句柄。
 *   6b. CPU 可见堆与行主序：两种可映射堆上只建线性布局；CPU 可见堆上的深度
 *      模板纹理按 E_NOTIMPL 拒绝；开发板 tex_msaa 的描述（4、8、16 采样的分配
 *      信息与提交纹理建成，2 采样拒绝，可映射堆上的多重采样纹理按 E_NOTIMPL
 *      拒绝）；开发板 tex_cpu 的描述（两种可映射堆上查询与放置的布局、大小与
 *      行距一致，分配信息写 ROW_MAJOR，照运行时的做法写读一遍，详细开关打开
 *      时的诊断行）；探针 tex_cpu_shapes 的四种多子资源形状（二维 3 级 mip、
 *      二维 2 层、三维、一维）在两种可映射堆上的分配信息写 ROW_MAJOR、各子
 *      资源的偏移、行距与片距，按行主序图案写完再读回不重叠，诊断行写出子
 *      资源号、mip 与层；行主序描述按 pRowMajorLayout 的行距与片距
 *      建（显式线性修饰符带这个行距，行距与自然行距不同时也按它建），建出后
 *      按图像的实际布局核对，对不上时拆掉图像并拒绝。
 *   7. 五个资源查询的纹理分支：分配信息（三种放置方式各查询一次、取最大者、
 *      对齐的五档 AlignmentRestriction、32 位大小字段、后端与参数的失败）、已建
 *      资源的分配信息（不小于建立时后端交回的大小、对齐与建立时一致）、子资源
 *      信息（线性、u-interleaved、AFBC 三种布局，下标 0、末个、越界与平面 1）、
 *      地址查询回 0 与分配句柄。
 *   7c. 紧密对齐的纹理：二维 64×64 不带 RT 与 DS 的描述带 USE_TIGHT_ALIGNMENT，
 *      经 0111 入口回答 4 KiB 对齐；放在偏移 4096 上建成；已建资源的分配信息与
 *      建立时相同。
 *   7b. AFBC 头部区间：区间从子资源起点到载荷起点、下标与 mip/层的对应、非 AFBC
 *      布局回答没有、后端失败与不合口径的区间、越界与空输出；三维纹理逐 Z 片
 *      回答段数与片距，最后一段越过子资源时拒绝，二维与数组只有一段。
 *   8. 并发：两个线程在同一堆的偏移 0 与 65536 上各建拆 200 次。
 *   9. 视频平面格式（NV12、P010）：分配信息只查视频线性一个掩码、对齐 64 KiB、
 *      大小是公共层布局的总大小按 64 KiB 取整；建立时交给后端的参数（布局掩码、
 *      建立标志、行距、两个平面偏移、层距、可转换格式条数）与期望布局一致；纹理记下的
 *      布局与期望布局逐项相同、布局行写出全部字段；已建资源的分配信息与子资源信息按
 *      同一布局回答；平面 1 的偏移差 256 时回 E_FAIL 并拆掉图像；行主序布局
 *      （开发板实测 Layout=1）的五种描述收下，布局与 UNDEFINED 布局的同一尺寸
 *      逐项相同。
 *  10. 两个只供参考的标志：编码只供参考 NV12 1920×1080 单层与两层的层大小取
 *      公共层与重建帧字节数（编码库算）的较大者，布局行 kind=encode-ref 带
 *      recon_slice；解码只供参考 P010 三层的布局与普通 P010 相同，kind=
 *      decode-ref；编码库尺寸界外的两个形状在建资源与分配信息两处拒绝，原因
 *      行写库的短名。
 *  11. 采样器反馈图：两种不透明格式按私有的 R32G32_UINT 图像建（填充宽高、1 级
 *      mip、层数取数组大小、存储加采样加拷贝用途、不用 AFBC），资源描述保留
 *      原宽高与 mip 数；分配信息与建立同一口径（两个掩码、64 KiB 对齐）；
 *      同尺寸普通纹理的建图像参数逐字段不变；区域不合格时描述校验拒绝、不建
 *      图像并写原因。形状按 d3d12_feedback_padded_extent() 的填充公式（256×256
 *      区域 8×8 是 35×35，100×100 区域 8×8 是 19×19）。
 * 文档：D12-TEX-TRES
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_core_ver.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_resource_rules.h"
#include "d3d12_shared.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_res.h"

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

/* 并发用例用的空收集器：两个线程同时写日志时不去碰共享缓冲。 */
static void
sink_discard(const char *line, void *user)
{
   (void)line;
   (void)user;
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

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_DEVICE_FUNCS_CORE_0111 core_table_0111;
static struct d3d12_ddi_tables tables;

static UINT baseline_allocations;

static uint64_t heap_mem[64];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t resource_mem[96];
static uint64_t resource_mem2[96];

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
   D3D12DDI_HADAPTER hAdapter;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;

   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
}

static void
destroy_device(void)
{
   d3d12_device_destroy(make_device());
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   d3d12_ddi_area_memory(&table_list);
   tables = table_list;

   /* 0111 档的核心表：换型入口只把资源描述复制成 0109 的前缀再调基表。 */
   memset(&core_table_0111, 0, sizeof(core_table_0111));
   d3d12_ddi_core_ver_fill_0111(&core_table_0111, &core_table);
}

static void
prepare_records(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_fail_image_create(S_OK);
   sink_reset();
}

static void
prepare(void)
{
   prepare_records();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(resource_mem, 0, sizeof(resource_mem));
   memset(resource_mem2, 0, sizeof(resource_mem2));
}

/* ---- 描述与调用辅助 -------------------------------------------------------- */

/* 运行时堆资源句柄与假运行时交回的分配句柄：与缓冲用例同一组开发板实测形状
 * （hAllocation=0x40000740）。 */
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u

/* 开发板实测的地址堆起点，假后端交回的堆地址与图像地址都从这里算起。 */
#define TEST_GPU_ADDRESS 0x102000000ull

/* 假后端交回的图像大小是 64 KiB，提交与放置用例的堆都按它取大小。 */
#define TEST_IMAGE_SIZE 65536ull

static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

static D3D12DDIARG_CREATEHEAP_0001
board_heap_desc(D3D12DDI_HEAP_FLAGS flags, uint64_t size)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = size;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = flags;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   return desc;
}

/* 纹理描述：默认是二维、单采样、1 级 mip、单层、UNDEFINED 布局、无标志。 */
static D3D12DDIARG_CREATERESOURCE_0109
texture_desc(D3D12DDI_RESOURCE_TYPE type, DXGI_FORMAT format, uint64_t width,
             unsigned height, unsigned depth_or_layers, unsigned mips,
             unsigned samples, D3D12DDI_RESOURCE_FLAGS_0003 flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = type;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = (UINT16)depth_or_layers;
   desc.MipLevels = (UINT16)mips;
   desc.Format = format;
   desc.SampleDesc.Count = samples;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

/* 缓冲描述：与 d3d12_resource_test.c 的开发板形状一致，用于在同一个堆上放缓冲。 */
static D3D12DDIARG_CREATERESOURCE_0109
buffer_desc(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = 65536;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

/* 经设备核心表调 pfnCreateHeapAndResource。heap_desc 非空时先建堆再建资源
 * （提交资源），为空时用 heap_private 指向的已有堆（放置资源）。 */
static HRESULT
create_heap_and_resource(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                         const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc,
                         void *heap_private, void *resource_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = resource_private;

   return core_table.pfnCreateHeapAndResource(
      make_device(), heap_desc, hHeap, hRTHeap, resource_desc,
      &board_clear_values, session, hResource);
}

/* 0111 的资源描述由 0109 的描述补上 LayoutGuid：到 CreateAtVirtualAddress 为止
 * 是同一段前缀。 */
static D3D12DDIARG_CREATERESOURCE_0111
desc_0111_from(const D3D12DDIARG_CREATERESOURCE_0109 *src)
{
   D3D12DDIARG_CREATERESOURCE_0111 out;

   memset(&out, 0, sizeof(out));
   memcpy(&out, src, sizeof(*src));
   return out;
}

/* 经 0111 档的核心表调 pfnCreateHeapAndResource，入参与上一函数相同。 */
static HRESULT
create_heap_and_resource_0111(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                              const D3D12DDIARG_CREATERESOURCE_0111
                                 *resource_desc,
                              void *heap_private, void *resource_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = resource_private;

   return core_table_0111.pfnCreateHeapAndResource(
      make_device(), heap_desc, hHeap, hRTHeap, resource_desc,
      &board_clear_values, session, hResource);
}

/* 只建堆。 */
static HRESULT
create_heap_only(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc, void *heap_private)
{
   return create_heap_and_resource(heap_desc, NULL, heap_private, NULL);
}

static void
destroy_heap_and_resource(void *heap_private, void *resource_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hResource.pDrvPrivate = resource_private;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

static void
check_allocations_balanced(void)
{
   int n = d3d12_fake_rt_allocation_count(&rt);
   int i;
   int allocated = 0;
   int deallocated = 0;
   int freed = 0;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_rt_allocation *rec =
         d3d12_fake_rt_allocation(&rt, i);

      if (rec == NULL)
         continue;
      if (strcmp(rec->name, "pfnAllocateCb") == 0 && rec->hr == S_OK)
         allocated++;
      if (strcmp(rec->name, "pfnDeallocateCb") == 0)
         deallocated++;
   }
   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *rec =
         d3d12_fake_backend_memory_call(i);

      if (rec != NULL && strcmp(rec->name, "memory:free") == 0)
         freed++;
   }
   if (allocated != deallocated + freed)
      fprintf(stderr, "balance: allocated=%d deallocated=%d freed=%d\n",
              allocated, deallocated, freed);
   CHECK(allocated == deallocated + freed);
}

static const struct d3d12_fake_backend_image_call *
image_call(int i)
{
   return d3d12_fake_backend_image_call(i);
}

/* 第 i 项为指定名字的图像调用条数；记录上限之外只计数，这里只看记录的条数。 */
static int
image_call_count_named(const char *name)
{
   int count = d3d12_fake_backend_image_call_count();
   int i, matches = 0;

   if (count > D3D12_FAKE_BACKEND_IMAGE_CALLS)
      count = D3D12_FAKE_BACKEND_IMAGE_CALLS;
   for (i = 0; i < count; i++) {
      const struct d3d12_fake_backend_image_call *rec = image_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         matches++;
   }
   return matches;
}

static int
memory_zero(const void *mem, size_t size)
{
   const unsigned char *p = (const unsigned char *)mem;
   size_t i;

   for (i = 0; i < size; i++) {
      if (p[i] != 0)
         return 0;
   }
   return 1;
}

/* 第 name 项最后一次图像调用的记录；没有时返回 NULL。 */
static const struct d3d12_fake_backend_image_call *
last_image_call_named(const char *name)
{
   int count = d3d12_fake_backend_image_call_count();
   const struct d3d12_fake_backend_image_call *found = NULL;
   int i;

   if (count > D3D12_FAKE_BACKEND_IMAGE_CALLS)
      count = D3D12_FAKE_BACKEND_IMAGE_CALLS;
   for (i = 0; i < count; i++) {
      const struct d3d12_fake_backend_image_call *rec = image_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

/* 先建堆，再按给定的查询结果在偏移上放置一个纹理：查询交回的大小、布局类别与
 * 平面数由调用方指定，其余取假后端的缺省值。 */
static HRESULT
create_placed_image(const D3D12DDIARG_CREATERESOURCE_0109 *desc, uint64_t offset,
                    uint64_t heap_size, D3D12DDI_HEAP_FLAGS heap_flags,
                    uint64_t image_size, uint32_t layout, uint32_t planes)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(heap_flags, heap_size);
   D3D12DDIARG_CREATERESOURCE_0109 placed = *desc;

   prepare();
   if (FAILED(create_heap_only(&heap_desc, heap_mem)))
      return E_FAIL;
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;
   prepare_records();
   d3d12_fake_backend_set_image_query_result(
      image_size, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT, layout, planes);
   return create_heap_and_resource(NULL, &placed, heap_mem, resource_mem);
}

/* ---- 1. 按区填表与对象大小 ------------------------------------------------ */

static void
case_table_and_size(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HDEVICE hDevice = make_device();

   CHECK(core_table.pfnCreateHeapAndResource != NULL);
   CHECK(core_table.pfnDestroyHeapAndResource != NULL);
   CHECK(core_table.pfnMakeResident != NULL);
   CHECK(core_table.pfnEvict != NULL);

   memset(&session, 0, sizeof(session));
   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(hDevice, &heap_desc,
                                                         &desc, session);
   CHECK(sizes.Heap == d3d12_heap_private_size());
   CHECK(sizes.Resource == d3d12_resource_private_size());
   CHECK(sizes.Resource >= sizeof(struct d3d12_resource));
}

/* ---- 2. 提交纹理 ---------------------------------------------------------- */

static void
case_committed_2d(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_image_call *rec;

   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);

   /* 次序：共享计划在建堆前先查一次图像，再导内存，建纹理前再查一次，建图
    * 像。假后端给这一格式的缺省修饰符 0x92（AFBC 32x8）不在可共享布局表内，
    * 描述块不带资源，建成后不核子资源布局。 */
   CHECK(strcmp(d3d12_fake_backend_step(0), "image:query") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:import") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(2), "image:query") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(3), "image:create") == 0);
   CHECK(d3d12_fake_backend_image_call_count() == 3);

   /* 计划与建立两次查询交下来的参数相同。 */
   rec = image_call(0);
   CHECK(rec != NULL && strcmp(rec->name, "image:query") == 0);
   CHECK(rec != NULL && rec->type == (uint32_t)D3D12DDI_RT_TEXTURE2D);
   CHECK(rec != NULL && rec->format == (uint32_t)d3d12_format_resource_pipe(
                                                   desc.Format, false));
   CHECK(rec != NULL && rec->width == 256 && rec->height == 256);
   CHECK(rec != NULL && rec->depth_or_layers == 1 && rec->mip_levels == 1);
   CHECK(rec != NULL && rec->sample_count == 1);
   CHECK(rec != NULL &&
         rec->usage == (D3D12_IMAGE_USAGE_TRANSFER_SRC |
                        D3D12_IMAGE_USAGE_TRANSFER_DST |
                        D3D12_IMAGE_USAGE_SAMPLED));
   /* R8G8B8A8_UNORM 按格式转换表带 MUTABLE_FORMAT（{UINT, SINT, _SRGB}）。 */
   CHECK(rec != NULL && rec->create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);

   rec = image_call(1);
   CHECK(rec != NULL && strcmp(rec->name, "image:query") == 0);
   CHECK(rec != NULL && rec->format == (uint32_t)d3d12_format_resource_pipe(
                                                   desc.Format, false));
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);

   rec = image_call(2);
   CHECK(rec != NULL && strcmp(rec->name, "image:create") == 0);
   CHECK(rec != NULL && rec->memory != NULL);
   CHECK(rec != NULL && rec->offset == 0);
   CHECK(rec != NULL && rec->handle != NULL);
   CHECK(rec != NULL && rec->address == TEST_GPU_ADDRESS);

   /* 对象：类型、大小、偏移、地址、堆的分配句柄与纹理字段。 */
   CHECK(resource->type == D3D12DDI_RT_TEXTURE2D);
   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_resource_size(resource) == TEST_IMAGE_SIZE);
   CHECK(d3d12_resource_offset(resource) == 0);
   CHECK(d3d12_resource_address(resource) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(d3d12_resource_allocation(resource) == (D3DKMT_HANDLE)TEST_HALLOCATION);
   CHECK(d3d12_resource_heap(resource) != NULL);
   CHECK(resource->texture.format == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(resource->texture.plane_count == D3D12_FAKE_BACKEND_IMAGE_PLANES);
   CHECK(resource->texture.layout == D3D12_FAKE_BACKEND_IMAGE_LAYOUT);
   CHECK(resource->texture.sample_count == 1);
   CHECK(resource->texture.sample_quality == 0);
   CHECK(resource->texture.subresource_count == 1);
   CHECK(resource->texture.initial_barrier_layout ==
         D3D12DDI_BARRIER_LAYOUT_UNDEFINED);

   /* 建成行。对齐是缺省的 64 KiB（256×256 的 mip 0 超过 4 KiB 小资源门槛）。 */
   CHECK(sink_contains("texture "));
   CHECK(sink_contains("created in heap"));
   CHECK(sink_contains("type 2D, 256x256x1, mips 1, samples 1"));
   CHECK(sink_contains("layout linear, planes 1, offset=0, size=65536, "
                       "alignment=65536"));

   /* 销毁：先放图像，再拆堆；拆入口不重复动作。 */
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(strcmp(d3d12_fake_backend_step(4), "image:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(5), "memory:free") == 0);
   CHECK(sink_contains("texture "));
   CHECK(sink_contains("destroyed"));
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   {
      int before = d3d12_fake_backend_image_call_count();

      d3d12_texture_destroy(&dev_mem, resource);
      CHECK(d3d12_fake_backend_image_call_count() == before);
   }
   check_allocations_balanced();
}

/* 运行时把分配信息回答的 ROW_MAJOR 填回建立入口的描述（开发板实测：默认堆上
 * 的单采样颜色纹理到达时 Layout=1，pRowMajorLayout 为空）。这类描述不是应用
 * 显式要的行主序：建立入口按普通描述的掩码建，失去 AFBC 与 u-interleaved 的
 * 老毛病不再出现；已建资源的分配信息按实际的布局回答。 */

/* 分配信息的三个辅助函数在第 7 组定义，第 2 组的默认堆用例先用到它们。 */
static void
check_texture_allocation_info(
   const D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info, uint64_t size,
   uint64_t alignment, unsigned layout);
static void
check_unsupported_allocation_info(
   const D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info);
static void
query_allocation_info(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      UINT32 alignment_restriction,
                      D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info);

static void
case_runtime_filled_row_major(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_HRESOURCE hResource;
   const struct d3d12_fake_backend_image_call *rec;

   /* 开发板实测：Layout=1、不带布局表。 */
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;

   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;

   prepare();
   d3d12_fake_backend_set_image_query_result(TEST_IMAGE_SIZE,
                                            D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
                                            D3D12_IMAGE_LAYOUT_AFBC, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);

   /* 共享计划按普通掩码查询一次（三类全允许）。假后端的缺省修饰符
    * 不在可共享布局表内，计划因此不带资源；建立入口按普通掩码建（三类全允许）。 */
   rec = image_call(0);
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
   rec = last_image_call_named("image:create");
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_AFBC);

   /* 布局选择的读数行：描述里的 Layout 原值、空布局表与取的掩码。 */
   CHECK(sink_contains("descriptor Layout=1"));
   CHECK(sink_contains("layout mask 0x7: the descriptor is row-major without "
                       "pRowMajorLayout"));

   /* 已建资源的分配信息按实际布局回答：AFBC 写 UNDEFINED，不按描述里留下的
    * ROW_MAJOR 回答。 */
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(make_device(), hResource,
                                                     &info);
   check_texture_allocation_info(&info, TEST_IMAGE_SIZE, 65536,
                                 D3D12DDI_TL_UNDEFINED);

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* 开发板实测：256×256 的单采样渲染目标（Flags=0x11）同样 Layout=1 到达。
    * 放在 RT、DS 纹理的堆上，计划按普通掩码查询（三类全允许），建立入口同样
    * 按普通掩码建，建成 AFBC。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 rt_heap =
         board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
      D3D12DDIARG_CREATERESOURCE_0109 rt_desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                      256, 1, 1, 1,
                      (D3D12DDI_RESOURCE_FLAGS_0003)(
                         (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                         (unsigned)D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE));

      rt_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
      prepare();
      d3d12_fake_backend_set_image_query_result(
         TEST_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
         D3D12_IMAGE_LAYOUT_AFBC, 1);
      CHECK(create_heap_and_resource(&rt_heap, &rt_desc, heap_mem,
                                     resource_mem) == S_OK);
      rec = image_call(0);
      CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
      rec = last_image_call_named("image:create");
      CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_AFBC);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }

   /* 一维的运行时填回 ROW_MAJOR：共享计划写重建类别（类别 4），建立入口按
    * 普通掩码建并写出布局选择的读数行。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 one_heap =
         board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
      D3D12DDIARG_CREATERESOURCE_0109 one_desc =
         texture_desc(D3D12DDI_RT_TEXTURE1D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 1,
                      1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);

      one_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
      prepare();
      d3d12_fake_backend_set_image_query_result(
         TEST_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
         D3D12_IMAGE_LAYOUT_AFBC, 1);
      CHECK(create_heap_and_resource(&one_heap, &one_desc, heap_mem,
                                     resource_mem) == S_OK);
      rec = last_image_call_named("image:create");
      CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
      CHECK(sink_contains("descriptor Layout=1"));
      CHECK(sink_contains("layout mask 0x7: the descriptor is row-major without "
                          "pRowMajorLayout"));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }
}

/* ---- 3. 维度、标志与建图像参数 -------------------------------------------- */

/* 建一个提交纹理，核对后端的类型、宽高、深或层、mip、采样数、用途位与建立
 * 标志位，再拆掉。heap_flags 按标志给。 */
static void
check_committed_shape(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      D3D12DDI_HEAP_FLAGS heap_flags, const char *type_name,
                      unsigned expected_create_flags, unsigned expected_usage)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(heap_flags, TEST_IMAGE_SIZE);
   const struct d3d12_fake_backend_image_call *rec;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;

   prepare();
   CHECK(create_heap_and_resource(&heap_desc, desc, heap_mem, resource_mem) ==
         S_OK);
   rec = image_call(0);
   CHECK(rec != NULL);
   CHECK(rec != NULL && rec->type == (uint32_t)desc->ResourceType);
   CHECK(rec != NULL && rec->width == desc->Width);
   CHECK(rec != NULL && rec->depth_or_layers == desc->DepthOrArraySize);
   CHECK(rec != NULL && rec->mip_levels == desc->MipLevels);
   CHECK(rec != NULL && rec->sample_count == desc->SampleDesc.Count);
   CHECK(rec != NULL && rec->usage == expected_usage);
   CHECK(rec != NULL && rec->create_flags == expected_create_flags);
   CHECK(resource->texture.subresource_count ==
         d3d12_texture_rules_subresource_count(desc));
   CHECK(sink_contains(type_name));
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();
}

static void
case_dimensions(void)
{
   const unsigned base_usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                               D3D12_IMAGE_USAGE_TRANSFER_DST;

   /* 一维、三层数组。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE1D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 1,
                      3, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);

      check_committed_shape(&desc, D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, "1D",
                           D3D12_IMAGE_CREATE_MUTABLE_FORMAT,
                           base_usage | D3D12_IMAGE_USAGE_SAMPLED);
   }

   /* 二维数组、6 层且宽高相等：立方兼容。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4,
                      6, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);

      check_committed_shape(&desc, D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, "2D",
                           D3D12_IMAGE_CREATE_CUBE_COMPATIBLE |
                              D3D12_IMAGE_CREATE_MUTABLE_FORMAT,
                           base_usage);
   }

   /* 三维、4 层深度、UAV：2D 数组兼容。R8_UNORM 有颜色附件特性，UAV 纹理
    * 另带颜色附件用途（带矩形的 UAV 清除用它当颜色附件）。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE3D, DXGI_FORMAT_R8_UNORM, 8, 8, 4, 1,
                      1, D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);

      check_committed_shape(&desc, D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, "3D",
                           D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE |
                              D3D12_IMAGE_CREATE_MUTABLE_FORMAT,
                           base_usage | D3D12_IMAGE_USAGE_STORAGE |
                              D3D12_IMAGE_USAGE_COLOR_ATTACHMENT);
   }

   /* 15 级 mip 的二维纹理。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 16384,
                      1, 1, 15, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);

      check_committed_shape(&desc, D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, "2D",
                           D3D12_IMAGE_CREATE_MUTABLE_FORMAT,
                           base_usage | D3D12_IMAGE_USAGE_SAMPLED);
   }

   /* BC1。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_BC1_UNORM, 64, 64, 1,
                      1, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);

      check_committed_shape(&desc, D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, "2D",
                           D3D12_IMAGE_CREATE_MUTABLE_FORMAT,
                           base_usage | D3D12_IMAGE_USAGE_SAMPLED);
   }

   /* 4 采样渲染目标：堆要 RT_DS 类别位，用途位带颜色附件。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                      1, 1, 4, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
      D3D12DDIARG_CREATEHEAP_0001 heap_desc =
         board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
      const struct d3d12_fake_backend_image_call *rec;
      struct d3d12_resource *resource =
         (struct d3d12_resource *)resource_mem;

      prepare();
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
            S_OK);
      rec = image_call(0);
      CHECK(rec != NULL &&
            rec->usage == (base_usage | D3D12_IMAGE_USAGE_COLOR_ATTACHMENT));
      CHECK(rec != NULL && rec->sample_count == 4);
      CHECK(resource->texture.sample_count == 4);
      CHECK(resource->texture.sample_style ==
            D3D12_TEXTURE_SAMPLE_STYLE_STANDARD);
      /* 4 采样、mip 0 不超过 4 MiB：对齐 64 KiB。 */
      CHECK(sink_contains("samples 4"));
      CHECK(sink_contains("alignment=65536"));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }

   /* 4 倍、8×8、R32_UINT、ALLOW_UNORDERED_ACCESS：带存储用途的多重采样纹理
    * 建出，后端收到采样数 4、存储用途与颜色附件用途（格式能作渲染目标，带矩形
    * 的 UAV 清除用它当颜色附件）。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R32_UINT, 8, 8, 1, 1,
                      4, D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc(
         D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
      const struct d3d12_fake_backend_image_call *rec;
      struct d3d12_resource *resource =
         (struct d3d12_resource *)resource_mem;

      prepare();
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
            S_OK);
      rec = image_call(0);
      CHECK(rec != NULL && rec->sample_count == 4);
      CHECK(rec != NULL && (rec->usage & D3D12_IMAGE_USAGE_STORAGE) != 0);
      CHECK(rec != NULL &&
            (rec->usage & D3D12_IMAGE_USAGE_COLOR_ATTACHMENT) != 0);
      CHECK(resource->texture.sample_count == 4);
      CHECK(sink_contains("samples 4"));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }

   /* 格式没有存储图像特性：带存储用途的多重采样纹理拒绝，日志写出格式号与原因
    * （带存储用途的格式查询不报采样数）。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R32_UINT, 8, 8, 1, 1,
                      4, D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc(
         D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);

      prepare();
      d3d12_fake_backend_set_format_features(
         D3D12_FAKE_BACKEND_FORMAT_OPTIMAL & ~0x2ull,
         D3D12_FAKE_BACKEND_FORMAT_LINEAR,
         D3D12_FAKE_BACKEND_FORMAT_BUFFER, 0x1d);
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
            E_INVALIDARG);
      CHECK(sink_contains("has no storage image feature"));
      CHECK(sink_contains("Format=42"));
      CHECK(image_call_count_named("image:create") == 0);
      CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }

   /* 2 采样：缺省的采样数掩码是 1 与 4，没有 2 采样，建立入口拒绝并写出
    * 字段与掩码。v10 的掩码只有 1、4、8、16。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                      1, 1, 2, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
      D3D12DDIARG_CREATEHEAP_0001 heap_desc =
         board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);

      prepare();
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
            E_INVALIDARG);
      CHECK(sink_contains("SampleDesc.Count=2"));
      CHECK(sink_contains("is not in the format's sample-count mask"));
      CHECK(image_call_count_named("image:create") == 0);
      CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }

   /* 8 采样：掩码设成 1、2、4、8、16 时建立入口收下，中心样式的质量档记进
    * 纹理对象。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                      1, 1, 8, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
      D3D12DDIARG_CREATEHEAP_0001 heap_desc =
         board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
      struct d3d12_resource *resource =
         (struct d3d12_resource *)resource_mem;

      desc.SampleDesc.Quality = D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED;
      prepare();
      d3d12_fake_backend_set_format_features(
         D3D12_FAKE_BACKEND_FORMAT_OPTIMAL, D3D12_FAKE_BACKEND_FORMAT_LINEAR,
         D3D12_FAKE_BACKEND_FORMAT_BUFFER, 0x1f);
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
            S_OK);
      CHECK(resource->texture.sample_count == 8);
      CHECK(resource->texture.sample_quality ==
            D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED);
      CHECK(resource->texture.sample_style ==
            D3D12_TEXTURE_SAMPLE_STYLE_CENTERED);
      CHECK(sink_contains("samples 8"));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }

   /* 质量档 1：不在 0、0xFFFFFFFE、0xFFFFFFFF 三个取值里，拒绝并写出原值。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                      1, 1, 4, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
      D3D12DDIARG_CREATEHEAP_0001 heap_desc =
         board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);

      desc.SampleDesc.Quality = 1;
      prepare();
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
            E_INVALIDARG);
      CHECK(sink_contains("SampleDesc.Quality=1"));
      CHECK(sink_contains("is not 0, 0xffffffff (standard) or "
                          "0xfffffffe (centered)"));
      CHECK(image_call_count_named("image:create") == 0);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }

   /* 深度模板：堆要 RT_DS 类别位，用途位带深度模板附件。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_D24_UNORM_S8_UINT, 64,
                      64, 1, 1, 1,
                      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);

      check_committed_shape(&desc, D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, "2D", 0,
                            base_usage |
                               D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT);
   }
}

/* ---- 4. 放置纹理 ---------------------------------------------------------- */

static HRESULT
create_placed(const D3D12DDIARG_CREATERESOURCE_0109 *desc, uint64_t offset,
              uint64_t heap_size, D3D12DDI_HEAP_FLAGS heap_flags)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(heap_flags, heap_size);
   D3D12DDIARG_CREATERESOURCE_0109 placed = *desc;

   prepare();
   if (FAILED(create_heap_only(&heap_desc, heap_mem)))
      return E_FAIL;
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;
   prepare_records();
   return create_heap_and_resource(NULL, &placed, heap_mem, resource_mem);
}

static void
case_placement(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   const struct d3d12_fake_backend_image_call *rec;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;

   /* 偏移 0：地址是堆的地址，后端只调查询与建立。 */
   CHECK(create_placed(&desc, 0, TEST_IMAGE_SIZE,
                       D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(d3d12_resource_offset(resource) == 0);
   CHECK(d3d12_resource_address(resource) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(strcmp(d3d12_fake_backend_step(0), "image:query") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "image:create") == 0);
   rec = image_call(1);
   CHECK(rec != NULL && rec->offset == 0);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(strcmp(d3d12_fake_backend_step(0), "image:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);

   /* 偏移 65536：恰好到堆尾（偏移加大小等于堆的大小）。 */
   CHECK(create_placed(&desc, 65536, 131072,
                       D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(d3d12_resource_offset(resource) == 65536);
   CHECK(d3d12_resource_address(resource) ==
         (UINT64)TEST_GPU_ADDRESS + 65536);
   rec = image_call(1);
   CHECK(rec != NULL && rec->offset == 65536);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 偏移 65535：不对齐（256×256 的 mip 0 超过小资源门槛，按 64 KiB）。 */
   CHECK(create_placed(&desc, 65535, 131072,
                       D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == E_INVALIDARG);
   CHECK(sink_contains("texture placement rejected: "
                       "ReuseBufferGPUVA.BaseAddress.UMD.Offset=65535 "
                       "(is not aligned to the texture allocation alignment)"));
   CHECK(image_call_count_named("image:create") == 0);
   destroy_heap_and_resource(heap_mem, NULL);

   /* 偏移 131072：越过堆尾。 */
   CHECK(create_placed(&desc, 131072, 131072,
                       D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == E_INVALIDARG);
   CHECK(sink_contains("offset plus size exceeds the heap"));
   CHECK(image_call_count_named("image:create") == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   destroy_heap_and_resource(heap_mem, NULL);

   /* 堆只有 BUFFERS：放不得普通纹理。 */
   CHECK(create_placed(&desc, 0, TEST_IMAGE_SIZE,
                       D3D12DDI_HEAP_FLAG_BUFFERS) == E_INVALIDARG);
   CHECK(sink_contains("heap Flags=4 (does not have "
                       "D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES)"));
   CHECK(image_call_count_named("image:create") == 0);
   destroy_heap_and_resource(heap_mem, NULL);

   /* 渲染目标纹理放到 NON_RT_DS 的堆：写出缺 RT_DS 类别位。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   CHECK(create_placed(&desc, 0, TEST_IMAGE_SIZE,
                       D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == E_INVALIDARG);
   CHECK(sink_contains("heap Flags=2 (does not have "
                       "D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES)"));
   CHECK(image_call_count_named("image:create") == 0);
   destroy_heap_and_resource(heap_mem, NULL);

   /* 堆层级 2 的混放：同一个堆带 BUFFERS 与普通纹理的类别位时，普通纹理仍然
    * 放置；三类位齐全的堆两种纹理都放得下，只看需要的那一位。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   CHECK(create_placed(&desc, 0, TEST_IMAGE_SIZE,
                       (D3D12DDI_HEAP_FLAGS)(
                          D3D12DDI_HEAP_FLAG_BUFFERS |
                          D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES)) == S_OK);
   CHECK(d3d12_resource_offset(resource) == 0);
   CHECK(image_call_count_named("image:create") == 1);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   CHECK(create_placed(&desc, 0, TEST_IMAGE_SIZE,
                       (D3D12DDI_HEAP_FLAGS)(
                          D3D12DDI_HEAP_FLAG_BUFFERS |
                          D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES |
                          D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES)) == S_OK);
   CHECK(image_call_count_named("image:create") == 1);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
}

/* ---- 别名与 AFBC 头部区间用的后端 ----------------------------------------- */

/* 按布局类别掩码交回不同大小的查询。大小故意取三种掩码互不相同且都是放置对齐
 * 的倍数，用于核对分配信息在几种掩码里取最大；数值不代表某一类布局的真实大小
 * （那是 PanVK 的回答，由 image-interop 的用例核对）。 */
#define TEST_ALIAS_SIZE_ALL 131072ull
#define TEST_ALIAS_SIZE_NO_AFBC 196608ull
#define TEST_ALIAS_SIZE_LINEAR 65536ull

static unsigned masked_query_masks[8];
static int masked_query_count;

static uint64_t
masked_query_size(unsigned layout_mask)
{
   if (layout_mask == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC)
      return TEST_ALIAS_SIZE_NO_AFBC;
   if (layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY)
      return TEST_ALIAS_SIZE_LINEAR;
   return TEST_ALIAS_SIZE_ALL;
}

/* 与掩码一致的布局类别：全允许按 AFBC，去 AFBC 按 u-interleaved，仅线性按
 * 线性。建立入口收下后记进纹理对象，头部区间的用例用它区分有无 AFBC。 */
static uint32_t
masked_query_layout(unsigned layout_mask)
{
   if (layout_mask & D3D12_IMAGE_LAYOUT_AFBC)
      return D3D12_IMAGE_LAYOUT_AFBC;
   if (layout_mask & D3D12_IMAGE_LAYOUT_U_INTERLEAVED)
      return D3D12_IMAGE_LAYOUT_U_INTERLEAVED;
   return D3D12_IMAGE_LAYOUT_LINEAR;
}

static HRESULT
masked_image_query(struct d3d12_device *dev,
                   const struct d3d12_image_params *params,
                   struct d3d12_texture_info *out_info)
{
   (void)dev;

   if (params == NULL || out_info == NULL)
      return E_FAIL;
   if (masked_query_count < (int)(sizeof(masked_query_masks) /
                                  sizeof(masked_query_masks[0])))
      masked_query_masks[masked_query_count++] = params->layout_mask;

   *out_info = (struct d3d12_texture_info){
      .size = masked_query_size(params->layout_mask),
      .alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      .layout = masked_query_layout(params->layout_mask),
      .plane_count = D3D12_FAKE_BACKEND_IMAGE_PLANES,
   };
   return S_OK;
}

/* 头部区间用例的后端：按 mip 与层交回不同的子资源偏移，头部区间从子资源起点
 * 开始，字节数由用例指定。test_afbc_header_shift 非 0 时把头部起点挪开，
 * test_afbc_header_size 为 0 时交回没有头部，test_afbc_header_fail 为真时查询
 * 失败。test_afbc_default_subresource 为真时改用假后端的缺省偏移，大小与片距
 * 可由另外两个变量覆盖，供三维 Z 片用例组织边界。 */
static uint64_t test_afbc_header_size;
static uint64_t test_afbc_header_shift;
static int test_afbc_header_fail;
static int header_range_call_count;
static bool test_afbc_default_subresource;
static uint64_t test_afbc_subresource_size;
static uint64_t test_afbc_depth_pitch;

static HRESULT
header_range_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                         unsigned mip, unsigned layer,
                         struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   header_range_call_count++;
   if (image == NULL || out_info == NULL || test_afbc_header_fail)
      return E_FAIL;

   memset(out_info, 0, sizeof(*out_info));
   out_info->offset = test_afbc_default_subresource
                         ? D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET
                         : 8192 + (uint64_t)mip * 65536 +
                              (uint64_t)layer * 131072;
   out_info->size = test_afbc_subresource_size != 0
                       ? test_afbc_subresource_size
                       : (test_afbc_default_subresource
                             ? D3D12_FAKE_BACKEND_IMAGE_SUB_SIZE
                             : 65536);
   out_info->row_pitch = 128;
   out_info->depth_pitch = test_afbc_depth_pitch != 0
                              ? test_afbc_depth_pitch
                              : (test_afbc_default_subresource
                                    ? D3D12_FAKE_BACKEND_IMAGE_SUB_DEPTH_PITCH
                                    : 65536);
   out_info->array_pitch = 131072;
   if (test_afbc_header_size != 0) {
      out_info->afbc_header_offset =
         out_info->offset + test_afbc_header_shift;
      out_info->afbc_header_size = test_afbc_header_size;
   }
   (void)plane;
   return S_OK;
}

/* ---- 4b. 别名与按掩码取最大 ------------------------------------------------- */

/* 四种组合的布局类别与大小：提交与放置、带与不带 RT。提交纹理三类全允许；
 * 放置的无 RT 纹理去掉 AFBC，带 RT 的纹理三类全允许；大小按各自的查询结果
 * 取整后记进对象。 */
static void
case_alias_shape(void)
{
   static const struct {
      bool committed;
      D3D12DDI_RESOURCE_FLAGS_0003 flags;
      D3D12DDI_HEAP_FLAGS heap_flags;
      uint64_t query_size;
      unsigned layout_mask;
      uint32_t layout;
   } cases[] = {
      { true, D3D12DDI_RESOURCE_FLAG_0003_NONE,
        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_ALIAS_SIZE_ALL,
        D3D12_IMAGE_LAYOUT_MASK_ALL, D3D12_IMAGE_LAYOUT_AFBC },
      { true, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_ALIAS_SIZE_NO_AFBC,
        D3D12_IMAGE_LAYOUT_MASK_ALL, D3D12_IMAGE_LAYOUT_AFBC },
      { false, D3D12DDI_RESOURCE_FLAG_0003_NONE,
        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_ALIAS_SIZE_LINEAR,
        D3D12_IMAGE_LAYOUT_MASK_NO_AFBC, D3D12_IMAGE_LAYOUT_U_INTERLEAVED },
      { false, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_ALIAS_SIZE_ALL,
        D3D12_IMAGE_LAYOUT_MASK_ALL, D3D12_IMAGE_LAYOUT_AFBC },
   };
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_image_call *rec;
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc =
         board_heap_desc(cases[i].heap_flags, 262144);
      D3D12DDIARG_CREATERESOURCE_0109 desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                      1, 1, 1, cases[i].flags);

      prepare();
      if (!cases[i].committed)
         CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
      else
         prepare_records();
      d3d12_fake_backend_set_image_query_result(
         cases[i].query_size, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
         cases[i].layout, D3D12_FAKE_BACKEND_IMAGE_PLANES);
      desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
      if (cases[i].committed)
         CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                        resource_mem) == S_OK);
      else
         CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem) ==
               S_OK);
      CHECK(resource->size == cases[i].query_size);
      CHECK(resource->texture.layout == cases[i].layout);
      rec = last_image_call_named("image:query");
      CHECK(rec != NULL && rec->layout_mask == cases[i].layout_mask);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }
}

/* 同一堆上的别名：两张普通纹理落在同一偏移，纹理与缓冲落在同一偏移。三项
 * 放置校验都只看本资源，不核对别的资源占过的范围，因此四种组合都建出；GPU
 * 地址相同。使用次序由应用负责。 */
static void
case_alias_overlap(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(
         (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_BUFFERS |
                               D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES),
         131072);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1,
                   1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 buffer = buffer_desc();
   struct d3d12_resource *resource_a = (struct d3d12_resource *)resource_mem;
   struct d3d12_resource *resource_b = (struct d3d12_resource *)resource_mem2;

   /* 两张纹理：同一偏移 0，两个图像各自建出，地址相同。 */
   prepare();
   CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem) == S_OK);
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem2) == S_OK);
   CHECK(d3d12_resource_is_created(resource_a));
   CHECK(d3d12_resource_is_created(resource_b));
   CHECK(d3d12_resource_offset(resource_a) == 0);
   CHECK(d3d12_resource_offset(resource_b) == 0);
   CHECK(d3d12_resource_address(resource_a) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(d3d12_resource_address(resource_b) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(image_call_count_named("image:create") == 2);
   destroy_heap_and_resource(NULL, resource_mem);
   destroy_heap_and_resource(NULL, resource_mem2);
   CHECK(image_call_count_named("image:destroy") == 2);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   CHECK(memory_zero(resource_mem2, sizeof(resource_mem2)));
   destroy_heap_and_resource(heap_mem, NULL);
   check_allocations_balanced();

   /* 纹理与缓冲：同一偏移 0 先建缓冲再建纹理，两者都在。 */
   prepare();
   CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
   buffer.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
   CHECK(create_heap_and_resource(NULL, &buffer, heap_mem, resource_mem2) ==
         S_OK);
   CHECK(d3d12_resource_is_created(resource_b));
   CHECK(d3d12_resource_address(resource_b) == (UINT64)TEST_GPU_ADDRESS);
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem) == S_OK);
   CHECK(d3d12_resource_is_created(resource_a));
   CHECK(d3d12_resource_address(resource_a) == (UINT64)TEST_GPU_ADDRESS);
   destroy_heap_and_resource(NULL, resource_mem);
   destroy_heap_and_resource(NULL, resource_mem2);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   CHECK(memory_zero(resource_mem2, sizeof(resource_mem2)));
   destroy_heap_and_resource(heap_mem, NULL);
   check_allocations_balanced();
}

/* ---- 5. 失败注入 ---------------------------------------------------------- */

/* 只让查询失败的后端副本：其余各项照假后端。 */
static HRESULT
failing_image_query(struct d3d12_device *dev,
                    const struct d3d12_image_params *params,
                    struct d3d12_texture_info *out_info)
{
   (void)dev;
   (void)params;
   (void)out_info;
   return E_FAIL;
}

static struct d3d12_device_backend failing_backend;

static void
case_failures(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);

   /* 描述校验失败：Width 0，回 E_INVALIDARG，一个后端调用也没有。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 1,
                       1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   prepare();
   CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
   prepare_records();
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("texture desc rejected: ResourceType=3, Width=0"));
   CHECK(d3d12_fake_backend_image_call_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   destroy_heap_and_resource(heap_mem, NULL);

   /* 可转换格式表不合格（元素 2 字节对资源格式的元素 4 字节）：描述核对处拒绝，
    * 一个后端调用也没有。 */
   {
      static const DXGI_FORMAT r16_uint[] = {DXGI_FORMAT_R16_UINT};

      desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                          256, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
      desc.pCastableFormats = r16_uint;
      desc.NumCastableFormats = 1;
   }
   prepare();
   CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
   prepare_records();
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreateHeapAndResource: castable format list "
                       "rejected: pCastableFormats[0]="));
   CHECK(sink_contains("has an element size that differs from the resource "
                       "format's element size"));
   CHECK(d3d12_fake_backend_image_call_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   destroy_heap_and_resource(heap_mem, NULL);

   /* 后端查询失败：回它的 HRESULT，没有建图像，私有内存为零值。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                       256, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   failing_backend = *d3d12_fake_backend_table();
   failing_backend.image_query = failing_image_query;
   dev_mem.backend = &failing_backend;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_FAIL);
   CHECK(sink_contains("querying a texture in heap"));
   CHECK(sink_contains("HRESULT 0x80004005"));
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   CHECK(strcmp(d3d12_fake_backend_step(0), "memory:import") == 0);
   check_allocations_balanced();
   dev_mem.backend = d3d12_fake_backend_table();

   /* 后端建图像失败：提交纹理的建图像失败由入口拆掉刚建的堆。共享计划的
    * 查询在堆建出之前先走。 */
   prepare();
   d3d12_fake_backend_fail_image_create(E_OUTOFMEMORY);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_OUTOFMEMORY);
   CHECK(strcmp(d3d12_fake_backend_step(0), "image:query") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:import") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(2), "image:query") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(3), "image:create") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(4), "memory:free") == 0);
   CHECK(sink_contains("creating a texture in heap"));
   CHECK(sink_contains("failed (HRESULT 0x8007000e, image is NULL)"));
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();

   /* 拆除入口在没建出与已拆掉的对象上都不动作。 */
   prepare_records();
   d3d12_texture_destroy(&dev_mem,
                         (struct d3d12_resource *)resource_mem);
   CHECK(d3d12_fake_backend_image_call_count() == 0);
}

/* ---- 6. 驻留与逐出 -------------------------------------------------------- */

static D3D12DDIARG_MAKERESIDENT_0001
make_resident_desc(D3D12DDI_HRTPAGINGQUEUE *queue,
                   const D3D12DDI_HANDLE_AND_TYPE *objects, UINT count,
                   UINT64 *fence)
{
   D3D12DDIARG_MAKERESIDENT_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.NumAdapters = 1;
   desc.pRTPagingQueue = queue;
   desc.NumObjects = count;
   desc.pObjects = objects;
   desc.Flags.Value = 0;
   desc.pPagingFenceValue = fence;
   return desc;
}

static void
case_residency(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDI_HANDLE_AND_TYPE object;
   D3D12DDI_HRTPAGINGQUEUE queue;
   D3D12DDIARG_MAKERESIDENT_0001 resident;
   D3D12DDIARG_EVICT evict;
   UINT64 fence = 0;
   HRESULT hr;
   int i;

   CHECK(create_placed(&desc, 0, TEST_IMAGE_SIZE,
                       D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);

   memset(&object, 0, sizeof(object));
   object.Handle = resource_mem;
   object.Type = D3D12DDI_HT_0012_RESOURCE;
   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)0x60112233u;
   resident = make_resident_desc(&queue, &object, 1, &fence);
   hr = core_table.pfnMakeResident(make_device(), &resident);
   CHECK(hr == S_OK);
   CHECK(!sink_contains("has not been created"));
   i = d3d12_fake_rt_residency_count(&rt);
   CHECK(i > 0);
   CHECK(d3d12_fake_rt_residency(&rt, i - 1) != NULL);
   CHECK(d3d12_fake_rt_residency(&rt, i - 1)->name != NULL);
   CHECK(strcmp(d3d12_fake_rt_residency(&rt, i - 1)->name,
                "pfnMakeResidentCb") == 0);
   CHECK(d3d12_fake_rt_residency(&rt, i - 1)->num_allocations == 1);
   CHECK(d3d12_fake_rt_residency(&rt, i - 1)->allocations[0] ==
         (D3DKMT_HANDLE)TEST_HALLOCATION);

   memset(&evict, 0, sizeof(evict));
   evict.NumObjects = 1;
   evict.pObjects = &object;
   evict.Flags.Value = 0;
   CHECK(core_table.pfnEvict(make_device(), &evict) == S_OK);
   i = d3d12_fake_rt_residency_count(&rt);
   CHECK(strcmp(d3d12_fake_rt_residency(&rt, i - 1)->name,
                "pfnEvictCb") == 0);

   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
}

/* ---- 6b. CPU 可见堆与行主序描述 ------------------------------------------- */

/* CPU 可见堆（WRITE_BACK 与 WRITE_COMBINE）上的纹理只允许线性布局：提交纹理
 * 按线性建，查询与建立收到的布局类别掩码是仅线性，对象记线性。 */
static void
case_cpu_visible(void)
{
   static const D3D12DDI_CPU_PAGE_PROPERTY properties[] = {
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
   };
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_image_call *rec;
   unsigned i;

   for (i = 0; i < sizeof(properties) / sizeof(properties[0]); i++) {
      heap_desc =
         board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
      heap_desc.CPUPageProperty = properties[i];
      prepare();
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                     resource_mem) == S_OK);
      /* 共享计划与纹理建立各查一次。 */
      CHECK(image_call_count_named("image:query") == 2);
      CHECK(image_call_count_named("image:create") == 1);
      rec = last_image_call_named("image:query");
      CHECK(rec != NULL &&
            rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
      rec = last_image_call_named("image:create");
      CHECK(rec != NULL &&
            rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
      CHECK(sink_contains("layout linear"));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }
}

/* CPU 可见堆上的深度模板纹理：线性布局无法创建这一类图像，按 E_NOTIMPL 拒绝；
 * 拒绝在纹理入口自己的查询之前。共享计划对建立入口会拒绝的描述不做查询（深度
 * 模板纹理在普通堆上按布局类别 4 共享，要先查一次），因此后端一次都没有被查询。
 * 提交路径的堆由入口按相反次序拆掉。 */
static void
case_cpu_visible_depth_stencil(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_D24_UNORM_S8_UINT, 64,
                   64, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);

   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_NOTIMPL);
   CHECK(d3d12_fake_backend_image_call_count() == 0);
   CHECK(sink_contains("CPUPageProperty=2"));
   CHECK(sink_contains("the D3D12 runtime does not create depth-stencil "
                       "textures in a CPU-mappable heap"));
   CHECK(sink_contains("return E_NOTIMPL (0x80000001)"));
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();
}

/* 开发板上 tex_msaa 的四个描述（开发板实测）：256×256 的 R8G8B8A8_UNORM
 * （格式 28）、Flags=0x11（RENDER_TARGET 与 SHADER_RESOURCE）、质量档 0，采样数
 * 2、4、8、16；v10 的格式能力回答 1、4、8、16 采样（掩码 0x1d）。4、8、16 采样的
 * 分配信息查询要成功（仅线性掩码的查询失败——线性图像只有 1 采样——只说明不能
 * 放进 CPU 可见堆，跳过），照查询的大小建提交纹理要成功；2 采样的查询与建立仍拒绝。可映射堆上的多重采样纹理按 E_NOTIMPL
 * 拒绝，不调后端。分配信息的三个辅助函数在第 7 组定义，声明在本文件前部（第 2
 * 组的默认堆用例先用到它们）。 */
static void
case_msaa_board(void)
{
   static const unsigned counts[] = { 4, 8, 16 };
   static const unsigned restrictions[] = { 0, 65536, 4194304 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_image_call *rec;
   unsigned i, j;

   for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
      desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM,
                          256, 256, 1, 1, counts[i],
                          (D3D12DDI_RESOURCE_FLAGS_0003)0x11);

      /* 分配信息：mip 0 是 256 KiB，限制 65536 时 64 KiB 对齐，其余 4 MiB；
       * 假后端交回 64 KiB，按对齐取整。查两次：三类全允许成功，仅线性失败
       * （与 PanVK 一样，线性图像只有 1 采样），失败只说明不能放进 CPU 可见
       * 堆，跳过它，不写 UINT64_MAX。 */
      for (j = 0; j < sizeof(restrictions) / sizeof(restrictions[0]); j++) {
         unsigned alignment = restrictions[j] == D3D12_LAYOUT_ALIGNMENT_DEFAULT
                                 ? D3D12_LAYOUT_ALIGNMENT_DEFAULT
                                 : D3D12_LAYOUT_ALIGNMENT_MSAA;

         prepare();
         d3d12_fake_backend_set_format_features(
            D3D12_FAKE_BACKEND_FORMAT_OPTIMAL, D3D12_FAKE_BACKEND_FORMAT_LINEAR,
            D3D12_FAKE_BACKEND_FORMAT_BUFFER, 0x1d);
         query_allocation_info(&desc, restrictions[j], &info);
         check_texture_allocation_info(
            &info,
            alignment == D3D12_LAYOUT_ALIGNMENT_DEFAULT ? TEST_IMAGE_SIZE
                                                        : alignment,
            alignment, D3D12DDI_TL_UNDEFINED);
         CHECK(d3d12_fake_backend_image_call_count() == 2);
         rec = image_call(0);
         CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL &&
               rec->sample_count == counts[i]);
         rec = image_call(1);
         CHECK(rec != NULL &&
               rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
         CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));
         CHECK(!sink_contains("querying a texture with layout mask"));
      }

      /* 照分配信息的大小建提交纹理（运行时的做法）：堆描述取开发板上提交
       * 纹理的形状（MemoryPool=0、CPUPageProperty=0）。 */
      prepare();
      d3d12_fake_backend_set_format_features(
         D3D12_FAKE_BACKEND_FORMAT_OPTIMAL, D3D12_FAKE_BACKEND_FORMAT_LINEAR,
         D3D12_FAKE_BACKEND_FORMAT_BUFFER, 0x1d);
      query_allocation_info(&desc, 65536, &info);
      CHECK(info.ResourceDataSize == TEST_IMAGE_SIZE);
      heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,
                                  info.ResourceDataSize);
      heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                     resource_mem) == S_OK);
      CHECK(resource->texture.sample_count == counts[i]);
      rec = last_image_call_named("image:create");
      CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL &&
            rec->sample_count == counts[i]);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();

      /* 可映射堆（WRITE_BACK 与 WRITE_COMBINE）：线性图像只有 1 采样，按
       * E_NOTIMPL 拒绝。共享计划对建立入口会拒绝的描述不做查询，堆仍建出，
       * 纹理入口再拒绝，图像后端一次都没有被调用。 */
      for (j = 0; j < 2; j++) {
         heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,
                                     TEST_IMAGE_SIZE);
         heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
         heap_desc.CPUPageProperty =
            j == 0 ? D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK
                   : D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
         prepare();
         d3d12_fake_backend_set_format_features(
            D3D12_FAKE_BACKEND_FORMAT_OPTIMAL, D3D12_FAKE_BACKEND_FORMAT_LINEAR,
            D3D12_FAKE_BACKEND_FORMAT_BUFFER, 0x1d);
         CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                        resource_mem) == E_NOTIMPL);
         CHECK(d3d12_fake_backend_image_call_count() == 0);
         CHECK(sink_contains("is multisampled: a CPU-mappable heap holds "
                             "linear textures only"));
         CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
         check_allocations_balanced();
      }
   }

   /* 2 采样：v10 没有这一档，分配信息写 UINT64_MAX，建立回 E_INVALIDARG（开发
    * 板实测 create_hr=0x80070057）。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                       256, 1, 1, 2, (D3D12DDI_RESOURCE_FLAGS_0003)0x11);
   prepare();
   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL, D3D12_FAKE_BACKEND_FORMAT_LINEAR,
      D3D12_FAKE_BACKEND_FORMAT_BUFFER, 0x1d);
   query_allocation_info(&desc, 65536, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("SampleDesc.Count=2"));
   heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,
                               TEST_IMAGE_SIZE);
   prepare();
   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL, D3D12_FAKE_BACKEND_FORMAT_LINEAR,
      D3D12_FAKE_BACKEND_FORMAT_BUFFER, 0x1d);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   /* 描述校验在纹理入口拒掉它：共享计划的查询已先走一步。 */
   CHECK(d3d12_fake_backend_image_call_count() == 1);
   check_allocations_balanced();
}

/* 开发板上 tex_cpu 的纹理（开发板实测）：PanVK 对 256×256 R8G8B8A8_UNORM 的三种
 * 掩码交回的大小——三类全允许选 AFBC、327680 字节；去 AFBC 选 u-interleaved、
 * 262144 字节；仅线性 262144 字节，行距 1024、片距 262144、偏移 0。 */
#define TEST_CPU_AFBC_SIZE 327680ull
#define TEST_CPU_LINEAR_SIZE 262144ull
#define TEST_CPU_ROW_PITCH 1024ull

static HRESULT
board_cpu_image_query(struct d3d12_device *dev,
                      const struct d3d12_image_params *params,
                      struct d3d12_texture_info *out_info)
{
   (void)dev;
   *out_info = (struct d3d12_texture_info){
      .size = params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL
                 ? TEST_CPU_AFBC_SIZE
                 : TEST_CPU_LINEAR_SIZE,
      .alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      .layout = params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL
                   ? D3D12_IMAGE_LAYOUT_AFBC
                : params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC
                   ? D3D12_IMAGE_LAYOUT_U_INTERLEAVED
                   : D3D12_IMAGE_LAYOUT_LINEAR,
      .plane_count = 1,
   };
   return S_OK;
}

static HRESULT
board_cpu_image_subresource(struct d3d12_device *dev, void *image,
                            unsigned plane, unsigned mip_level,
                            unsigned array_layer,
                            struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   (void)plane;
   (void)mip_level;
   (void)array_layer;
   if (image == NULL)
      return E_FAIL;
   *out_info = (struct d3d12_texture_subresource_info){
      .offset = 0,
      .size = TEST_CPU_LINEAR_SIZE,
      .row_pitch = TEST_CPU_ROW_PITCH,
      .depth_pitch = TEST_CPU_LINEAR_SIZE,
      .array_pitch = TEST_CPU_LINEAR_SIZE,
   };
   return S_OK;
}

/* 开发板上 tex_cpu 的一份描述与两种堆（开发板实测）：自定义堆 MemoryPool=0
 * （L0）、CPUPageProperty 2（WRITE_BACK）与 1（WRITE_COMBINE）、ByteSize=327680、
 * Flags=0x2e；纹理 256×256 R8G8B8A8_UNORM、Flags=0x10、Layout=UNDEFINED，放在
 * 偏移 0；运行时查询分配信息时 AlignmentRestriction=65536。
 *
 * 核对查询与放置一致：分配信息的 Layout 是 ROW_MAJOR（运行时照它做 CPU 读写），
 * 大小 327680 不小于放置时的 262144；放置按线性建，已建资源的分配信息与描述版
 * 查询回答同一个 Layout；子资源信息的行距 1024 是一行的字节数，按行主序图案
 * 加偏移与行距算出的地址正是线性布局的地址。再照运行时的做法经映射写入递增
 * 图样、按同一套参数读回逐字节比对，并核对详细开关打开时的诊断行。 */
static void
case_cpu_board(void)
{
   static const D3D12DDI_CPU_PAGE_PROPERTY pages[] = {
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
   };
   static struct d3d12_device_backend board_backend;
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info, existing;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_SUBRESOURCE_INFO sub;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HHEAP hHeap;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   char old_verbose[1024];
   DWORD n_verbose;
   int had_verbose;
   unsigned p;

   board_backend = *d3d12_fake_backend_table();
   board_backend.image_query = board_cpu_image_query;
   board_backend.image_subresource = board_cpu_image_subresource;
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;

   /* 分配信息：三种掩码各查一次，取最大的 327680（AFBC），布局 ROW_MAJOR。 */
   prepare();
   dev_mem.backend = &board_backend;
   query_allocation_info(&desc, 65536, &info);
   check_texture_allocation_info(&info, TEST_CPU_AFBC_SIZE, 65536,
                                 D3D12DDI_TL_ROW_MAJOR);

   n_verbose = GetEnvironmentVariableA("RK_D3D12_VERBOSE", old_verbose,
                                       sizeof(old_verbose));
   had_verbose = n_verbose > 0 && n_verbose < sizeof(old_verbose);

   for (p = 0; p < sizeof(pages) / sizeof(pages[0]); p++) {
      unsigned char *map = NULL;
      uint64_t r, c, bad = 0;

      heap_desc = board_heap_desc((D3D12DDI_HEAP_FLAGS)0x2e,
                                  info.ResourceDataSize);
      heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
      heap_desc.CPUPageProperty = pages[p];
      prepare();
      d3d12_fake_backend_set_writable_mapping(1);
      CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
      CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem) ==
            S_OK);

      /* 放置：线性、262144 字节，不超过分配信息的大小。 */
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
      CHECK(d3d12_resource_size(resource) == TEST_CPU_LINEAR_SIZE);
      CHECK(d3d12_resource_size(resource) <= info.ResourceDataSize);
      CHECK(sink_contains("layout linear"));

      /* 已建资源的分配信息与描述版查询同一个 Layout。 */
      memset(&existing, 0xa5, sizeof(existing));
      core_table.pfnCheckExistingResourceAllocationInfo(make_device(),
                                                       hResource, &existing);
      CHECK(existing.Layout == info.Layout);
      CHECK(existing.Layout == D3D12DDI_TL_ROW_MAJOR);
      CHECK(existing.ResourceDataSize == TEST_CPU_LINEAR_SIZE);

      /* 子资源信息：行距是一行的字节数，256 行正好是放置的大小。 */
      memset(&sub, 0xa5, sizeof(sub));
      core_table.pfnCheckSubresourceInfo(make_device(), hResource, 0, &sub);
      CHECK(sub.Offset == 0);
      CHECK(sub.RowStride == 256 * 4);
      CHECK(sub.DepthStride == TEST_CPU_LINEAR_SIZE);
      CHECK(sub.RowStride * 256 == d3d12_resource_size(resource));
      CHECK(sub.RowBytePreSwizzleOffset == 0 &&
            sub.ColumnPreSwizzleOffset == 0 && sub.DepthPreSwizzleOffset == 0);

      /* 照运行时的做法：映射堆，按偏移与行距逐行写入探针的图样
       * （(行 × 1024 + 列) & 0xff），再按同一套参数读回比对。 */
      CHECK(core_table.pfnMapHeap(make_device(), hHeap, (void **)&map) == S_OK);
      CHECK(map != NULL);
      if (map != NULL) {
         for (r = 0; r < 256; r++)
            for (c = 0; c < sub.RowStride; c++)
               map[resource->offset + sub.Offset + r * sub.RowStride + c] =
                  (unsigned char)((r * sub.RowStride + c) & 0xff);
         for (r = 0; r < 256; r++)
            for (c = 0; c < sub.RowStride; c++)
               bad += map[resource->offset + sub.Offset + r * sub.RowStride +
                          c] != (unsigned char)((r * sub.RowStride + c) & 0xff);
         CHECK(bad == 0);

         /* 诊断：详细开关打开时，子资源信息另写一行驱动一侧看到的内容。图样
          * 里每 256 个字节有 1 个 0，262144 字节中非零 261120 个。 */
         CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
         d3d12_log_reset_for_test();
         sink_reset();
         core_table.pfnCheckSubresourceInfo(make_device(), hResource, 0, &sub);
         CHECK(sink_contains("pfnCheckSubresourceInfo: CPU view of texture"));
         CHECK(sink_contains("CPU view of texture"));
         CHECK(sink_contains("Subresource=0 (plane=0, mip=0, layer=0): heap "
                             "CPU pointer"));
         CHECK(sink_contains("+ texture offset 0 + subresource offset 0"));
         CHECK(sink_contains("row stride 1024, depth stride 262144, 262144 "
                             "bytes scanned, 261120 "
                             "nonzero; row 0: [00 01 02 03 04 05 06 07], row 1: "
                             "[00 01 02 03 04 05 06 07], row 255: [00 01 02 03 "
                             "04 05 06 07]"));
         CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                       had_verbose ? old_verbose : NULL) != 0);
         d3d12_log_reset_for_test();
         core_table.pfnUnmapHeap(make_device(), hHeap);
      }

      destroy_heap_and_resource(heap_mem, resource_mem);
      d3d12_fake_backend_set_writable_mapping(0);
      check_allocations_balanced();
   }
   dev_mem.backend = d3d12_fake_backend_table();
}

/* 多子资源纹理的线性布局，按 PanVK 线性图像的排法（行距按 64 字节取整，各级
 * mip 依次排列、每级起点按 64 字节取整，层距是全部 mip 的总字节按 64 字节取
 * 整，三维的一级 mip 含全部片、片距是行距乘行数）。只用于 R8G8B8A8_UNORM（4
 * 字节一个元素）。 */
static const D3D12DDIARG_CREATERESOURCE_0109 *shape_desc;

static void
shape_mip_extent(const D3D12DDIARG_CREATERESOURCE_0109 *desc, unsigned mip,
                 uint64_t *w, uint64_t *h, uint64_t *d)
{
   *w = desc->Width >> mip;
   *h = desc->ResourceType == D3D12DDI_RT_TEXTURE1D
           ? 1
           : (uint64_t)(desc->Height >> mip);
   *d = desc->ResourceType == D3D12DDI_RT_TEXTURE3D
           ? (uint64_t)(desc->DepthOrArraySize >> mip)
           : 1;
   if (*w == 0)
      *w = 1;
   if (*h == 0)
      *h = 1;
   if (*d == 0)
      *d = 1;
}

static void
shape_subresource(const D3D12DDIARG_CREATERESOURCE_0109 *desc, unsigned mip,
                  unsigned layer, struct d3d12_texture_subresource_info *out)
{
   uint64_t w, h, d, array_stride = 0;
   unsigned m;

   memset(out, 0, sizeof(*out));
   for (m = 0; m < desc->MipLevels; m++) {
      uint64_t row, size;

      shape_mip_extent(desc, m, &w, &h, &d);
      row = (w * 4 + 63) / 64 * 64;
      size = row * h * d;
      if (m == mip) {
         out->offset = array_stride;
         out->row_pitch = row;
         out->depth_pitch = row * h;
         out->size = size;
      }
      array_stride = (array_stride + size + 63) / 64 * 64;
   }
   out->array_pitch = array_stride;
   out->offset += (uint64_t)layer * array_stride;
}

static uint64_t
shape_image_size(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   struct d3d12_texture_subresource_info sub;
   unsigned layers = desc->ResourceType == D3D12DDI_RT_TEXTURE3D
                        ? 1
                        : desc->DepthOrArraySize;

   shape_subresource(desc, 0, 0, &sub);
   return sub.array_pitch * layers;
}

static HRESULT
shape_image_query(struct d3d12_device *dev,
                  const struct d3d12_image_params *params,
                  struct d3d12_texture_info *out_info)
{
   (void)dev;
   *out_info = (struct d3d12_texture_info){
      .size = shape_image_size(shape_desc),
      .alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      .layout = params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY
                   ? D3D12_IMAGE_LAYOUT_LINEAR
                   : D3D12_IMAGE_LAYOUT_U_INTERLEAVED,
      .plane_count = 1,
   };
   return S_OK;
}

static HRESULT
shape_image_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                        unsigned mip_level, unsigned array_layer,
                        struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   if (image == NULL || plane != 0)
      return E_FAIL;
   shape_subresource(shape_desc, mip_level, array_layer, out_info);
   return S_OK;
}

/* 一个子资源一个元素的图样：按列、行、片与子资源编号区分（与探针
 * tex_cpu_shapes 同一取法）。 */
static unsigned char
shape_byte(unsigned s, uint64_t z, uint64_t r, uint64_t c)
{
   return (unsigned char)((c + r * 3 + z * 29 + s * 91) & 0xff);
}

/* 探针 tex_cpu_shapes 的四种形状（二维 64×64 3 级 mip、二维 64×64 2 层、三维
 * 32×32×8、一维 256，R8G8B8A8_UNORM、Flags=0x10），放在开发板 tex_cpu 的两种
 * 堆上（自定义 L0、CPUPageProperty 2 与 1、Flags=0x2e，开发板实测）。核对：
 *   - 描述版与已建资源版的分配信息都写 ROW_MAJOR，交错转换为 0；
 *   - 每个子资源的子资源信息交出线性布局的偏移、行距与片距，交错前偏移为 0；
 *   - 照运行时按行主序图案换算的地址（映射指针 + 偏移 + 片 × 片距 + 行 × 行距
 *     + 列）把每个子资源都写完，再逐个读回，逐字节一致：子资源之间不重叠、
 *     都在资源的大小之内；
 *   - 详细开关打开时 CPU view 一行写出子资源号、mip、层、偏移与片距。 */
static void
case_cpu_shapes(void)
{
   static const D3D12DDI_CPU_PAGE_PROPERTY pages[] = {
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
      D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
   };
   static const struct {
      D3D12DDI_RESOURCE_TYPE type;
      unsigned width, height, depth, mips;
      unsigned subresources;
   } shapes[] = {
      { D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 3, 3 },
      { D3D12DDI_RT_TEXTURE2D, 64, 64, 2, 1, 2 },
      { D3D12DDI_RT_TEXTURE3D, 32, 32, 8, 1, 1 },
      { D3D12DDI_RT_TEXTURE1D, 256, 1, 1, 1, 1 },
   };
   static struct d3d12_device_backend shape_backend;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HHEAP hHeap;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   char old_verbose[1024];
   DWORD n_verbose;
   int had_verbose;
   unsigned p, k;

   shape_backend = *d3d12_fake_backend_table();
   shape_backend.image_query = shape_image_query;
   shape_backend.image_subresource = shape_image_subresource;
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   n_verbose = GetEnvironmentVariableA("RK_D3D12_VERBOSE", old_verbose,
                                       sizeof(old_verbose));
   had_verbose = n_verbose > 0 && n_verbose < sizeof(old_verbose);

   for (k = 0; k < sizeof(shapes) / sizeof(shapes[0]); k++) {
      D3D12DDIARG_CREATERESOURCE_0109 desc = texture_desc(
         shapes[k].type, DXGI_FORMAT_R8G8B8A8_UNORM, shapes[k].width,
         shapes[k].height, shapes[k].depth, shapes[k].mips, 1,
         D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
      D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info, existing;

      shape_desc = &desc;
      prepare();
      dev_mem.backend = &shape_backend;
      query_allocation_info(&desc, 65536, &info);
      check_texture_allocation_info(&info, 65536, 65536,
                                    D3D12DDI_TL_ROW_MAJOR);
      CHECK(info.MipLevelSwizzleTransition[0] == 0 &&
            info.PlaneSliceSwizzleTransition[0] == 0);

      for (p = 0; p < sizeof(pages) / sizeof(pages[0]); p++) {
         D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc(
            (D3D12DDI_HEAP_FLAGS)0x2e, info.ResourceDataSize);
         D3D12DDI_SUBRESOURCE_INFO sub[3];
         unsigned char *map = NULL;
         uint64_t bad = 0, z, r, c;
         unsigned s;

         heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
         heap_desc.CPUPageProperty = pages[p];
         prepare();
         d3d12_fake_backend_set_writable_mapping(1);
         CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
         CHECK(create_heap_and_resource(NULL, &desc, heap_mem,
                                        resource_mem) == S_OK);
         CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
         CHECK(resource->texture.subresource_count == shapes[k].subresources);

         memset(&existing, 0xa5, sizeof(existing));
         core_table.pfnCheckExistingResourceAllocationInfo(make_device(),
                                                          hResource, &existing);
         CHECK(existing.Layout == D3D12DDI_TL_ROW_MAJOR);

         /* 子资源信息：下标先走 mip、再走层（Subresource = mip + 层 ×
          * MipLevels），交出的三个量与线性布局相同。 */
         for (s = 0; s < shapes[k].subresources; s++) {
            struct d3d12_texture_subresource_info want;

            shape_subresource(&desc, s % shapes[k].mips, s / shapes[k].mips,
                              &want);
            memset(&sub[s], 0xa5, sizeof(sub[s]));
            core_table.pfnCheckSubresourceInfo(make_device(), hResource, s,
                                               &sub[s]);
            CHECK(sub[s].Offset == want.offset);
            CHECK(sub[s].RowStride == want.row_pitch);
            CHECK(sub[s].DepthStride == want.depth_pitch);
            CHECK(sub[s].RowBytePreSwizzleOffset == 0 &&
                  sub[s].ColumnPreSwizzleOffset == 0 &&
                  sub[s].DepthPreSwizzleOffset == 0);
            CHECK(sub[s].Offset + want.size <= d3d12_resource_size(resource));
         }

         /* 照运行时的做法：映射堆，按行主序图案逐子资源写完，再逐个读回。 */
         CHECK(core_table.pfnMapHeap(make_device(), hHeap, (void **)&map) ==
               S_OK);
         CHECK(map != NULL);
         if (map != NULL) {
            for (s = 0; s < shapes[k].subresources; s++) {
               uint64_t w, h, d;

               shape_mip_extent(&desc, s % shapes[k].mips, &w, &h, &d);
               for (z = 0; z < d; z++)
                  for (r = 0; r < h; r++)
                     for (c = 0; c < w * 4; c++)
                        map[resource->offset + sub[s].Offset +
                            z * sub[s].DepthStride + r * sub[s].RowStride + c] =
                           shape_byte(s, z, r, c);
            }
            for (s = 0; s < shapes[k].subresources; s++) {
               uint64_t w, h, d;

               shape_mip_extent(&desc, s % shapes[k].mips, &w, &h, &d);
               for (z = 0; z < d; z++)
                  for (r = 0; r < h; r++)
                     for (c = 0; c < w * 4; c++)
                        bad += map[resource->offset + sub[s].Offset +
                                   z * sub[s].DepthStride +
                                   r * sub[s].RowStride + c] !=
                               shape_byte(s, z, r, c);
            }
            CHECK(bad == 0);

            /* 诊断：末个子资源的 CPU view 一行写出子资源号、平面、mip、层、
             * 子资源偏移、行距与片距。 */
            {
               char want[256];

               s = shapes[k].subresources - 1;
               CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
               d3d12_log_reset_for_test();
               sink_reset();
               core_table.pfnCheckSubresourceInfo(make_device(), hResource, s,
                                                  &sub[s]);
               snprintf(want, sizeof(want),
                        "Subresource=%u (plane=0, mip=%u, layer=%u): heap CPU "
                        "pointer",
                        s, s % shapes[k].mips, s / shapes[k].mips);
               CHECK(sink_contains(want));
               snprintf(want, sizeof(want),
                        "+ texture offset 0 + subresource offset %llu = ",
                        (unsigned long long)sub[s].Offset);
               CHECK(sink_contains(want));
               snprintf(want, sizeof(want),
                        "row stride %llu, depth stride %llu, ",
                        (unsigned long long)sub[s].RowStride,
                        (unsigned long long)sub[s].DepthStride);
               CHECK(sink_contains(want));
               CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                             had_verbose ? old_verbose
                                                         : NULL) != 0);
               d3d12_log_reset_for_test();
            }
            core_table.pfnUnmapHeap(make_device(), hHeap);
         }

         destroy_heap_and_resource(heap_mem, resource_mem);
         d3d12_fake_backend_set_writable_mapping(0);
         check_allocations_balanced();
      }
      dev_mem.backend = d3d12_fake_backend_table();
   }
   shape_desc = NULL;
}

/* 行主序建图的后端：查询照假后端答，另记下建图像参数里的行距；子资源按运行时
 * 交来的行主序布局回答。用例用它证明建成一侧照用了 pRowMajorLayout 的行距。 */
static struct d3d12_device_backend row_major_backend;
static uint64_t row_major_params_row_pitch;
static uint64_t row_major_sub_row_pitch;
static uint64_t row_major_sub_slice_pitch;

static HRESULT
row_major_image_query(struct d3d12_device *dev,
                      const struct d3d12_image_params *params,
                      struct d3d12_texture_info *out_info)
{
   if (params != NULL)
      row_major_params_row_pitch = params->row_pitch;
   return d3d12_fake_backend_table()->image_query(dev, params, out_info);
}

static HRESULT
row_major_image_subresource(struct d3d12_device *dev, void *image,
                            unsigned plane, unsigned mip_level,
                            unsigned array_layer,
                            struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   (void)plane;
   (void)mip_level;
   (void)array_layer;
   if (image == NULL || out_info == NULL)
      return E_FAIL;
   *out_info = (struct d3d12_texture_subresource_info){
      .offset = 0,
      .size = row_major_sub_slice_pitch,
      .row_pitch = row_major_sub_row_pitch,
      .depth_pitch = row_major_sub_slice_pitch,
      .array_pitch = row_major_sub_slice_pitch,
      .afbc_header_offset = 0,
      .afbc_header_size = 0,
   };
   return S_OK;
}

/* 行主序描述：给了行主序布局时按它要求的行距与片距建，图像建出之后按平面的
 * 实际布局核对；对不上时拆掉图像并拒绝。 */
static void
case_row_major(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT layout;
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 32,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_image_call *rec;

   /* 64×32 的 R8G8B8A8：最小行距 256、最小片距 8192，与假后端交回的线性布局
    * 相同。 */
   layout = (D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT){
      .RowPitch = 256,
      .SlicePitch = 8192,
   };
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.pRowMajorLayout = &layout;

   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   /* 共享计划与纹理建立各查一次；建成核对与行主序核对各查一次子资源。 */
   CHECK(image_call_count_named("image:query") == 2);
   CHECK(image_call_count_named("image:create") == 1);
   CHECK(image_call_count_named("image:subresource") == 2);
   rec = last_image_call_named("image:query");
   CHECK(rec != NULL &&
         rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   rec = last_image_call_named("image:create");
   CHECK(rec != NULL &&
         rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER);
   CHECK(rec != NULL && rec->modifier == PAN_WDDM_SHARED_MOD_LINEAR);
   rec = last_image_call_named("image:subresource");
   CHECK(rec != NULL && rec->plane == 0 && rec->mip_level == 0 &&
         rec->array_layer == 0 && rec->handle != NULL);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
   CHECK(resource->desc.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(resource->desc.pRowMajorLayout == NULL);
   CHECK(sink_contains("layout linear"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* 行距小于最小值：描述校验在纹理入口拒绝，共享计划的查询已先走一步。 */
   layout.RowPitch = 128;
   layout.SlicePitch = 8192;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(d3d12_fake_backend_image_call_count() == 1);
   CHECK(sink_contains("pRowMajorLayout->RowPitch=128 (is smaller than the "
                       "format's minimum row pitch)"));
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();

   /* 行距与片距合格但 PanVK 交回的线性布局不同：图像建出后拆掉，对象保持零
    * 值，堆由入口拆掉。 */
   layout.RowPitch = 512;
   layout.SlicePitch = 16384;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_NOTIMPL);
   CHECK(image_call_count_named("image:create") == 1);
   CHECK(image_call_count_named("image:destroy") == 1);
   CHECK(sink_contains("the image has row pitch 256 and slice pitch 8192, the "
                       "resource desc asks RowPitch=512 and SlicePitch=16384"));
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();

   /* 运行时交来的行距大于自然行距（64×32 的自然行距 256，这里要 512、片距
    * 16384）：建成一侧照这个行距建（显式线性修饰符的行距），建成后的行主序
    * 核对与共享核对都按 512 与 16384 过，资源与图像留在。限制：按自然行距
    * 256 建时行主序核对不符、回 E_NOTIMPL。 */
   layout.RowPitch = 512;
   layout.SlicePitch = 16384;
   prepare();
   d3d12_fake_backend_set_image_query_result(16384, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   d3d12_fake_backend_set_image_query_layout(PAN_WDDM_SHARED_MOD_LINEAR, true);
   row_major_params_row_pitch = 0;
   row_major_sub_row_pitch = 512;
   row_major_sub_slice_pitch = 16384;
   row_major_backend = *d3d12_fake_backend_table();
   row_major_backend.image_query = row_major_image_query;
   row_major_backend.image_subresource = row_major_image_subresource;
   dev_mem.backend = &row_major_backend;
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(row_major_params_row_pitch == 512u);
   CHECK(d3d12_heap_shared((const struct d3d12_heap *)heap_mem) != NULL);
   CHECK(image_call_count_named("image:destroy") == 0);
   CHECK(!sink_contains("the shared plan asks"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations_balanced();
}

/* ---- 7. 五个资源查询 ------------------------------------------------------ */

/* 分配信息的公共字段：纹理没有附加数据，附加数据的两个大小是 0、两个对齐是
 * 1，两组交错转换都是 0。运行时照这份回答合成出的大小等于数据大小（已按对齐
 * 取整），对齐等于数据对齐。 */
static void
check_texture_allocation_info(
   const D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info, uint64_t size,
   uint64_t alignment, unsigned layout)
{
   uint64_t api_alignment = 0;
   int i;

   CHECK(info->ResourceDataSize == size);
   CHECK(info->ResourceDataAlignment == alignment);
   CHECK(info->AdditionalDataHeaderSize == 0);
   CHECK(info->AdditionalDataSize == 0);
   CHECK(info->AdditionalDataHeaderAlignment == 1);
   CHECK(info->AdditionalDataAlignment == 1);
   CHECK(info->Layout == layout);
   for (i = 0; i < 5; i++)
      CHECK(info->MipLevelSwizzleTransition[i] == 0);
   for (i = 0; i < 2; i++)
      CHECK(info->PlaneSliceSwizzleTransition[i] == 0);
   CHECK(d3d12_resource_allocation_info_api_size(info, 0, &api_alignment) ==
         size);
   CHECK(api_alignment == alignment);
}

/* 无法给出的分配信息：ResourceDataSize 是 UINT64_MAX，两个附加数据对齐仍是
 * 1，其余为 0；运行时合成出的大小也是 UINT64_MAX。 */
static void
check_unsupported_allocation_info(
   const D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   CHECK(info->ResourceDataSize == ~(UINT64)0);
   CHECK(info->ResourceDataAlignment == 0);
   CHECK(info->AdditionalDataHeaderSize == 0);
   CHECK(info->AdditionalDataSize == 0);
   CHECK(info->AdditionalDataHeaderAlignment == 1);
   CHECK(info->AdditionalDataAlignment == 1);
   CHECK(d3d12_resource_allocation_info_api_size(info, 0, NULL) ==
         ~(uint64_t)0);
   CHECK(d3d12_resource_allocation_info_api_size(info, 65536, NULL) ==
         ~(uint64_t)0);
}

/* 一次分配信息的查询：prepare 之后调描述版入口。 */
static void
query_allocation_info(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      UINT32 alignment_restriction,
                      D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   memset(info, 0xa5, sizeof(*info));
   core_table.pfnCheckResourceAllocationInfo(
      make_device(), desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE,
      alignment_restriction, 1, info);
}

/* 只对仅线性掩码回 E_FAIL 的查询，其余掩码照假后端：模拟 PanVK 无法创建这一描述
 * 的线性图像。失败时输出里仍留着比其余掩码大四倍的大小，用来核对跳过的掩码
 * 不计入大小的最大值。 */
static HRESULT
linear_failing_image_query(struct d3d12_device *dev,
                           const struct d3d12_image_params *params,
                           struct d3d12_texture_info *out_info)
{
   if (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY) {
      d3d12_fake_backend_table()->image_query(dev, params, out_info);
      out_info->size = TEST_IMAGE_SIZE * 4;
      return E_FAIL;
   }
   return d3d12_fake_backend_table()->image_query(dev, params, out_info);
}

/* 仅线性掩码查询成功，但交回的对齐（4 MiB）大于放置对齐（64 KiB），大小是
 * 其余掩码的四倍；其余掩码照假后端。 */
static HRESULT
linear_misaligned_image_query(struct d3d12_device *dev,
                              const struct d3d12_image_params *params,
                              struct d3d12_texture_info *out_info)
{
   HRESULT hr = d3d12_fake_backend_table()->image_query(dev, params, out_info);

   if (SUCCEEDED(hr) &&
       params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY) {
      out_info->size = TEST_IMAGE_SIZE * 4;
      out_info->alignment = 4194304;
   }
   return hr;
}

static void
case_allocation_info(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   const struct d3d12_fake_backend_image_call *rec;
   unsigned restrictions[5] = { 0, 1, 4096, 65536, 4194304 };
   unsigned i;

   /* 三种放置方式各查询一次（掩码不同），取最大者：假后端每次交回 64 KiB，
    * 256×256 的 mip 0 超过 4 KiB 小资源门槛，按缺省的 64 KiB 对齐。 */
   prepare();
   query_allocation_info(&desc, 0, &info);
   check_texture_allocation_info(&info, TEST_IMAGE_SIZE, 65536,
                                 D3D12DDI_TL_ROW_MAJOR);
   CHECK(d3d12_fake_backend_image_call_count() == 3);
   rec = image_call(0);
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
   rec = image_call(1);
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);
   rec = image_call(2);
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));

   /* AlignmentRestriction 的五个取值：小资源（64×64，mip 0 不超过 64 KiB、不带
    * RT 与 DS）只有 4096 那一档落到 4 KiB 对齐，其余 64 KiB。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   for (i = 0; i < 5; i++) {
      prepare();
      query_allocation_info(&desc, restrictions[i], &info);
      check_texture_allocation_info(
         &info, TEST_IMAGE_SIZE,
         restrictions[i] == D3D12_LAYOUT_ALIGNMENT_SMALL
            ? D3D12_LAYOUT_ALIGNMENT_SMALL
            : D3D12_LAYOUT_ALIGNMENT_DEFAULT,
         D3D12DDI_TL_ROW_MAJOR);
   }

   /* 多重采样：只有 AlignmentRestriction 为 65536 且 mip 0 不超过 4 MiB 时
    * 落到 64 KiB，其余 4 MiB；带 RT 时提交与放置的掩码相同，另查仅线性一次
    * （假后端对多重采样回 E_FAIL，跳过）。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 4, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   for (i = 0; i < 5; i++) {
      unsigned alignment =
         restrictions[i] == D3D12_LAYOUT_ALIGNMENT_DEFAULT
            ? D3D12_LAYOUT_ALIGNMENT_DEFAULT
            : D3D12_LAYOUT_ALIGNMENT_MSAA;

      prepare();
      query_allocation_info(&desc, restrictions[i], &info);
      check_texture_allocation_info(
         &info,
         alignment == D3D12_LAYOUT_ALIGNMENT_DEFAULT ? TEST_IMAGE_SIZE
                                                     : alignment,
         alignment, D3D12DDI_TL_UNDEFINED);
      CHECK(d3d12_fake_backend_image_call_count() == 2);
   }

   /* 行主序描述三种放置方式都只允许线性：查一次，布局写 ROW_MAJOR。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   prepare();
   query_allocation_info(&desc, 4096, &info);
   check_texture_allocation_info(&info, TEST_IMAGE_SIZE,
                                 D3D12_LAYOUT_ALIGNMENT_SMALL,
                                 D3D12DDI_TL_ROW_MAJOR);
   CHECK(d3d12_fake_backend_image_call_count() == 1);

   /* 带 DS 标志的描述：提交与放置的掩码都是三类全允许，另查仅线性一次（不
    * 先验排除）。假后端对仅线性也回成功，但建立入口在 CPU 可见堆上拒绝深度
    * 模板纹理，Layout 仍写 UNDEFINED。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_D24_UNORM_S8_UINT,
                       256, 256, 1, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   prepare();
   query_allocation_info(&desc, 0, &info);
   check_texture_allocation_info(&info, TEST_IMAGE_SIZE, 65536,
                                 D3D12DDI_TL_UNDEFINED);
   CHECK(d3d12_fake_backend_image_call_count() == 2);
   rec = image_call(0);
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
   rec = image_call(1);
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));

   /* 仅线性掩码的查询失败（后端只对仅线性回 E_FAIL）：单采样颜色纹理不写
    * UINT64_MAX，大小按其余两种放置方式，Layout 写 UNDEFINED；详细开关下写
    * 一行"cannot be placed in a CPU-visible heap"。行主序描述只有仅线性这一个
    * 掩码，它失败时整条描述写 UINT64_MAX。 */
   {
      static struct d3d12_device_backend linear_failing_backend;
      char old_verbose[1024];
      DWORD n_verbose = GetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                                old_verbose,
                                                sizeof(old_verbose));
      int had_verbose = n_verbose > 0 && n_verbose < sizeof(old_verbose);

      linear_failing_backend = *d3d12_fake_backend_table();
      linear_failing_backend.image_query = linear_failing_image_query;
      desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM,
                          256, 256, 1, 1, 1,
                          D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
      prepare();
      dev_mem.backend = &linear_failing_backend;
      CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
      d3d12_log_reset_for_test();
      sink_reset();
      query_allocation_info(&desc, 65536, &info);
      check_texture_allocation_info(&info, TEST_IMAGE_SIZE, 65536,
                                    D3D12DDI_TL_UNDEFINED);
      CHECK(d3d12_fake_backend_image_call_count() == 3);
      CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));
      CHECK(sink_contains("layout mask 0x1 (CPU-visible heap): the backend "
                          "query failed (HRESULT 0x80004005), the texture "
                          "cannot be placed in a CPU-visible heap"));
      CHECK(sink_contains("layout=0 (3 layout mask(s) queried)"));

      /* 仅线性掩码因对齐不满足跳过：详细行写两个对齐，不写恒为 S_OK 的
       * HRESULT；它交回的更大大小不计入最大值。 */
      linear_failing_backend.image_query = linear_misaligned_image_query;
      prepare();
      dev_mem.backend = &linear_failing_backend;
      d3d12_log_reset_for_test();
      sink_reset();
      query_allocation_info(&desc, 65536, &info);
      check_texture_allocation_info(&info, TEST_IMAGE_SIZE, 65536,
                                    D3D12DDI_TL_UNDEFINED);
      CHECK(d3d12_fake_backend_image_call_count() == 3);
      CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));
      CHECK(sink_contains("layout mask 0x1 (CPU-visible heap): the image "
                          "alignment=4194304 is larger than the placement "
                          "alignment=65536, the texture cannot be placed in a "
                          "CPU-visible heap"));
      CHECK(!sink_contains("HRESULT 0x00000000"));
      linear_failing_backend.image_query = linear_failing_image_query;

      CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                    had_verbose ? old_verbose : NULL) != 0);
      d3d12_log_reset_for_test();

      desc.Layout = D3D12DDI_TL_ROW_MAJOR;
      prepare();
      query_allocation_info(&desc, 65536, &info);
      check_unsupported_allocation_info(&info);
      CHECK(sink_contains("querying a texture with layout mask 0x1 failed"));
      dev_mem.backend = d3d12_fake_backend_table();
   }

   /* 多级 mip、数组与三维：仅线性查询成功时同样写 ROW_MAJOR，在 CPU 可见堆上
    * 按线性建、每个子资源都是行主序；大小不变。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                       256, 1, 0, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   prepare();
   query_allocation_info(&desc, 65536, &info);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                       256, 4, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   prepare();
   query_allocation_info(&desc, 65536, &info);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   desc = texture_desc(D3D12DDI_RT_TEXTURE3D, DXGI_FORMAT_R8G8B8A8_UNORM, 32,
                       32, 32, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   prepare();
   query_allocation_info(&desc, 65536, &info);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(info.ResourceDataSize == TEST_IMAGE_SIZE);

   /* 描述不合格（Width 0）：写 UINT64_MAX 与第一个不合格的字段。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                       256, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   prepare();
   desc.Width = 0;
   query_allocation_info(&desc, 4096, &info);
   check_unsupported_allocation_info(&info);
   CHECK(info.ResourceDataAlignment == 0);
   CHECK(sink_contains("texture desc rejected: ResourceType=3, Width=0"));
   CHECK(d3d12_fake_backend_image_call_count() == 0);

   /* 采样数与质量档在分配信息查询里同样拒绝（假后端的格式能力缺省只有 1 与
    * 4 采样）：写 UINT64_MAX 与第一个不合格的字段。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 2, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   prepare();
   query_allocation_info(&desc, 0, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("pfnCheckResourceAllocationInfo: texture desc rejected: "
                       "ResourceType=3, SampleDesc.Count=2"));
   CHECK(d3d12_fake_backend_image_call_count() == 0);

   desc.SampleDesc.Count = 4;
   desc.SampleDesc.Quality = 1;
   prepare();
   query_allocation_info(&desc, 0, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("pfnCheckResourceAllocationInfo: texture desc rejected: "
                       "ResourceType=3, SampleDesc.Quality=1"));
   CHECK(d3d12_fake_backend_image_call_count() == 0);

   /* 可转换格式表不合格：写 UINT64_MAX 与原因，格式表的核对先于任何后端查询。 */
   {
      static const DXGI_FORMAT r16_uint[] = {DXGI_FORMAT_R16_UINT};

      desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                          64, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
      desc.pCastableFormats = r16_uint;
      desc.NumCastableFormats = 1;
   }
   prepare();
   query_allocation_info(&desc, 0, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("pfnCheckResourceAllocationInfo: castable format list "
                       "rejected: pCastableFormats[0]="));
   CHECK(sink_contains("has an element size that differs from the resource "
                       "format's element size"));
   CHECK(sink_contains("ResourceDataSize is written as UINT64_MAX"));
   CHECK(d3d12_fake_backend_image_call_count() == 0);

   /* 后端缺席、后端查询失败、查询交回的量不可用：各写一行原因并写 UINT64_MAX。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   prepare();
   dev_mem.backend = NULL;
   query_allocation_info(&desc, 0, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("has no image query backend"));
   dev_mem.backend = d3d12_fake_backend_table();

   prepare();
   failing_backend = *d3d12_fake_backend_table();
   failing_backend.image_query = failing_image_query;
   dev_mem.backend = &failing_backend;
   query_allocation_info(&desc, 0, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("querying a texture with layout mask"));
   dev_mem.backend = d3d12_fake_backend_table();

   prepare();
   d3d12_fake_backend_set_image_query_result(
      TEST_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT, 0,
      D3D12_FAKE_BACKEND_IMAGE_PLANES);
   query_allocation_info(&desc, 0, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("layout=0x0"));

   /* 对齐：后端交回的对齐大于放置规则算出的对齐时拒绝并写两个取值。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(
      TEST_IMAGE_SIZE, 65536, D3D12_FAKE_BACKEND_IMAGE_LAYOUT,
      D3D12_FAKE_BACKEND_IMAGE_PLANES);
   query_allocation_info(&desc, 4096, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("image alignment=65536 is larger than the placement "
                       "alignment=4096"));

   /* 32 位大小字段：交回的大小取整后超过 UINT32_MAX 时回 E_OUTOFMEMORY 的口径
    * 并写字节数。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(
      (uint64_t)UINT32_MAX + 1, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT, 1, 1);
   query_allocation_info(&desc, 0, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("texture size rejected: size=4294967296 (exceeds the "
                       "32-bit texture size field)"));

   /* 输出指针为空：写一行原因，不写输出。 */
   prepare();
   core_table.pfnCheckResourceAllocationInfo(
      make_device(), &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
      NULL);
   CHECK(sink_contains("pInfo is NULL"));
}

/* 分配信息在几种掩码里取最大：无 RT、DS 的放置纹理要查三种掩码，最大落在
 * 去 AFBC 的那一次；带 RT 的纹理只查两种掩码，最大落在全允许的那一次。 */
static void
case_alias_allocation_max(void)
{
   static struct d3d12_device_backend masked_backend;
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;

   masked_backend = *d3d12_fake_backend_table();
   masked_backend.image_query = masked_image_query;

   /* 无 RT、DS：掩码全允许、去 AFBC、仅线性各查一次，取最大的 196608。 */
   prepare();
   masked_query_count = 0;
   dev_mem.backend = &masked_backend;
   query_allocation_info(&desc, 0, &info);
   check_texture_allocation_info(&info, TEST_ALIAS_SIZE_NO_AFBC,
                                 D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                 D3D12DDI_TL_ROW_MAJOR);
   CHECK(masked_query_count == 3);
   CHECK(masked_query_masks[0] == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(masked_query_masks[1] == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);
   CHECK(masked_query_masks[2] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);

   /* 带 RT：提交与放置的掩码相同，与 CPU 可见堆一起去重后查两次，取最大的
    * 131072。 */
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   prepare();
   masked_query_count = 0;
   query_allocation_info(&desc, 0, &info);
   check_texture_allocation_info(&info, TEST_ALIAS_SIZE_ALL,
                                 D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                 D3D12DDI_TL_ROW_MAJOR);
   CHECK(masked_query_count == 2);
   CHECK(masked_query_masks[0] == D3D12_IMAGE_LAYOUT_MASK_ALL);
   CHECK(masked_query_masks[1] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY);
   dev_mem.backend = d3d12_fake_backend_table();
}

/* 分配信息的两版查询对三类布局的回答（失败分类与子资源下标合成一份之后行为
 * 不变，期望值即假后端的回答）：假后端对每个掩码都交回 65536 字节、对齐 64 KiB
 * 与给定的布局类别。
 *   - 描述版（256×256 R8G8B8A8_UNORM、UNDEFINED、不带标志）：三个掩码都查询
 *     成功，仅线性掩码成功，Layout 写 ROW_MAJOR，三类布局都一样；
 *   - 已建资源版（默认堆）：线性写 ROW_MAJOR，u-interleaved 与 AFBC 写描述的
 *     布局 UNDEFINED；大小与对齐是建立时的。 */
static void
case_allocation_info_layouts(void)
{
   static const unsigned layouts[] = {
      D3D12_IMAGE_LAYOUT_AFBC,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED,
      D3D12_IMAGE_LAYOUT_LINEAR,
   };
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, 131072);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   D3D12DDI_HRESOURCE hResource;
   unsigned i;

   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;

   for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++) {
      prepare();
      d3d12_fake_backend_set_image_query_result(
         65536, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT, layouts[i], 1);
      memset(&info, 0xa5, sizeof(info));
      query_allocation_info(&desc, 0, &info);
      check_texture_allocation_info(&info, 65536, 65536,
                                    D3D12DDI_TL_ROW_MAJOR);
      CHECK(d3d12_fake_backend_image_call_count() == 3);
      CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));

      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                     resource_mem) == S_OK);
      CHECK(resource->texture.layout == layouts[i]);
      memset(&info, 0xa5, sizeof(info));
      core_table.pfnCheckExistingResourceAllocationInfo(make_device(),
                                                       hResource, &info);
      check_texture_allocation_info(
         &info, 65536, 65536,
         layouts[i] == D3D12_IMAGE_LAYOUT_LINEAR ? D3D12DDI_TL_ROW_MAJOR
                                                 : D3D12DDI_TL_UNDEFINED);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }
}

static void
case_existing_allocation_info(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, 131072);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   D3D12DDI_HRESOURCE hResource;

   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;

   /* 假后端交回 70000 字节（不是对齐的倍数），建立时的分配大小是按 64 KiB
    * 取整的 131072；已建资源的分配信息不小于后端交回的大小，对齐与建立时的
    * 一致。默认堆上 PanVK 选了 AFBC：Layout 按实际布局回答，不是
    * ROW_MAJOR（描述版查询对同一描述回答 ROW_MAJOR，那是放在 CPU 可见堆上时
    * 的布局）。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(70000,
                                            D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
                                            D3D12_IMAGE_LAYOUT_AFBC, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(d3d12_resource_size(resource) == 131072);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_AFBC);
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(make_device(), hResource,
                                                    &info);
   check_texture_allocation_info(&info, 131072, 65536,
                                 D3D12DDI_TL_UNDEFINED);
   CHECK(info.ResourceDataSize >= 70000);
   CHECK(info.ResourceDataAlignment == resource->texture.allocation_alignment);
   CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));

   /* 地址查询：纹理没有可用的 GPU 虚拟地址，回 0 且不写原因。 */
   sink_reset();
   CHECK(core_table.pfnCheckResourceVirtualAddress(make_device(), hResource) ==
         0);
   CHECK(!sink_contains("textures are not implemented"));

   /* 分配句柄：所在堆的核心层分配句柄。 */
   CHECK(core_table.pfnCheckResourceAllocationHandle(make_device(), hResource) ==
         (D3DKMT_HANDLE)TEST_HALLOCATION);

   /* 输出指针为空与没建出的对象：各写一行原因。 */
   core_table.pfnCheckExistingResourceAllocationInfo(make_device(), hResource,
                                                    NULL);
   CHECK(sink_contains("pInfo is NULL"));
   /* 纹理挂在堆的资源链上，不能直接清它的私有内存：经拆除入口拆掉，对象随之
    * 是零值。 */
   destroy_heap_and_resource(NULL, resource_mem);
   sink_reset();
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(make_device(), hResource,
                                                    &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("not a created resource"));

   /* 收尾：上面建出的堆在这里拆掉（纹理已经拆掉，只拆堆），核心层分配与释放
    * 配平。 */
   destroy_heap_and_resource(heap_mem, NULL);
   check_allocations_balanced();

   /* 放在 CPU 可见堆（WRITE_BACK）上的已建纹理按线性建：二维单子资源与 2 级
    * mip 的线性纹理都写 ROW_MAJOR（与描述版查询同一口径）。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 cpu_heap =
         board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, 131072);
      D3D12DDIARG_CREATERESOURCE_0109 mip_desc =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                      256, 1, 2, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);

      cpu_heap.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
      prepare();
      CHECK(create_heap_and_resource(&cpu_heap, &desc, heap_mem,
                                     resource_mem) == S_OK);
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
      memset(&info, 0xa5, sizeof(info));
      core_table.pfnCheckExistingResourceAllocationInfo(make_device(),
                                                       hResource, &info);
      CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();

      prepare();
      CHECK(create_heap_and_resource(&cpu_heap, &mip_desc, heap_mem,
                                     resource_mem) == S_OK);
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
      memset(&info, 0xa5, sizeof(info));
      core_table.pfnCheckExistingResourceAllocationInfo(make_device(),
                                                       hResource, &info);
      CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }
}

/* 组 7c：紧密对齐的纹理。二维 64×64、不带 RT 与 DS 的描述带
 * USE_TIGHT_ALIGNMENT，经 0111 入口回答 4 KiB 对齐；同一描述放在偏移 4096 上
 * 建成；已建资源的分配信息与建立时相同。 */
static void
case_tight_texture(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, 131072);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 placed;
   D3D12DDIARG_CREATERESOURCE_0111 desc_0111;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 existing;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   D3D12DDI_HRESOURCE hResource;

   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;

   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   desc_0111 = desc_0111_from(&desc);

   /* 分配信息：限制 8（运行时对带标志的放置纹理交来的值）时对齐 4 KiB，大小
    * 按 4 KiB 取整。 */
   prepare();
   memset(&info, 0xa5, sizeof(info));
   core_table_0111.pfnCheckResourceAllocationInfo(
      make_device(), &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 8, 1,
      &info);
   CHECK(info.ResourceDataAlignment == D3D12_LAYOUT_ALIGNMENT_SMALL);
   CHECK(info.ResourceDataSize == TEST_IMAGE_SIZE);
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) ==
         TEST_IMAGE_SIZE);
   CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));

   /* 放置：偏移 4096 建成；已建资源的分配信息与上面这一份相同（假后端交回
    * 线性布局，两条路径都写 ROW_MAJOR）。 */
   prepare();
   CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
   placed = desc;
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 4096;
   sink_reset();
   desc_0111 = desc_0111_from(&placed);
   CHECK(create_heap_and_resource_0111(NULL, &desc_0111, heap_mem,
                                      resource_mem) == S_OK);
   CHECK(d3d12_resource_offset(resource) == 4096);
   CHECK(resource->texture.allocation_alignment ==
         D3D12_LAYOUT_ALIGNMENT_SMALL);
   memset(&existing, 0xa5, sizeof(existing));
   core_table.pfnCheckExistingResourceAllocationInfo(make_device(), hResource,
                                                     &existing);
   CHECK(memcmp(&info, &existing, sizeof(info)) == 0);
   destroy_heap_and_resource(NULL, resource_mem);
   destroy_heap_and_resource(heap_mem, NULL);
   check_allocations_balanced();
}

static void
case_subresource_info(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256,
                   3, 4, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDI_SUBRESOURCE_INFO info;
   D3D12DDI_HRESOURCE hResource;
   const struct d3d12_fake_backend_image_call *rec;

   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;

   /* 线性布局：4 级 mip、3 层共 12 个子资源。下标 0 写偏移、行距与片距，后端
    * 收到平面 0、mip 0、层 0；末个（11）拆成平面 0、mip 3、层 2。 */
   CHECK(create_placed_image(&desc, 0, TEST_IMAGE_SIZE,
                             D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                             TEST_IMAGE_SIZE, D3D12_IMAGE_LAYOUT_LINEAR,
                             D3D12_FAKE_BACKEND_IMAGE_PLANES) == S_OK);
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckSubresourceInfo(make_device(), hResource, 0, &info);
   CHECK(info.Offset == D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET);
   CHECK(info.RowStride == D3D12_FAKE_BACKEND_IMAGE_SUB_ROW_PITCH);
   CHECK(info.DepthStride == D3D12_FAKE_BACKEND_IMAGE_SUB_DEPTH_PITCH);
   CHECK(info.RowBytePreSwizzleOffset == 0);
   CHECK(info.ColumnPreSwizzleOffset == 0);
   CHECK(info.DepthPreSwizzleOffset == 0);
   rec = last_image_call_named("image:subresource");
   CHECK(rec != NULL && rec->plane == 0 && rec->mip_level == 0 &&
         rec->array_layer == 0);

   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckSubresourceInfo(make_device(), hResource, 11, &info);
   CHECK(info.Offset == D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET);
   rec = last_image_call_named("image:subresource");
   CHECK(rec != NULL && rec->plane == 0 && rec->mip_level == 3 &&
         rec->array_layer == 2);

   /* 越界（12）：写原因与全 0，不调后端。 */
   prepare_records();
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckSubresourceInfo(make_device(), hResource, 12, &info);
   CHECK(info.Offset == 0 && info.RowStride == 0 && info.DepthStride == 0);
   CHECK(sink_contains("Subresource=12 (the texture has 12 subresources)"));
   CHECK(d3d12_fake_backend_image_call_count() == 0);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 平面 1：带模板的深度格式有深度与模板两个平面，2 级 mip 共 4 个子资源，
    * 下标 2 是模板平面的 mip 0。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_D24_UNORM_S8_UINT, 64,
                       64, 1, 2, 1, D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   CHECK(create_placed_image(&desc, 0, TEST_IMAGE_SIZE,
                             D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE,
                             D3D12_IMAGE_LAYOUT_LINEAR, 2) == S_OK);
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckSubresourceInfo(make_device(), hResource, 2, &info);
   CHECK(info.Offset == D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET);
   rec = last_image_call_named("image:subresource");
   CHECK(rec != NULL && rec->plane == 1 && rec->mip_level == 0 &&
         rec->array_layer == 0);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* u-interleaved 与 AFBC：交错图案无法用行距与片距表达，只写偏移，两个步长
    * 写 0。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                       256, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   CHECK(create_placed_image(&desc, 0, TEST_IMAGE_SIZE,
                             D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                             TEST_IMAGE_SIZE, D3D12_IMAGE_LAYOUT_U_INTERLEAVED,
                             D3D12_FAKE_BACKEND_IMAGE_PLANES) == S_OK);
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckSubresourceInfo(make_device(), hResource, 0, &info);
   CHECK(info.Offset == D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET);
   CHECK(info.RowStride == 0 && info.DepthStride == 0);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   CHECK(create_placed_image(&desc, 0, TEST_IMAGE_SIZE,
                             D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                             TEST_IMAGE_SIZE, D3D12_IMAGE_LAYOUT_AFBC,
                             D3D12_FAKE_BACKEND_IMAGE_PLANES) == S_OK);
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckSubresourceInfo(make_device(), hResource, 0, &info);
   CHECK(info.Offset == D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET);
   CHECK(info.RowStride == 0 && info.DepthStride == 0);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 没建出的对象与输出指针为空：各写一行原因。 */
   memset(resource_mem, 0, sizeof(resource_mem));
   memset(&info, 0xa5, sizeof(info));
   sink_reset();
   core_table.pfnCheckSubresourceInfo(make_device(), hResource, 0, &info);
   CHECK(info.Offset == 0);
   CHECK(sink_contains("not a created resource"));
   core_table.pfnCheckSubresourceInfo(make_device(), hResource, 0, NULL);
   CHECK(sink_contains("pInfo is NULL"));
}

/* ---- 7b. AFBC 头部区间 ---------------------------------------------------- */

/* 头部区间与 PanVK 一侧的口径相同（image-interop 的"子资源的口径"一节，与
 * D12-PVK-DEV 用例按同一条件核对）：起点是子资源的起点，字节数从起点到载荷
 * 起点，小于整个子资源；非 AFBC 的子资源回答没有头部。查询只转交后端并按上面
 * 的口径核对它落在子资源之内，不自算头部。 */
static void
case_afbc_header_range(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, 1048576);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                   2, 2, 1, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   static struct d3d12_device_backend header_backend;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   uint64_t offset;
   uint64_t size;

   /* 2 级 mip、2 层的 AFBC 渲染目标纹理：4 个子资源，分配大小 1 MiB。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(
      1048576, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT, D3D12_IMAGE_LAYOUT_AFBC, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_AFBC);
   CHECK(resource->texture.subresource_count == 4);

   header_backend = *d3d12_fake_backend_table();
   header_backend.image_subresource = header_range_subresource;
   dev_mem.backend = &header_backend;
   test_afbc_header_size = 4096;
   test_afbc_header_shift = 0;
   test_afbc_header_fail = 0;

   /* 下标 0：头部从子资源起点 8192 开始，字节数 4096。 */
   header_range_call_count = 0;
   offset = size = 0;
   CHECK(d3d12_texture_afbc_header_range(&dev_mem, resource, 0, &offset,
                                         &size));
   CHECK(offset == 8192);
   CHECK(size == 4096);
   CHECK(size > 0 && size < 65536);
   CHECK(header_range_call_count == 1);

   /* 下标 3 是 mip 1、层 1：子资源偏移 8192 + 65536 + 131072 = 204800，
    * 头部跟着子资源走。 */
   offset = size = 0;
   CHECK(d3d12_texture_afbc_header_range(&dev_mem, resource, 3, &offset,
                                         &size));
   CHECK(offset == 204800);
   CHECK(size == 4096);

   /* 后端交回没有头部：回答假。 */
   test_afbc_header_size = 0;
   offset = size = 0;
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem, resource, 0, &offset,
                                          &size));
   CHECK(offset == 0 && size == 0);

   /* 交回的头部起点不在子资源起点：不合口径，回答假并写原因。 */
   test_afbc_header_size = 4096;
   test_afbc_header_shift = 4096;
   sink_reset();
   offset = size = 0;
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem, resource, 0, &offset,
                                          &size));
   CHECK(offset == 0 && size == 0);
   CHECK(sink_contains("the backend returned header offset=12288 and size=4096 "
                       "for subresource offset=8192 and size=65536"));

   /* 交回的头部不小于子资源：区间会盖住载荷，不合口径。 */
   test_afbc_header_shift = 0;
   test_afbc_header_size = 65536;
   offset = size = 0;
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem, resource, 0, &offset,
                                          &size));
   CHECK(offset == 0 && size == 0);

   /* 后端查询失败：回答假并写原因。 */
   test_afbc_header_size = 4096;
   test_afbc_header_fail = 1;
   sink_reset();
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem, resource, 0, &offset,
                                          &size));
   CHECK(sink_contains("HRESULT 0x80004005, no header range is written"));

   /* 下标越界：回答假，不调后端。 */
   test_afbc_header_fail = 0;
   header_range_call_count = 0;
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem, resource, 4, &offset,
                                          &size));
   CHECK(header_range_call_count == 0);
   CHECK(sink_contains("Subresource=4 (the texture has 4 subresources)"));

   /* 输出指针为空：回答假，不写输出。 */
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem, resource, 0, NULL, &size));
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem, resource, 0, &offset,
                                          NULL));

   dev_mem.backend = d3d12_fake_backend_table();
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* 线性布局：没有 AFBC 头部，回答假且不调后端。 */
   heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, 65536);
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   prepare();
   d3d12_fake_backend_set_image_query_result(
      TEST_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_LINEAR, D3D12_FAKE_BACKEND_IMAGE_PLANES);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);

   header_backend.image_subresource = header_range_subresource;
   dev_mem.backend = &header_backend;
   header_range_call_count = 0;
   offset = size = 0;
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem, resource, 0, &offset,
                                          &size));
   CHECK(offset == 0 && size == 0);
   CHECK(header_range_call_count == 0);
   dev_mem.backend = d3d12_fake_backend_table();
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* 没建出的对象：回答假并写原因。 */
   sink_reset();
   offset = size = 0;
   CHECK(!d3d12_texture_afbc_header_range(&dev_mem,
                                          (struct d3d12_resource *)resource_mem,
                                          0, &offset, &size));
   CHECK(sink_contains("not a created texture"));
}

/* ---- 7c. 三维纹理的 AFBC 头部 Z 片 ----------------------------------------- */

static void
case_afbc_header_slices(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, 1048576);
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                   2, 2, 1, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   static struct d3d12_device_backend slices_backend;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   unsigned count;
   uint64_t stride;

   slices_backend = *d3d12_fake_backend_table();
   slices_backend.image_subresource = header_range_subresource;

   /* S1：二维 AFBC 纹理只有一个头部段，片距为 0。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(
      1048576, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT, D3D12_IMAGE_LAYOUT_AFBC, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   dev_mem.backend = &slices_backend;
   test_afbc_header_size = 1024;
   test_afbc_header_shift = 0;
   test_afbc_header_fail = 0;
   test_afbc_default_subresource = false;
   test_afbc_subresource_size = 0;
   test_afbc_depth_pitch = 0;
   count = 0;
   stride = 123;
   CHECK(d3d12_texture_afbc_header_slices(&dev_mem, resource, 0, &count,
                                          &stride));
   CHECK(count == 1 && stride == 0);
   dev_mem.backend = d3d12_fake_backend_table();
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* S2～S4：64×64×4、2 级 mip；后端缺省子资源起点 256，覆盖大小与片距。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE3D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 4, 2, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   prepare();
   d3d12_fake_backend_set_image_query_result(
      1048576, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT, D3D12_IMAGE_LAYOUT_AFBC, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(resource->texture.subresource_count == 2);
   dev_mem.backend = &slices_backend;
   test_afbc_default_subresource = true;
   test_afbc_subresource_size = 32768;
   test_afbc_depth_pitch = 8192;

   count = 0;
   stride = 0;
   CHECK(d3d12_texture_afbc_header_slices(&dev_mem, resource, 0, &count,
                                          &stride));
   CHECK(count == 4 && stride == 8192);
   count = 0;
   stride = 0;
   CHECK(d3d12_texture_afbc_header_slices(&dev_mem, resource, 1, &count,
                                          &stride));
   CHECK(count == 2 && stride == 8192);

   /* 最后一段终点 256 + 3×8192 + 1024 = 25856，越过子资源终点 16640。 */
   test_afbc_subresource_size = 16384;
   sink_reset();
   count = 17;
   stride = 23;
   CHECK(!d3d12_texture_afbc_header_slices(&dev_mem, resource, 0, &count,
                                           &stride));
   CHECK(count == 17 && stride == 23);
   CHECK(sink_contains("end past the subresource"));
   dev_mem.backend = d3d12_fake_backend_table();
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* S5：非 AFBC 布局不调后端子资源查询，也不写原因。 */
   heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, 65536);
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64,
                       64, 1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   prepare();
   d3d12_fake_backend_set_image_query_result(
      TEST_IMAGE_SIZE, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_LINEAR, D3D12_FAKE_BACKEND_IMAGE_PLANES);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   dev_mem.backend = &slices_backend;
   header_range_call_count = 0;
   sink_reset();
   CHECK(!d3d12_texture_afbc_header_slices(&dev_mem, resource, 0, &count,
                                           &stride));
   CHECK(header_range_call_count == 0);
   CHECK(!sink_contains("d3d12_texture_afbc_header_slices"));

   /* S6：空输出指针与未建出的对象各写一行原因。 */
   CHECK(!d3d12_texture_afbc_header_slices(&dev_mem, resource, 0, NULL,
                                           &stride));
   CHECK(!d3d12_texture_afbc_header_slices(&dev_mem, resource, 0, &count,
                                           NULL));
   CHECK(sink_contains("no slice count is written"));
   dev_mem.backend = d3d12_fake_backend_table();
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
   sink_reset();
   CHECK(!d3d12_texture_afbc_header_slices(&dev_mem, resource, 0, &count,
                                           &stride));
   CHECK(sink_contains("not a created texture"));

   test_afbc_default_subresource = false;
   test_afbc_subresource_size = 0;
   test_afbc_depth_pitch = 0;
}

/* ---- 8. 两个线程在同一堆的不同偏移上建拆 ---------------------------------- */

struct thread_arg {
   uint64_t offset;
   uint64_t *private_memory;
   int iterations;
   int failures;
};

static DWORD WINAPI
texture_thread(LPVOID param)
{
   struct thread_arg *arg = (struct thread_arg *)param;
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64,
                   1, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HHEAP hNoHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   int i;

   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = arg->offset;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hNoHeap, 0, sizeof(hNoHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&hResource, 0, sizeof(hResource));
   memset(&session, 0, sizeof(session));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = arg->private_memory;

   for (i = 0; i < arg->iterations; i++) {
      HRESULT hr = core_table.pfnCreateHeapAndResource(
         make_device(), NULL, hHeap, hRTHeap, &desc, NULL, session, hResource);

      if (FAILED(hr)) {
         arg->failures++;
         continue;
      }
      /* 只拆资源，堆是两个线程共用的，由用例在最后拆。 */
      core_table.pfnDestroyHeapAndResource(make_device(), hNoHeap, hResource);
   }
   return 0;
}

static void
case_threads(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc(
      D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, 131072);
   struct thread_arg args[2];
   HANDLE threads[2];
   int side;

   prepare();
   CHECK(create_heap_only(&heap_desc, heap_mem) == S_OK);
   prepare_records();
   d3d12_log_set_sink(sink_discard, NULL);

   memset(args, 0, sizeof(args));
   args[0].offset = 0;
   args[0].private_memory = resource_mem;
   args[0].iterations = 200;
   args[1].offset = 65536;
   args[1].private_memory = resource_mem2;
   args[1].iterations = 200;

   threads[0] = CreateThread(NULL, 0, texture_thread, &args[0], 0, NULL);
   threads[1] = CreateThread(NULL, 0, texture_thread, &args[1], 0, NULL);
   CHECK(threads[0] != NULL && threads[1] != NULL);
   for (side = 0; side < 2; side++) {
      if (threads[side] != NULL) {
         WaitForSingleObject(threads[side], INFINITE);
         CloseHandle(threads[side]);
      }
   }

   d3d12_log_set_sink(sink_collect, NULL);
   CHECK(args[0].failures == 0 && args[1].failures == 0);
   /* 两个线程各建拆 200 次；假后端的记录上限之外只计数，这里只核对两个线程
    * 都调到了后端，并且私有内存没有被留下的对象占着。 */
   CHECK(d3d12_fake_backend_image_call_count() > 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   CHECK(memory_zero(resource_mem2, sizeof(resource_mem2)));
   prepare_records();
   destroy_heap_and_resource(heap_mem, NULL);
}

/* ---- 9. 视频格式（NV12、P010、YUY2、AYUV）--------------------------------- */

/* 视频纹理的期望布局：逐项按格式的平面排布公式算出：行距按 256 字节对齐（宽 ×
 * 每像素字节，NV12 取 1、P010 取 2、YUY2 取 2 且宽减半、AYUV 取 4），对齐高度取
 * 高按 64 对齐；两个平面的偏移是行距 × 对齐高度（色度高度减半），层大小是两平面
 * 之和；数组步长与总大小按层数累加，分配大小按 64 KiB 取整。假后端的子资源查询
 * 按它交回，核对前端记下与交出的布局与期望相同。image_pipe 与 image_width 是建
 * 图像参数里的资源 pipe 格式与宽
 * （两平面格式取资源宽；单平面打包格式是平面 0 的取样别名，YUY2 的宽是像素宽的
 * 一半）；planes 是格式的平面数；castable 是可转换格式表的条数。 */
struct test_video_case {
   DXGI_FORMAT format;
   uint32_t width;
   uint32_t height;
   uint32_t layers;
   const char *name;
   enum pipe_format image_pipe;
   uint32_t image_width;
   uint32_t planes;
   unsigned castable;
   uint64_t row_pitch;
   uint32_t aligned_height;
   uint64_t plane_offset[2];
   uint64_t slice_size;
   uint64_t array_stride;
   uint64_t total_size;
   uint64_t allocation_size;
};

static const struct test_video_case video_cases[] = {
   {DXGI_FORMAT_NV12, 1920, 1080, 1, "NV12", PIPE_FORMAT_G8_B8R8_420_UNORM,
    1920, 2, 4, 2048, 1088, {0, 2228224}, 3342336, 0, 3342336, 3342336},
   {DXGI_FORMAT_NV12, 320, 240, 3, "NV12", PIPE_FORMAT_G8_B8R8_420_UNORM,
    320, 2, 4, 512, 256, {0, 131072}, 196608, 196608, 589824, 589824},
   {DXGI_FORMAT_P010, 1920, 1080, 3, "P010", PIPE_FORMAT_P016, 1920, 2, 5,
    3840, 1088, {0, 4177920}, 6266880, 6266880, 18800640, 18808832},
   /* 探针 -vres 的第一张与第四张纹理（开发板实测的形状）：NV12 与 P010 各
    * 64×64 单层（与期望布局表的 64×64 一行相同）。运行时给的资源标志是
    * SHADER_RESOURCE（0x10），布局是行主序（Layout=1）。 */
   {DXGI_FORMAT_NV12, 64, 64, 1, "NV12", PIPE_FORMAT_G8_B8R8_420_UNORM,
    64, 2, 4, 256, 64, {0, 16384}, 24576, 0, 24576, 65536},
   {DXGI_FORMAT_P010, 64, 64, 1, "P010", PIPE_FORMAT_P016, 64, 2, 5, 256, 64,
    {0, 16384}, 24576, 0, 24576, 65536},
   /* 探针 -vproc 的 vproc_yuy2_in 与 vproc_ayuv_in 的输入纹理（开发板实测的
    * 形状）：64×64 单层，资源标志 SHADER_RESOURCE（0x10）、布局 UNDEFINED。
    * 单平面打包格式只有平面 0，层大小是行距 × 对齐高度取整 4096；建出的图像是
    * 平面 0 的取样别名，YUY2 的宽减半。 */
   {DXGI_FORMAT_YUY2, 64, 64, 1, "YUY2", PIPE_FORMAT_R8G8B8A8_UNORM, 32, 1, 4,
    256, 64, {0, 0}, 16384, 0, 16384, 65536},
   {DXGI_FORMAT_AYUV, 64, 64, 1, "AYUV", PIPE_FORMAT_R8G8B8A8_UNORM, 64, 1, 3,
    256, 64, {0, 0}, 16384, 0, 16384, 65536},
};

/* 假后端交回的子资源布局：取当前用例的期望布局；plane 1 的偏移另加
 * video_sub_shift，供"两侧布局不一致"的用例注入。 */
static const struct test_video_case *video_case;
static uint64_t video_sub_shift;

static HRESULT
video_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                  unsigned mip, unsigned layer,
                  struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   (void)mip;
   if (image == NULL || out_info == NULL || video_case == NULL)
      return E_FAIL;

   memset(out_info, 0, sizeof(*out_info));
   out_info->offset = video_case->plane_offset[plane] +
                      (uint64_t)layer * video_case->array_stride +
                      (plane == 1 ? video_sub_shift : 0);
   out_info->size = video_case->slice_size;
   out_info->row_pitch = video_case->row_pitch;
   out_info->depth_pitch = video_case->slice_size;
   out_info->array_pitch = video_case->array_stride;
   return S_OK;
}

/* 假后端记下的建图像参数（视频路线的四项另记）。 */
struct test_video_params {
   unsigned calls;
   uint32_t layout_mask;
   uint32_t create_flags;
   uint32_t usage;
   uint32_t format;
   uint64_t width;
   uint32_t height;
   uint32_t layers;
   uint32_t mip_levels;
   uint32_t sample_count;
   uint64_t row_pitch;
   uint32_t plane_count;
   uint64_t plane_offset[2];
   uint64_t array_pitch;
   uint32_t castable_count;
};

static struct test_video_params video_query_params;
static struct test_video_params video_create_params;

static void
video_record_params(struct test_video_params *rec,
                    const struct d3d12_image_params *params)
{
   if (params == NULL)
      return;
   rec->calls++;
   rec->layout_mask = params->layout_mask;
   rec->create_flags = params->create_flags;
   rec->usage = params->usage;
   rec->format = (uint32_t)params->format;
   rec->width = params->width;
   rec->height = params->height;
   rec->layers = params->depth_or_layers;
   rec->mip_levels = params->mip_levels;
   rec->sample_count = params->sample_count;
   rec->row_pitch = params->row_pitch;
   rec->plane_count = params->plane_count;
   rec->plane_offset[0] = params->plane_offset[0];
   rec->plane_offset[1] = params->plane_offset[1];
   rec->array_pitch = params->array_pitch;
   rec->castable_count = params->castable_format_count;
}

/* 视频查询：先经假后端记下这次调用，再交回比布局总大小小的字节数（两平面格式
 * 取平面 1 的起点，单平面格式取行距 × 资源高度，都与 PanVK 按平面高度算出的大
 * 小同一量级），分配大小因此由公共层布局的总大小定。 */
static HRESULT
video_query(struct d3d12_device *dev,
            const struct d3d12_image_params *params,
            struct d3d12_texture_info *out_info)
{
   struct d3d12_texture_info fake;
   HRESULT hr;

   video_record_params(&video_query_params, params);
   hr = d3d12_fake_backend_table()->image_query(dev, params, &fake);
   if (FAILED(hr) || params == NULL || out_info == NULL)
      return FAILED(hr) ? hr : E_FAIL;

   *out_info = (struct d3d12_texture_info){
      .size = params->plane_count > 1 ? params->plane_offset[1]
                                      : params->row_pitch * params->height,
      .alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      .layout = D3D12_IMAGE_LAYOUT_LINEAR,
      .plane_count = params->plane_count,
   };
   return S_OK;
}

static HRESULT
video_create(struct d3d12_device *dev,
             const struct d3d12_image_params *params, void *memory,
             uint64_t offset, void **out_image, uint64_t *out_address)
{
   (void)dev;
   video_record_params(&video_create_params, params);
   return d3d12_fake_backend_table()->image_create(dev, params, memory, offset,
                                                   out_image, out_address);
}

static struct d3d12_device_backend video_backend;

/* 视频纹理用例的用途位：建资源与回收的两项恒有；带 SHADER_RESOURCE 标志的描述
 * 另加采样（d3d12_layout_rules_image_params）。 */
#define D3D12_VIDEO_TEST_USAGE \
   (D3D12_IMAGE_USAGE_TRANSFER_SRC | D3D12_IMAGE_USAGE_TRANSFER_DST)

static void
check_video_params(const struct test_video_params *rec,
                   const struct test_video_case *c, uint32_t usage)
{
   CHECK(rec->calls == 1);
   CHECK(rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR);
   CHECK(rec->create_flags == (D3D12_IMAGE_CREATE_MUTABLE_FORMAT |
                               D3D12_IMAGE_CREATE_EXTENDED_USAGE));
   CHECK(rec->usage == usage);
   CHECK(rec->format == (uint32_t)c->image_pipe);
   CHECK(rec->width == c->image_width && rec->height == c->height);
   CHECK(rec->layers == c->layers);
   CHECK(rec->mip_levels == 1);
   CHECK(rec->sample_count == 1);
   CHECK(rec->row_pitch == c->row_pitch);
   CHECK(rec->plane_count == c->planes);
   CHECK(rec->plane_offset[0] == c->plane_offset[0]);
   CHECK(rec->plane_offset[1] == c->plane_offset[1]);
   CHECK(rec->array_pitch == c->array_stride);
   CHECK(rec->castable_count == c->castable);
}

/* 视频纹理的三条路径：分配信息只查视频线性一个掩码、建立时交给后端的参数与
 * 期望布局一致、分配大小是布局总大小按 64 KiB 取整、纹理记下的布局与期望布局一致、布局
 * 行写出全部字段；建成之后两个分配信息查询与子资源查询按同一布局回答。最后注入
 * 一次"平面 1 的偏移差 256"，核对建资源回 E_FAIL、写一行原因并拆掉图像。 */
static void
case_video_texture(void)
{
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_SUBRESOURCE_INFO sub_info;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_video_res_layout layout;
   D3D12DDI_HRESOURCE hResource;
   char expect[256];
   unsigned i;

   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;

   video_backend = *d3d12_fake_backend_table();
   video_backend.image_query = video_query;
   video_backend.image_create = video_create;
   video_backend.image_subresource = video_subresource;

   for (i = 0; i < sizeof(video_cases) / sizeof(video_cases[0]); i++) {
      const struct test_video_case *c = &video_cases[i];

      video_case = c;
      video_sub_shift = 0;
      desc = texture_desc(D3D12DDI_RT_TEXTURE2D, c->format, c->width, c->height,
                          c->layers, 1, 1, D3D12DDI_RESOURCE_FLAG_0003_NONE);

      /* 分配信息：只查一次，掩码是视频线性，对齐 64 KiB。 */
      prepare();
      memset(&video_query_params, 0, sizeof(video_query_params));
      dev_mem.backend = &video_backend;
      query_allocation_info(&desc, 0, &info);
      check_texture_allocation_info(&info, c->allocation_size,
                                    D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                    D3D12DDI_TL_ROW_MAJOR);
      CHECK(d3d12_fake_backend_image_call_count() == 1);
      check_video_params(&video_query_params, c, D3D12_VIDEO_TEST_USAGE);

      /* 建立：按分配信息的大小建提交纹理。 */
      prepare();
      memset(&video_create_params, 0, sizeof(video_create_params));
      dev_mem.backend = &video_backend;
      heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                                  c->allocation_size);
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                     resource_mem) == S_OK);
      check_video_params(&video_create_params, c, D3D12_VIDEO_TEST_USAGE);
      CHECK(resource->size == c->allocation_size);
      CHECK(resource->texture.allocation_alignment ==
            D3D12_LAYOUT_ALIGNMENT_DEFAULT);
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);
      CHECK(resource->texture.plane_count == c->planes);

      /* 纹理对象记下的布局与期望布局逐项相同。 */
      memset(&layout, 0xa5, sizeof(layout));
      CHECK(d3d12_video_res_layout_get(resource, &layout));
      CHECK(layout.format == c->format);
      CHECK(layout.width == c->width && layout.height == c->height);
      CHECK(layout.layers == c->layers);
      CHECK(layout.kind == D3D12_VIDEO_RES_KIND_PLAIN);
      CHECK(layout.row_pitch == c->row_pitch);
      CHECK(layout.aligned_height == c->aligned_height);
      CHECK(layout.plane_offset[0] == c->plane_offset[0]);
      CHECK(layout.plane_offset[1] == c->plane_offset[1]);
      CHECK(layout.slice_size == c->slice_size);
      CHECK(layout.array_stride == c->array_stride);
      CHECK(layout.total_size == c->total_size);
      CHECK(layout.recon_slice_bytes == 0);

      /* 布局行写出全部字段。 */
      snprintf(expect, sizeof(expect),
               "video texture %p format=%s %ux%u layers=%u kind=plain "
               "row_pitch=%llu aligned_height=%u plane1_offset=%llu "
               "slice=%llu array_stride=%llu total=%llu",
               (void *)resource, c->name, c->width, c->height, c->layers,
               (unsigned long long)c->row_pitch, c->aligned_height,
               (unsigned long long)c->plane_offset[1],
               (unsigned long long)c->slice_size,
               (unsigned long long)c->array_stride,
               (unsigned long long)c->total_size);
      CHECK(sink_contains(expect));

      /* 已建资源的分配信息按同一布局回答。 */
      memset(&info, 0xa5, sizeof(info));
      core_table.pfnCheckExistingResourceAllocationInfo(make_device(), hResource,
                                                        &info);
      check_texture_allocation_info(&info, c->allocation_size,
                                    D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                    D3D12DDI_TL_ROW_MAJOR);

      /* 子资源信息：子资源号 = mip + 层 × mip 级数 + 平面 × mip 级数 × 层数，
       * 最后一个平面的第 0 层是平面号 × 层数这个下标（两平面格式取平面 1，
       * 单平面打包格式只有平面 0）；交出的偏移、行距与片距就是布局里的那一份。 */
      memset(&sub_info, 0xa5, sizeof(sub_info));
      core_table.pfnCheckSubresourceInfo(make_device(), hResource,
                                         (c->planes - 1u) * c->layers,
                                         &sub_info);
      CHECK(sub_info.Offset == c->plane_offset[c->planes - 1]);
      CHECK(sub_info.RowStride == c->row_pitch);
      CHECK(sub_info.DepthStride == c->slice_size);

      destroy_heap_and_resource(heap_mem, resource_mem);
      CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
      check_allocations_balanced();
   }

   /* 平面 1 的偏移比期望多 256：建资源回 E_FAIL，写一行平面、字段与两边的值，
    * 图像已拆，对象保持为零值。 */
   video_case = &video_cases[0];
   video_sub_shift = 256;
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, video_cases[0].format,
                       video_cases[0].width, video_cases[0].height,
                       video_cases[0].layers, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   prepare();
   dev_mem.backend = &video_backend;
   heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                               video_cases[0].allocation_size);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_FAIL);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   CHECK(last_image_call_named("image:destroy") != NULL);
   snprintf(expect, sizeof(expect),
            "plane 1 offset is %llu, the layout asks %llu",
            (unsigned long long)(video_cases[0].plane_offset[1] + 256),
            (unsigned long long)video_cases[0].plane_offset[1]);
   CHECK(sink_contains(expect));
   video_sub_shift = 0;
   video_case = NULL;
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations_balanced();
}

/* 行主序布局（开发板实测 Layout=1，即 D3D12DDI_TL_ROW_MAJOR）：运行时给视频平面
 * 纹理交的就是它。五种描述都收下，分配信息、建图像参数与建成后记下的布局都与
 * UNDEFINED 布局的同一尺寸逐项相同：布局仍由公共层算，不按描述给的行距。标志取
 * 开发板实测的 SHADER_RESOURCE（0x10），用途位因此另含采样。 */
static void
case_video_layout_row_major(void)
{
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_video_res_layout layout;
   unsigned i;

   video_backend = *d3d12_fake_backend_table();
   video_backend.image_query = video_query;
   video_backend.image_create = video_create;
   video_backend.image_subresource = video_subresource;

   for (i = 0; i < sizeof(video_cases) / sizeof(video_cases[0]); i++) {
      const struct test_video_case *c = &video_cases[i];

      video_case = c;
      video_sub_shift = 0;
      desc = texture_desc(D3D12DDI_RT_TEXTURE2D, c->format, c->width, c->height,
                          c->layers, 1, 1,
                          D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
      desc.Layout = D3D12DDI_TL_ROW_MAJOR;

      prepare();
      memset(&video_query_params, 0, sizeof(video_query_params));
      dev_mem.backend = &video_backend;
      query_allocation_info(&desc, 0, &info);
      check_texture_allocation_info(&info, c->allocation_size,
                                    D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                    D3D12DDI_TL_ROW_MAJOR);
      check_video_params(
         &video_query_params, c,
         D3D12_VIDEO_TEST_USAGE | D3D12_IMAGE_USAGE_SAMPLED);

      prepare();
      memset(&video_create_params, 0, sizeof(video_create_params));
      dev_mem.backend = &video_backend;
      heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                                  c->allocation_size);
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                     resource_mem) == S_OK);
      check_video_params(
         &video_create_params, c,
         D3D12_VIDEO_TEST_USAGE | D3D12_IMAGE_USAGE_SAMPLED);
      CHECK(resource->desc.Layout == D3D12DDI_TL_ROW_MAJOR);
      CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR);

      memset(&layout, 0xa5, sizeof(layout));
      CHECK(d3d12_video_res_layout_get(resource, &layout));
      CHECK(layout.row_pitch == c->row_pitch);
      CHECK(layout.aligned_height == c->aligned_height);
      CHECK(layout.plane_offset[0] == c->plane_offset[0]);
      CHECK(layout.plane_offset[1] == c->plane_offset[1]);
      CHECK(layout.slice_size == c->slice_size);
      CHECK(layout.array_stride == c->array_stride);
      CHECK(layout.total_size == c->total_size);
      CHECK(layout.recon_slice_bytes == 0);

      destroy_heap_and_resource(heap_mem, resource_mem);
      CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
      check_allocations_balanced();
   }

   video_case = NULL;
   dev_mem.backend = d3d12_fake_backend_table();
}

/* ---- 10. 两个只供参考的标志（解码参考帧与编码重建帧） ---------------------- */

/* 编码只供参考 NV12 1920×1080：层大小取公共层的层大小（3342336）与重建帧
 * 字节数的较大者，期望值按被测的同一编码库函数求出，不由本文件手写；层数取单层
 * 与两层各一例，两层的层距就是放大后的层大小。解码只供参考 P010 1920×1080 三层
 * 的布局与普通 P010 相同（video_cases[2]）。编码库尺寸界外的两个形状（宽超上限、
 * 高低于下限）在建资源与分配信息两处都拒绝，原因行写库的短名。 */
static void
case_video_reference_only(void)
{
   const struct test_video_case *decode = &video_cases[2];
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_video_res_layout layout;
   struct test_video_case enc;
   char expect[256];
   uint64_t recon;
   uint64_t layer;
   unsigned enc_layers;
   int code;

   code = d3d12_video_enc_recon_slice_bytes(1920, 1080, &recon);
   CHECK(code == 0);
   layer = d3d12_video_res_layer_bytes(video_cases[0].slice_size, recon);
   CHECK(layer >= video_cases[0].slice_size);
   CHECK(layer % D3D12_VIDEO_ENC_RECON_ALIGN == 0);

   for (enc_layers = 1; enc_layers <= 2; enc_layers++) {
      memset(&enc, 0, sizeof(enc));
      enc.format = DXGI_FORMAT_NV12;
      enc.width = 1920;
      enc.height = 1080;
      enc.layers = enc_layers;
      enc.name = "NV12";
      enc.image_pipe = video_cases[0].image_pipe;
      enc.image_width = video_cases[0].image_width;
      enc.planes = video_cases[0].planes;
      enc.castable = video_cases[0].castable;
      enc.row_pitch = video_cases[0].row_pitch;
      enc.aligned_height = video_cases[0].aligned_height;
      enc.plane_offset[0] = 0;
      enc.plane_offset[1] = video_cases[0].plane_offset[1];
      enc.slice_size = layer;
      enc.array_stride = enc_layers > 1 ? layer : 0;
      enc.total_size = layer * enc_layers;
      enc.allocation_size = (enc.total_size + 65535) / 65536 * 65536;

      video_case = &enc;
      video_sub_shift = 0;
      desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_NV12, 1920, 1080,
                          enc_layers, 1, 1,
                          D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY);

      /* 分配信息：层大小放大后的总大小按 64 KiB 取整，只查视频线性一个掩码。 */
      prepare();
      memset(&video_query_params, 0, sizeof(video_query_params));
      dev_mem.backend = &video_backend;
      query_allocation_info(&desc, 0, &info);
      check_texture_allocation_info(&info, enc.allocation_size,
                                    D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                    D3D12DDI_TL_ROW_MAJOR);
      CHECK(d3d12_fake_backend_image_call_count() == 1);
      check_video_params(&video_query_params, &enc, D3D12_VIDEO_TEST_USAGE);

      /* 建立：交给后端的层距取放大后的层大小（单层为 0）。 */
      prepare();
      memset(&video_create_params, 0, sizeof(video_create_params));
      dev_mem.backend = &video_backend;
      heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                                  enc.allocation_size);
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                     resource_mem) == S_OK);
      check_video_params(&video_create_params, &enc, D3D12_VIDEO_TEST_USAGE);
      CHECK(resource->size == enc.allocation_size);

      /* 纹理对象记下的布局：种类、层大小与重建帧字节数。 */
      memset(&layout, 0xa5, sizeof(layout));
      CHECK(d3d12_video_res_layout_get(resource, &layout));
      CHECK(layout.kind == D3D12_VIDEO_RES_KIND_ENCODE_REF);
      CHECK(layout.slice_size == layer);
      CHECK(layout.array_stride == enc.array_stride);
      CHECK(layout.total_size == enc.total_size);
      CHECK(layout.recon_slice_bytes == recon);

      /* 布局行：kind=encode-ref 带 recon_slice。 */
      snprintf(expect, sizeof(expect),
               "video texture %p format=NV12 1920x1080 layers=%u "
               "kind=encode-ref row_pitch=2048 aligned_height=%u "
               "plane1_offset=%llu slice=%llu array_stride=%llu total=%llu "
               "recon_slice=%llu",
               (void *)resource, enc_layers, enc.aligned_height,
               (unsigned long long)enc.plane_offset[1],
               (unsigned long long)layer,
               (unsigned long long)enc.array_stride,
               (unsigned long long)enc.total_size,
               (unsigned long long)recon);
      CHECK(sink_contains(expect));

      destroy_heap_and_resource(heap_mem, resource_mem);
      CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
      check_allocations_balanced();
   }

   /* 解码只供参考 P010 1920×1080 三层：布局与普通 P010 相同，kind=decode-ref。 */
   video_case = decode;
   video_sub_shift = 0;
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_P010, 1920, 1080, 3,
                       1, 1,
                       D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY);
   prepare();
   memset(&video_create_params, 0, sizeof(video_create_params));
   dev_mem.backend = &video_backend;
   heap_desc = board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                               decode->allocation_size);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                   resource_mem) == S_OK);
   check_video_params(&video_create_params, decode, D3D12_VIDEO_TEST_USAGE);
   memset(&layout, 0xa5, sizeof(layout));
   CHECK(d3d12_video_res_layout_get(resource, &layout));
   CHECK(layout.kind == D3D12_VIDEO_RES_KIND_DECODE_REF);
   CHECK(layout.slice_size == decode->slice_size);
   CHECK(layout.array_stride == decode->array_stride);
   CHECK(layout.total_size == decode->total_size);
   CHECK(layout.recon_slice_bytes == 0);
   snprintf(expect, sizeof(expect),
            "video texture %p format=P010 1920x1080 layers=3 kind=decode-ref "
            "row_pitch=%llu aligned_height=%u plane1_offset=%llu slice=%llu "
            "array_stride=%llu total=%llu",
            (void *)resource, (unsigned long long)decode->row_pitch,
            decode->aligned_height,
            (unsigned long long)decode->plane_offset[1],
            (unsigned long long)decode->slice_size,
            (unsigned long long)decode->array_stride,
            (unsigned long long)decode->total_size);
   CHECK(sink_contains(expect));

   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();

   /* 编码库的尺寸界外：宽 4098 超上限，高 62 低于下限（都是偶宽高的合法视频
    * 描述）。期望的短名按库的同一函数求出；两处拒绝都没有后端调用。 */
   {
      static const unsigned bad_sizes[2][2] = {{4098, 2304}, {64, 62}};
      unsigned i;

      for (i = 0; i < 2; i++) {
         uint64_t bytes;

         code = d3d12_video_enc_recon_slice_bytes(bad_sizes[i][0],
                                                   bad_sizes[i][1], &bytes);
         CHECK(code != 0);
         snprintf(expect, sizeof(expect), "reason=%s (code %u)",
                  venc_h264_layout_reason_name((uint32_t)code),
                  (uint32_t)code);

         desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_NV12,
                             bad_sizes[i][0], bad_sizes[i][1], 1, 1, 1,
                             D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY);
         prepare();
         dev_mem.backend = &video_backend;
         CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                        resource_mem) == E_INVALIDARG);
         CHECK(sink_contains(expect));
         CHECK(d3d12_fake_backend_image_call_count() == 0);
         CHECK(memory_zero(resource_mem, sizeof(resource_mem)));

         prepare();
         query_allocation_info(&desc, 0, &info);
         check_unsupported_allocation_info(&info);
         CHECK(sink_contains(expect));
      }
   }

   video_case = NULL;
   dev_mem.backend = d3d12_fake_backend_table();
   check_allocations_balanced();
}

/* ---- 11. 采样器反馈图 ------------------------------------------------------ */

/* 反馈图的描述：二维、单采样、UNKNOWN 布局、UAV 与 SAMPLER_FEEDBACK 位；mip
 * 区域每一维 2 的幂、不小于 4。形状按填充公式与 11 节的用例一致。 */
static D3D12DDIARG_CREATERESOURCE_0109
feedback_desc(DXGI_FORMAT format, uint64_t width, unsigned height,
              unsigned mips, unsigned layers, unsigned rw, unsigned rh)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(D3D12DDI_RT_TEXTURE2D, format, width, height, layers, mips, 1,
                   (D3D12DDI_RESOURCE_FLAGS_0003)(
                      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                      D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK));

   desc.SamplerFeedbackMipRegion.Width = rw;
   desc.SamplerFeedbackMipRegion.Height = rh;
   desc.SamplerFeedbackMipRegion.Depth = 1;
   return desc;
}

/* 反馈图的建资源、分配信息与普通纹理的对照。假后端交回 9800 字节（35×35 的
 * R32G32_UINT 每像素 8 字节，35×35×8 = 9800），分配按
 * 64 KiB 取整。 */
static void
case_sampler_feedback(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   struct d3d12_texture_feedback feedback;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_image_call *rec;

   /* MinMip 256×256、区域 8×8、9 级 mip：私有图像 35×35、1 级、R32G32_UINT
    * （填充尺寸 35×35）；原描述的 256×256 与 9 级 mip 保留在资源描述里
    * 供运行时查询，子资源个数是 9。 */
   desc = feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 9,
                        1, 8, 8);
   prepare();
   d3d12_fake_backend_set_image_query_result(
      9800, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   rec = last_image_call_named("image:create");
   CHECK(rec != NULL && rec->type == (uint32_t)D3D12DDI_RT_TEXTURE2D);
   CHECK(rec != NULL && rec->format == (uint32_t)PIPE_FORMAT_R32G32_UINT);
   CHECK(rec != NULL && rec->width == 35 && rec->height == 35);
   CHECK(rec != NULL && rec->depth_or_layers == 1 && rec->mip_levels == 1);
   CHECK(rec != NULL && rec->sample_count == 1);
   CHECK(rec != NULL &&
         rec->usage == (D3D12_IMAGE_USAGE_TRANSFER_SRC |
                        D3D12_IMAGE_USAGE_TRANSFER_DST |
                        D3D12_IMAGE_USAGE_SAMPLED | D3D12_IMAGE_USAGE_STORAGE));
   CHECK(rec != NULL && rec->create_flags == 0);
   CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC);
   CHECK(resource->size == TEST_IMAGE_SIZE);
   CHECK(resource->texture.allocation_alignment ==
         D3D12_LAYOUT_ALIGNMENT_DEFAULT);
   CHECK(resource->texture.layout == D3D12_IMAGE_LAYOUT_U_INTERLEAVED);
   CHECK(resource->texture.subresource_count == 9);
   CHECK(resource->desc.Width == 256 && resource->desc.Height == 256 &&
         resource->desc.MipLevels == 9 &&
         resource->desc.DepthOrArraySize == 1);
   CHECK(d3d12_texture_is_feedback(resource));
   CHECK(d3d12_texture_feedback_info(resource, &feedback));
   CHECK(feedback.kind == D3D12_TEXTURE_FEEDBACK_KIND_MIN_MIP);
   CHECK(feedback.region_width == 8 && feedback.region_height == 8 &&
         feedback.region_depth == 1);
   CHECK(feedback.padded_width == 35 && feedback.padded_height == 35);
   CHECK(sink_contains("sampler feedback texture"));
   CHECK(sink_contains("R32G32_UINT image 35x35, 1 mip"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();

   /* 分配信息：两个掩码（不用 AFBC 与仅线性）各查一次，同一份建图像参数；
    * 大小按 64 KiB 取整，对齐 64 KiB，Layout 写 UNDEFINED。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(
      9800, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   query_allocation_info(&desc, 0, &info);
   check_texture_allocation_info(&info, TEST_IMAGE_SIZE,
                                 D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                 D3D12DDI_TL_UNDEFINED);
   CHECK(image_call_count_named("image:query") == 2);
   rec = image_call(0);
   CHECK(rec != NULL &&
         rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC &&
         rec->format == (uint32_t)PIPE_FORMAT_R32G32_UINT &&
         rec->width == 35 && rec->height == 35 && rec->mip_levels == 1);
   rec = image_call(1);
   CHECK(rec != NULL &&
         rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY &&
         rec->format == (uint32_t)PIPE_FORMAT_R32G32_UINT &&
         rec->width == 35 && rec->height == 35 && rec->mip_levels == 1);
   CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));

   /* MipRegionUsed 100×100、区域 8×8、7 级 mip、数组 2：私有图像 19×19、2 层
    * （填充尺寸 19×19）；D3D 子资源个数是 7 × 2 = 14。 */
   desc = feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE, 100,
                        100, 7, 2, 8, 8);
   prepare();
   d3d12_fake_backend_set_image_query_result(
      9800, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   rec = last_image_call_named("image:create");
   CHECK(rec != NULL && rec->width == 19 && rec->height == 19);
   CHECK(rec != NULL && rec->depth_or_layers == 2 && rec->mip_levels == 1);
   CHECK(resource->texture.subresource_count == 14);
   CHECK(resource->desc.DepthOrArraySize == 2 && resource->desc.MipLevels == 7);
   CHECK(d3d12_texture_is_feedback(resource));
   CHECK(d3d12_texture_feedback_info(resource, &feedback));
   CHECK(feedback.kind == D3D12_TEXTURE_FEEDBACK_KIND_MIP_REGION_USED);
   CHECK(feedback.padded_width == 19 && feedback.padded_height == 19);
   CHECK(sink_contains("R32G32_UINT image 19x19, 1 mip"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* 同尺寸的普通纹理 R8G8B8A8_UNORM：建图像参数与反馈图之前逐字段相同（256×256、
    * 1 级 mip、ALL 掩码、可变格式位、传输与采样用途），且不是反馈图。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 plain =
         texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                      256, 1, 1, 1,
                      D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);

      prepare();
      CHECK(create_heap_and_resource(&heap_desc, &plain, heap_mem,
                                     resource_mem) == S_OK);
      rec = last_image_call_named("image:create");
      CHECK(rec != NULL &&
            rec->format ==
               (uint32_t)d3d12_format_resource_pipe(plain.Format, false));
      CHECK(rec != NULL && rec->width == 256 && rec->height == 256 &&
            rec->mip_levels == 1 && rec->depth_or_layers == 1);
      CHECK(rec != NULL && rec->layout_mask == D3D12_IMAGE_LAYOUT_MASK_ALL);
      CHECK(rec != NULL &&
            rec->create_flags == D3D12_IMAGE_CREATE_MUTABLE_FORMAT);
      CHECK(rec != NULL &&
            rec->usage == (D3D12_IMAGE_USAGE_TRANSFER_SRC |
                           D3D12_IMAGE_USAGE_TRANSFER_DST |
                           D3D12_IMAGE_USAGE_SAMPLED));
      CHECK(!d3d12_texture_is_feedback(resource));
      CHECK(!d3d12_texture_feedback_info(resource, &feedback));
      destroy_heap_and_resource(heap_mem, resource_mem);
      check_allocations_balanced();
   }

   /* 拒绝：区域 2×4 在描述校验处拒绝并写出字段与原值，后端一张图像也没有建。 */
   desc = feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 9,
                        1, 2, 4);
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(image_call_count_named("image:create") == 0);
   CHECK(sink_contains("SamplerFeedbackMipRegion.Width=2 (mip region "
                       "width/height is less than 4)"));
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
}

/* 本次记录里格式为 PIPE_FORMAT_NONE 的图像查询条数。反馈图的共享描述若按普通
 * 纹理查询，会以两种不透明格式换出的格式 0 查询一次。 */
static int
image_query_none_format_count(void)
{
   int count = d3d12_fake_backend_image_call_count();
   int i, matches = 0;

   if (count > D3D12_FAKE_BACKEND_IMAGE_CALLS)
      count = D3D12_FAKE_BACKEND_IMAGE_CALLS;
   for (i = 0; i < count; i++) {
      const struct d3d12_fake_backend_image_call *rec = image_call(i);

      if (rec != NULL && strcmp(rec->name, "image:query") == 0 &&
          rec->format == (uint32_t)PIPE_FORMAT_NONE)
         matches++;
   }
   return matches;
}

/* 开发板实测输入：系统自带的运行时对两种反馈图交下 Flags=0x98
 * （SIMULTANEOUS_ACCESS | SHADER_RESOURCE | UNORDERED_ACCESS），不带
 * SAMPLER_FEEDBACK（0x800）。形状取开发板探针的两张反馈图（格式 189 256×256、
 * 9 级、1 层；格式 190 100×100、7 级、2 层；区域都是 8×8×1）。分配信息、提交
 * 与放置三条路都按反馈图收下，大小与带 0x800 的同一描述相同；共享描述不对反馈
 * 图做普通图像查询。普通格式带 0x800 与缓冲带 0x800 仍拒绝。 */
static void
case_sampler_feedback_board(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc_0x800;
   D3D12DDIARG_CREATERESOURCE_0109 buffer;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info_0x800;
   struct d3d12_texture_feedback feedback;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_image_call *rec;

   desc = feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 9,
                        1, 8, 8);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98;
   desc_0x800 = desc;
   desc_0x800.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x898;

   /* 分配信息：0x98 与 0x898 回答相同，不是 UINT64_MAX。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(
      9800, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   query_allocation_info(&desc, 0, &info);
   check_texture_allocation_info(&info, TEST_IMAGE_SIZE,
                                 D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                 D3D12DDI_TL_UNDEFINED);
   CHECK(info.ResourceDataSize != ~(UINT64)0);
   prepare();
   d3d12_fake_backend_set_image_query_result(
      9800, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   query_allocation_info(&desc_0x800, 0, &info_0x800);
   CHECK(memcmp(&info, &info_0x800, sizeof(info)) == 0);

   /* 提交资源：按反馈图建 35×35 的 R32G32_UINT 私有图像；共享描述一步不以
    * 格式 0 查询。 */
   prepare();
   d3d12_fake_backend_set_image_query_result(
      9800, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   rec = last_image_call_named("image:create");
   CHECK(rec != NULL && rec->format == (uint32_t)PIPE_FORMAT_R32G32_UINT);
   CHECK(rec != NULL && rec->width == 35 && rec->height == 35 &&
         rec->mip_levels == 1 && rec->depth_or_layers == 1);
   CHECK(image_query_none_format_count() == 0);
   CHECK(resource->size == TEST_IMAGE_SIZE);
   CHECK(d3d12_texture_is_feedback(resource));
   CHECK(d3d12_texture_feedback_info(resource, &feedback));
   CHECK(feedback.kind == D3D12_TEXTURE_FEEDBACK_KIND_MIN_MIP);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* 放置资源：同一描述放在 64 KiB 堆的偏移 0。 */
   CHECK(create_placed_image(&desc, 0, TEST_IMAGE_SIZE,
                             D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, 9800,
                             D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1) == S_OK);
   rec = last_image_call_named("image:create");
   CHECK(rec != NULL && rec->format == (uint32_t)PIPE_FORMAT_R32G32_UINT &&
         rec->width == 35 && rec->height == 35);
   CHECK(d3d12_texture_is_feedback(resource));
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 格式 190 100×100、7 级、2 层，Flags=0x98：私有图像 19×19、2 层。 */
   desc = feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE, 100,
                        100, 7, 2, 8, 8);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98;
   prepare();
   d3d12_fake_backend_set_image_query_result(
      9800, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   query_allocation_info(&desc, 0, &info);
   check_texture_allocation_info(&info, TEST_IMAGE_SIZE,
                                 D3D12_LAYOUT_ALIGNMENT_DEFAULT,
                                 D3D12DDI_TL_UNDEFINED);
   prepare();
   d3d12_fake_backend_set_image_query_result(
      9800, D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      D3D12_IMAGE_LAYOUT_U_INTERLEAVED, 1);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   rec = last_image_call_named("image:create");
   CHECK(rec != NULL && rec->width == 19 && rec->height == 19 &&
         rec->depth_or_layers == 2 && rec->mip_levels == 1);
   CHECK(image_query_none_format_count() == 0);
   CHECK(resource->texture.subresource_count == 14);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* 普通格式 28 带 0x800：分配信息写 UINT64_MAX，建资源按 Format 拒绝，后端
    * 一张图像也没有建。 */
   desc = texture_desc(D3D12DDI_RT_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 256,
                       256, 1, 9, 1, (D3D12DDI_RESOURCE_FLAGS_0003)0x898);
   prepare();
   query_allocation_info(&desc, 0, &info);
   check_unsupported_allocation_info(&info);
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(image_call_count_named("image:create") == 0);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();

   /* 缓冲带 0x800：分配信息写 UINT64_MAX。 */
   buffer = buffer_desc();
   buffer.Flags = D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   prepare();
   query_allocation_info(&buffer, 0, &info);
   CHECK(info.ResourceDataSize == ~(UINT64)0);
}

int
main(void)
{
   struct d3d12_device_live_counts live;

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
   setup_table();

   case_table_and_size();
   case_committed_2d();
   case_runtime_filled_row_major();
   case_dimensions();
   case_placement();
   case_alias_shape();
   case_alias_overlap();
   case_alias_allocation_max();
   case_failures();
   case_residency();
   case_cpu_visible();
   case_cpu_visible_depth_stencil();
   case_msaa_board();
   case_cpu_board();
   case_cpu_shapes();
   case_row_major();
   case_allocation_info();
   case_allocation_info_layouts();
   case_existing_allocation_info();
   case_tight_texture();
   case_subresource_info();
   case_afbc_header_range();
   case_afbc_header_slices();
   case_video_texture();
   case_video_layout_row_major();
   case_video_reference_only();
   case_sampler_feedback();
   case_sampler_feedback_board();
   case_threads();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_texture_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
