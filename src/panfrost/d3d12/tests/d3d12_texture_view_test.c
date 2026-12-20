/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 纹理对象视图缓存的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测的是 d3d12_texture_view.c：纹理对象的视图表按视图参数查找，没有时经设备
 * 后端表的 image_view_create 建出并插入。纹理用假后端与假运行时的核心层分配
 * 回调建出（PC 上没有本驱动的适配器，真的 PanVK 图像与视图无法创建）；视图的
 * 参数与描述由假后端记录与交出（模块文档 docs/d3d12/textures/texture-views/）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 命中：同参数第二次取视图时视图个数与建立次数都不变，交回的句柄与两份
 *      描述与第一次相同；最小 LOD 不同的描述命中同一个视图。
 *   2. 新建：视图类别或 mip、层范围不同的参数各建一个新视图，后端收到的建视图
 *      参数与交下去的一致。
 *   3. 失败：建视图失败时不插入、不留下的对象，键指向别的资源或另一张图像时
 *      拒绝；失败之后同一参数可以重试成功。
 *   4. 并发：两个线程对同一纹理交错各取 1000 次，视图个数与建立次数相等。
 *   5. 销毁：拆纹理之后图像与视图的建立与拆除次数相等，核心层分配配平，资源
 *      私有内存为零值。
 *   6. 渲染目标视图与深度模板视图：每种视图维度的 56 字节载荷逐字段与逐字节
 *      核对（含所属资源对象的地址与该 mip 的宽高，字节位置按偏移断言核对），
 *      缓冲 RTV 与 DSV、越界、族外格式、表外维度与目的堆类型不符各写空
 *      记录与原因，无类型资源配有名视图按格式族收下。记录之后的 16 字节视图
 *      参数在两类堆上是空视图，描述符拷贝之后载荷、所属堆地址与空视图一致。
 *      d3d12_texture_target_record_read 按类型读回整份载荷，类型不符、句柄
 *      为 0 与输出为空回假。
 *   7. 采样器反馈的无序访问视图：配对资源为空时与纹理 UAV 的空描述符逐字节
 *      相同；反馈句柄为空、反馈资源未建出时各写一行原因、写与纹理 UAV 的空描
 *      述符逐字节相同的描述符，同一原因只写第一次；一层与两层分别建二维与二维
 *      数组视图（R32G32_UINT、mip 0），同一组参数命中缓存；反馈句柄不是反馈图
 *      时写一行原因、写空描述符。
 * 文档：D12-TEX-TVIEW
 */

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_ddi_areas.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"
#include "d3d12_texture_view.h"

#include "util/format/u_format.h"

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

/* 并发用例用的空收集器：两个线程同时取视图时不去碰共享缓冲。 */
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

/* 日志缓冲里 sub 出现的次数。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t n = strlen(sub);
   int count = 0;

   while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += n;
   }
   return count;
}

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static struct d3d12_ddi_tables tables;

static uint64_t heap_mem[128];
static uint64_t resource_mem[96];
static uint64_t depth_heap_mem[128];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t depth_resource_mem[96];
static uint64_t typed_heap_mem[128];
static uint64_t typed_resource_mem[96];

/* 渲染目标视图与深度模板视图的用例各自建一张纹理：四种维度（一维、二维、
 * 三维、立方）与深度模板的三个维度各占一个槽位。 */
#define TARGET_SLOTS 8
static uint64_t target_heap_mem[TARGET_SLOTS][128];
static uint64_t target_resource_mem[TARGET_SLOTS][96];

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
   d3d12_ddi_area_textures(&table_list);
   d3d12_ddi_area_descriptors(&table_list);
   tables = table_list;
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

/* 每个用例从空记录开始：视图的建立与拆除次数按用例单独核对。 */
static void
prepare(void)
{
   prepare_records();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(resource_mem, 0, sizeof(resource_mem));
   memset(depth_heap_mem, 0, sizeof(depth_heap_mem));
   memset(depth_resource_mem, 0, sizeof(depth_resource_mem));
   memset(typed_heap_mem, 0, sizeof(typed_heap_mem));
   memset(typed_resource_mem, 0, sizeof(typed_resource_mem));
   memset(target_heap_mem, 0, sizeof(target_heap_mem));
   memset(target_resource_mem, 0, sizeof(target_resource_mem));
}

/* ---- 描述与调用辅助 -------------------------------------------------------- */

/* 运行时堆资源句柄与假运行时交回的分配句柄：与纹理对象的用例同一组开发板实测
 * 形状（hAllocation=0x40000740）。 */
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u

/* 假后端交回的图像大小是 64 KiB，堆按它取大小。 */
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

/* 用例的纹理：二维、64×64、2 层、4 级 mip、单采样、R8G8B8A8_UNORM，带渲染
 * 目标与无序访问标志，使 SRV、UAV、RTV 三类键都能在同一张纹理上换算。 */
static D3D12DDIARG_CREATERESOURCE_0109
cache_texture_desc(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 64;
   desc.Height = 64;
   desc.DepthOrArraySize = 2;
   desc.MipLevels = 4;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

/* 经设备核心表建设备与纹理：堆用 RT_DS_TEXTURES 位（纹理带渲染目标标志）。 */
static HRESULT
create_texture(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc = cache_texture_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = resource_mem;

   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_texture(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = resource_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 一张带模板的深度纹理：二维、64×64、2 层、2 级 mip、D24_UNORM_S8_UINT、
 * 深度模板标志。视图参数换 aspect 时要看资源标志与平面切片，用例用它与彩色
 * 纹理对照。 */
static D3D12DDIARG_CREATERESOURCE_0109
depth_texture_desc(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 64;
   desc.Height = 64;
   desc.DepthOrArraySize = 2;
   desc.MipLevels = 2;
   desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

/* 深度纹理建在 RT_DS_TEXTURES 堆上，与彩色纹理用同一套假后端。 */
static HRESULT
create_depth_texture(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc = depth_texture_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = depth_heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = depth_resource_mem;

   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_depth_texture(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = depth_heap_mem;
   hResource.pDrvPrivate = depth_resource_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 格式与资源标志由调用方给的两层纹理：无类型资源配有类型视图、三种深度格式
 * 配同格式的采样视图，以及不带深度模板标志的 R24G8 族资源，用例逐个建拆。 */
static HRESULT
create_format_texture(DXGI_FORMAT format, D3D12DDI_RESOURCE_FLAGS_0003 flags)
{
   /* 带深度模板标志的纹理放进 RT/DS 纹理堆，不带的放进非 RT/DS 纹理堆（堆标志
    * 与资源标志须相容）。 */
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc(
      ((unsigned)flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0
         ? D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES
         : D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
      TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = 64;
   resource_desc.Height = 64;
   resource_desc.DepthOrArraySize = 2;
   resource_desc.MipLevels = 2;
   resource_desc.Format = format;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = flags;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   resource_desc.CreateAtVirtualAddress = 0;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = typed_heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = typed_resource_mem;

   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_format_texture(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = typed_heap_mem;
   hResource.pDrvPrivate = typed_resource_mem;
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

/* 第 i 条图像调用条数为指定名字的条数；记录上限之外只计数，这里只数记录的。 */
static int
image_call_count_named(const char *name)
{
   int count = d3d12_fake_backend_image_call_count();
   int i, matches = 0;

   if (count > D3D12_FAKE_BACKEND_IMAGE_CALLS)
      count = D3D12_FAKE_BACKEND_IMAGE_CALLS;
   for (i = 0; i < count; i++) {
      const struct d3d12_fake_backend_image_call *rec =
         d3d12_fake_backend_image_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         matches++;
   }
   return matches;
}

static int
view_call_count_named(const char *name)
{
   int count = d3d12_fake_backend_view_call_count();
   int i, matches = 0;

   if (count > D3D12_FAKE_BACKEND_VIEW_CALLS)
      count = D3D12_FAKE_BACKEND_VIEW_CALLS;
   for (i = 0; i < count; i++) {
      const struct d3d12_fake_backend_view_call *rec =
         d3d12_fake_backend_view_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         matches++;
   }
   return matches;
}

/* ---- 键与视图参数 ---------------------------------------------------------- */

/* 一个视图键：资源取纹理对象的地址。类别、mip 与层范围由调用方给。 */
static struct d3d12_texture_view_params
view_key(unsigned view_class, unsigned base_mip, unsigned mip_count,
         unsigned base_layer, unsigned layer_count, float min_lod)
{
   struct d3d12_texture_view_params key;

   memset(&key, 0, sizeof(key));
   key.resource = resource_mem;
   key.view_class = view_class;
   key.format = DXGI_FORMAT_R8G8B8A8_UNORM;
   key.dimension = D3D12DDI_RD_TEXTURE2D;
   key.base_mip = base_mip;
   key.mip_count = mip_count;
   key.base_layer = base_layer;
   key.layer_count = layer_count;
   key.plane = 0;
   key.component_mapping =
      view_class == D3D12_TEXTURE_VIEW_CLASS_SRV
         ? D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY
         : 0;
   key.min_lod_fixed = d3d12_texture_view_min_lod_fixed(min_lod);
   return key;
}

/* 与上面那个键对应的一次建视图参数。格式取 pipe 值，维度与范围与键相同。 */
static struct d3d12_image_view_params
view_image_params(struct d3d12_texture_view_params key, uint32_t type)
{
   struct d3d12_image_view_params params;

   memset(&params, 0, sizeof(params));
   params.image =
      ((const struct d3d12_resource *)resource_mem)->texture.image;
   params.format = (uint32_t)PIPE_FORMAT_R8G8B8A8_UNORM;
   params.type = type;
   params.aspects = D3D12_IMAGE_ASPECT_COLOR;
   params.base_mip_level = key.base_mip;
   params.level_count = key.mip_count;
   params.base_array_layer = key.base_layer;
   params.layer_count = key.layer_count;
   params.components[0] = D3D12_IMAGE_VIEW_SWIZZLE_R;
   params.components[1] = D3D12_IMAGE_VIEW_SWIZZLE_G;
   params.components[2] = D3D12_IMAGE_VIEW_SWIZZLE_B;
   params.components[3] = D3D12_IMAGE_VIEW_SWIZZLE_A;
   return params;
}

static struct d3d12_texture_view_table *
view_table(void)
{
   return &((struct d3d12_resource *)resource_mem)->texture.views;
}

/* ---- 渲染目标视图与深度模板视图 ----------------------------- */

/* 描述符堆：四类都用同一条 64 字节记录，RTV 与 DSV 堆只在 CPU 侧使用。 */
static D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001
target_heap_desc(unsigned type, unsigned count, unsigned flags)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Type = (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type;
   desc.NumDescriptors = count;
   desc.Flags = (D3D12DDI_DESCRIPTOR_HEAP_FLAGS)flags;
   desc.NodeMask = 1;
   return desc;
}

static HRESULT
create_descriptor_heap(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
                       unsigned char **out_mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;
   HRESULT hr;

   *out_mem = NULL;
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(), desc);
   if (bytes == 0)
      return E_FAIL;
   *out_mem = (unsigned char *)calloc(1, bytes);
   if (*out_mem == NULL)
      return E_OUTOFMEMORY;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = *out_mem;
   hr = core_table.pfnCreateDescriptorHeap(make_device(), desc, hHeap);
   if (FAILED(hr)) {
      free(*out_mem);
      *out_mem = NULL;
   }
   return hr;
}

static void
destroy_descriptor_heap(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   if (mem == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
   free(mem);
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
target_cpu_at(unsigned char *mem, uint32_t index)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&cpu, 0, sizeof(cpu));
   hHeap.pDrvPrivate = mem;
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(), hHeap);
   cpu.ptr += (SIZE_T)index * 64u;
   return cpu;
}

static uint8_t *
target_record_at(unsigned char *mem, uint32_t index)
{
   return (uint8_t *)(uintptr_t)target_cpu_at(mem, index).ptr;
}

/* 按视图维度给一张纹理的描述：一维与二维的数组层 2、三维的深度 4、立方 6 个
 * 面；mip 链至少 2 级，mip 1 与层范围因此都有取得到的值。 */
static D3D12DDIARG_CREATERESOURCE_0109
target_texture_desc(unsigned type, DXGI_FORMAT format, unsigned flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = (D3D12DDI_RESOURCE_TYPE)type;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   switch (type) {
   case D3D12DDI_RD_TEXTURE1D:
      desc.ResourceType = D3D12DDI_RT_TEXTURE1D;
      desc.Width = 64;
      desc.Height = 1;
      desc.DepthOrArraySize = 2;
      desc.MipLevels = 4;
      break;
   case D3D12DDI_RD_TEXTURE2D:
      desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
      desc.Width = 64;
      desc.Height = 64;
      desc.DepthOrArraySize = 2;
      desc.MipLevels = 4;
      break;
   case D3D12DDI_RD_TEXTURE3D:
      desc.ResourceType = D3D12DDI_RT_TEXTURE3D;
      desc.Width = 64;
      desc.Height = 64;
      desc.DepthOrArraySize = 4;
      desc.MipLevels = 2;
      break;
   case D3D12DDI_RD_TEXTURECUBE:
      /* 立方不是一种资源类型：六个面的立方是一张六层的二维纹理。 */
      desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
      desc.Width = 64;
      desc.Height = 64;
      desc.DepthOrArraySize = 6;
      desc.MipLevels = 2;
      break;
   default:
      break;
   }
   return desc;
}

/* 一张缓冲：RTV 的缓冲维度由渲染目标的绑定模块处理，本入口拒绝，用例核对
 * 它写空记录。 */
static HRESULT
create_target_buffer(unsigned slot)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_BUFFERS, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = 256;
   resource_desc.Height = 1;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_UNKNOWN;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = target_heap_mem[slot];
   hRTHeap.handle = (void *)(uintptr_t)(TEST_RT_RESOURCE + slot);
   hResource.pDrvPrivate = target_resource_mem[slot];

   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static HRESULT
create_target_texture(unsigned slot, D3D12DDIARG_CREATERESOURCE_0109 desc)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = target_heap_mem[slot];
   hRTHeap.handle = (void *)(uintptr_t)(TEST_RT_RESOURCE + slot);
   hResource.pDrvPrivate = target_resource_mem[slot];

   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &desc, &board_clear_values,
      session, hResource);
}

static void
destroy_target_resource(unsigned slot)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = target_heap_mem[slot];
   hResource.pDrvPrivate = target_resource_mem[slot];
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 一张反馈图：二维、100×100、区域 8×8、7 级 mip、单采样、布局 UNKNOWN、带
 * UAV 与 SAMPLER_FEEDBACK 位；建出的私有图像是 R32G32_UINT、19×19、1 级 mip、
 * 层数同 DepthOrArraySize。层数由调用方给：1 层建二维视图，2 层建二维数组
 * 视图。反馈图放在非 RT/DS 纹理堆，与建资源规则相容。 */
static HRESULT
create_feedback_texture(unsigned slot, unsigned layers)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = 100;
   resource_desc.Height = 100;
   resource_desc.DepthOrArraySize = (UINT16)layers;
   resource_desc.MipLevels = 7;
   resource_desc.Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE;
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
   hHeap.pDrvPrivate = target_heap_mem[slot];
   hRTHeap.handle = (void *)(uintptr_t)(TEST_RT_RESOURCE + slot);
   hResource.pDrvPrivate = target_resource_mem[slot];

   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

/* 一条 RTV 或 DSV 的视图键：与入口内部走的同一组纯函数换算。用例用它核对
 * 缓存里的视图句柄（入口建出之后这里只命中，不再调后端）。 */
static int
target_rtv_key(struct d3d12_resource *resource,
               const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *desc,
               struct d3d12_texture_view_params *key)
{
   struct d3d12_texture_rules_error err;

   memset(&err, 0, sizeof(err));
   return d3d12_texture_view_rtv_params(desc, d3d12_resource_desc(resource),
                                        key, &err);
}

static int
target_dsv_key(struct d3d12_resource *resource,
               const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *desc,
               struct d3d12_texture_view_params *key)
{
   struct d3d12_texture_rules_error err;

   memset(&err, 0, sizeof(err));
   return d3d12_texture_view_dsv_params(desc, d3d12_resource_desc(resource),
                                        key, &err);
}

static int
target_view_handle(struct d3d12_resource *resource,
                   const struct d3d12_texture_view_params *key, void **out)
{
   struct d3d12_image_view_params params;
   struct d3d12_texture_view view;

   if (!d3d12_texture_view_image_params(key, resource, &params))
      return 0;
   if (!d3d12_texture_view_get(&dev_mem, &resource->texture.views, key, &params,
                               &view))
      return 0;
   *out = view.view;
   return 1;
}

/* 记录区之后的 16 字节视图参数是不是空视图：RTV、DSV 堆只写记录，命令一侧
 * 读载荷。 */
static void
check_target_view_empty(unsigned char *mem, uint32_t index)
{
   struct d3d12_descriptor_view view;

   CHECK(d3d12_descriptor_view_read(
      (const struct d3d12_descriptor_heap *)mem, index, &view));
   CHECK(view.kind == D3D12_DESCRIPTOR_VIEW_NONE);
   CHECK(view.format == 0 && view.flags == 0);
   CHECK(view.element_bytes == 0);
   CHECK(view.first_element == 0 && view.element_count == 0);
}

/* 56 字节载荷逐字节核对：期望结构全零之后填字段，记录的第 56～63 字节另核
 * 是这一堆的地址，记录之后的视图参数另核是空视图。 */
static void
check_target_record(unsigned char *mem, uint32_t index,
                    const struct d3d12_texture_target_record *expected)
{
   const uint8_t *record = target_record_at(mem, index);
   uint64_t owner;
   unsigned i;

   for (i = 0; i < D3D12_TEXTURE_TARGET_RECORD_BYTES; i++)
      CHECK(record[i] == ((const uint8_t *)expected)[i]);
   memcpy(&owner, record + D3D12_DESCRIPTOR_OWNER_OFFSET, sizeof(owner));
   CHECK(owner == (uint64_t)(uintptr_t)mem);
   check_target_view_empty(mem, index);
}

/* 记录第 8～11 字节的 DXGI 格式。 */
static uint32_t
target_record_format(unsigned char *mem, uint32_t index)
{
   uint32_t format;

   memcpy(&format, target_record_at(mem, index) + 8, sizeof(format));
   return format;
}

/* 记录是不是全零（空记录）。 */
static int
target_record_zero(unsigned char *mem, uint32_t index)
{
   const uint8_t *record = target_record_at(mem, index);
   unsigned i;

   for (i = 0; i < D3D12_TEXTURE_TARGET_RECORD_BYTES; i++) {
      if (record[i] != 0)
         return 0;
   }
   return 1;
}

/* 载荷第 32～47 字节的偏移断言：资源对象地址、该 mip 的宽与高按文档的字节
 * 位置逐个读出核对（逐字节比较之外再核一遍字节位置）。 */
static void
check_target_record_offsets(unsigned char *mem, uint32_t index,
                            const struct d3d12_texture_target_record *expected)
{
   const uint8_t *record = target_record_at(mem, index);
   uint64_t resource;
   uint32_t width, height;

   memcpy(&resource, record + 32, sizeof(resource));
   memcpy(&width, record + 40, sizeof(width));
   memcpy(&height, record + 44, sizeof(height));
   CHECK(resource == expected->resource);
   CHECK(width == expected->width);
   CHECK(height == expected->height);
}


/* 假后端建视图交回的两份描述：纹理描述第 i 字节是 0x10+i，存储描述是 0x40+i。 */
static int
descs_match(const struct d3d12_image_view_descs *descs)
{
   unsigned i;

   for (i = 0; i < D3D12_FAKE_BACKEND_VIEW_DESC_BYTES; i++) {
      if (descs->texture[i] !=
          (uint8_t)(D3D12_FAKE_BACKEND_VIEW_TEXTURE_BASE + i))
         return 0;
      if (descs->storage[i] !=
          (uint8_t)(D3D12_FAKE_BACKEND_VIEW_STORAGE_BASE + i))
         return 0;
   }
   return 1;
}

/* ---- 1. 命中与新建 --------------------------------------------------------- */

static void
case_hit_and_new(void)
{
   struct d3d12_texture_view_params srv, srv_hit, uav, rtv;
   struct d3d12_image_view_params params;
   struct d3d12_texture_view view, second, third;
   const struct d3d12_fake_backend_view_call *rec;

   prepare();
   CHECK(create_texture() == S_OK);
   CHECK(d3d12_texture_view_count(view_table()) == 0);

   srv = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 4, 0, 2, 1.0f);
   params = view_image_params(srv, D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);
   CHECK(d3d12_texture_view_get(&dev_mem, view_table(), &srv, &params, &view));
   CHECK(d3d12_texture_view_count(view_table()) == 1);
   CHECK(d3d12_fake_backend_view_call_count() == 1);
   CHECK(view_call_count_named("view:create") == 1);
   CHECK(view_call_count_named("view:destroy") == 0);
   CHECK(view.view != NULL);
   CHECK(descs_match(&view.descs));

   /* 后端收到的建视图参数与交下去的一致。 */
   rec = d3d12_fake_backend_view_call(0);
   CHECK(rec != NULL && strcmp(rec->name, "view:create") == 0);
   if (rec != NULL) {
      CHECK(rec->image == params.image);
      CHECK(rec->format == (uint32_t)PIPE_FORMAT_R8G8B8A8_UNORM);
      CHECK(rec->type == D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);
      CHECK(rec->aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(rec->base_mip_level == 0 && rec->level_count == 4);
      CHECK(rec->base_array_layer == 0 && rec->layer_count == 2);
      CHECK(rec->components[0] == D3D12_IMAGE_VIEW_SWIZZLE_R);
      CHECK(rec->components[3] == D3D12_IMAGE_VIEW_SWIZZLE_A);
   }

   /* 同参数第二次：命中，视图个数与建立次数都不变，句柄与描述相同。 */
   srv_hit = srv;
   CHECK(d3d12_texture_view_get(&dev_mem, view_table(), &srv_hit, &params,
                                &second));
   CHECK(second.view == view.view);
   CHECK(memcmp(second.descs.texture, view.descs.texture,
                sizeof(second.descs.texture)) == 0);
   CHECK(memcmp(second.descs.storage, view.descs.storage,
                sizeof(second.descs.storage)) == 0);
   CHECK(second.params.min_lod_fixed == srv.min_lod_fixed);
   CHECK(d3d12_texture_view_count(view_table()) == 1);
   CHECK(d3d12_fake_backend_view_call_count() == 1);

   /* 最小 LOD 不同（1.0 与 2.5）：最小 LOD 写在纹理描述里，进缓存的键，建一个
    * 新视图。 */
   srv_hit.min_lod_fixed = d3d12_texture_view_min_lod_fixed(2.5f);
   CHECK(srv_hit.min_lod_fixed == 640);
   CHECK(d3d12_texture_view_get(&dev_mem, view_table(), &srv_hit, &params,
                                &second));
   CHECK(second.view != NULL);
   CHECK(d3d12_texture_view_count(view_table()) == 2);
   CHECK(view_call_count_named("view:create") == 2);

   /* 类别与范围不同的参数各建一个新视图。 */
   uav = view_key(D3D12_TEXTURE_VIEW_CLASS_UAV, 1, 1, 0, 1, 0.0f);
   params = view_image_params(uav, D3D12_IMAGE_VIEW_TYPE_2D);
   CHECK(d3d12_texture_view_get(&dev_mem, view_table(), &uav, &params, &third));
   CHECK(d3d12_texture_view_count(view_table()) == 3);
   CHECK(view_call_count_named("view:create") == 3);

   rtv = view_key(D3D12_TEXTURE_VIEW_CLASS_RTV, 2, 1, 1, 1, 0.0f);
   params = view_image_params(rtv, D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);
   CHECK(d3d12_texture_view_get(&dev_mem, view_table(), &rtv, &params, &third));
   CHECK(d3d12_texture_view_count(view_table()) == 4);
   CHECK(view_call_count_named("view:create") == 4);

   /* 拆纹理：先拆四个视图，再拆图像；图像与视图的建拆次数相等，分配配平，
    * 资源私有内存为零值。 */
   destroy_texture();
   CHECK(view_call_count_named("view:create") == 4);
   CHECK(view_call_count_named("view:destroy") == 4);
   CHECK(image_call_count_named("image:create") == 1);
   CHECK(image_call_count_named("image:destroy") == 1);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();
}

/* ---- 2. 建立失败与拒绝 ----------------------------------------------------- */

static void
case_failure(void)
{
   struct d3d12_texture_view_params key;
   struct d3d12_image_view_params params;
   struct d3d12_texture_view view;

   prepare();
   CHECK(create_texture() == S_OK);

   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 3, 1, 1, 1, 0.0f);
   params = view_image_params(key, D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);

   /* 后端建视图失败：不插入、不留对象，表还是空的。 */
   d3d12_fake_backend_fail_image_view_create(E_FAIL);
   CHECK(!d3d12_texture_view_get(&dev_mem, view_table(), &key, &params,
                                 &view));
   CHECK(view.view == NULL);
   CHECK(descs_match(&view.descs) == 0);
   CHECK(d3d12_texture_view_count(view_table()) == 0);
   CHECK(view_call_count_named("view:create") == 1);
   CHECK(view_call_count_named("view:destroy") == 0);
   CHECK(sink_contains("creating a view failed"));
   CHECK(sink_contains("no view is cached"));

   /* 同一参数重试：后端恢复之后建成并插入。 */
   d3d12_fake_backend_fail_image_view_create(S_OK);
   CHECK(d3d12_texture_view_get(&dev_mem, view_table(), &key, &params, &view));
   CHECK(view.view != NULL);
   CHECK(d3d12_texture_view_count(view_table()) == 1);
   CHECK(view_call_count_named("view:create") == 2);
   CHECK(view_call_count_named("view:destroy") == 0);

   /* 键指向别的资源、后端参数指向另一张图像：拒绝，不调后端、不插入。 */
   key.resource = (const void *)0x1234;
   CHECK(!d3d12_texture_view_get(&dev_mem, view_table(), &key, &params,
                                 &view));
   CHECK(sink_contains("the view key names resource"));
   CHECK(view_call_count_named("view:create") == 2);

   key.resource = resource_mem;
   params.image = (void *)0x5678;
   CHECK(!d3d12_texture_view_get(&dev_mem, view_table(), &key, &params,
                                 &view));
   CHECK(sink_contains("the image params name image"));
   CHECK(view_call_count_named("view:create") == 2);

   /* 输出指针为空：写原因、回假。 */
   params.image = ((const struct d3d12_resource *)resource_mem)->texture.image;
   CHECK(!d3d12_texture_view_get(&dev_mem, view_table(), &key, &params, NULL));
   CHECK(sink_contains("out is NULL"));

   /* 表为空：回假，不崩。 */
   CHECK(!d3d12_texture_view_get(&dev_mem, NULL, &key, &params, &view));

   destroy_texture();
   CHECK(view_call_count_named("view:create") == 2);
   CHECK(view_call_count_named("view:destroy") == 1);
   CHECK(image_call_count_named("image:create") == 1);
   CHECK(image_call_count_named("image:destroy") == 1);
   check_allocations_balanced();
}

/* ---- 3. 两个线程对同一纹理交错取 ------------------------------------------ */

struct thread_arg {
   struct d3d12_texture_view_params key;
   struct d3d12_image_view_params params;
   int iterations;
   int failures;
   void *view;
   HANDLE start;
};

static DWORD WINAPI
view_thread(LPVOID param)
{
   struct thread_arg *arg = (struct thread_arg *)param;
   int i;

   /* 等主线程放行，两个线程的第一轮取视图从同一时刻开始。 */
   if (arg->start != NULL)
      WaitForSingleObject(arg->start, INFINITE);

   for (i = 0; i < arg->iterations; i++) {
      struct d3d12_texture_view view;

      if (!d3d12_texture_view_get(&dev_mem, view_table(), &arg->key,
                                  &arg->params, &view)) {
         arg->failures++;
         continue;
      }
      if (view.view == NULL)
         arg->failures++;
      arg->view = view.view;
   }
   return 0;
}

static void
case_threads(void)
{
   struct d3d12_texture_view_params key;
   struct d3d12_image_view_params params;
   struct thread_arg args[2];
   HANDLE threads[2];
   HANDLE start;
   int side;

   prepare();
   CHECK(create_texture() == S_OK);

   /* 一个新键：缓存从空开始，两个线程同时第一次取它。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 2, 1, 0, 1, 0.0f);
   params = view_image_params(key, D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);

   memset(args, 0, sizeof(args));
   for (side = 0; side < 2; side++) {
      args[side].key = key;
      args[side].params = params;
      args[side].iterations = 1000;
   }

   /* 起始栅栏：两个线程都在主线程放行之后才开始第一轮取视图。没有一个线程先
    * 建完、另一个只命中的次序，缓存从空开始建立的那一步因此被两个线程争到。 */
   start = CreateEvent(NULL, TRUE, FALSE, NULL);
   CHECK(start != NULL);
   for (side = 0; side < 2; side++)
      args[side].start = start;

   /* 两个线程同时写日志时不去碰共享缓冲。 */
   d3d12_log_set_sink(sink_discard, NULL);
   threads[0] = CreateThread(NULL, 0, view_thread, &args[0], 0, NULL);
   threads[1] = CreateThread(NULL, 0, view_thread, &args[1], 0, NULL);
   CHECK(threads[0] != NULL && threads[1] != NULL);
   if (start != NULL)
      SetEvent(start);
   for (side = 0; side < 2; side++) {
      if (threads[side] != NULL) {
         WaitForSingleObject(threads[side], INFINITE);
         CloseHandle(threads[side]);
      }
   }
   if (start != NULL)
      CloseHandle(start);
   d3d12_log_set_sink(sink_collect, NULL);

   /* 两个线程各 1000 次都取到同一个视图：视图个数 1，建立次数 1。 */
   CHECK(args[0].failures == 0 && args[1].failures == 0);
   CHECK(args[0].view != NULL && args[0].view == args[1].view);
   CHECK(d3d12_texture_view_count(view_table()) == 1);
   CHECK(view_call_count_named("view:create") == 1);
   CHECK(view_call_count_named("view:destroy") == 0);

   destroy_texture();
   CHECK(view_call_count_named("view:create") == 1);
   CHECK(view_call_count_named("view:destroy") == 1);
   CHECK(image_call_count_named("image:create") == 1);
   CHECK(image_call_count_named("image:destroy") == 1);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();
}

/* ---- 4. 视图参数换成建视图参数 -------------------------------------------- */

/* 键与资源换成 PanVK 一侧的建视图参数：维度与层数决定 VkImageViewType，格式
 * 换成 pipe 格式（深度模板资源用深度代表），资源标志与平面决定 aspect 位，
 * SRV 的分量映射解码成 VkComponentSwizzle。不合法时回假、不写输出。 */
static void
case_image_params(void)
{
   const struct d3d12_resource *color =
      (const struct d3d12_resource *)resource_mem;
   const struct d3d12_resource *depth =
      (const struct d3d12_resource *)depth_resource_mem;
   struct d3d12_texture_view_params key;
   struct d3d12_image_view_params params;
   unsigned i;

   prepare();
   CHECK(create_texture() == S_OK);
   CHECK(create_depth_texture() == S_OK);

   /* 二维：单层与数组。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 4, 0, 1, 0.0f);
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.image == color->texture.image);
   CHECK(params.format == (uint32_t)PIPE_FORMAT_R8G8B8A8_UNORM);
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_2D);
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(params.base_mip_level == 0 && params.level_count == 4);
   CHECK(params.base_array_layer == 0 && params.layer_count == 1);
   CHECK(params.components[0] == D3D12_IMAGE_VIEW_SWIZZLE_R);
   CHECK(params.components[1] == D3D12_IMAGE_VIEW_SWIZZLE_G);
   CHECK(params.components[2] == D3D12_IMAGE_VIEW_SWIZZLE_B);
   CHECK(params.components[3] == D3D12_IMAGE_VIEW_SWIZZLE_A);

   key.base_layer = 1;
   key.layer_count = 2;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);
   CHECK(params.base_array_layer == 1 && params.layer_count == 2);

   /* 一维：单层与数组。 */
   key.dimension = D3D12DDI_RD_TEXTURE1D;
   key.base_mip = 1;
   key.mip_count = 1;
   key.base_layer = 0;
   key.layer_count = 1;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_1D);
   key.layer_count = 2;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_1D_ARRAY);
   CHECK(params.base_mip_level == 1 && params.level_count == 1);

   /* 三维 SRV：三维视图只有一层，没有 z 片范围。 */
   key.dimension = D3D12DDI_RD_TEXTURE3D;
   key.base_mip = 1;
   key.mip_count = 2;
   key.base_layer = 0;
   key.layer_count = 1;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_3D);
   CHECK(params.base_array_layer == 0 && params.layer_count == 1);
   CHECK(params.z_slice_offset == 0 && params.z_slice_count == 0);
   CHECK(params.usage == D3D12_IMAGE_USAGE_SAMPLED);

   /* 三维 UAV（FirstWSlice=2、WSize=3）：三维视图的层范围是 0 与 1，z 片范围
    * 交给存储描述，z=0 落在第 2 片。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_UAV, 1, 1, 2, 3, 0.0f);
   key.dimension = D3D12DDI_RD_TEXTURE3D;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_3D);
   CHECK(params.base_array_layer == 0 && params.layer_count == 1);
   CHECK(params.z_slice_offset == 2 && params.z_slice_count == 3);
   CHECK(params.usage == D3D12_IMAGE_USAGE_STORAGE);

   /* 三维 RTV（FirstWSlice=2、WSize=3）：二维数组视图，层取 z 片；WSize=1
    * 同样是二维数组视图。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_RTV, 1, 1, 2, 3, 0.0f);
   key.dimension = D3D12DDI_RD_TEXTURE3D;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);
   CHECK(params.base_array_layer == 2 && params.layer_count == 3);
   CHECK(params.z_slice_offset == 0 && params.z_slice_count == 0);
   CHECK(params.usage == D3D12_IMAGE_USAGE_COLOR_ATTACHMENT);
   key.layer_count = 1;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);

   /* 立方的 RTV 与 DSV：ArraySize=1 建二维视图，不建立方；多个面建二维数组。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_RTV, 0, 1, 3, 1, 0.0f);
   key.dimension = D3D12DDI_RD_TEXTURECUBE;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_2D);
   CHECK(params.base_array_layer == 3 && params.layer_count == 1);
   key.layer_count = 2;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);

   /* 立方：六个面与两个立方。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 1, 0, 1, 0.0f);
   key.dimension = D3D12DDI_RD_TEXTURECUBE;
   key.base_mip = 0;
   key.mip_count = 1;
   key.base_layer = 0;
   key.layer_count = 6;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_CUBE);
   CHECK(params.layer_count == 6);
   key.base_layer = 6;
   key.layer_count = 12;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_CUBE_ARRAY);
   CHECK(params.base_array_layer == 6 && params.layer_count == 12);

   /* 无序访问视图：分量映射按恒等处理。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_UAV, 1, 1, 0, 1, 0.0f);
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.type == D3D12_IMAGE_VIEW_TYPE_2D);
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_COLOR);
   for (i = 0; i < 4; i++)
      CHECK(params.components[i] == D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY);

   /* 分量映射：第一个分量强制 0、第二个取自内存 3、第三个取自内存 2、第四个
    * 强制 1。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 1, 0, 1, 0.0f);
   key.component_mapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET |
                           (4u << 0) | (3u << 3) | (2u << 6) | (5u << 9);
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.components[0] == D3D12_IMAGE_VIEW_SWIZZLE_ZERO);
   CHECK(params.components[1] == D3D12_IMAGE_VIEW_SWIZZLE_A);
   CHECK(params.components[2] == D3D12_IMAGE_VIEW_SWIZZLE_B);
   CHECK(params.components[3] == D3D12_IMAGE_VIEW_SWIZZLE_ONE);

   /* 最小 LOD：键里的 24.8 定点值换回按资源 mip 号计的浮点（1.5 是 384）；
    * 0 不钳制；视图第一级为 1 时仍交绝对值 1.5（PanVK 换成视图空间）。UAV 的
    * 键不带最小 LOD。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 3, 0, 1, 1.5f);
   CHECK(key.min_lod_fixed == 384);
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.min_lod == 1.5f);
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 1, 2, 0, 1, 1.5f);
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.min_lod == 1.5f);
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 3, 0, 1, 0.0f);
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.min_lod == 0.0f);
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_UAV, 0, 1, 0, 1, 0.0f);
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.min_lod == 0.0f);

   /* B8G8R8X8 的 SRV：图像按 B8G8R8A8 建，A 固定为 1；应用映射交换 R 与 B 时
    * A 仍是 1。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 1, 0, 1, 0.0f);
   key.format = (unsigned)DXGI_FORMAT_B8G8R8X8_UNORM;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.components[0] == D3D12_IMAGE_VIEW_SWIZZLE_R);
   CHECK(params.components[1] == D3D12_IMAGE_VIEW_SWIZZLE_G);
   CHECK(params.components[2] == D3D12_IMAGE_VIEW_SWIZZLE_B);
   CHECK(params.components[3] == D3D12_IMAGE_VIEW_SWIZZLE_ONE);
   key.component_mapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET |
                           (2u << 0) | (1u << 3) | (0u << 6) | (3u << 9);
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   CHECK(params.components[0] == D3D12_IMAGE_VIEW_SWIZZLE_B);
   CHECK(params.components[2] == D3D12_IMAGE_VIEW_SWIZZLE_R);
   CHECK(params.components[3] == D3D12_IMAGE_VIEW_SWIZZLE_ONE);
   /* 同一格式的 RTV 与 UAV：分量映射为恒等。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_RTV, 0, 1, 0, 1, 0.0f);
   key.format = (unsigned)DXGI_FORMAT_B8G8R8X8_UNORM;
   CHECK(d3d12_texture_view_image_params(&key, color, &params));
   for (i = 0; i < 4; i++)
      CHECK(params.components[i] == D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY);

   /* 深度模板资源：采样视图的平面 0 看深度、平面 1 看模板；深度模板视图的
    * 两平面格式看深度与模板；渲染目标看颜色。 */
   memset(&key, 0, sizeof(key));
   key.resource = depth_resource_mem;
   key.view_class = D3D12_TEXTURE_VIEW_CLASS_SRV;
   key.format = (unsigned)DXGI_FORMAT_D24_UNORM_S8_UINT;
   key.dimension = D3D12DDI_RD_TEXTURE2D;
   key.base_mip = 0;
   key.mip_count = 2;
   key.base_layer = 0;
   key.layer_count = 2;
   key.component_mapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   CHECK(d3d12_texture_view_image_params(&key, depth, &params));
   CHECK(params.format == (uint32_t)PIPE_FORMAT_Z24_UNORM_S8_UINT);
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_DEPTH);
   key.plane = 1;
   CHECK(d3d12_texture_view_image_params(&key, depth, &params));
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_STENCIL);
   key.view_class = D3D12_TEXTURE_VIEW_CLASS_DSV;
   key.plane = 0;
   key.mip_count = 1;
   key.component_mapping = 0;
   CHECK(d3d12_texture_view_image_params(&key, depth, &params));
   CHECK(params.aspects == (D3D12_IMAGE_ASPECT_DEPTH |
                            D3D12_IMAGE_ASPECT_STENCIL));
   CHECK(params.usage == D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT);
   key.view_class = D3D12_TEXTURE_VIEW_CLASS_RTV;
   CHECK(d3d12_texture_view_image_params(&key, depth, &params));
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_COLOR);

   /* 模板视图格式 X24_TYPELESS_G8_UINT：aspect 取模板（立方与一维没有平面
    * 切片也一样），模板值重排到 G（{0, R, 0, 0}）；只看深度的
    * R24_UNORM_X8_TYPELESS 看深度、恒等映射。 */
   memset(&key, 0, sizeof(key));
   key.resource = depth_resource_mem;
   key.view_class = D3D12_TEXTURE_VIEW_CLASS_SRV;
   key.format = (unsigned)DXGI_FORMAT_X24_TYPELESS_G8_UINT;
   key.dimension = D3D12DDI_RD_TEXTURE2D;
   key.mip_count = 1;
   key.layer_count = 1;
   key.plane = 1;
   key.component_mapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   CHECK(d3d12_texture_view_image_params(&key, depth, &params));
   CHECK(params.format == (uint32_t)PIPE_FORMAT_Z24_UNORM_S8_UINT);
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_STENCIL);
   CHECK(params.components[0] == D3D12_IMAGE_VIEW_SWIZZLE_ZERO);
   CHECK(params.components[1] == D3D12_IMAGE_VIEW_SWIZZLE_R);
   CHECK(params.components[2] == D3D12_IMAGE_VIEW_SWIZZLE_ZERO);
   CHECK(params.components[3] == D3D12_IMAGE_VIEW_SWIZZLE_ZERO);
   key.dimension = D3D12DDI_RD_TEXTURECUBE;
   key.plane = 0;
   key.layer_count = 6;
   CHECK(d3d12_texture_view_image_params(&key, depth, &params));
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_STENCIL);
   CHECK(params.components[1] == D3D12_IMAGE_VIEW_SWIZZLE_R);
   key.dimension = D3D12DDI_RD_TEXTURE2D;
   key.layer_count = 1;
   key.format = (unsigned)DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
   CHECK(d3d12_texture_view_image_params(&key, depth, &params));
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_DEPTH);
   CHECK(params.components[0] == D3D12_IMAGE_VIEW_SWIZZLE_R);
   CHECK(params.components[1] == D3D12_IMAGE_VIEW_SWIZZLE_G);

   /* 无类型资源配有类型视图与三种深度格式的采样视图：深度模板资源的图像
    * 格式取资源格式的深度代表，不取视图格式。R24G8 与 R32G8X24 两族有两
    * 个平面，平面 1 看模板。 */
   {
      static const struct {
         DXGI_FORMAT resource_format;
         DXGI_FORMAT view_format;
         enum pipe_format pipe;
         unsigned planes;
      } cases[] = {
         { DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT,
           PIPE_FORMAT_Z32_FLOAT, 1 },
         { DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT,
           PIPE_FORMAT_Z24_UNORM_S8_UINT, 2 },
         { DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM,
           PIPE_FORMAT_Z16_UNORM, 1 },
         { DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D32_FLOAT,
           PIPE_FORMAT_Z32_FLOAT, 1 },
         { DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_D16_UNORM,
           PIPE_FORMAT_Z16_UNORM, 1 },
         { DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
           DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
           PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, 2 },
      };
      unsigned c;

      for (c = 0; c < (unsigned)(sizeof(cases) / sizeof(cases[0])); c++) {
         const struct d3d12_resource *typed =
            (const struct d3d12_resource *)typed_resource_mem;

         CHECK(create_format_texture(cases[c].resource_format,
                                     D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) ==
               S_OK);
         memset(&key, 0, sizeof(key));
         key.resource = typed_resource_mem;
         key.view_class = D3D12_TEXTURE_VIEW_CLASS_SRV;
         key.format = (unsigned)cases[c].view_format;
         key.dimension = D3D12DDI_RD_TEXTURE2D;
         key.base_mip = 0;
         key.mip_count = 1;
         key.base_layer = 0;
         key.layer_count = 1;
         key.plane = 0;
         key.component_mapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
         CHECK(d3d12_texture_view_image_params(&key, typed, &params));
         CHECK(params.format == (uint32_t)cases[c].pipe);
         CHECK(params.aspects == D3D12_IMAGE_ASPECT_DEPTH);
         if (cases[c].planes >= 2) {
            key.plane = 1;
            CHECK(d3d12_texture_view_image_params(&key, typed, &params));
            CHECK(params.aspects == D3D12_IMAGE_ASPECT_STENCIL);
         }
         destroy_format_texture();
         CHECK(memory_zero(typed_heap_mem, sizeof(typed_heap_mem)));
         CHECK(memory_zero(typed_resource_mem, sizeof(typed_resource_mem)));
      }
   }

   /* 拒绝：输出为空、资源为空、键指向别的资源、格式换不出、表外维度、
    * 分量映射不合法。失败时输出为零值。 */
   sink_reset();
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 1, 0, 1, 0.0f);
   CHECK(!d3d12_texture_view_image_params(&key, color, NULL));
   CHECK(sink_contains("out is NULL"));
   CHECK(!d3d12_texture_view_image_params(&key, NULL, &params));
   CHECK(sink_contains("key="));
   key.resource = (const void *)0x1234;
   CHECK(!d3d12_texture_view_image_params(&key, color, &params));
   CHECK(sink_contains("names resource"));
   key.resource = resource_mem;
   key.format = (unsigned)DXGI_FORMAT_UNKNOWN;
   CHECK(!d3d12_texture_view_image_params(&key, color, &params));
   CHECK(sink_contains("has no pipe format"));
   key.format = (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM;
   key.dimension = 6;
   CHECK(!d3d12_texture_view_image_params(&key, color, &params));
   CHECK(sink_contains("is not a texture dimension"));
   key.dimension = D3D12DDI_RD_TEXTURE2D;
   key.component_mapping = (unsigned)DXGI_FORMAT_UNKNOWN;
   CHECK(!d3d12_texture_view_image_params(&key, color, &params));
   CHECK(sink_contains("Shader4ComponentMapping=0"));
   CHECK(params.image == NULL && params.format == 0 && params.type == 0);

   destroy_depth_texture();
   destroy_texture();
   CHECK(memory_zero(depth_resource_mem, sizeof(depth_resource_mem)));
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   check_allocations_balanced();
}

/* 不带深度模板标志的 R24G8 族资源上的视图参数。单独成一个用例：假后端的内存
 * 调用记录只有 16 条，与上一个用例放在一起会越出记录、核不了配平。 */
static void
case_image_params_r24g8_no_flag(void)
{
   prepare();
   /* 不带深度模板标志的 R24G8_TYPELESS 资源：图像按 Z24S8 建（格式表这一族只有
    * 深度代表），其上 X24_TYPELESS_G8_UINT 的 SRV 看模板、R24_UNORM_X8_TYPELESS
    * 的 SRV 看深度，图像格式都是 Z24S8。 */
   {
      const struct d3d12_resource *typed =
         (const struct d3d12_resource *)typed_resource_mem;
      struct d3d12_texture_view_params key;
      struct d3d12_image_view_params params;

      CHECK(create_format_texture(DXGI_FORMAT_R24G8_TYPELESS,
                                  D3D12DDI_RESOURCE_FLAG_0003_NONE) == S_OK);
      memset(&key, 0, sizeof(key));
      key.resource = typed_resource_mem;
      key.view_class = D3D12_TEXTURE_VIEW_CLASS_SRV;
      key.format = (unsigned)DXGI_FORMAT_X24_TYPELESS_G8_UINT;
      key.dimension = D3D12DDI_RD_TEXTURE2D;
      key.mip_count = 1;
      key.layer_count = 1;
      key.plane = 1;
      key.component_mapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
      CHECK(d3d12_texture_view_image_params(&key, typed, &params));
      CHECK(params.format == (uint32_t)PIPE_FORMAT_Z24_UNORM_S8_UINT);
      CHECK(params.aspects == D3D12_IMAGE_ASPECT_STENCIL);
      key.format = (unsigned)DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
      key.plane = 0;
      CHECK(d3d12_texture_view_image_params(&key, typed, &params));
      CHECK(params.format == (uint32_t)PIPE_FORMAT_Z24_UNORM_S8_UINT);
      CHECK(params.aspects == D3D12_IMAGE_ASPECT_DEPTH);
      destroy_format_texture();
      CHECK(memory_zero(typed_heap_mem, sizeof(typed_heap_mem)));
      CHECK(memory_zero(typed_resource_mem, sizeof(typed_resource_mem)));
   }
   check_allocations_balanced();
}

/* ---- 4b. 渲染目标视图与深度模板视图 ---------------------------------------- */

/* 每种 RTV 维度各一张纹理、一条记录：载荷的格式、mip、层范围与平面逐字节
 * 核对，资源地址与该 mip 的宽高按偏移断言核对，视图经缓存只建一次。 */
static void
case_target_rtv_dimensions(void)
{
   static const struct {
      unsigned dimension;
      unsigned base_layer;
      unsigned layer_count;
      unsigned mip_width;
      unsigned mip_height;
   } cases[] = {
      { D3D12DDI_RD_TEXTURE1D, 1, 1, 32, 1 },
      { D3D12DDI_RD_TEXTURE2D, 1, 1, 32, 32 },
      { D3D12DDI_RD_TEXTURE3D, 1, 1, 32, 32 },
      { D3D12DDI_RD_TEXTURECUBE, 0, 6, 32, 32 },
   };
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 heap_desc =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 4, 0);
   unsigned char *rtv_mem = NULL;
   unsigned c;

   prepare();
   CHECK(create_descriptor_heap(&heap_desc, &rtv_mem) == S_OK);
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
      D3D12DDIARG_CREATERESOURCE_0109 resource_desc = target_texture_desc(
         cases[c].dimension, DXGI_FORMAT_R8G8B8A8_UNORM,
         D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
      D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view_desc;
      struct d3d12_resource *resource;
      struct d3d12_texture_view_params key;
      struct d3d12_texture_target_record expected;
      void *view = NULL;

      CHECK(create_target_texture(c, resource_desc) == S_OK);
      resource = (struct d3d12_resource *)target_resource_mem[c];

      memset(&view_desc, 0, sizeof(view_desc));
      view_desc.hDrvResource.pDrvPrivate = resource;
      view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      view_desc.ResourceDimension =
         (D3D12DDI_RESOURCE_DIMENSION)cases[c].dimension;
      switch (cases[c].dimension) {
      case D3D12DDI_RD_TEXTURE1D:
         view_desc.Tex1D.MipSlice = 1;
         view_desc.Tex1D.FirstArraySlice = cases[c].base_layer;
         view_desc.Tex1D.ArraySize = cases[c].layer_count;
         break;
      case D3D12DDI_RD_TEXTURE2D:
         view_desc.Tex2D.MipSlice = 1;
         view_desc.Tex2D.FirstArraySlice = cases[c].base_layer;
         view_desc.Tex2D.ArraySize = cases[c].layer_count;
         view_desc.Tex2D.PlaneSlice = 0;
         break;
      case D3D12DDI_RD_TEXTURE3D:
         view_desc.Tex3D.MipSlice = 1;
         view_desc.Tex3D.FirstW = cases[c].base_layer;
         view_desc.Tex3D.WSize = cases[c].layer_count;
         break;
      case D3D12DDI_RD_TEXTURECUBE:
         view_desc.TexCube.MipSlice = 1;
         view_desc.TexCube.FirstArraySlice = cases[c].base_layer;
         view_desc.TexCube.ArraySize = cases[c].layer_count;
         break;
      default:
         break;
      }

      core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                           target_cpu_at(rtv_mem, c));

      CHECK(target_rtv_key(resource, &view_desc, &key));
      CHECK(key.view_class == D3D12_TEXTURE_VIEW_CLASS_RTV);
      CHECK(key.dimension == cases[c].dimension);
      CHECK(key.base_mip == 1 && key.mip_count == 1);
      CHECK(key.base_layer == cases[c].base_layer);
      CHECK(key.layer_count == cases[c].layer_count);
      CHECK(key.plane == 0);
      CHECK(target_view_handle(resource, &key, &view));

      memset(&expected, 0, sizeof(expected));
      expected.view = (uint64_t)(uintptr_t)view;
      expected.format = (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM;
      expected.mip = 1;
      expected.base_layer = cases[c].base_layer;
      expected.layer_count = cases[c].layer_count;
      expected.plane = 0;
      expected.flags = 0;
      expected.resource = (uint64_t)(uintptr_t)resource;
      expected.width = cases[c].mip_width;
      expected.height = cases[c].mip_height;
      check_target_record(rtv_mem, c, &expected);
      check_target_record_offsets(rtv_mem, c, &expected);

      CHECK(d3d12_texture_view_count(&resource->texture.views) == 1);
      CHECK(view_call_count_named("view:create") == c + 1);

      destroy_target_resource(c);
      CHECK(memory_zero(target_resource_mem[c], sizeof(target_resource_mem[c])));
   }

   CHECK(view_call_count_named("view:destroy") == 4);

   /* RTV 堆只在 CPU 侧使用，没有 GPU 起点。 */
   {
      D3D12DDI_HDESCRIPTORHEAP hHeap;
      D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = rtv_mem;
      gpu = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                             hHeap);
      CHECK(gpu.ptr == 0);
   }

   destroy_descriptor_heap(rtv_mem);
}

/* 每种 DSV 维度各一条记录：只读标志原值进载荷，资源地址与该 mip 的宽高随
 * 维度核对，深度模板资源看深度与模板。 */
static void
case_target_dsv_dimensions(void)
{
   static const struct {
      unsigned dimension;
      unsigned base_layer;
      unsigned layer_count;
      unsigned flags;
      unsigned mip_width;
      unsigned mip_height;
   } cases[] = {
      { D3D12DDI_RD_TEXTURE1D, 1, 1,
        D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH, 32, 1 },
      { D3D12DDI_RD_TEXTURE2D, 1, 1,
        D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH |
           D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL,
        32, 32 },
      { D3D12DDI_RD_TEXTURECUBE, 0, 6, D3D12DDI_CREATE_DSV_FLAG_NONE, 32, 32 },
   };
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 heap_desc =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, 3, 0);
   unsigned char *dsv_mem = NULL;
   unsigned c;

   prepare();
   CHECK(create_descriptor_heap(&heap_desc, &dsv_mem) == S_OK);
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
      D3D12DDIARG_CREATERESOURCE_0109 resource_desc = target_texture_desc(
         cases[c].dimension, DXGI_FORMAT_D24_UNORM_S8_UINT,
         D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
      D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW view_desc;
      struct d3d12_resource *resource;
      struct d3d12_texture_view_params key;
      struct d3d12_texture_target_record expected;
      void *view = NULL;

      CHECK(create_target_texture(c, resource_desc) == S_OK);
      resource = (struct d3d12_resource *)target_resource_mem[c];

      memset(&view_desc, 0, sizeof(view_desc));
      view_desc.hDrvResource.pDrvPrivate = resource;
      view_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
      view_desc.ResourceDimension =
         (D3D12DDI_RESOURCE_DIMENSION)cases[c].dimension;
      view_desc.Flags =
         (D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS)cases[c].flags;
      switch (cases[c].dimension) {
      case D3D12DDI_RD_TEXTURE1D:
         view_desc.Tex1D.MipSlice = 1;
         view_desc.Tex1D.FirstArraySlice = cases[c].base_layer;
         view_desc.Tex1D.ArraySize = cases[c].layer_count;
         break;
      case D3D12DDI_RD_TEXTURE2D:
         view_desc.Tex2D.MipSlice = 1;
         view_desc.Tex2D.FirstArraySlice = cases[c].base_layer;
         view_desc.Tex2D.ArraySize = cases[c].layer_count;
         break;
      case D3D12DDI_RD_TEXTURECUBE:
         view_desc.TexCube.MipSlice = 1;
         view_desc.TexCube.FirstArraySlice = cases[c].base_layer;
         view_desc.TexCube.ArraySize = cases[c].layer_count;
         break;
      default:
         break;
      }

      core_table.pfnCreateDepthStencilView(make_device(), &view_desc,
                                           target_cpu_at(dsv_mem, c));

      CHECK(target_dsv_key(resource, &view_desc, &key));
      CHECK(key.view_class == D3D12_TEXTURE_VIEW_CLASS_DSV);
      CHECK(key.dsv_flags == cases[c].flags);
      CHECK(target_view_handle(resource, &key, &view));

      memset(&expected, 0, sizeof(expected));
      expected.view = (uint64_t)(uintptr_t)view;
      expected.format = (uint32_t)DXGI_FORMAT_D24_UNORM_S8_UINT;
      expected.mip = 1;
      expected.base_layer = cases[c].base_layer;
      expected.layer_count = cases[c].layer_count;
      expected.plane = 0;
      expected.flags = cases[c].flags;
      expected.resource = (uint64_t)(uintptr_t)resource;
      expected.width = cases[c].mip_width;
      expected.height = cases[c].mip_height;
      check_target_record(dsv_mem, c, &expected);
      check_target_record_offsets(dsv_mem, c, &expected);

      CHECK(d3d12_texture_view_count(&resource->texture.views) == 1);
      destroy_target_resource(c);
      CHECK(memory_zero(target_resource_mem[c], sizeof(target_resource_mem[c])));
   }

   CHECK(view_call_count_named("view:create") == 3);
   CHECK(view_call_count_named("view:destroy") == 3);

   /* DSV 堆同样只在 CPU 侧使用。 */
   {
      D3D12DDI_HDESCRIPTORHEAP hHeap;
      D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = dsv_mem;
      gpu = core_table.pfnGetGPUDescriptorHandleForHeapStart(make_device(),
                                                             hHeap);
      CHECK(gpu.ptr == 0);
   }

   destroy_descriptor_heap(dsv_mem);
}

/* 拒绝：缓冲 RTV、越界、族外格式、平面越界、目的堆类型不符、空资源、空描述、
 * DSV 的三维视图与只有深度平面的只读模板。前五项先把一条合法记录写进同一个
 * 下标，确认拒绝把它写成 56 字节全零。 */
static void
case_target_rejects(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 rtv_heap =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 4, 0);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 dsv_heap =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, 2, 0);
   unsigned char *rtv_mem = NULL;
   unsigned char *dsv_mem = NULL;
   D3D12DDIARG_CREATERESOURCE_0109 color_desc = target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   D3D12DDIARG_CREATERESOURCE_0109 depth_desc = target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_D32_FLOAT,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   D3D12DDIARG_CREATERESOURCE_0109 cube_desc = target_texture_desc(
      D3D12DDI_RD_TEXTURECUBE, DXGI_FORMAT_D24_UNORM_S8_UINT,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view_desc;
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW dsv_desc;

   prepare();
   CHECK(create_descriptor_heap(&rtv_heap, &rtv_mem) == S_OK);
   CHECK(create_descriptor_heap(&dsv_heap, &dsv_mem) == S_OK);

   /* 缓冲：拒绝，写空记录。 */
   CHECK(create_target_buffer(0) == S_OK);
   memset(&view_desc, 0, sizeof(view_desc));
   view_desc.hDrvResource.pDrvPrivate = target_resource_mem[0];
   view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   view_desc.ResourceDimension = D3D12DDI_RD_BUFFER;
   view_desc.Buffer.FirstElement = 0;
   view_desc.Buffer.NumElements = 4;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 0));
   CHECK(target_record_zero(rtv_mem, 0));
   CHECK(sink_contains("buffer render target views are not handled"));
   CHECK(view_call_count_named("view:create") == 0);

   /* 同一张缓冲配 DSV 入口同样拒绝，写原因与空记录。 */
   memset(&dsv_desc, 0, sizeof(dsv_desc));
   dsv_desc.hDrvResource.pDrvPrivate = target_resource_mem[0];
   dsv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   dsv_desc.ResourceDimension = D3D12DDI_RD_BUFFER;
   sink_reset();
   core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc,
                                        target_cpu_at(dsv_mem, 0));
   CHECK(target_record_zero(dsv_mem, 0));
   CHECK(sink_contains("buffer render target views are not handled"));
   CHECK(view_call_count_named("view:create") == 0);
   destroy_target_resource(0);

   /* 2D 彩色纹理：一条合法记录之后逐项拒绝。 */
   CHECK(create_target_texture(1, color_desc) == S_OK);
   memset(&view_desc, 0, sizeof(view_desc));
   view_desc.hDrvResource.pDrvPrivate = target_resource_mem[1];
   view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   view_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   view_desc.Tex2D.MipSlice = 0;
   view_desc.Tex2D.FirstArraySlice = 0;
   view_desc.Tex2D.ArraySize = 1;
   view_desc.Tex2D.PlaneSlice = 0;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 0));
   CHECK(!target_record_zero(rtv_mem, 0));
   CHECK(view_call_count_named("view:create") == 1);

   /* mip 越界：资源有 4 级，MipSlice 4。 */
   view_desc.Tex2D.MipSlice = 4;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 0));
   CHECK(target_record_zero(rtv_mem, 0));
   CHECK(sink_contains("is not inside the resource's mip chain"));
   CHECK(view_call_count_named("view:create") == 1);

   /* 层越界：资源有 2 层，FirstArraySlice 2。 */
   view_desc.Tex2D.MipSlice = 0;
   view_desc.Tex2D.FirstArraySlice = 2;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 0));
   CHECK(target_record_zero(rtv_mem, 0));
   CHECK(sink_contains("does not fit in the resource's array layers"));

   /* 族外格式：R8G8B8A8 资源配 R32_FLOAT。 */
   view_desc.Tex2D.FirstArraySlice = 0;
   view_desc.Format = DXGI_FORMAT_R32_FLOAT;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 0));
   CHECK(target_record_zero(rtv_mem, 0));
   CHECK(sink_contains("is not in the resource format's family"));

   /* 平面越界：彩色资源只有 1 个平面，PlaneSlice 1。 */
   view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   view_desc.Tex2D.PlaneSlice = 1;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 0));
   CHECK(target_record_zero(rtv_mem, 0));
   CHECK(sink_contains("is not inside the resource's planes"));

   /* 目的句柄在 DSV 堆里：RTV 入口拒绝，不改那条记录。 */
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(dsv_mem, 0));
   CHECK(sink_contains("is not in a RTV heap"));
   CHECK(target_record_zero(dsv_mem, 0));

   /* 目的句柄为 0 与描述为空：只写原因。 */
   {
      D3D12DDI_CPU_DESCRIPTOR_HANDLE none;
      memset(&none, 0, sizeof(none));
      core_table.pfnCreateRenderTargetView(make_device(), NULL, none);
      CHECK(sink_contains("desc is NULL"));
      core_table.pfnCreateRenderTargetView(make_device(), &view_desc, none);
      CHECK(sink_contains("DestDescriptor.ptr=0"));
   }

   /* 空资源：写空记录，不建视图。 */
   view_desc.Tex2D.PlaneSlice = 0;
   view_desc.hDrvResource.pDrvPrivate = NULL;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 1));
   CHECK(target_record_zero(rtv_mem, 1));
   CHECK(view_call_count_named("view:create") == 1);

   destroy_target_resource(1);

   /* 只有深度平面的资源上要只读模板：拒绝，写空。 */
   CHECK(create_target_texture(2, depth_desc) == S_OK);
   memset(&dsv_desc, 0, sizeof(dsv_desc));
   dsv_desc.hDrvResource.pDrvPrivate = target_resource_mem[2];
   dsv_desc.Format = DXGI_FORMAT_D32_FLOAT;
   dsv_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   dsv_desc.Flags = D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL;
   dsv_desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc,
                                        target_cpu_at(dsv_mem, 0));
   CHECK(target_record_zero(dsv_mem, 0));
   CHECK(sink_contains("asks for a read-only stencil"));
   CHECK(view_call_count_named("view:create") == 1);
   destroy_target_resource(2);

   /* DSV 没有三维视图：立方资源配三维维度。 */
   CHECK(create_target_texture(3, cube_desc) == S_OK);
   memset(&dsv_desc, 0, sizeof(dsv_desc));
   dsv_desc.hDrvResource.pDrvPrivate = target_resource_mem[3];
   dsv_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   dsv_desc.ResourceDimension = D3D12DDI_RD_TEXTURE3D;
   core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc,
                                        target_cpu_at(dsv_mem, 0));
   CHECK(target_record_zero(dsv_mem, 0));
   CHECK(sink_contains("a DSV does not have a 3D view"));
   destroy_target_resource(3);

   /* DSV 的资源为空：写空记录，不建视图，也不写原因。 */
   memset(&dsv_desc, 0, sizeof(dsv_desc));
   dsv_desc.hDrvResource.pDrvPrivate = NULL;
   dsv_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   dsv_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   dsv_desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc,
                                        target_cpu_at(dsv_mem, 0));
   CHECK(target_record_zero(dsv_mem, 0));
   CHECK(view_call_count_named("view:create") == 1);

   /* 两个入口的表外维度：0、6、7 与 0xFFFFFFFF 各拒绝一次，写空记录。 */
   CHECK(create_target_texture(1, target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_TYPELESS,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) == S_OK);
   CHECK(create_target_texture(2, target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R32_TYPELESS,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) == S_OK);
   {
      static const unsigned dims[] = { 0, 6, 7, 0xFFFFFFFFu };
      unsigned i;

      memset(&view_desc, 0, sizeof(view_desc));
      view_desc.hDrvResource.pDrvPrivate = target_resource_mem[1];
      view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      view_desc.Tex2D.ArraySize = 1;
      memset(&dsv_desc, 0, sizeof(dsv_desc));
      dsv_desc.hDrvResource.pDrvPrivate = target_resource_mem[2];
      dsv_desc.Format = DXGI_FORMAT_D32_FLOAT;
      dsv_desc.Tex2D.ArraySize = 1;
      for (i = 0; i < sizeof(dims) / sizeof(dims[0]); i++) {
         view_desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dims[i];
         core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                              target_cpu_at(rtv_mem, 0));
         CHECK(target_record_zero(rtv_mem, 0));
         dsv_desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dims[i];
         core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc,
                                              target_cpu_at(dsv_mem, 0));
         CHECK(target_record_zero(dsv_mem, 0));
      }
      CHECK(sink_contains("is not a texture dimension"));
      CHECK(view_call_count_named("view:create") == 1);
   }

   /* 无类型资源配有名视图：按格式族收下，记录写视图格式。 */
   view_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 1));
   CHECK(target_record_format(rtv_mem, 1) ==
         (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM);
   dsv_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc,
                                        target_cpu_at(dsv_mem, 1));
   CHECK(target_record_format(dsv_mem, 1) ==
         (uint32_t)DXGI_FORMAT_D32_FLOAT);
   CHECK(view_call_count_named("view:create") == 3);
   destroy_target_resource(1);
   destroy_target_resource(2);

   /* R16_TYPELESS 配 D16_UNORM 的 DSV 同样收下。 */
   CHECK(create_target_texture(3, target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R16_TYPELESS,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) == S_OK);
   memset(&dsv_desc, 0, sizeof(dsv_desc));
   dsv_desc.hDrvResource.pDrvPrivate = target_resource_mem[3];
   dsv_desc.Format = DXGI_FORMAT_D16_UNORM;
   dsv_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   dsv_desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc,
                                        target_cpu_at(dsv_mem, 0));
   CHECK(target_record_format(dsv_mem, 0) ==
         (uint32_t)DXGI_FORMAT_D16_UNORM);
   CHECK(view_call_count_named("view:create") == 4);
   destroy_target_resource(3);

   destroy_descriptor_heap(rtv_mem);
   destroy_descriptor_heap(dsv_mem);
}

/* 描述符拷贝：RTV 堆与 DSV 堆各写一条记录，各拷一条，载荷与所属堆地址一致；
 * 没有写过的记录是空的。 */
static void
case_target_copy(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 rtv_heap =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 4, 0);
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 dsv_heap =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, 2, 0);
   unsigned char *rtv_mem = NULL;
   unsigned char *dsv_mem = NULL;
   D3D12DDIARG_CREATERESOURCE_0109 color_desc = target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   D3D12DDIARG_CREATERESOURCE_0109 depth_desc = target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_D24_UNORM_S8_UINT,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view_desc;
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW dsv_desc;

   prepare();
   CHECK(create_descriptor_heap(&rtv_heap, &rtv_mem) == S_OK);
   CHECK(create_descriptor_heap(&dsv_heap, &dsv_mem) == S_OK);

   /* RTV 写第 0 条，拷到第 1 条。 */
   CHECK(create_target_texture(0, color_desc) == S_OK);
   memset(&view_desc, 0, sizeof(view_desc));
   view_desc.hDrvResource.pDrvPrivate = target_resource_mem[0];
   view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   view_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   view_desc.Tex2D.MipSlice = 1;
   view_desc.Tex2D.FirstArraySlice = 1;
   view_desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc,
                                        target_cpu_at(rtv_mem, 0));
   CHECK(!target_record_zero(rtv_mem, 0));
   CHECK(target_record_zero(rtv_mem, 2));
   core_table.pfnCopyDescriptorsSimple(
      make_device(), 1, target_cpu_at(rtv_mem, 1), target_cpu_at(rtv_mem, 0),
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
   CHECK(memcmp(target_record_at(rtv_mem, 1), target_record_at(rtv_mem, 0),
                D3D12_TEXTURE_TARGET_RECORD_BYTES) == 0);
   check_target_view_empty(rtv_mem, 0);
   check_target_view_empty(rtv_mem, 1);

   /* DSV 写第 0 条，拷到第 1 条。 */
   CHECK(create_target_texture(1, depth_desc) == S_OK);
   memset(&dsv_desc, 0, sizeof(dsv_desc));
   dsv_desc.hDrvResource.pDrvPrivate = target_resource_mem[1];
   dsv_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   dsv_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   dsv_desc.Flags = D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH |
                    D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL;
   dsv_desc.Tex2D.MipSlice = 1;
   dsv_desc.Tex2D.FirstArraySlice = 1;
   dsv_desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc,
                                        target_cpu_at(dsv_mem, 0));
   CHECK(!target_record_zero(dsv_mem, 0));
   core_table.pfnCopyDescriptorsSimple(
      make_device(), 1, target_cpu_at(dsv_mem, 1), target_cpu_at(dsv_mem, 0),
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV);
   CHECK(memcmp(target_record_at(dsv_mem, 1), target_record_at(dsv_mem, 0),
                D3D12_TEXTURE_TARGET_RECORD_BYTES) == 0);
   check_target_view_empty(dsv_mem, 0);
   check_target_view_empty(dsv_mem, 1);

   CHECK(view_call_count_named("view:create") == 2);
   destroy_target_resource(0);
   destroy_target_resource(1);
   CHECK(view_call_count_named("view:destroy") == 2);

   destroy_descriptor_heap(rtv_mem);
   destroy_descriptor_heap(dsv_mem);
}

/* d3d12_texture_target_record_read：按类型读回整份载荷，类型不符、句柄为 0
 * 与输出为空回假。 */
static void
case_target_record_read(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 rtv_heap =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 2, 0);
   unsigned char *rtv_mem = NULL;
   D3D12DDIARG_CREATERESOURCE_0109 color_desc = target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view_desc;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE none;
   struct d3d12_texture_target_record rec;
   struct d3d12_resource *resource;

   prepare();
   CHECK(create_descriptor_heap(&rtv_heap, &rtv_mem) == S_OK);
   CHECK(create_target_texture(0, color_desc) == S_OK);
   resource = (struct d3d12_resource *)target_resource_mem[0];

   memset(&view_desc, 0, sizeof(view_desc));
   view_desc.hDrvResource.pDrvPrivate = resource;
   view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   view_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   view_desc.Tex2D.MipSlice = 1;
   view_desc.Tex2D.FirstArraySlice = 1;
   view_desc.Tex2D.ArraySize = 1;
   dest = target_cpu_at(rtv_mem, 0);
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc, dest);

   memset(&none, 0, sizeof(none));

   /* 按同一类型读回：整份载荷与记录一致，资源地址与该 mip 的宽高对上。 */
   memset(&rec, 0, sizeof(rec));
   CHECK(d3d12_texture_target_record_read(dest,
                                          D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                                          &rec));
   CHECK(rec.view != 0 && rec.mip == 1);
   CHECK(rec.resource == (uint64_t)(uintptr_t)resource);
   CHECK(rec.width == 32 && rec.height == 32);

   /* 类型不符（按 DSV 类型读 RTV 堆的句柄）、句柄为 0 与输出为空回假。 */
   CHECK(!d3d12_texture_target_record_read(dest,
                                           D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV,
                                           &rec));
   CHECK(!d3d12_texture_target_record_read(none,
                                           D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                                           &rec));
   CHECK(!d3d12_texture_target_record_read(dest,
                                           D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                                           NULL));

   destroy_target_resource(0);
   CHECK(memory_zero(target_resource_mem[0], sizeof(target_resource_mem[0])));
   destroy_descriptor_heap(rtv_mem);
}

/* 可转换格式表：建资源时纹理对象复制保存运行时给的表（运行时的表只在建立入口
 * 这一次调用里有效），视图规则按副本收表内的族外格式；销毁纹理时副本释放。 */
static void
case_castable_formats(void)
{
   DXGI_FORMAT given[2] = {DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_FLOAT};
   D3D12DDIARG_CREATERESOURCE_0109 color_desc = target_texture_desc(
      D3D12DDI_RD_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   struct d3d12_texture_view_params key;
   struct d3d12_texture_rules_error err;
   struct d3d12_resource *resource;

   prepare();
   color_desc.pCastableFormats = given;
   color_desc.NumCastableFormats = 2;
   CHECK(create_target_texture(0, color_desc) == S_OK);
   resource = (struct d3d12_resource *)target_resource_mem[0];
   CHECK(resource->desc.NumCastableFormats == 2);
   CHECK(resource->desc.pCastableFormats != NULL &&
         resource->desc.pCastableFormats != given);
   /* 运行时的表改掉之后，副本不变。 */
   given[0] = DXGI_FORMAT_UNKNOWN;
   given[1] = DXGI_FORMAT_UNKNOWN;
   CHECK(resource->desc.pCastableFormats[0] == DXGI_FORMAT_R32_UINT &&
         resource->desc.pCastableFormats[1] == DXGI_FORMAT_R32_FLOAT);

   memset(&srv, 0, sizeof(srv));
   srv.hDrvResource.pDrvPrivate = resource;
   srv.Format = DXGI_FORMAT_R32_UINT;
   srv.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   srv.Shader4ComponentMapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_texture_view_srv_params(&srv, d3d12_resource_desc(resource),
                                       &key, &err) == 1);
   srv.Format = DXGI_FORMAT_R8G8B8A8_UINT;
   CHECK(d3d12_texture_view_srv_params(&srv, d3d12_resource_desc(resource),
                                       &key, &err) == 0);

   destroy_target_resource(0);
   check_allocations_balanced();
}

/* ---- 5. 视频平面格式的平面视图 ----------------------------------------------- */

/* 视频用例的后端表：查询、建立与子资源按建图像参数回答。 */
static struct d3d12_device_backend video_view_backend;

/* 建 NV12 320×240 纹理后的两个平面视图：SRV 换算出平面自己的 pipe
 * 格式与 aspect 位（亮度 R8 取 PLANE_0、色度 R8G8 取 PLANE_1）；RTV
 * 的记录宽高按平面尺寸（色度平面 160×120）。 */
static void
case_video_plane_views(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 rtv_heap =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 2, 0);
   unsigned char *rtv_mem = NULL;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view_desc;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest;
   struct d3d12_texture_view_params key;
   struct d3d12_image_view_params params;
   struct d3d12_texture_target_record rec;
   struct d3d12_resource *resource;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   prepare();
   video_view_backend = *d3d12_fake_backend_table();
   d3d12_fake_backend_video_images(&video_view_backend);
   dev_mem.backend = &video_view_backend;

   CHECK(create_descriptor_heap(&rtv_heap, &rtv_mem) == S_OK);

   /* NV12 320×240、单层、单级 mip、带渲染目标标志（RTV 的平面
    * 视图需要）。堆大小取布局总大小 196608 按 64 KiB
    * 取整。 */
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 320;
   desc.Height = 240;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_NV12;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc =
         board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, 262144);

      hHeap.pDrvPrivate = target_heap_mem[0];
      hRTHeap.handle = (void *)(uintptr_t)(TEST_RT_RESOURCE + 0);
      hResource.pDrvPrivate = target_resource_mem[0];
      CHECK(core_table.pfnCreateHeapAndResource(
               make_device(), &heap_desc, hHeap, hRTHeap, &desc,
               &board_clear_values, session, hResource) == S_OK);
   }
   resource = (struct d3d12_resource *)target_resource_mem[0];

   /* 两个平面的 SRV 参数：格式是平面的 pipe 格式，aspect 是平面 0、
    * 平面 1 两位。 */
   key = view_key(D3D12_TEXTURE_VIEW_CLASS_SRV, 0, 1, 0, 1, 0.0f);
   key.resource = resource;
   key.format = DXGI_FORMAT_R8_UNORM;
   key.plane = 0;
   CHECK(d3d12_texture_view_image_params(&key, resource, &params));
   CHECK(params.image == resource->texture.image);
   CHECK(params.format == (uint32_t)PIPE_FORMAT_R8_UNORM);
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_PLANE_0);
   CHECK(params.usage == D3D12_IMAGE_USAGE_SAMPLED);
   key.format = DXGI_FORMAT_R8G8_UNORM;
   key.plane = 1;
   CHECK(d3d12_texture_view_image_params(&key, resource, &params));
   CHECK(params.format == (uint32_t)PIPE_FORMAT_R8G8_UNORM);
   CHECK(params.aspects == D3D12_IMAGE_ASPECT_PLANE_1);

   /* RTV 的记录宽高：亮度平面 320×240，色度平面
    * 160×120。 */
   memset(&view_desc, 0, sizeof(view_desc));
   view_desc.hDrvResource.pDrvPrivate = resource;
   view_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   view_desc.Tex2D.MipSlice = 0;
   view_desc.Tex2D.FirstArraySlice = 0;
   view_desc.Tex2D.ArraySize = 1;
   view_desc.Format = DXGI_FORMAT_R8_UNORM;
   view_desc.Tex2D.PlaneSlice = 0;
   dest = target_cpu_at(rtv_mem, 0);
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc, dest);
   memset(&rec, 0, sizeof(rec));
   CHECK(d3d12_texture_target_record_read(
            dest, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, &rec));
   CHECK(rec.resource == (uint64_t)(uintptr_t)resource);
   CHECK(rec.width == 320 && rec.height == 240);

   view_desc.Format = DXGI_FORMAT_R8G8_UNORM;
   view_desc.Tex2D.PlaneSlice = 1;
   dest = target_cpu_at(rtv_mem, 1);
   core_table.pfnCreateRenderTargetView(make_device(), &view_desc, dest);
   memset(&rec, 0, sizeof(rec));
   CHECK(d3d12_texture_target_record_read(
            dest, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, &rec));
   CHECK(rec.width == 160 && rec.height == 120);

   /* 两个平面视图建了两次。 */
   CHECK(view_call_count_named("view:create") == 2);

   destroy_target_resource(0);
   CHECK(memory_zero(target_resource_mem[0],
                     sizeof(target_resource_mem[0])));
   destroy_descriptor_heap(rtv_mem);
   dev_mem.backend = d3d12_fake_backend_table();
}

/* ---- 6. 多重采样纹理的 UAV ------------------------------------------------- */

/* 4 倍、8×8、R32_UINT 的 UAV 纹理：DDI 的 Tex2D 视图建成二维（数组）存储视图
 * （mip 0、单层），后端收到存储用途；MipSlice 1 在描述符入口拒绝，写空描述符并
 * 写出原因。 */
static void
case_multisample_uav(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 uav_heap =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, 0);
   unsigned char *uav_mem = NULL;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 view_desc;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest;
   const struct d3d12_fake_backend_view_call *rec;
   struct d3d12_resource *resource;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   prepare();
   CHECK(create_descriptor_heap(&uav_heap, &uav_mem) == S_OK);

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 8;
   desc.Height = 8;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_R32_UINT;
   desc.SampleDesc.Count = 4;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, TEST_IMAGE_SIZE);
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = target_heap_mem[0];
   hRTHeap.handle = (void *)(uintptr_t)(TEST_RT_RESOURCE + 0);
   hResource.pDrvPrivate = target_resource_mem[0];
   CHECK(core_table.pfnCreateHeapAndResource(
            make_device(), &heap_desc, hHeap, hRTHeap, &desc,
            &board_clear_values, session, hResource) == S_OK);
   resource = (struct d3d12_resource *)target_resource_mem[0];
   CHECK(resource->texture.sample_count == 4);

   memset(&view_desc, 0, sizeof(view_desc));
   view_desc.hDrvResource.pDrvPrivate = resource;
   view_desc.Format = DXGI_FORMAT_R32_UINT;
   view_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   view_desc.Tex2D.MipSlice = 0;
   view_desc.Tex2D.FirstArraySlice = 0;
   view_desc.Tex2D.ArraySize = 1;
   view_desc.Tex2D.PlaneSlice = 0;
   dest = target_cpu_at(uav_mem, 0);
   core_table.pfnCreateUnorderedAccessView(make_device(), &view_desc, dest);
   CHECK(view_call_count_named("view:create") == 1);
   rec = d3d12_fake_backend_view_call(0);
   CHECK(rec != NULL && strcmp(rec->name, "view:create") == 0);
   if (rec != NULL) {
      CHECK(rec->type == D3D12_IMAGE_VIEW_TYPE_2D);
      CHECK(rec->format == (uint32_t)PIPE_FORMAT_R32_UINT);
      CHECK(rec->aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(rec->base_mip_level == 0 && rec->level_count == 1);
      CHECK(rec->base_array_layer == 0 && rec->layer_count == 1);
   }

   /* MipSlice 1：拒绝，写空描述符并在日志里写出字段与原值。 */
   view_desc.Tex2D.MipSlice = 1;
   dest = target_cpu_at(uav_mem, 1);
   core_table.pfnCreateUnorderedAccessView(make_device(), &view_desc, dest);
   CHECK(view_call_count_named("view:create") == 1);
   check_target_view_empty(uav_mem, 1);
   CHECK(sink_contains("is not 0 on a UAV of a multisampled texture"));

   destroy_target_resource(0);
   destroy_descriptor_heap(uav_mem);
}

/* ---- 7. 采样器反馈的无序访问视图 ------------------------------------------ */

/* 空配对资源、反馈句柄为空、反馈资源未建出、一层与两层、非反馈图几种输入。空
 * 配对、反馈句柄为空与反馈资源未建出写出的描述符与纹理 UAV 的空描述符逐字节相
 * 同，后两条各写一行原因；一层与两层分别建二维与二维数组视图（格式 R32G32_UINT、
 * mip 0、层数取反馈图的 DepthOrArraySize），第二次取同一组参数命中缓存；非反馈图
 * 写一行原因并写空描述符。 */
static void
case_sampler_feedback_uav(void)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 heap_desc =
      target_heap_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 10, 0);
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 null_desc;
   D3D12DDI_HRESOURCE no_resource, target, feedback;
   unsigned char *uav_mem = NULL;
   struct d3d12_descriptor_view params;
   const struct d3d12_fake_backend_view_call *rec;
   const uint8_t *record;
   unsigned i;

   prepare();
   CHECK(create_descriptor_heap(&heap_desc, &uav_mem) == S_OK);
   memset(&no_resource, 0, sizeof(no_resource));

   /* 现有的纹理 UAV 空描述符：资源句柄为空时写空描述符。 */
   memset(&null_desc, 0, sizeof(null_desc));
   null_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   null_desc.Format = DXGI_FORMAT_R32G32_UINT;
   core_table.pfnCreateUnorderedAccessView(make_device(), &null_desc,
                                           target_cpu_at(uav_mem, 0));

   /* 配对资源为空、反馈图有效：写出的描述与上面的空描述符逐字节相同。 */
   CHECK(create_feedback_texture(0, 1) == S_OK);
   memset(&feedback, 0, sizeof(feedback));
   feedback.pDrvPrivate = (struct d3d12_resource *)target_resource_mem[0];
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), no_resource, feedback, target_cpu_at(uav_mem, 1));
   CHECK(view_call_count_named("view:create") == 0);
   CHECK(memcmp(target_record_at(uav_mem, 0), target_record_at(uav_mem, 1),
                D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   check_target_view_empty(uav_mem, 1);
   destroy_target_resource(0);

   /* 配对资源有效、反馈句柄为空：写一行原因，描述符与空纹理 UAV 的空描述符逐
    * 字节相同；同一原因只写第一次。 */
   prepare();
   CHECK(create_texture() == S_OK);
   memset(&target, 0, sizeof(target));
   memset(&feedback, 0, sizeof(feedback));
   target.pDrvPrivate = (struct d3d12_resource *)resource_mem;
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 2));
   CHECK(view_call_count_named("view:create") == 0);
   CHECK(memcmp(target_record_at(uav_mem, 0), target_record_at(uav_mem, 2),
                D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   check_target_view_empty(uav_mem, 2);
   CHECK(sink_count("feedback resource handle is NULL") == 1);
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 3));
   CHECK(view_call_count_named("view:create") == 0);
   CHECK(memcmp(target_record_at(uav_mem, 0), target_record_at(uav_mem, 3),
                D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   check_target_view_empty(uav_mem, 3);
   CHECK(sink_count("feedback resource handle is NULL") == 1);

   /* 反馈资源未建出：句柄指向一块零值的资源对象内存，零值即未建出的状态。写一
    * 行原因，描述符同样与空纹理 UAV 的空描述符逐字节相同；同一原因只写第一次。 */
   CHECK(!d3d12_resource_is_created(
      (const struct d3d12_resource *)typed_resource_mem));
   memset(&feedback, 0, sizeof(feedback));
   feedback.pDrvPrivate = (struct d3d12_resource *)typed_resource_mem;
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 4));
   CHECK(view_call_count_named("view:create") == 0);
   CHECK(memcmp(target_record_at(uav_mem, 0), target_record_at(uav_mem, 4),
                D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   check_target_view_empty(uav_mem, 4);
   CHECK(sink_count("is not a created resource") == 1);
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 5));
   CHECK(view_call_count_named("view:create") == 0);
   CHECK(memcmp(target_record_at(uav_mem, 0), target_record_at(uav_mem, 5),
                D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   check_target_view_empty(uav_mem, 5);
   CHECK(sink_count("is not a created resource") == 1);
   destroy_texture();

   /* 一层：二维视图。 */
   prepare();
   CHECK(create_texture() == S_OK);
   CHECK(create_feedback_texture(0, 1) == S_OK);
   memset(&target, 0, sizeof(target));
   memset(&feedback, 0, sizeof(feedback));
   target.pDrvPrivate = (struct d3d12_resource *)resource_mem;
   feedback.pDrvPrivate = (struct d3d12_resource *)target_resource_mem[0];
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 2));
   CHECK(view_call_count_named("view:create") == 1);
   rec = d3d12_fake_backend_view_call(0);
   CHECK(rec != NULL && strcmp(rec->name, "view:create") == 0);
   if (rec != NULL) {
      CHECK(rec->type == D3D12_IMAGE_VIEW_TYPE_2D);
      CHECK(rec->format == (uint32_t)PIPE_FORMAT_R32G32_UINT);
      CHECK(rec->aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(rec->base_mip_level == 0 && rec->level_count == 1);
      CHECK(rec->base_array_layer == 0 && rec->layer_count == 1);
   }
   record = target_record_at(uav_mem, 2);
   for (i = 0; i < D3D12_FAKE_BACKEND_VIEW_DESC_BYTES; i++)
      CHECK(record[i] == (uint8_t)(D3D12_FAKE_BACKEND_VIEW_STORAGE_BASE + i));
   for (i = D3D12_FAKE_BACKEND_VIEW_DESC_BYTES;
        i < D3D12_DESCRIPTOR_WRITE_BYTES; i++)
      CHECK(record[i] == 0);
   CHECK(d3d12_descriptor_view_read(
      (const struct d3d12_descriptor_heap *)uav_mem, 2, &params));
   CHECK(params.kind == D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE);
   CHECK(params.format == (uint32_t)DXGI_FORMAT_R32G32_UINT);
   CHECK(params.flags == 0);
   CHECK(params.element_bytes == 0x0100u);
   CHECK(params.first_element == 0 && params.element_count == 1);

   /* 同一组参数第二次：命中缓存，不再建视图，描述不变。 */
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 3));
   CHECK(view_call_count_named("view:create") == 1);
   CHECK(memcmp(target_record_at(uav_mem, 2), target_record_at(uav_mem, 3),
                D3D12_DESCRIPTOR_WRITE_BYTES) == 0);
   destroy_texture();
   destroy_target_resource(0);
   CHECK(view_call_count_named("view:destroy") == 1);

   /* 两层：二维数组视图，层 0 起 2 层。 */
   prepare();
   CHECK(create_texture() == S_OK);
   CHECK(create_feedback_texture(0, 2) == S_OK);
   memset(&target, 0, sizeof(target));
   memset(&feedback, 0, sizeof(feedback));
   target.pDrvPrivate = (struct d3d12_resource *)resource_mem;
   feedback.pDrvPrivate = (struct d3d12_resource *)target_resource_mem[0];
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 2));
   CHECK(view_call_count_named("view:create") == 1);
   rec = d3d12_fake_backend_view_call(0);
   CHECK(rec != NULL && strcmp(rec->name, "view:create") == 0);
   if (rec != NULL) {
      CHECK(rec->type == D3D12_IMAGE_VIEW_TYPE_2D_ARRAY);
      CHECK(rec->format == (uint32_t)PIPE_FORMAT_R32G32_UINT);
      CHECK(rec->base_mip_level == 0 && rec->level_count == 1);
      CHECK(rec->base_array_layer == 0 && rec->layer_count == 2);
   }
   CHECK(d3d12_descriptor_view_read(
      (const struct d3d12_descriptor_heap *)uav_mem, 2, &params));
   CHECK(params.kind == D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE);
   CHECK(params.first_element == 0 && params.element_count == 2);
   destroy_texture();
   destroy_target_resource(0);

   /* 反馈句柄是普通纹理：写一行原因，描述符为空；同一原因只写第一次。 */
   prepare();
   CHECK(create_texture() == S_OK);
   memset(&target, 0, sizeof(target));
   memset(&feedback, 0, sizeof(feedback));
   target.pDrvPrivate = (struct d3d12_resource *)resource_mem;
   feedback.pDrvPrivate = (struct d3d12_resource *)resource_mem;
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 0));
   core_table.pfnCreateSamplerFeedbackUnorderedAccessView(
      make_device(), target, feedback, target_cpu_at(uav_mem, 1));
   CHECK(view_call_count_named("view:create") == 0);
   CHECK(target_record_zero(uav_mem, 0));
   CHECK(target_record_zero(uav_mem, 1));
   check_target_view_empty(uav_mem, 0);
   CHECK(sink_count("is not a sampler feedback texture") == 1);
   destroy_texture();

   destroy_descriptor_heap(uav_mem);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   setup_table();

   case_hit_and_new();
   case_failure();
   case_threads();
   case_image_params();
   case_image_params_r24g8_no_flag();
   case_target_rtv_dimensions();
   case_target_dsv_dimensions();
   case_target_rejects();
   case_target_copy();
   case_target_record_read();
   case_castable_formats();
   case_video_plane_views();
   case_multisample_uav();
   case_sampler_feedback_uav();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_texture_view_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
