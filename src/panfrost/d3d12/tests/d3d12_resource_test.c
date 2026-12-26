/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_memory 装进设备核心表之后调用，与运行时走的是同一
 * 条路：pfnCalcPrivateHeapAndResourceSizes 的资源部分、pfnCreateHeapAndResource
 * 的提交缓冲与放置缓冲、pfnDestroyHeapAndResource 的资源分支。设备用假后端与
 * 假运行时的核心层分配回调建出：PC 上没有本驱动的适配器，真的 kmod 设备与 PanVK
 * 缓冲无法创建（模块文档 docs/d3d12/memory/buffers/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：memory 一区的入口非空；大小按堆描述与资源描述各自回答，资源
 *      部分只算资源对象。
 *   2. 提交缓冲：先建堆（核心层分配、导入、在整块内存上建 VkBuffer），再在
 *      偏移 0 建缓冲；缓冲引用堆的 VkBuffer，地址等于堆地址加偏移；清除值非空时
 *      照收下、不参与判定。
 *   3. 逐字段取值：Width 取 0、1、UINT32_MAX、UINT32_MAX + 1；描述的每个字段各
 *      给一个非法值；CreateAtVirtualAddress 取 0 收下（非 0 的两条路径在 4c）；
 *      纹理交给纹理模块建出；受保护会话回 E_INVALIDARG。
 *   4. 放置：偏移取 0、65535、65536、恰好到堆尾、越过堆尾；堆的 Flags 取
 *      NONE、只有 BUFFERS、只有纹理类别位与三类位齐全的混放。能收的建出再拆掉，
 *      不能收的回 E_INVALIDARG 且按相反次序收尾。
 *      放置的堆也可以只由基资源指明（开发板实测的次序：运行时建堆时连带建
 *      一块覆盖整个堆的缓冲，放置缓冲的 hHeap 为空、
 *      ReuseBufferGPUVA.BaseAddress.UMD.hResource 是那块缓冲）：偏移 0 与 65536
 *      各建一块，都不调后端建缓冲，引用堆的 VkBuffer 加各自的偏移；按四种次序
 *      拆除（先放置缓冲、先连带的缓冲、先堆、堆与连带的缓冲一起）都不重复释放，
 *      VkBuffer 只随堆销毁一次，地址查找表始终只有堆的一条；越界、基资源不是
 *      与堆一起建出的缓冲、基资源没有建出、两种指法都没有，各拒绝并写原值。
 *   5. 失败注入：建提交缓冲的每一步各注入一次（核心层分配、导入、描述校验、
 *      建堆的 VkBuffer），核对收尾次序、allocations 计数，以及核心层分配要么被
 *      核心层释放、要么由后端放掉内存对象。
 *   5b. 按给定 GPU 地址重建（能力 1087 报 TIER_1）：堆 131072 字节建在 0x110000000
 *      上，覆盖它的缓冲地址相同；放置缓冲在偏移 65536 上，给定地址等于堆地址加
 *      偏移时收下，不等时拒绝并写原因；资源类型不是缓冲（三个纹理类型与一个表外
 *      取值）在建堆之前拒绝、不建分配。
 *   6. 销毁：缓冲先拆、堆后拆；空句柄与没建出的缓冲不动作。
 *   7. 五个资源查询：缓冲的地址、分配信息（描述版与已建出版）、子资源 0、所在堆
 *      的分配句柄；纹理描述版的分配信息（假后端查询三次、64 KiB 对齐）；没建出的
 *      对象与输出指针为空的原因。
 *      上传堆、回读堆与默认堆上的提交缓冲（开发板实测的三行入参）地址都是堆的
 *      地址，不是 0。
 *   8. 后端缓冲句柄查询：建出时是堆的 VkBuffer 与缓冲在其中的偏移（录制入口经
 *      它取后端缓冲），空指针与没建出时回 NULL、偏移 0。
 *   9. 每个堆一个 VkBuffer：一个堆上放 1000 块放置缓冲，后端只建一次缓冲、
 *      查找表只有 1 条；对覆盖区与各放置缓冲的地址查找一次命中堆的缓冲，偏移
 *      按堆算；拆掉放置缓冲不影响查找。Width 0xFFFF0000 的提交缓冲建得出（堆
 *      0xFFFF0000 字节）；Width 0xFFFF0001 取整后要 4 GiB，超过单个 VkBuffer 的
 *      上限，分配信息查询与建立入口都在描述校验处拒绝。
 *  10. 资源的 32 位视频地址：堆的映射（假 map32 第一次交回 0x10000000）加资源
 *      在堆里的偏移；NV12 纹理与缓冲同一条公式；地址加偏移超过 32 位拒绝并写
 *      两边的值；资源没有建出与空参数写原因回 E_INVALIDARG；拆堆先解映射。
 *  11. 紧密对齐的接入：带 USE_TIGHT_ALIGNMENT 的缓冲经 0111 入口回答分配信息，
 *      同一描述连查两次相同；同一个堆上按 256 字节的偏移放三块 Width=100 的
 *      缓冲；偏移不对齐与越过堆尾各拒绝；提交缓冲的已建资源分配信息与建立时
 *      相同（4096 对齐、运行时大小 4096）。
 * 文档：D12-MEM-BUF
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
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
#include "d3d12_va_map.h"
#include "d3d12_video_res.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* %p 写出的空句柄：64 位是 16 位十六进制，32 位是 8 位。 */
#if defined(_WIN64)
#define NULL_PTR_TEXT "0000000000000000"
#else
#define NULL_PTR_TEXT "00000000"
#endif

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

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_DEVICE_FUNCS_CORE_0111 core_table_0111;
static struct d3d12_ddi_tables tables;

/* 建出设备之后三类对象里的分配数。假后端把内部逻辑设备记作一个分配，因此这个
 * 基线不是 0；建一个堆之后应比它多 1，拆掉之后回到它。缓冲不另加分配。 */
static UINT baseline_allocations;

/* 提交缓冲用例里后端交回的缓冲与内存对象。拆缓冲时按它们核对放掉的是不是
 * 建出的那一个。 */
static void *expected_buffer;
static void *expected_memory;

/* 运行时给的堆与缓冲私有内存。两个对象的大小由各自的 private_size 回答，这里
 * 各给足 512 字节并核对够用。 */
static uint64_t heap_mem[64];
static uint64_t resource_mem[96];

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
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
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
}

/* 每次用例开头清掉假后端的调用记录与两个假回调的预设返回值，并把两块私有内存
 * 清零：建堆与建缓冲之前用。建立之后只清记录用 prepare_records，不能清私有内存
 * （那里存着刚建出的对象）。 */
static void
prepare_records(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_fail_buffer_create(S_OK);
   sink_reset();
}

static void
prepare(void)
{
   prepare_records();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(resource_mem, 0, sizeof(resource_mem));
}

/* ---- 描述与调用辅助 -------------------------------------------------------- */

/* 运行时堆资源句柄与假运行时交回的分配句柄：按开发板实测的 D3DKMT 句柄形状
 * （hAllocation=0x40000740），资源句柄取相邻值。 */
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u

/* 开发板实测的地址堆起点，假后端交回的堆地址与缓冲地址都从这里算起。 */
#define TEST_GPU_ADDRESS 0x102000000ull

/* 清除值只对纹理有意义：缓冲要能带着非空的清除值建出。 */
static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

static D3D12DDIARG_CREATEHEAP_0001
board_heap_desc(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = 65536;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   return desc;
}

static D3D12DDIARG_CREATERESOURCE_0109
board_buffer_desc(void)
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

/* 经设备核心表调 pfnCreateHeapAndResource。heap_private 与 resource_private 为
 * 空时对应的句柄也留空（只建堆时资源句柄为空，放置时堆描述为空）。清除值取
 * 非空的开发板形状，用于核对缓冲忽略它。 */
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

/* 全部失败路径的账目：核心层建成的分配，要么由核心层释放，要么由后端放掉
 * 内存对象（owned 导入时由 kmod 拆分配）。两者之和应与建成的分配数相等。 */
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

/* 提交缓冲的资源一步被拒、刚建的堆被拆掉时的后端步骤：堆导入并在整块内存上建
 * VkBuffer，随后销毁 VkBuffer、放内存对象；查找表回到空。 */
static void
check_heap_rolled_back(void)
{
   CHECK(d3d12_fake_backend_memory_call_count() == 4);
   CHECK(strcmp(d3d12_fake_backend_step(0), "memory:import") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "buffer:create") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(2), "buffer:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(3), "memory:free") == 0);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
}

/* ---- 1. 按区填表与私有内存的大小 ------------------------------------------ */

static void
case_table_and_size(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc = board_buffer_desc();
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HDEVICE hDevice = make_device();

   setup_table();
   CHECK(core_table.pfnCalcPrivateHeapAndResourceSizes != NULL);
   CHECK(core_table.pfnCreateHeapAndResource != NULL);
   CHECK(core_table.pfnDestroyHeapAndResource != NULL);
   CHECK(core_table.pfnMapHeap != NULL);
   CHECK(core_table.pfnUnmapHeap != NULL);
   CHECK(core_table.pfnCheckResourceVirtualAddress != NULL);
   CHECK(core_table.pfnCheckResourceAllocationInfo != NULL);
   CHECK(core_table.pfnCheckExistingResourceAllocationInfo != NULL);
   CHECK(core_table.pfnCheckSubresourceInfo != NULL);
   CHECK(core_table.pfnCheckResourceAllocationHandle != NULL);
   CHECK(d3d12_heap_private_size() <= sizeof(heap_mem));
   CHECK(d3d12_resource_private_size() <= sizeof(resource_mem));

   memset(&session, 0, sizeof(session));

   /* 提交缓冲：堆与资源两部分都回答。 */
   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(
      hDevice, &heap_desc, &resource_desc, session);
   CHECK(sizes.Heap == d3d12_heap_private_size());
   CHECK(sizes.Resource == d3d12_resource_private_size());

   /* 只建堆：资源部分为 0。 */
   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(hDevice, &heap_desc,
                                                         NULL, session);
   CHECK(sizes.Heap == d3d12_heap_private_size());
   CHECK(sizes.Resource == 0);

   /* 在已有堆上放置：没有堆对象要建，堆部分为 0。 */
   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(hDevice, NULL,
                                                         &resource_desc,
                                                         session);
   CHECK(sizes.Heap == 0);
   CHECK(sizes.Resource == d3d12_resource_private_size());

   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(hDevice, NULL, NULL,
                                                         session);
   CHECK(sizes.Heap == 0);
   CHECK(sizes.Resource == 0);
}

/* ---- 2. 提交缓冲的建立与销毁 ---------------------------------------------- */

static void
check_committed_created(void)
{
   const struct d3d12_fake_rt_allocation *alloc =
      d3d12_fake_rt_allocation(&rt, 0);
   const struct d3d12_fake_backend_memory_call *import =
      d3d12_fake_backend_memory_call(0);
   const struct d3d12_fake_backend_memory_call *buffer =
      d3d12_fake_backend_memory_call(1);
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)resource_mem;
   struct d3d12_device_live_counts live;

   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   CHECK(alloc != NULL && strcmp(alloc->name, "pfnAllocateCb") == 0);
   CHECK(alloc != NULL && alloc->hr == S_OK);
   CHECK(alloc != NULL && alloc->resource == (HANDLE)TEST_RT_RESOURCE);
   CHECK(alloc != NULL && alloc->allocation == (D3DKMT_HANDLE)TEST_HALLOCATION);

   /* 次序：先导入堆的内存对象，再在整块内存上建堆的 VkBuffer；缓冲本身不另建
    * 后端对象。 */
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
   CHECK(buffer != NULL && strcmp(buffer->name, "buffer:create") == 0);
   CHECK(import != NULL && buffer != NULL && buffer->memory == import->handle);
   CHECK(buffer != NULL && buffer->offset == 0);
   CHECK(buffer != NULL && buffer->size == 65536);
   CHECK(buffer != NULL && buffer->address == (UINT64)TEST_GPU_ADDRESS);
   expected_buffer = buffer != NULL ? buffer->handle : NULL;
   expected_memory = import != NULL ? import->handle : NULL;

   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_resource_desc(resource) != NULL);
   CHECK(d3d12_resource_size(resource) == 65536);
   CHECK(d3d12_resource_offset(resource) == 0);
   CHECK(d3d12_resource_address(resource) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(d3d12_resource_allocation(resource) ==
         (D3DKMT_HANDLE)TEST_HALLOCATION);
   {
      uint64_t base = 1;

      CHECK(d3d12_resource_backend_buffer(resource, &base) == expected_buffer);
      CHECK(base == 0);
      CHECK(d3d12_heap_backend_buffer((const struct d3d12_heap *)heap_mem) ==
            expected_buffer);
   }
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);

   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations + 1);

   CHECK(sink_contains("buffer "));
   CHECK(sink_contains("created in heap "));
   CHECK(sink_contains("offset=0, size=65536, Width=65536"));
   CHECK(sink_contains("GPU address=0x0000000102000000"));
   CHECK(sink_contains("hAllocation=0x40000740"));
   CHECK(sink_contains("InitialBarrierLayout=4294967295"));
}

static void
case_committed_create_and_destroy(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc = board_buffer_desc();

   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                  resource_mem) == S_OK);
   check_committed_created();
   /* 清除值对缓冲没有意义：带着非空的清除值照旧建出，也不写一行拒绝。 */
   CHECK(!sink_contains("clear"));

   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   /* 次序：缓冲没有后端对象；拆堆时先销毁堆的 VkBuffer，再放内存对象。 */
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   CHECK(strcmp(d3d12_fake_backend_step(0), "buffer:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);
   {
      const struct d3d12_fake_backend_memory_call *buffer =
         d3d12_fake_backend_memory_call(0);
      const struct d3d12_fake_backend_memory_call *free_call =
         d3d12_fake_backend_memory_call(1);

      CHECK(buffer != NULL && buffer->handle == expected_buffer);
      CHECK(free_call != NULL && free_call->memory == expected_memory);
   }
   CHECK(sink_contains("buffer "));
   CHECK(sink_contains("destroyed: heap "));
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }

   /* 再拆一次：两个对象都已清零，不改变计数、不再放内存对象。 */
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
}

/* ---- 3. Width 与逐字段的取值 ---------------------------------------------- */

static void
case_width(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   struct d3d12_resource_rules_error err;

   /* Width 0：描述校验拒绝。堆先建出，再按相反次序拆掉。 */
   desc.Width = 0;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                  resource_mem) == E_INVALIDARG);
   CHECK(sink_contains("buffer desc rejected: Width=0 "
                       "(is not in 1..0xFFFF0000"));
   check_heap_rolled_back();
   check_allocations_balanced();
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }

   /* Width 1：正常建出，分配大小按 64 KiB 取整。 */
   desc.Width = 1;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                  resource_mem) == S_OK);
   CHECK(d3d12_resource_size((const struct d3d12_resource *)resource_mem) ==
         65536);
   {
      const struct d3d12_fake_backend_memory_call *buffer =
         d3d12_fake_backend_memory_call(1);

      CHECK(buffer != NULL && buffer->size == 65536);
   }
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* Width 取上限 0xFFFF0000：描述校验收下，分配大小是 0xFFFF0000。这么大的缓冲
    * 放不进 64 KiB 的堆，放置校验按"偏移加大小超过堆"拒绝，按放不下回答
    * E_OUTOFMEMORY（运行时只放过它与 S_OK）。这一条同时说明上限由纯函数头回答，
    * 资源入口负责按堆拒绝。 */
   desc.Width = D3D12_RESOURCE_MAX_WIDTH;
   CHECK(d3d12_resource_buffer_desc_valid(&desc, &err) == 1);
   CHECK(d3d12_resource_size_rounded(desc.Width) == 0xFFFF0000ull);
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                  resource_mem) == E_OUTOFMEMORY);
   CHECK(sink_contains("buffer placement rejected: "
                       "ReuseBufferGPUVA.BaseAddress.UMD.Offset=0 "
                       "(offset plus size exceeds the heap)"));
   check_allocations_balanced();
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }

   /* Width UINT32_MAX + 1：描述校验拒绝。 */
   desc.Width = 0x100000000ull;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                  resource_mem) == E_INVALIDARG);
   CHECK(sink_contains("buffer desc rejected: Width=4294967296 "
                       "(is not in 1..0xFFFF0000"));
   check_allocations_balanced();
}

/* 一个字段非法：堆先建出，描述校验拒绝，堆再拆掉。核对原因行与账目。 */
static void
check_rejected(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
               const char *field, unsigned long long value, const char *reason)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   char expected[256];

   prepare();
   CHECK(create_heap_and_resource(&heap_desc, desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   check_heap_rolled_back();
   check_allocations_balanced();
   snprintf(expected, sizeof(expected),
            "buffer desc rejected: %s=%llu (%s), return E_INVALIDARG "
            "(0x80070057)",
            field, value, reason);
   CHECK(sink_contains(expected));

   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

static void
case_invalid_fields(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();

   desc.Height = 2;
   check_rejected(&desc, "Height", 2, "is not 1");
   desc = board_buffer_desc();

   desc.DepthOrArraySize = 2;
   check_rejected(&desc, "DepthOrArraySize", 2, "is not 1");
   desc = board_buffer_desc();

   desc.MipLevels = 2;
   check_rejected(&desc, "MipLevels", 2, "is not 1");
   desc = board_buffer_desc();

   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   check_rejected(&desc, "Format", DXGI_FORMAT_R8G8B8A8_UNORM,
                  "is not DXGI_FORMAT_UNKNOWN");
   desc = board_buffer_desc();

   desc.SampleDesc.Count = 2;
   check_rejected(&desc, "SampleDesc.Count", 2, "is not 1");
   desc = board_buffer_desc();

   desc.SampleDesc.Quality = 1;
   check_rejected(&desc, "SampleDesc.Quality", 1, "is not 0");
   desc = board_buffer_desc();

   desc.Layout = D3D12DDI_TL_UNDEFINED;
   check_rejected(&desc, "Layout", D3D12DDI_TL_UNDEFINED,
                  "is not D3D12DDI_TL_ROW_MAJOR");
   desc = board_buffer_desc();

   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x4000;
   check_rejected(&desc, "Flags", 0x4000, "has unknown bits");
   desc = board_buffer_desc();

   /* CreateAtVirtualAddress 非 0 不再由缓冲描述的校验拒绝（能力 1087 报 TIER_1）：
    * 地址的对齐、地址堆范围由建堆入口判，放置缓冲由资源入口核对堆与偏移。两条
    * 路径在组 4c 里逐条用例覆盖。 */

   /* CreateAtVirtualAddress 取 0 收下；描述里的放置字段对提交缓冲不起作用，偏移
    * 仍固定为 0。 */
   desc = board_buffer_desc();
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 65536;
   desc.CreateAtVirtualAddress = 0;
   {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
      const struct d3d12_fake_backend_memory_call *buffer;

      prepare();
      CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                     resource_mem) == S_OK);
      CHECK(d3d12_resource_offset(
               (const struct d3d12_resource *)resource_mem) == 0);
      buffer = d3d12_fake_backend_memory_call(1);
      CHECK(buffer != NULL && buffer->offset == 0);
   }
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
}

/* ---- 4. 纹理与受保护会话 -------------------------------------------------- */

static void
case_texture_and_protected(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HDEVICE hDevice = make_device();

   /* 纹理：资源入口按类型分派到纹理模块，堆的类别位放非 RT/DS 纹理。共享计划
    * 在建堆之前先查一次图像，再导内存、按纹理再查一次、建图像。假后端给这一
    * 格式的缺省修饰符 0x92（AFBC 32x8）不在可共享布局表内，描述块不带资源，
    * 建成后不核布局。建成之后按相反次序拆：先放图像，再拆堆。 */
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.Width = 256;
   desc.Height = 256;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(sink_contains("texture "));
   CHECK(sink_contains("created in heap"));
   CHECK(strcmp(d3d12_fake_backend_step(0), "image:query") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:import") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(2), "image:query") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(3), "image:create") == 0);
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(strcmp(d3d12_fake_backend_step(4), "image:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(5), "memory:free") == 0);
   check_allocations_balanced();

   /* 受保护资源会话非空：在建堆之前拒绝，一个分配也不建。 */
   desc = board_buffer_desc();
   prepare();
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = resource_mem;
   session.pDrvPrivate = (void *)0x12345678;
   CHECK(core_table.pfnCreateHeapAndResource(
            hDevice, &heap_desc, hHeap, hRTHeap, &desc, &board_clear_values,
            session, hResource) == E_INVALIDARG);
   CHECK(sink_contains("hProtectedResourceSession="));
   CHECK(sink_contains("is not supported, return E_INVALIDARG "
                       "(0x80070057)"));
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
}

/* ---- 5. 放置缓冲 ---------------------------------------------------------- */

/* 先建一个只含堆的堆（资源描述为空），再用放置缓冲建到它上面。 */
static HRESULT
create_placed(const D3D12DDIARG_CREATERESOURCE_0109 *desc, uint64_t offset,
              uint64_t heap_size)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 placed = *desc;
   HRESULT hr;

   heap_desc.ByteSize = heap_size;
   prepare();
   hr = create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL);
   if (FAILED(hr))
      return hr;
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;
   prepare_records();
   return create_heap_and_resource(NULL, &placed, heap_mem, resource_mem);
}

static void
case_placement_offsets(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   void *buffer_handle;

   /* 偏移 0：建出，地址是堆的地址。 */
   CHECK(create_placed(&desc, 0, 131072) == S_OK);
   CHECK(d3d12_resource_offset(
            (const struct d3d12_resource *)resource_mem) == 0);
   CHECK(d3d12_resource_address(
            (const struct d3d12_resource *)resource_mem) ==
         (UINT64)TEST_GPU_ADDRESS);
   /* 放置缓冲不另建后端缓冲：引用堆的 VkBuffer，偏移 0。 */
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   {
      uint64_t base = 1;

      buffer_handle = d3d12_resource_backend_buffer(
         (const struct d3d12_resource *)resource_mem, &base);
      CHECK(buffer_handle != NULL &&
            buffer_handle ==
               d3d12_heap_backend_buffer((const struct d3d12_heap *)heap_mem));
      CHECK(base == 0);
   }
   CHECK(d3d12_resource_allocation(
            (const struct d3d12_resource *)resource_mem) ==
         (D3DKMT_HANDLE)TEST_HALLOCATION);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(strcmp(d3d12_fake_backend_step(0), "buffer:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);

   /* 偏移 65535：不按 64 KiB 对齐，入参错，回 E_INVALIDARG。放置失败不改变已有
    * 的堆，也没有调后端（记录在放置之前刚清过）。 */
   CHECK(create_placed(&desc, 65535, 131072) == E_INVALIDARG);
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));
   CHECK(sink_contains("buffer placement rejected: "
                       "ReuseBufferGPUVA.BaseAddress.UMD.Offset=65535 "
                       "(is not 64 KiB aligned)"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(d3d12_fake_backend_step_count() == 0);
   destroy_heap_and_resource(heap_mem, NULL);

   /* 偏移 65536：恰好到堆尾（偏移加大小等于堆的大小），建出，地址加 64 KiB。 */
   CHECK(create_placed(&desc, 65536, 131072) == S_OK);
   CHECK(d3d12_resource_offset(
            (const struct d3d12_resource *)resource_mem) == 65536);
   CHECK(d3d12_resource_address(
            (const struct d3d12_resource *)resource_mem) ==
         (UINT64)TEST_GPU_ADDRESS + 65536);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   {
      uint64_t base = 0;

      CHECK(d3d12_resource_backend_buffer(
               (const struct d3d12_resource *)resource_mem, &base) ==
            d3d12_heap_backend_buffer((const struct d3d12_heap *)heap_mem));
      CHECK(base == 65536);
   }
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 偏移 131072：越过堆尾，按放不下拒绝（E_OUTOFMEMORY）。 */
   CHECK(create_placed(&desc, 131072, 131072) == E_OUTOFMEMORY);
   CHECK(sink_contains("return E_OUTOFMEMORY (0x8007000e)"));
   CHECK(sink_contains("ReuseBufferGPUVA.BaseAddress.UMD.Offset=131072 "
                       "(offset plus size exceeds the heap)"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   destroy_heap_and_resource(heap_mem, NULL);

   /* 堆句柄为空、基资源也为空、偏移非 0：没有指明堆，拒绝，不调后端。拒绝行
    * 写出两个句柄、偏移与宽度。偏移为 0 的同一种入参是保留资源，由
    * d3d12_reserved_test 与保留资源的其余用例覆盖。 */
   prepare();
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 65536u;
   CHECK(create_heap_and_resource(NULL, &desc, NULL, resource_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("resource placement rejected: hHeap is NULL and the "
                       "base resource is NULL, no heap is named; "
                       "ResourceType=1 Width=65536, hHeap=" NULL_PTR_TEXT ", "
                       "ReuseBufferGPUVA.BaseAddress.UMD.hResource="
                       NULL_PTR_TEXT " Offset=65536, "));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0u;

   /* 堆句柄非空但堆没有建出（全零的私有内存）：拒绝。 */
   prepare();
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("resource placement rejected: hHeap is not a created "
                       "heap; ResourceType=1 Width=65536, hHeap="));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
}

/* ---- 4c. 按给定 GPU 地址建的堆与放置缓冲（能力 1087 报 TIER_1） ------------ */

/* 堆与覆盖它的缓冲一起建在 address 上：应用建 ID3D12Heap 时运行时交下的两份
 * 描述，重建时地址经缓冲描述的 CreateAtVirtualAddress 交下。 */
static HRESULT
create_at_heap_and_buffer(uint64_t heap_bytes, uint64_t address)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();

   heap_desc.ByteSize = heap_bytes;
   heap_desc.Alignment = 65536;
   desc.Width = heap_bytes;
   desc.CreateAtVirtualAddress = address;
   return create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem);
}

/* 在已有的堆上放一块缓冲：hHeap 指法，偏移按放置字段。 */
static HRESULT
create_placed_in_heap(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      uint64_t offset, void *resource_private)
{
   D3D12DDIARG_CREATERESOURCE_0109 placed = *desc;

   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;
   return create_heap_and_resource(NULL, &placed, heap_mem, resource_private);
}

/* 最新一条名为 name 的内存调用记录（定义在本文件的放置用例之后）。 */
static const struct d3d12_fake_backend_memory_call *
last_memory_call(const char *name);

/* 按给定地址重建的两条路径：堆（与堆一起建出的缓冲在偏移 0，地址等于堆的地址）
 * 与放置缓冲（堆的地址加 HeapOffset 必须等于给定地址）。纹理与表外的资源类型在
 * 建堆之前拒绝，只有缓冲进入建立路径。 */
static void
case_create_at(void)
{
   static uint64_t placed_mem[96];
   const struct d3d12_heap *heap = (const struct d3d12_heap *)heap_mem;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   const struct d3d12_fake_backend_memory_call *at;
   size_t i;

   CHECK(sizeof(placed_mem) >= d3d12_resource_private_size());

   /* 资源类型不是缓冲：每条各一遍，都在建堆之前拒绝、不建分配；表外的取值同样
    * 拒绝。缓冲本身由下面第一条用例进入建立路径。 */
   {
      static const unsigned types[] = {
         D3D12DDI_RT_TEXTURE1D, D3D12DDI_RT_TEXTURE2D, D3D12DDI_RT_TEXTURE3D, 5,
      };

      for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
         D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
         char want[160];

         heap_desc.ByteSize = 131072;
         heap_desc.Alignment = 65536;
         desc = board_buffer_desc();
         desc.Width = 131072;
         desc.ResourceType = (D3D12DDI_RESOURCE_TYPE)types[i];
         desc.CreateAtVirtualAddress = 0x110000000ull;

         prepare();
         CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem,
                                        resource_mem) == E_INVALIDARG);
         snprintf(want, sizeof(want),
                  "CreateAtVirtualAddress=0x0000000110000000 is set on a "
                  "resource of type %u; only heaps and buffers can be created "
                  "at a given GPU virtual address",
                  types[i]);
         CHECK(sink_contains(want));
         CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
         CHECK(d3d12_fake_backend_memory_call_count() == 0);
         CHECK(!d3d12_heap_is_created(heap));
      }
   }

   /* 堆 131072 字节建在 0x110000000 上，覆盖它的缓冲也在那里。 */
   prepare();
   CHECK(create_at_heap_and_buffer(131072, 0x110000000ull) == S_OK);
   CHECK(d3d12_heap_is_created(heap));
   CHECK(d3d12_heap_address(heap) == 0x110000000ull);
   CHECK(d3d12_resource_address(
            (const struct d3d12_resource *)resource_mem) == 0x110000000ull);
   at = last_memory_call("memory:import_at");
   CHECK(at != NULL && at->address == 0x110000000ull);
   CHECK(last_memory_call("memory:import") == NULL);

   /* 放置缓冲在偏移 65536 上，给定地址是堆的地址加偏移：收下。 */
   desc = board_buffer_desc();
   desc.Width = 65536;
   desc.CreateAtVirtualAddress = 0x110010000ull;
   prepare_records();
   memset(placed_mem, 0, sizeof(placed_mem));
   CHECK(create_placed_in_heap(&desc, 65536, placed_mem) == S_OK);
   CHECK(d3d12_resource_is_created(
            (const struct d3d12_resource *)placed_mem));
   CHECK(d3d12_resource_offset(
            (const struct d3d12_resource *)placed_mem) == 65536);
   CHECK(d3d12_resource_address(
            (const struct d3d12_resource *)placed_mem) == 0x110010000ull);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);

   /* 先拆掉这块放置缓冲：资源入口在每次调用开头把资源私有内存清零，下一次用
    * 同一块私有内存之前那块资源必须已从堆的链上摘下。 */
   prepare_records();
   destroy_heap_and_resource(NULL, placed_mem);
   CHECK(!d3d12_resource_is_created(
            (const struct d3d12_resource *)placed_mem));

   /* 给定地址与"堆的地址加偏移"不等：拒绝，已有的堆不变。 */
   desc.CreateAtVirtualAddress = 0x110000000ull;
   prepare_records();
   CHECK(create_placed_in_heap(&desc, 65536, placed_mem) == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateHeapAndResource: create at GPU VA rejected: "
                       "CreateAtVirtualAddress=0x0000000110000000 does not "
                       "match the heap address 0x0000000110000000 + "
                       "HeapOffset 65536"));
   CHECK(!d3d12_resource_is_created(
            (const struct d3d12_resource *)placed_mem));
   CHECK(d3d12_heap_is_created(heap));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);

   /* 拆掉堆与覆盖它的缓冲。 */
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
}

/* ---- 5b. 放置在运行时建的堆里：堆由基资源指明 ---------------------------- */

/* 开发板实测的次序：应用建 ID3D12Heap（上传堆，131072 字节）时运行时把堆描述与
 * 一份同宽的缓冲描述一起交下（ByteSize=131072 Alignment=65536 MemoryPool=0
 * CPUPageProperty=1 Flags=0x2e；ResourceType=1 Width=131072 Flags=0x90
 * Layout=1）；建放置缓冲时堆描述为空、hHeap 为空、hRTHeap 为空，
 * ReuseBufferGPUVA.BaseAddress.UMD.hResource 是那块缓冲，Offset 是放置偏移，
 * Width=65536。 */
static uint64_t base_mem[96];
static uint64_t placed0_mem[96];
static uint64_t placed1_mem[96];

static HRESULT
create_runtime_heap(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 131072;
   heap_desc.Alignment = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)0x2e;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   desc.Width = 131072;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90;

   memset(heap_mem, 0, sizeof(heap_mem));
   memset(base_mem, 0, sizeof(base_mem));
   memset(placed0_mem, 0, sizeof(placed0_mem));
   memset(placed1_mem, 0, sizeof(placed1_mem));
   return create_heap_and_resource(&heap_desc, &desc, heap_mem, base_mem);
}

/* 放置缓冲：三个与堆有关的入参都为空，堆只由基资源指明。 */
static HRESULT
create_placed_on_base(void *base, uint64_t offset, uint64_t width,
                      void *resource_private)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_private;
   desc.Width = width;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90;
   desc.ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate = base;
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;

   /* 堆描述为空时没有堆对象要建，堆部分的大小是 0。 */
   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(make_device(), NULL,
                                                         &desc, session);
   CHECK(sizes.Heap == 0);
   CHECK(sizes.Resource == d3d12_resource_private_size());

   return core_table.pfnCreateHeapAndResource(make_device(), NULL, hHeap,
                                              hRTHeap, &desc, NULL, session,
                                              hResource);
}

static int
count_steps(const char *name)
{
   int n = 0;
   int i;

   for (i = 0; i < d3d12_fake_backend_step_count(); i++) {
      if (strcmp(d3d12_fake_backend_step(i), name) == 0)
         n++;
   }
   return n;
}

/* 最新一条名为 name 的内存调用记录；没有时回 NULL。 */
static const struct d3d12_fake_backend_memory_call *
last_memory_call(const char *name)
{
   const struct d3d12_fake_backend_memory_call *found = NULL;
   int i;

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *rec =
         d3d12_fake_backend_memory_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

/* 建堆（连带缓冲）与偏移 0、65536 的两块放置缓冲，核对地址与查找表；记录在
 * 返回前清掉，后面的拆除从空记录数起。 */
static void
create_heap_with_two_placed(void)
{
   const struct d3d12_resource *p0 = (const struct d3d12_resource *)placed0_mem;
   const struct d3d12_resource *p1 = (const struct d3d12_resource *)placed1_mem;
   void *heap_buffer;
   void *buffer = NULL;
   uint64_t offset = 0;
   uint64_t size = 0;
   uint64_t base = 1;

   prepare_records();
   CHECK(create_runtime_heap() == S_OK);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
   heap_buffer = d3d12_heap_backend_buffer((const struct d3d12_heap *)heap_mem);
   CHECK(heap_buffer != NULL);

   prepare_records();
   CHECK(create_placed_on_base(base_mem, 0, 65536, placed0_mem) == S_OK);
   CHECK(d3d12_resource_is_created(p0));
   CHECK(d3d12_resource_heap(p0) == (struct d3d12_heap *)heap_mem);
   CHECK(d3d12_resource_offset(p0) == 0);
   CHECK(d3d12_resource_size(p0) == 65536);
   /* 偏移 0 的放置缓冲与堆、与堆一起建出的缓冲同一个地址。 */
   CHECK(d3d12_resource_address(p0) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(d3d12_resource_address(p0) ==
         d3d12_resource_address((const struct d3d12_resource *)base_mem));
   CHECK(d3d12_resource_allocation(p0) == (D3DKMT_HANDLE)TEST_HALLOCATION);
   /* 放置缓冲不另建后端缓冲：引用堆的 VkBuffer 加偏移。 */
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(d3d12_resource_backend_buffer(p0, &base) == heap_buffer);
   CHECK(base == 0);

   prepare_records();
   CHECK(create_placed_on_base(base_mem, 65536, 65536, placed1_mem) == S_OK);
   CHECK(d3d12_resource_heap(p1) == (struct d3d12_heap *)heap_mem);
   CHECK(d3d12_resource_offset(p1) == 65536);
   CHECK(d3d12_resource_address(p1) == (UINT64)TEST_GPU_ADDRESS + 65536);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(d3d12_resource_backend_buffer(p1, &base) == heap_buffer);
   CHECK(base == 65536);

   /* 查找表只有堆的一条；两块放置缓冲里的地址都查到堆的 VkBuffer，偏移按堆
    * 算，长度是堆的大小；堆尾之后查不到。 */
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS + 8, &buffer,
                             &offset, &size));
   CHECK(buffer == heap_buffer && offset == 8 && size == 131072);
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS + 65536 + 8,
                             &buffer, &offset, &size));
   CHECK(buffer == heap_buffer && offset == 65536 + 8 && size == 131072);
   CHECK(!d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS + 131072,
                              &buffer, &offset, &size));

   /* 没有拒绝，也没有查找表的错误行。 */
   CHECK(!sink_contains("rejected"));
   CHECK(!sink_contains("requires a created heap"));
   prepare_records();
}

/* 拆完之后：堆的 VkBuffer 与内存对象各放一次，查找表为空，分配计数回到基线，
 * 没有查找表的错误行。 */
static void
check_all_released(void)
{
   struct d3d12_device_live_counts live;

   CHECK(count_steps("buffer:destroy") == 1);
   CHECK(count_steps("memory:free") == 1);
   CHECK(!d3d12_resource_is_created((const struct d3d12_resource *)base_mem));
   CHECK(!d3d12_resource_is_created(
      (const struct d3d12_resource *)placed0_mem));
   CHECK(!d3d12_resource_is_created(
      (const struct d3d12_resource *)placed1_mem));
   CHECK(!d3d12_heap_is_created((const struct d3d12_heap *)heap_mem));
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);
   CHECK(!sink_contains("already registered"));
   CHECK(!sink_contains("is not registered"));
}

static void
case_placed_on_base_resource(void)
{
   void *buffer = NULL;
   uint64_t offset = 0;
   uint64_t size = 0;

   /* 次序一（运行时的正常次序）：先拆两块放置缓冲（只给资源句柄），再把堆与
    * 连带的缓冲一起拆。 */
   create_heap_with_two_placed();
   destroy_heap_and_resource(NULL, placed0_mem);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
   CHECK(d3d12_fake_backend_step_count() == 0);
   destroy_heap_and_resource(NULL, placed1_mem);
   CHECK(d3d12_heap_is_created((const struct d3d12_heap *)heap_mem));
   destroy_heap_and_resource(heap_mem, base_mem);
   check_all_released();
   CHECK(!sink_contains("is still in it"));
   CHECK(d3d12_fake_backend_step_count() == 2);
   CHECK(strcmp(d3d12_fake_backend_step(0), "buffer:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);

   /* 次序二：先拆与堆一起建出的缓冲。放置缓冲不引用它：仍建着，地址仍查得
    * 到，之后仍然拆；堆最后拆。 */
   create_heap_with_two_placed();
   destroy_heap_and_resource(NULL, base_mem);
   CHECK(d3d12_resource_is_created(
      (const struct d3d12_resource *)placed0_mem));
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS + 8, &buffer,
                             &offset, &size));
   CHECK(offset == 8 && size == 131072);
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS + 65536 + 8,
                             &buffer, &offset, &size));
   CHECK(offset == 65536 + 8 && size == 131072);
   destroy_heap_and_resource(NULL, placed1_mem);
   destroy_heap_and_resource(NULL, placed0_mem);
   destroy_heap_and_resource(heap_mem, NULL);
   check_all_released();
   CHECK(!sink_contains("is still in it"));

   /* 次序三：堆先拆（只给堆句柄），三块缓冲都还在。堆的拆除入口先把它们拆掉
    * 再放内存对象，写一行原因；之后对三块缓冲的拆除调用不动作，后端对象不放
    * 第二次。 */
   create_heap_with_two_placed();
   destroy_heap_and_resource(heap_mem, NULL);
   CHECK(sink_contains("is destroyed while resource "));
   CHECK(sink_contains("is still in it; the resource is released first"));
   CHECK(d3d12_fake_backend_step_count() == 2);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);
   check_all_released();
   destroy_heap_and_resource(NULL, placed0_mem);
   destroy_heap_and_resource(NULL, base_mem);
   destroy_heap_and_resource(NULL, placed1_mem);
   destroy_heap_and_resource(heap_mem, NULL);
   CHECK(d3d12_fake_backend_step_count() == 2);
   check_all_released();

   /* 次序四：运行时拆堆（堆与连带的缓冲一起给）时放置缓冲还在。 */
   create_heap_with_two_placed();
   destroy_heap_and_resource(heap_mem, base_mem);
   CHECK(sink_contains("is still in it; the resource is released first"));
   CHECK(strcmp(d3d12_fake_backend_step(0), "buffer:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);
   check_all_released();
   destroy_heap_and_resource(NULL, placed1_mem);
   destroy_heap_and_resource(NULL, placed0_mem);
   CHECK(d3d12_fake_backend_step_count() == 2);
   prepare();
}

/* 按堆截短的分配大小（d3d12_resource_placement_fit_size）：页大小的堆上 Width
 * 放得下、取整后放不下时截到堆的剩余部分；64 KiB 整数倍的堆上结果不变；Width
 * 放不下或偏移越过堆尾时原样返回，交给放置判定拒绝。页大小堆上的完整建立路径
 * 见 d3d12_heap_test 的 case_placed_on_page_heap。 */
static void
case_placement_fit_size(void)
{
   /* 4096 字节的堆、偏移 0：1536 与 4096 都截到 4096；8192 放不下，原样。 */
   CHECK(d3d12_resource_placement_fit_size(0, 65536, 1536, 4096) == 4096);
   CHECK(d3d12_resource_placement_fit_size(0, 65536, 4096, 4096) == 4096);
   CHECK(d3d12_resource_placement_fit_size(0, 65536, 8192, 4096) == 65536);
   /* 偏移越过堆尾：原样。 */
   CHECK(d3d12_resource_placement_fit_size(8192, 65536, 1, 4096) == 65536);
   /* 64 KiB 整数倍的堆：放得下时取整后也放得下，不变；放不下时原样。 */
   CHECK(d3d12_resource_placement_fit_size(65536, 65536, 65536, 131072) ==
         65536);
   CHECK(d3d12_resource_placement_fit_size(65536, 131072, 131072, 131072) ==
         131072);
   /* 收紧（256 字节取整）：剩余 3840 放得下 1792，不变；剩余 1536 时截到 1536。 */
   CHECK(d3d12_resource_placement_fit_size(256, 1792, 1536, 4096) == 1792);
   CHECK(d3d12_resource_placement_fit_size(2560, 1792, 1536, 4096) == 1536);
}

/* 基资源指法的拒绝：每一种都写出原值、不调后端、不改变堆。指法本身不成立（基资源
 * 不对、没有指明堆）回 E_INVALIDARG；指法成立而放不下（越过堆尾）回
 * E_OUTOFMEMORY。 */
static void
case_placed_on_base_rejected(void)
{
   static uint64_t other_mem[96];
   static uint64_t unused_mem[96];

   create_heap_with_two_placed();

   /* 越界：偏移 131072 已在堆尾；偏移 65536 加宽度 131072 超出堆尾。 */
   memset(other_mem, 0, sizeof(other_mem));
   CHECK(create_placed_on_base(base_mem, 131072, 65536, other_mem) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("buffer placement rejected: "
                       "ReuseBufferGPUVA.BaseAddress.UMD.Offset=131072 "
                       "(offset plus size exceeds the heap), Width=65536, "
                       "heap="));
   CHECK(sink_contains("size=131072, hHeap=" NULL_PTR_TEXT ", "
                       "ReuseBufferGPUVA.BaseAddress.UMD.hResource="));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(!d3d12_resource_is_created((const struct d3d12_resource *)other_mem));
   prepare_records();
   CHECK(create_placed_on_base(base_mem, 65536, 131072, other_mem) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("ReuseBufferGPUVA.BaseAddress.UMD.Offset=65536 "
                       "(offset plus size exceeds the heap), Width=131072"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);

   /* 基资源是放置缓冲，不是与堆一起建出的缓冲。 */
   prepare_records();
   CHECK(create_placed_on_base(placed0_mem, 0, 65536, other_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("resource placement rejected: the base resource is not "
                       "a buffer created together with its heap; "
                       "ResourceType=1 Width=65536, hHeap=" NULL_PTR_TEXT ", "
                       "ReuseBufferGPUVA.BaseAddress.UMD.hResource="));
   CHECK(sink_contains("Offset=0, base resource ResourceType=1 created "
                       "together with its heap=no, return E_INVALIDARG "
                       "(0x80070057)"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);

   /* 基资源没有建出（全零的私有内存）。 */
   prepare_records();
   memset(other_mem, 0, sizeof(other_mem));
   CHECK(create_placed_on_base(other_mem, 65536, 65536, unused_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("resource placement rejected: the base resource is not "
                       "a created resource; ResourceType=1 Width=65536"));
   CHECK(sink_contains("Offset=65536, base resource ResourceType=0 created "
                       "together with its heap=no"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);

   /* 两种指法都没有、偏移非 0：没有指明堆，拒绝。偏移为 0 的同一种入参是保留
    * 资源，由 d3d12_reserved_test 覆盖。 */
   prepare_records();
   CHECK(create_placed_on_base(NULL, 65536, 65536, other_mem) == E_INVALIDARG);
   CHECK(sink_contains("resource placement rejected: hHeap is NULL and the "
                       "base resource is NULL, no heap is named; "
                       "ResourceType=1 Width=65536, hHeap=" NULL_PTR_TEXT ", "
                       "ReuseBufferGPUVA.BaseAddress.UMD.hResource="
                       NULL_PTR_TEXT " Offset=65536"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);

   /* 拒绝不改变已有的堆与它上面的三块缓冲。 */
   CHECK(d3d12_heap_is_created((const struct d3d12_heap *)heap_mem));
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
   prepare_records();
   destroy_heap_and_resource(NULL, placed0_mem);
   destroy_heap_and_resource(NULL, placed1_mem);
   destroy_heap_and_resource(heap_mem, base_mem);
   check_all_released();
   prepare();
}


/* ---- 6. 堆的 Flags -------------------------------------------------------- */

static void
case_heap_flags(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();

   /* 只有 BUFFERS：放得下缓冲。 */
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* NONE：放不得缓冲，描述校验通过后由放置校验拒绝。 */
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_NONE;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("buffer placement rejected: heap Flags=0 "
                       "(does not have D3D12DDI_HEAP_FLAG_BUFFERS)"));
   check_allocations_balanced();
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }

   /* 只有纹理类别位：缺 BUFFERS，放不得缓冲。 */
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("heap Flags=2 "
                       "(does not have D3D12DDI_HEAP_FLAG_BUFFERS)"));
   check_allocations_balanced();

   heap_desc.Flags = D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("heap Flags=32 "
                       "(does not have D3D12DDI_HEAP_FLAG_BUFFERS)"));
   check_allocations_balanced();

   /* 层级 2 的混放：BUFFERS 与两种纹理类别位同时出现时，缓冲仍然放下。 */
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)(
      D3D12DDI_HEAP_FLAG_BUFFERS | D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES |
      D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES);
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
}

/* ---- 7. 五个资源查询 ------------------------------------------------------ */

/* 分配信息的通用字段：缓冲没有附加数据（两个大小是 0、两个对齐是 1）、没有
 * mip 与平面，数据对齐按 64 KiB，布局取描述的行主序。size 是 Width 按 64 KiB
 * 取整后的大小，也是运行时照这份回答合成出的大小。 */
static void
check_allocation_info(const D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info,
                      UINT64 size)
{
   uint64_t alignment = 0;
   int i;

   CHECK(info->ResourceDataSize == size);
   CHECK(info->ResourceDataAlignment == D3D12_RESOURCE_PLACEMENT_ALIGNMENT);
   CHECK(info->AdditionalDataHeaderSize == 0);
   CHECK(info->AdditionalDataSize == 0);
   CHECK(info->AdditionalDataHeaderAlignment == 1);
   CHECK(info->AdditionalDataAlignment == 1);
   CHECK(info->Layout == D3D12DDI_TL_ROW_MAJOR);
   for (i = 0; i < 5; i++)
      CHECK(info->MipLevelSwizzleTransition[i] == 0);
   for (i = 0; i < 2; i++)
      CHECK(info->PlaneSliceSwizzleTransition[i] == 0);
   CHECK(d3d12_resource_allocation_info_api_size(info, 0, &alignment) == size);
   CHECK(alignment == D3D12_RESOURCE_PLACEMENT_ALIGNMENT);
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

/* 详细开关按真实来源（环境变量 RK_D3D12_VERBOSE）打开或恢复。日志模块在
 * d3d12_log_reset_for_test 之后重读开关。 */
static char saved_verbose[1024];
static int had_verbose;

static void
verbose_on(void)
{
   DWORD n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose,
                                     sizeof(saved_verbose));

   had_verbose = n > 0 && n < sizeof(saved_verbose);
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
}

static void
verbose_restore(void)
{
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                 had_verbose ? saved_verbose : NULL) != 0);
}

/* 日志里某个子串出现的次数。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += strlen(sub);
   }
   return n;
}

/* 经设备核心表查一次缓冲的分配信息，输出先填成 0xa5。 */
static void
query_buffer_allocation_info(UINT64 width,
                             D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();

   desc.Width = width;
   memset(info, 0xa5, sizeof(*info));
   core_table.pfnCheckResourceAllocationInfo(
      make_device(), &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
      info);
}

/* ---- 7a. 缓冲分配信息的答复行 ---------------------------------------------- */

static void
case_allocation_answer_line(void)
{
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   /* 开发板实测：探针 mem_alloc_info 的三种宽度 1、65536、65537。进程里第一次
    * 回答写成关键行，行里是写给运行时的字段与运行时会合成出的大小；详细开关
    * 关着时之后的回答不写。 */
   prepare();
   query_buffer_allocation_info(1, &info);
   check_allocation_info(&info, 65536);
   CHECK(sink_contains(
      " K pfnCheckResourceAllocationInfo: buffer Width=1 -> "
      "ResourceDataSize=65536 ResourceDataAlignment=65536 "
      "AdditionalDataHeaderAlignment=1 AdditionalDataAlignment=1 Layout=1, "
      "runtime SizeInBytes=65536"));
   query_buffer_allocation_info(65536, &info);
   check_allocation_info(&info, 65536);
   query_buffer_allocation_info(65537, &info);
   check_allocation_info(&info, 131072);
   CHECK(sink_count("pfnCheckResourceAllocationInfo: buffer Width=") == 1);

   /* 详细开关打开：第一次仍是关键行，之后每次写详细行。 */
   verbose_on();
   prepare();
   query_buffer_allocation_info(1, &info);
   query_buffer_allocation_info(65536, &info);
   query_buffer_allocation_info(65537, &info);
   CHECK(sink_count("pfnCheckResourceAllocationInfo: buffer Width=") == 3);
   CHECK(sink_contains(" K pfnCheckResourceAllocationInfo: buffer Width=1 -> "
                       "ResourceDataSize=65536 "));
   CHECK(sink_contains(
      " V pfnCheckResourceAllocationInfo: buffer Width=65536 -> "
      "ResourceDataSize=65536 ResourceDataAlignment=65536 "
      "AdditionalDataHeaderAlignment=1 AdditionalDataAlignment=1 Layout=1, "
      "runtime SizeInBytes=65536"));
   CHECK(sink_contains(
      " V pfnCheckResourceAllocationInfo: buffer Width=65537 -> "
      "ResourceDataSize=131072 ResourceDataAlignment=65536 "
      "AdditionalDataHeaderAlignment=1 AdditionalDataAlignment=1 Layout=1, "
      "runtime SizeInBytes=131072"));
   verbose_restore();

   /* 无法给出的描述不写答复行，只写拒绝的原因。 */
   prepare();
   query_buffer_allocation_info(0, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_count("pfnCheckResourceAllocationInfo: buffer Width=") == 0);
   CHECK(sink_contains("buffer desc rejected: Width=0 "));

   /* 纹理不写缓冲的答复行。 */
   prepare();
   desc = board_buffer_desc();
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 256;
   desc.Height = 256;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      make_device(), &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
      &info);
   CHECK(info.AdditionalDataHeaderAlignment == 1);
   CHECK(info.AdditionalDataAlignment == 1);
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) ==
         info.ResourceDataSize);
   CHECK(sink_count("pfnCheckResourceAllocationInfo: buffer Width=") == 0);
   prepare();
}

/* ---- 7b. 照运行时的次序建堆与缓冲 ------------------------------------------ */

/* 开发板实测的一次建堆：运行时先查缓冲的分配信息，再照它合成出的大小填堆描述
 * 的 ByteSize，连同与堆同宽的缓冲描述一起交给 pfnCreateHeapAndResource（应用
 * 调 CreateHeap 与 CreateCommittedResource 时都是这样，堆描述与资源描述同时
 * 非空）。堆描述的其余字段按原值输入：MemoryPool=0，两个节点掩码 1，缓冲的
 * Flags=0x90、Layout=1。建成后拆掉。 */
static void
runtime_create(UINT64 width, UINT64 heap_alignment,
               D3D12DDI_CPU_PAGE_PROPERTY page, unsigned heap_flags)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   uint64_t byte_size;
   uint64_t alignment = 0;

   desc.Width = width;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90;

   prepare();
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      make_device(), &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
      &info);
   byte_size =
      d3d12_resource_allocation_info_api_size(&info, heap_alignment, &alignment);
   CHECK(byte_size == width);
   CHECK(alignment == heap_alignment);

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = byte_size;
   heap_desc.Alignment = heap_alignment;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = page;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)heap_flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&session, 0, sizeof(session));
   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(
      make_device(), &heap_desc, &desc, session);
   CHECK(sizes.Heap == d3d12_heap_private_size());
   CHECK(sizes.Resource == d3d12_resource_private_size());

   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(!sink_contains("rejected"));
   CHECK(d3d12_resource_is_created(
      (const struct d3d12_resource *)resource_mem));
   CHECK(d3d12_resource_size((const struct d3d12_resource *)resource_mem) ==
         width);
   CHECK(d3d12_heap_byte_size((const struct d3d12_heap *)heap_mem) == width);
   /* 不清记录：建与拆的账目在同一份记录里配平。 */
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
}

static void
case_runtime_sequence(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;

   /* 开发板实测的各种堆描述：CPU 不能映射的堆 CPUPageProperty=0、Flags=0x26；
    * 上传堆 CPUPageProperty=1 与回读堆 CPUPageProperty=2 的 Flags=0x2e。对齐
    * 65536 配宽度 65536 与 67108864，对齐 4194304 配宽度 4194304。 */
   runtime_create(65536, 65536, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0x26);
   runtime_create(4194304, 4194304, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                  0x26);
   runtime_create(67108864, 65536, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                  0x26);
   runtime_create(65536, 65536, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0x2e);
   runtime_create(4194304, 4194304, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
                  0x2e);
   runtime_create(65536, 65536, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, 0x2e);
   runtime_create(4194304, 4194304, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
                  0x2e);

   /* 开发板实测：修前的一次调用。分配信息的两个附加数据对齐为 0 时运行时
    * 合成出 UINT64_MAX，堆描述的 ByteSize 是 18446744073709551615；建堆回
    * E_OUTOFMEMORY，没有分配。 */
   memset(&info, 0, sizeof(info));
   info.ResourceDataSize = 65536;
   info.ResourceDataAlignment = 65536;
   info.Layout = D3D12DDI_TL_ROW_MAJOR;
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize =
      d3d12_resource_allocation_info_api_size(&info, 65536, NULL);
   CHECK(heap_desc.ByteSize == 18446744073709551615ull);
   heap_desc.Alignment = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)0x26;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("heap desc rejected: ByteSize=18446744073709551615 "
                       "(rounding to 64 KiB overflows)"));
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   prepare();
}

/* ---- 7c. 缓冲的地址与堆的种类无关 ------------------------------------------ */

/* 照开发板实测的一行入参建提交缓冲，再经 pfnCheckResourceVirtualAddress 取地址：
 * 回答是堆的地址（提交缓冲在偏移 0），不是 0，与堆能不能被 CPU 映射无关。
 * 运行时在核心级设备上只对它认可的堆调这个入口（能力 1081 报假时只有默认堆），
 * 驱动一侧不分堆的种类。建成行写出描述里的 InitialBarrierLayout。 */
static void
address_of_committed_buffer(D3D12DDI_CPU_PAGE_PROPERTY page,
                            unsigned heap_flags, unsigned barrier_layout)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_GPU_VIRTUAL_ADDRESS address;
   char line[64];

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.Alignment = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = page;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)heap_flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   desc.Width = 65536;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90;
   desc.InitialBarrierLayout = (D3D12DDI_BARRIER_LAYOUT)barrier_layout;

   /* 清日志计数：地址的答复行只在第一次写成关键行。 */
   d3d12_log_reset_for_test();
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(!sink_contains("rejected"));
   snprintf(line, sizeof(line), "InitialBarrierLayout=%u", barrier_layout);
   CHECK(sink_contains(line));

   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;
   address = core_table.pfnCheckResourceVirtualAddress(make_device(), hResource);
   CHECK(address != 0);
   CHECK(address == (D3D12DDI_GPU_VIRTUAL_ADDRESS)TEST_GPU_ADDRESS);
   CHECK(address ==
         d3d12_heap_address((const struct d3d12_heap *)heap_mem));
   /* 答复行写出缓冲、堆、偏移与地址（日志计数清过，这一次是关键行）。 */
   CHECK(sink_contains("pfnCheckResourceVirtualAddress: buffer "));
   CHECK(sink_contains("offset=0 -> GPU address=0x0000000102000000"));

   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
}

static void
case_address_on_cpu_visible_heaps(void)
{
   /* 开发板实测的三行入参，缓冲都是 Width=65536、Flags=0x90、Layout=1：
    * 上传堆 CPUPageProperty=1、Flags=0x2e、InitialBarrierLayout=31；
    * 回读堆 CPUPageProperty=2、Flags=0x2e、InitialBarrierLayout=2147483649；
    * 默认堆 CPUPageProperty=0、Flags=0x26、InitialBarrierLayout=0。 */
   address_of_committed_buffer(D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, 0x2e,
                               31);
   address_of_committed_buffer(D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, 0x2e,
                               2147483649u);
   address_of_committed_buffer(D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, 0x26,
                               0);
   prepare();
}

static void
case_queries(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_SUBRESOURCE_INFO sub_info;
   D3D12DDI_HDEVICE hDevice = make_device();
   D3D12DDI_HRESOURCE hResource;
   uint64_t empty_mem[96];

   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;

   /* 缓冲地址：假后端按开发板实测的地址堆起点 0x102000000 交回堆地址，缓冲在
    * 偏移 0 上。 */
   CHECK(core_table.pfnCheckResourceVirtualAddress(hDevice, hResource) ==
         (D3D12DDI_GPU_VIRTUAL_ADDRESS)TEST_GPU_ADDRESS);

   /* 分配信息（描述版）：Width 65536、65537、上限 0xFFFF0000 各一次；对齐限制与
    * 可见节点掩码不改数据对齐。 */
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 4096, 2, &info);
   check_allocation_info(&info, 65536);
   desc.Width = 65537;
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_SHADER_RESOURCE,
      0x100000, 1, &info);
   check_allocation_info(&info, 131072);
   desc.Width = D3D12_RESOURCE_MAX_WIDTH;
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
   check_allocation_info(&info, 0xFFFF0000ull);
   desc = board_buffer_desc();

   /* 已建出的缓冲的分配信息：与描述版同一组取值，不写"答不出来"的行。 */
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(hDevice, hResource, &info);
   check_allocation_info(&info, 65536);
   CHECK(!sink_contains("ResourceDataSize is written as UINT64_MAX"));

   /* 子资源 0：缓冲的偏移与两个步长都是 0，不写拒绝行。 */
   memset(&sub_info, 0xa5, sizeof(sub_info));
   core_table.pfnCheckSubresourceInfo(hDevice, hResource, 0, &sub_info);
   CHECK(sub_info.Offset == 0);
   CHECK(sub_info.RowStride == 0);
   CHECK(sub_info.DepthStride == 0);
   CHECK(sub_info.RowBytePreSwizzleOffset == 0);
   CHECK(sub_info.ColumnPreSwizzleOffset == 0);
   CHECK(sub_info.DepthPreSwizzleOffset == 0);
   CHECK(!sink_contains("Subresource="));

   /* 子资源 1：缓冲只有子资源 0，输出全 0 并写原因。 */
   memset(&sub_info, 0xa5, sizeof(sub_info));
   core_table.pfnCheckSubresourceInfo(hDevice, hResource, 1, &sub_info);
   CHECK(sub_info.Offset == 0);
   CHECK(sink_contains("Subresource=1 (a buffer has only subresource 0)"));

   /* 分配句柄取自缓冲所在的堆，是开发板实测的 hAllocation=0x40000740。 */
   CHECK(core_table.pfnCheckResourceAllocationHandle(hDevice, hResource) ==
         (D3DKMT_HANDLE)TEST_HALLOCATION);

   /* 描述版查询的纹理路径：纹理的分配信息由纹理模块按布局规则合成（每种放置
    * 方式各查询一次假后端，掩码不同查三次）。256×256 的 RGBA 的 mip 0 超过小
    * 资源门槛，按 64 KiB 对齐；假后端交回 64 KiB，取整后仍是 64 KiB。 */
   desc = board_buffer_desc();
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 256;
   desc.Height = 256;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   memset(&info, 0xa5, sizeof(info));
   sink_reset();
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
   CHECK(info.ResourceDataSize == D3D12_FAKE_BACKEND_IMAGE_SIZE);
   CHECK(info.ResourceDataAlignment == D3D12_RESOURCE_PLACEMENT_ALIGNMENT);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(!sink_contains("textures are not implemented"));
   desc = board_buffer_desc();

   /* 缓冲描述不合格：Width 0，回 UINT64_MAX 并写第一个不合格的字段。 */
   desc = board_buffer_desc();
   desc.Width = 0;
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("buffer desc rejected: Width=0 "
                       "(is not in 1..0xFFFF0000"));

   /* 描述为空、输出指针为空：各写一行原因，不动作。 */
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, NULL, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("pResourceDesc is NULL"));

   desc = board_buffer_desc();
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, NULL);
   CHECK(sink_contains("pInfo is NULL"));

   core_table.pfnCheckExistingResourceAllocationInfo(hDevice, hResource, NULL);
   CHECK(sink_contains("pInfo is NULL"));
   core_table.pfnCheckSubresourceInfo(hDevice, hResource, 0, NULL);
   CHECK(sink_contains("pInfo is NULL"));

   /* 没建出的对象（全零的私有内存）：五个查询各回 0 或 UINT64_MAX 并写原因。 */
   memset(empty_mem, 0, sizeof(empty_mem));
   hResource.pDrvPrivate = empty_mem;
   sink_reset();

   CHECK(core_table.pfnCheckResourceVirtualAddress(hDevice, hResource) == 0);
   CHECK(sink_contains("is not a created resource, return 0"));

   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(hDevice, hResource, &info);
   check_unsupported_allocation_info(&info);
   CHECK(sink_contains("is not a created resource, ResourceDataSize is written "
                       "as UINT64_MAX"));

   memset(&sub_info, 0xa5, sizeof(sub_info));
   core_table.pfnCheckSubresourceInfo(hDevice, hResource, 0, &sub_info);
   CHECK(sub_info.Offset == 0);
   CHECK(sink_contains("is not a created resource, Subresource=0, subresource "
                       "info is written as 0"));

   CHECK(core_table.pfnCheckResourceAllocationHandle(hDevice, hResource) == 0);
   CHECK(sink_contains("is not a created resource, return 0"));

   /* 句柄的私有内存为空：同样各写一行原因。 */
   memset(&hResource, 0, sizeof(hResource));
   sink_reset();
   CHECK(core_table.pfnCheckResourceVirtualAddress(hDevice, hResource) == 0);
   CHECK(sink_contains("hResource.pDrvPrivate is NULL, return 0"));
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(hDevice, hResource, &info);
   check_unsupported_allocation_info(&info);
   memset(&sub_info, 0xa5, sizeof(sub_info));
   core_table.pfnCheckSubresourceInfo(hDevice, hResource, 0, &sub_info);
   CHECK(sub_info.Offset == 0);
   CHECK(core_table.pfnCheckResourceAllocationHandle(hDevice, hResource) == 0);

   /* 收尾：缓冲先拆、堆后拆；分配计数回到基线（owned 导入的那一笔由 kmod 拆，
    * 核心层不再收一次）。 */
   hResource.pDrvPrivate = resource_mem;
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(strcmp(d3d12_fake_backend_step(0), "buffer:destroy") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

/* ---- 7.1 后端缓冲句柄的只读查询 -------------------------------------------- */

static void
case_backend_buffer_query(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   const struct d3d12_fake_backend_memory_call *buffer;
   const struct d3d12_resource *resource;
   uint64_t empty_mem[96];
   uint64_t base;

   prepare();
   base = 7;
   CHECK(d3d12_resource_backend_buffer(NULL, &base) == NULL);
   CHECK(base == 0);
   memset(empty_mem, 0, sizeof(empty_mem));
   base = 7;
   CHECK(d3d12_resource_backend_buffer(
            (const struct d3d12_resource *)empty_mem, &base) == NULL);
   CHECK(base == 0);

   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   buffer = d3d12_fake_backend_memory_call(1);
   CHECK(buffer != NULL && strcmp(buffer->name, "buffer:create") == 0);
   resource = (const struct d3d12_resource *)resource_mem;
   base = 7;
   CHECK(buffer != NULL &&
         d3d12_resource_backend_buffer(resource, &base) == buffer->handle);
   CHECK(base == 0);
   /* 只要句柄的调用方可以不收偏移。 */
   CHECK(buffer != NULL &&
         d3d12_resource_backend_buffer(resource, NULL) == buffer->handle);

   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(d3d12_resource_backend_buffer(
            (const struct d3d12_resource *)resource_mem, &base) == NULL);
}

/* ---- 7.2 每个堆一个 VkBuffer ----------------------------------------------- */

#define MANY_PLACED 1000

static void
case_many_placed_one_entry(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   unsigned char *placed;
   size_t stride = d3d12_resource_private_size();
   void *heap_buffer;
   void *buffer = NULL;
   uint64_t offset = 0;
   uint64_t size = 0;
   unsigned i;

   placed = (unsigned char *)calloc(MANY_PLACED, stride);
   CHECK(placed != NULL);
   if (placed == NULL)
      return;

   /* 只建堆：MANY_PLACED 块 64 KiB 的放置位置。 */
   heap_desc.ByteSize = (UINT64)MANY_PLACED * 65536;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL) == S_OK);
   heap_buffer = d3d12_heap_backend_buffer((const struct d3d12_heap *)heap_mem);
   CHECK(heap_buffer != NULL);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);

   prepare_records();
   for (i = 0; i < MANY_PLACED; i++) {
      D3D12DDIARG_CREATERESOURCE_0109 one = desc;

      one.ReuseBufferGPUVA.BaseAddress.UMD.Offset = (UINT64)i * 65536;
      CHECK(create_heap_and_resource(NULL, &one, heap_mem,
                                     placed + (size_t)i * stride) == S_OK);
   }
   /* 1000 块放置缓冲：后端一次也不建缓冲，查找表仍只有堆的一条。 */
   CHECK(count_steps("buffer:create") == 0);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
   {
      const struct d3d12_resource *last =
         (const struct d3d12_resource *)(placed +
                                         (size_t)(MANY_PLACED - 1) * stride);
      uint64_t base = 0;

      CHECK(d3d12_resource_backend_buffer(last, &base) == heap_buffer);
      CHECK(base == (uint64_t)(MANY_PLACED - 1) * 65536);
   }

   /* 覆盖区的首地址、中间一块放置缓冲里的地址与末 4 字节：一次命中堆的缓冲，
    * 偏移按堆算，从地址到堆末尾的字节数不被截在某块放置缓冲的末尾。 */
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS, &buffer,
                             &offset, &size));
   CHECK(buffer == heap_buffer && offset == 0 &&
         size == (uint64_t)MANY_PLACED * 65536);
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map,
                             TEST_GPU_ADDRESS + 500ull * 65536 + 65532,
                             &buffer, &offset, &size));
   CHECK(buffer == heap_buffer && offset == 500ull * 65536 + 65532);
   CHECK(size - offset == 499ull * 65536 + 4);
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map,
                             TEST_GPU_ADDRESS + (uint64_t)MANY_PLACED * 65536 -
                                4,
                             &buffer, &offset, &size));

   /* 拆掉一半放置缓冲：后端不动作，查找仍然命中。 */
   prepare_records();
   for (i = 0; i < MANY_PLACED; i += 2)
      destroy_heap_and_resource(NULL, placed + (size_t)i * stride);
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
   CHECK(d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS + 8, &buffer,
                             &offset, &size));
   CHECK(buffer == heap_buffer && offset == 8);

   /* 堆连同剩下的放置缓冲一起拆：VkBuffer 与内存对象各放一次。 */
   destroy_heap_and_resource(heap_mem, NULL);
   CHECK(count_steps("buffer:destroy") == 1);
   CHECK(count_steps("memory:free") == 1);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   for (i = 1; i < MANY_PLACED; i += 2) {
      CHECK(!d3d12_resource_is_created(
         (const struct d3d12_resource *)(placed + (size_t)i * stride)));
   }
   free(placed);
   prepare();
}

/* 提交缓冲的 Width 靠近单个 VkBuffer 的上限。运行时按分配信息建堆：Width 按
 * 64 KiB 取整，0xFFFF0000 的堆放得进一个 VkBuffer；0xFFFF0001 要 4 GiB，分配信息
 * 查询答 UINT64_MAX、建立入口回 E_INVALIDARG，两处都在描述校验处拒绝并写出
 * Width 与上限。开发板实测的地址堆长 0xFE000000 放不下 0xFFFF0000 的堆，用例换
 * 一张不回答地址堆区间的后端表（读不到区间时容纳判定跳过），只看 VkBuffer 的
 * 上限。 */
static void
case_width_near_buffer_limit(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   struct d3d12_device_backend wide_backend = *d3d12_fake_backend_table();

   wide_backend.address_range = NULL;
   dev_mem.backend = &wide_backend;

   desc.Width = 0xFFFF0000ull;
   d3d12_resource_allocation_info(&desc, D3D12_RESOURCE_PLACEMENT_ALIGNMENT,
                                 &info);
   heap_desc.ByteSize = info.ResourceDataSize;
   CHECK(heap_desc.ByteSize == 0xFFFF0000ull);
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(d3d12_resource_is_created((const struct d3d12_resource *)resource_mem));
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);

   desc.Width = 0xFFFF0001ull;
   prepare();
   core_table.pfnCheckResourceAllocationInfo(
      make_device(), &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
      &info);
   CHECK(info.ResourceDataSize == UINT64_MAX);
   CHECK(sink_contains("pfnCheckResourceAllocationInfo: buffer desc rejected: "
                       "Width=4294901761 (is not in 1..0xFFFF0000"));
   heap_desc.ByteSize = 0xFFFF0000ull;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreateHeapAndResource: buffer desc rejected: "
                       "Width=4294901761 (is not in 1..0xFFFF0000"));
   CHECK(!d3d12_resource_is_created(
      (const struct d3d12_resource *)resource_mem));
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   check_allocations_balanced();

   dev_mem.backend = d3d12_fake_backend_table();
   prepare();
}

/* ---- 8. 失败注入 ---------------------------------------------------------- */

static void
case_core_allocate_failure(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   const struct d3d12_fake_rt_allocation *alloc;

   prepare();
   d3d12_fake_rt_set_core_alloc_hr(&rt, E_OUTOFMEMORY);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   alloc = d3d12_fake_rt_allocation(&rt, 0);
   CHECK(alloc != NULL && alloc->hr == E_OUTOFMEMORY);
   /* 分配没建成：没有分配可收，也没有导入与建缓冲。 */
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(sink_contains("pfnAllocateCb failed for hResource="));
   check_allocations_balanced();
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

static void
case_import_failure(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   const struct d3d12_fake_rt_allocation *alloc;
   const struct d3d12_fake_rt_allocation *dealloc;

   prepare();
   d3d12_fake_backend_fail_memory_import(E_OUTOFMEMORY);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_OUTOFMEMORY);

   /* 次序：核心层分配 → 后端导入 → 核心层释放；没有建缓冲。 */
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 2);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   CHECK(strcmp(d3d12_fake_backend_step(0), "memory:import") == 0);
   alloc = d3d12_fake_rt_allocation(&rt, 0);
   dealloc = d3d12_fake_rt_allocation(&rt, 1);
   CHECK(alloc != NULL && strcmp(alloc->name, "pfnAllocateCb") == 0);
   CHECK(dealloc != NULL && strcmp(dealloc->name, "pfnDeallocateCb") == 0);
   /* 按建分配时的运行时堆资源句柄收回：只给资源句柄，句柄表为空。 */
   CHECK(alloc != NULL && dealloc != NULL && alloc->resource != NULL &&
         dealloc->resource == alloc->resource);
   CHECK(dealloc != NULL && dealloc->hr == S_OK &&
         dealloc->num_allocations == 0);
   CHECK(sink_contains("importing hAllocation=0x40000740 hResource="));
   check_allocations_balanced();
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

static void
case_buffer_create_failure(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();

   prepare();
   d3d12_fake_backend_fail_buffer_create(E_OUTOFMEMORY);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_OUTOFMEMORY);

   /* 次序：核心层分配 → 后端导入 → 后端在整块内存上建堆的 VkBuffer（失败）→
    * 放掉内存对象。owned 导入的那一笔由 kmod 拆掉，核心层不再调
    * pfnDeallocateCb。 */
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   CHECK(d3d12_fake_backend_memory_call_count() == 3);
   CHECK(strcmp(d3d12_fake_backend_step(0), "memory:import") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "buffer:create") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(2), "memory:free") == 0);
   CHECK(sink_contains("creating the VkBuffer over heap "));
   CHECK(sink_contains("size=65536 failed (HRESULT 0x8007000e, buffer is "
                       "NULL)"));
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   CHECK(!sink_contains("destroyed: heap"));
   check_allocations_balanced();
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

/* ---- 9. 空参数 ------------------------------------------------------------ */

static void
case_invalid_arguments(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HDEVICE null_device;

   /* 两个描述都为空：没有东西可建。 */
   prepare();
   CHECK(create_heap_and_resource(NULL, NULL, NULL, NULL) == E_INVALIDARG);
   CHECK(sink_contains("heap desc is NULL and resource desc is NULL"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);

   /* 缓冲的私有内存为空：先建出已有的堆，再放置，资源入口拒绝。 */
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL) == S_OK);
   prepare_records();
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, NULL) == E_INVALIDARG);
   CHECK(sink_contains("hResource.pDrvPrivate is NULL"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   destroy_heap_and_resource(heap_mem, NULL);

   /* 拆缓冲时设备为空、缓冲私有内存为空：各写一行，不动作。 */
   prepare();
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   memset(&null_device, 0, sizeof(null_device));
   hResource.pDrvPrivate = resource_mem;
   core_table.pfnDestroyHeapAndResource(null_device, hHeap, hResource);
   CHECK(sink_contains("pfnDestroyHeapAndResource: invalid argument: hDevice is "
                       "NULL"));
   hResource.pDrvPrivate = NULL;
   d3d12_resource_destroy(make_device(), hResource);
   CHECK(sink_contains("hResource.pDrvPrivate is NULL"));
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
}

/* ---- 10. 资源的 32 位视频地址 ---------------------------------------------- */

/* steps 里一个名字的下标：找不到时回 -1，用例判找到之后再比大小。 */
static int
res_step_index(const char *name)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_step_count(); i++) {
      if (strcmp(d3d12_fake_backend_step(i), name) == 0)
         return i;
   }
   return -1;
}

/* NV12 320×240 单层的脚本布局（与 d3d12_texture_test.c 的 video_cases 同一组常量）：假后端的查询与子资源按它回答。 */
#define NV12_ROW_PITCH 512ull
#define NV12_PLANE1_OFFSET 131072ull
#define NV12_SLICE 196608ull

/* NV12 320×240 单层的查询：大小按平面 1 的起点（与 PanVK 按平面高度算出的
 * 大小同一量级），布局线性、两个平面；建立交给假后端仍然记录与交回哨兵。 */
static HRESULT
nv12_image_query(struct d3d12_device *dev,
                 const struct d3d12_image_params *params,
                 struct d3d12_texture_info *out_info)
{
   struct d3d12_texture_info fake;
   HRESULT hr;

   hr = d3d12_fake_backend_table()->image_query(dev, params, &fake);
   if (FAILED(hr) || params == NULL || out_info == NULL)
      return FAILED(hr) ? hr : E_FAIL;

   *out_info = (struct d3d12_texture_info){
      .size = NV12_PLANE1_OFFSET,
      .alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      .layout = D3D12_IMAGE_LAYOUT_LINEAR,
      .plane_count = 2,
   };
   return S_OK;
}

static HRESULT
nv12_image_create(struct d3d12_device *dev,
                 const struct d3d12_image_params *params, void *memory,
                 uint64_t offset, void **out_image, uint64_t *out_address)
{
   return d3d12_fake_backend_table()->image_create(dev, params, memory, offset,
                                                   out_image, out_address);
}

static HRESULT
nv12_image_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                       unsigned mip, unsigned layer,
                       struct d3d12_texture_subresource_info *out_info)
{
   (void)dev;
   (void)mip;
   (void)layer;
   if (image == NULL || out_info == NULL)
      return E_FAIL;

   memset(out_info, 0, sizeof(*out_info));
   out_info->offset = plane == 0 ? 0 : NV12_PLANE1_OFFSET;
   out_info->size = NV12_SLICE;
   out_info->row_pitch = NV12_ROW_PITCH;
   out_info->depth_pitch = NV12_SLICE;
   out_info->array_pitch = 0;
   return S_OK;
}

static void
case_video_va32(void)
{
   struct d3d12_device_backend nv12_backend;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc, placed;
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_video_call *vrec;
   uint64_t va = 0;

   nv12_backend = *d3d12_fake_backend_table();
   nv12_backend.image_query = nv12_image_query;
   nv12_backend.image_create = nv12_image_create;
   nv12_backend.image_subresource = nv12_image_subresource;

   /* R1：放在堆偏移 0x30000 的缓冲：地址是堆的映射（假 map32 第一次交回
    * 0x10000000）加偏移。 */
   prepare();
   heap_desc = board_heap_desc();
   heap_desc.ByteSize = 0x100000;
   CHECK(create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL) == S_OK);
   desc = board_buffer_desc();
   placed = desc;
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0x30000;
   CHECK(create_heap_and_resource(NULL, &placed, heap_mem, resource_mem) ==
         S_OK);
   CHECK(d3d12_resource_offset(resource) == 0x30000);
   va = 1;
   CHECK(d3d12_video_res_va32(&dev_mem, resource, &va) == S_OK);
   CHECK(va == 0x10030000ull);
   CHECK(d3d12_fake_backend_video_call_count() == 1);
   vrec = d3d12_fake_backend_video_call(0);
   CHECK(vrec != NULL && strcmp(vrec->name, "video:map32") == 0);
   CHECK(vrec != NULL && vrec->h_allocation == (uint32_t)TEST_HALLOCATION);
   CHECK(vrec != NULL && vrec->bytes == 0x100000);
   CHECK(sink_contains("at 32-bit video address 0x10000000"));

   /* 拆堆：解映射在释放内存对象之前（销毁堆的 VkBuffer 之后）。 */
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(res_step_index("video:unmap32") >= 0);
   CHECK(res_step_index("video:unmap32") < res_step_index("memory:free"));
   vrec = d3d12_fake_backend_video_call(0);
   CHECK(vrec != NULL && strcmp(vrec->name, "video:unmap32") == 0);
   CHECK(vrec != NULL && vrec->va32 == 0x10000000ull);
   CHECK(vrec != NULL && vrec->bytes == 0x100000);

   /* R2：放在堆偏移 0x10000 的 NV12 纹理（320×240，探针与 mesa 实际用的尺寸，
    * 单层）：同一条公式。 */
   prepare();
   dev_mem.backend = &nv12_backend;
   heap_desc = board_heap_desc();
   heap_desc.ByteSize = 0x100000;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   CHECK(create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL) == S_OK);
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
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.CreateAtVirtualAddress = 0;
   placed = desc;
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0x10000;
   CHECK(create_heap_and_resource(NULL, &placed, heap_mem, resource_mem) ==
         S_OK);
   CHECK(d3d12_resource_offset(resource) == 0x10000);
   va = 1;
   CHECK(d3d12_video_res_va32(&dev_mem, resource, &va) == S_OK);
   CHECK(va == 0x10010000ull);
   CHECK(d3d12_fake_backend_video_call_count() == 1);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(res_step_index("video:unmap32") >= 0);
   CHECK(res_step_index("video:unmap32") < res_step_index("memory:free"));
   dev_mem.backend = d3d12_fake_backend_table();

   /* R3：地址加偏移超过 32 位：假 map32 交回 0xFFFF0000、偏移 0x20000，回
    * E_INVALIDARG 并写两边的值；堆的映射已建，同一次要偏移内的资源仍然可用。 */
   prepare();
   d3d12_fake_backend_set_video_map32_va(0xFFFF0000ull);
   heap_desc = board_heap_desc();
   heap_desc.ByteSize = 0x100000;
   CHECK(create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL) == S_OK);
   desc = board_buffer_desc();
   placed = desc;
   placed.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0x20000;
   CHECK(create_heap_and_resource(NULL, &placed, heap_mem, resource_mem) ==
         S_OK);
   va = 1;
   CHECK(d3d12_video_res_va32(&dev_mem, resource, &va) == E_INVALIDARG);
   CHECK(va == 0);
   CHECK(sink_contains("video address 0xffff0000 plus the offset 0x20000"));
   CHECK(sink_contains("exceeds 32 bits"));
   d3d12_fake_backend_set_video_map32_va(0);
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(res_step_index("video:unmap32") >= 0);

   /* R4：资源没有建出（零值的私有内存）与空参数写原因回 E_INVALIDARG，不调
    * 后端。 */
   prepare();
   memset(resource_mem, 0, sizeof(resource_mem));
   va = 1;
   CHECK(d3d12_video_res_va32(&dev_mem, resource, &va) == E_INVALIDARG);
   CHECK(va == 0);
   CHECK(d3d12_video_res_va32(NULL, resource, &va) == E_INVALIDARG);
   CHECK(d3d12_video_res_va32(&dev_mem, NULL, &va) == E_INVALIDARG);
   CHECK(d3d12_video_res_va32(&dev_mem, resource, NULL) == E_INVALIDARG);
   CHECK(sink_contains("d3d12_video_res_va32: invalid argument"));
   CHECK(d3d12_fake_backend_video_call_count() == 0);
}

/* ---- 0111 档的三个换型入口 -------------------------------------------------- */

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

/* 一段字节是否全为 0。 */
static int
bytes_zero(const void *p, size_t size)
{
   const unsigned char *b = (const unsigned char *)p;
   size_t i;

   for (i = 0; i < size; i++) {
      if (b[i] != 0)
         return 0;
   }
   return 1;
}

/* 0111 档的核心表由基表换版后，三个换型入口只把资源描述复制成 0109 的前缀再调
 * 基表同一槽位：三组描述（缓冲 Width=65536、二维 256×256 R8G8B8A8_UNORM、行主序
 * 16×16）经两套入口得到逐字节相同的分配信息，建出的资源的地址、大小与偏移相同；
 * Layout 取头文件的全部取值，GUID（4）之外的分配信息相同。GUID 布局在三个入口
 * 各按自己的结果拒绝（私有大小照现有入口回答、建立回 E_INVALIDARG、分配信息回
 * "无法给出"），同一入口的原因只写一次。 */
static void
case_core_0111_entries(void)
{
   static const unsigned layouts[] = { 0, 1, 2, 3, 4, 0x100 };
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 descs[3];
   D3D12DDIARG_CREATERESOURCE_0109 desc_0109;
   D3D12DDIARG_CREATERESOURCE_0111 desc_0111;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info_0109;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info_0111;
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes_0109;
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes_0111;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HDEVICE hDevice = make_device();
   const GUID guid = { 0x01020304, 0x0506, 0x0708,
                       { 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10 } };
   UINT64 address;
   UINT64 size;
   UINT64 offset;
   size_t i;

   memset(&session, 0, sizeof(session));
   memset(&core_table_0111, 0, sizeof(core_table_0111));
   d3d12_ddi_core_ver_fill_0111(&core_table_0111, &core_table);

   /* 三组描述：缓冲、二维纹理、行主序小纹理。分配信息的回答逐字节相同。 */
   descs[0] = board_buffer_desc();
   descs[1] = board_buffer_desc();
   descs[1].ResourceType = D3D12DDI_RT_TEXTURE2D;
   descs[1].Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   descs[1].Width = 256;
   descs[1].Height = 256;
   descs[1].Layout = D3D12DDI_TL_UNDEFINED;
   descs[2] = descs[1];
   descs[2].Width = 16;
   descs[2].Height = 16;
   descs[2].Layout = D3D12DDI_TL_ROW_MAJOR;

   for (i = 0; i < sizeof(descs) / sizeof(descs[0]); i++) {
      desc_0111 = desc_0111_from(&descs[i]);
      prepare_records();
      memset(&info_0109, 0xa5, sizeof(info_0109));
      memset(&info_0111, 0xa5, sizeof(info_0111));
      core_table.pfnCheckResourceAllocationInfo(
         hDevice, &descs[i], D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
         &info_0109);
      core_table_0111.pfnCheckResourceAllocationInfo(
         hDevice, &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
         &info_0111);
      CHECK(memcmp(&info_0109, &info_0111, sizeof(info_0109)) == 0);
   }

   /* Layout 取头文件的全部取值与表外值 0x100：GUID 之外的分配信息相同。 */
   desc_0109 = board_buffer_desc();
   for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++) {
      desc_0109.Layout = (D3D12DDI_TEXTURE_LAYOUT)layouts[i];
      desc_0111 = desc_0111_from(&desc_0109);
      if (layouts[i] == D3D12DDI_TL_GUID)
         desc_0111.LayoutGuid = guid;
      /* 不在这里清记录与日志：GUID 的原因行在下面再查两次核对只写一次。 */
      memset(&info_0109, 0xa5, sizeof(info_0109));
      memset(&info_0111, 0xa5, sizeof(info_0111));
      core_table.pfnCheckResourceAllocationInfo(
         hDevice, &desc_0109, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
         &info_0109);
      core_table_0111.pfnCheckResourceAllocationInfo(
         hDevice, &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
         &info_0111);
      if (layouts[i] != D3D12DDI_TL_GUID) {
         CHECK(memcmp(&info_0109, &info_0111, sizeof(info_0109)) == 0);
      } else {
         CHECK(info_0111.ResourceDataSize == ~(UINT64)0);
         CHECK(sink_contains("pfnCheckResourceAllocationInfo: resource desc "
                             "Layout=4 (D3D12DDI_TL_GUID) with LayoutGuid "
                             "{01020304-0506-0708-090a-0b0c0d0e0f10} is not "
                             "supported (GUID texture layout tier is "
                             "NOT_SUPPORTED), ResourceDataSize is written as "
                             "UINT64_MAX (0xffffffffffffffff)"));
      }
   }
   /* GUID 再查两次：同一入口的同一原因只写一次。 */
   core_table_0111.pfnCheckResourceAllocationInfo(
      hDevice, &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
      &info_0111);
   core_table_0111.pfnCheckResourceAllocationInfo(
      hDevice, &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
      &info_0111);
   CHECK(sink_count("pfnCheckResourceAllocationInfo: resource desc Layout=4") ==
         1);

   /* 建立：同一组描述经两套入口建出的资源地址、大小与偏移相同。 */
   heap_desc = board_heap_desc();
   desc_0109 = board_buffer_desc();
   desc_0111 = desc_0111_from(&desc_0109);
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc_0109, heap_mem,
                                  resource_mem) == S_OK);
   address = d3d12_resource_address((struct d3d12_resource *)resource_mem);
   size = d3d12_resource_size((struct d3d12_resource *)resource_mem);
   offset = d3d12_resource_offset((struct d3d12_resource *)resource_mem);
   destroy_heap_and_resource(heap_mem, resource_mem);
   prepare();
   CHECK(create_heap_and_resource_0111(&heap_desc, &desc_0111, heap_mem,
                                      resource_mem) == S_OK);
   CHECK(d3d12_resource_address((struct d3d12_resource *)resource_mem) ==
         address);
   CHECK(d3d12_resource_size((struct d3d12_resource *)resource_mem) == size);
   CHECK(d3d12_resource_offset((struct d3d12_resource *)resource_mem) == offset);
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* GUID 布局的建立：回 E_INVALIDARG，资源的私有内存清零，原因行只写一次。 */
   desc_0109 = board_buffer_desc();
   desc_0109.Layout = D3D12DDI_TL_GUID;
   desc_0111 = desc_0111_from(&desc_0109);
   desc_0111.LayoutGuid = guid;
   prepare();
   CHECK(create_heap_and_resource_0111(&heap_desc, &desc_0111, heap_mem,
                                      resource_mem) == E_INVALIDARG);
   CHECK(bytes_zero(resource_mem, d3d12_resource_private_size()));
   CHECK(sink_contains("pfnCreateHeapAndResource: resource desc Layout=4 "
                       "(D3D12DDI_TL_GUID) with LayoutGuid "
                       "{01020304-0506-0708-090a-0b0c0d0e0f10} is not "
                       "supported (GUID texture layout tier is "
                       "NOT_SUPPORTED), return E_INVALIDARG (0x80070057)"));
   CHECK(create_heap_and_resource_0111(&heap_desc, &desc_0111, heap_mem,
                                      resource_mem) == E_INVALIDARG);
   CHECK(sink_count("pfnCreateHeapAndResource: resource desc Layout=4") == 1);

   /* 私有大小：同一份描述经两套入口回答同样的两个大小；GUID 描述照现有入口
    * 回答（描述非空即回资源对象的大小），原因行只写一次。 */
   desc_0109 = board_buffer_desc();
   desc_0111 = desc_0111_from(&desc_0109);
   sizes_0109 = core_table.pfnCalcPrivateHeapAndResourceSizes(
      hDevice, &heap_desc, &desc_0109, session);
   sizes_0111 = d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes(
      hDevice, &heap_desc, &desc_0111, session);
   CHECK(sizes_0111.Heap == sizes_0109.Heap);
   CHECK(sizes_0111.Resource == sizes_0109.Resource);

   desc_0109.Layout = D3D12DDI_TL_GUID;
   desc_0111 = desc_0111_from(&desc_0109);
   desc_0111.LayoutGuid = guid;
   sizes_0109 = core_table.pfnCalcPrivateHeapAndResourceSizes(
      hDevice, &heap_desc, &desc_0109, session);
   sizes_0111 = d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes(
      hDevice, &heap_desc, &desc_0111, session);
   CHECK(sizes_0111.Heap == sizes_0109.Heap);
   CHECK(sizes_0111.Resource == sizes_0109.Resource);
   CHECK(sink_contains("pfnCalcPrivateHeapAndResourceSizes: resource desc "
                       "Layout=4 (D3D12DDI_TL_GUID) with LayoutGuid "
                       "{01020304-0506-0708-090a-0b0c0d0e0f10} is not "
                       "supported (GUID texture layout tier is "
                       "NOT_SUPPORTED), the private sizes of the description "
                       "are answered"));
   sizes_0111 = d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes(
      hDevice, &heap_desc, &desc_0111, session);
   CHECK(sink_count("pfnCalcPrivateHeapAndResourceSizes: resource desc "
                    "Layout=4") == 1);
}

/* ---- 11. 紧密对齐的接入 ---------------------------------------------------- */

/* 缓冲的分配信息经 0111 入口（带 USE_TIGHT_ALIGNMENT）按规则回答，同一描述连查
 * 两次逐字节相同；一个 64 KiB 的堆上按 256 字节的偏移放三块 Width=100 的紧密
 * 缓冲；提交缓冲的已建资源分配信息按建立时记下的 4096 回答。 */
static void
case_tight_alignment(void)
{
   static const struct {
      uint64_t width;
      unsigned restriction;
      uint64_t data_size;
      unsigned alignment;
      uint64_t runtime_size;
   } tight_cases[] = {
      { 1, 8, 1, 256, 256 },
      { 100, 8, 100, 256, 256 },
      { 256, 8, 256, 256, 256 },
      { 257, 8, 257, 256, 512 },
      { 4096, 8, 4096, 256, 4096 },
      { 65536, 8, 65536, 256, 65536 },
      { 65537, 8, 65537, 256, 65792 },
      { 100, 4096, 100, 4096, 4096 },
      { 5000, 4096, 5000, 4096, 8192 },
   };
   static uint64_t placed_mem[3][96];
   static uint64_t failed_mem[96];
   static const uint64_t placed_offsets[3] = { 0, 256, 65280 };
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDIARG_CREATERESOURCE_0111 desc_0111;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 again;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 created;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 existing;
   D3D12DDI_HDEVICE hDevice = make_device();
   D3D12DDI_HRESOURCE hResource;
   size_t i;

   memset(&core_table_0111, 0, sizeof(core_table_0111));
   d3d12_ddi_core_ver_fill_0111(&core_table_0111, &core_table);

   /* 分配信息：每条描述经 0111 入口查两次，逐字节相同，取值与规则的表相同。 */
   for (i = 0; i < sizeof(tight_cases) / sizeof(tight_cases[0]); i++) {
      desc = board_buffer_desc();
      desc.Width = tight_cases[i].width;
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
      desc_0111 = desc_0111_from(&desc);
      prepare_records();
      memset(&info, 0xa5, sizeof(info));
      memset(&again, 0xa5, sizeof(again));
      core_table_0111.pfnCheckResourceAllocationInfo(
         hDevice, &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE,
         tight_cases[i].restriction, 1, &info);
      core_table_0111.pfnCheckResourceAllocationInfo(
         hDevice, &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE,
         tight_cases[i].restriction, 1, &again);
      CHECK(info.ResourceDataSize == tight_cases[i].data_size);
      CHECK(info.ResourceDataAlignment == tight_cases[i].alignment);
      CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
      CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) ==
            tight_cases[i].runtime_size);
      CHECK(memcmp(&info, &again, sizeof(info)) == 0);
   }

   /* 限制不是 2 的幂：回"无法给出"，原因行写出对象与取值，只写一次。 */
   desc = board_buffer_desc();
   desc.Width = 100;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   desc_0111 = desc_0111_from(&desc);
   prepare();
   memset(&info, 0xa5, sizeof(info));
   core_table_0111.pfnCheckResourceAllocationInfo(
      hDevice, &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 3, 1,
      &info);
   CHECK(info.ResourceDataSize == D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED);
   CHECK(info.ResourceDataAlignment == 0);
   CHECK(info.AdditionalDataHeaderAlignment == 1);
   CHECK(info.AdditionalDataAlignment == 1);
   CHECK(sink_contains("pfnCheckResourceAllocationInfo: buffer allocation info "
                       "rejected: AlignmentRestriction=3 is not a power of two"));
   CHECK(sink_contains("Width=100 Flags=0x00008000"));
   memset(&again, 0xa5, sizeof(again));
   core_table_0111.pfnCheckResourceAllocationInfo(
      hDevice, &desc_0111, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 3, 1,
      &again);
   CHECK(again.ResourceDataSize == D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED);
   CHECK(sink_count("is not a power of two") == 1);

   /* 放置：一个 64 KiB 的缓冲堆上放三块 Width=100 的紧密缓冲，偏移 0、256、
    * 65280；分配大小都是 256，地址相差 256 与 65024。 */
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL) == S_OK);
   for (i = 0; i < 3; i++) {
      desc = board_buffer_desc();
      desc.Width = 100;
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
      desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = placed_offsets[i];
      memset(placed_mem[i], 0, sizeof(placed_mem[i]));
      sink_reset();
      CHECK(create_heap_and_resource(NULL, &desc, heap_mem, placed_mem[i]) ==
            S_OK);
      CHECK(d3d12_resource_offset(
               (const struct d3d12_resource *)placed_mem[i]) ==
            placed_offsets[i]);
      CHECK(d3d12_resource_size(
               (const struct d3d12_resource *)placed_mem[i]) == 256);
      CHECK(sink_contains("tight=1"));
   }
   CHECK(d3d12_resource_address((const struct d3d12_resource *)placed_mem[1]) -
            d3d12_resource_address(
               (const struct d3d12_resource *)placed_mem[0]) ==
         256);
   CHECK(d3d12_resource_address((const struct d3d12_resource *)placed_mem[2]) -
            d3d12_resource_address(
               (const struct d3d12_resource *)placed_mem[1]) ==
         65024);

   /* 已建资源的分配信息与建立时相同：放置缓冲的建立时回答（限制 8）是 256
    * 对齐，已建资源的入口按记下的对齐回答同一份。 */
   memset(&created, 0xa5, sizeof(created));
   memset(&existing, 0xa5, sizeof(existing));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 8, 1, &created);
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = placed_mem[2];
   core_table.pfnCheckExistingResourceAllocationInfo(hDevice, hResource,
                                                     &existing);
   CHECK(memcmp(&created, &existing, sizeof(created)) == 0);

   /* 偏移 128 不是 256 的倍数：拒绝两次，同一原因只写一次。 */
   desc = board_buffer_desc();
   desc.Width = 100;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 128;
   memset(failed_mem, 0, sizeof(failed_mem));
   sink_reset();
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, failed_mem) ==
         E_INVALIDARG);
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, failed_mem) ==
         E_INVALIDARG);
   CHECK(sink_count("is not 256 B aligned") == 1);

   /* Width=257 占 512 字节：偏移 65280 加 512 越过堆尾，按放不下拒绝。 */
   desc.Width = 257;
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 65280;
   sink_reset();
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, failed_mem) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("offset plus size exceeds the heap"));

   for (i = 0; i < 3; i++)
      destroy_heap_and_resource(NULL, placed_mem[i]);
   destroy_heap_and_resource(heap_mem, NULL);
   check_allocations_balanced();

   /* 提交缓冲：运行时按 align(Width, 4096) 建隐含堆，Width=100 时堆描述是
    * 4096 字节；堆取整到 64 KiB，缓冲的分配大小 256、放在偏移 0。已建资源的
    * 分配信息按建立时记下的 4096 回答，运行时合成出 4096。 */
   heap_desc = board_heap_desc();
   heap_desc.ByteSize = 4096;
   desc = board_buffer_desc();
   desc.Width = 100;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(d3d12_resource_size((const struct d3d12_resource *)resource_mem) ==
         256);
   CHECK(sink_contains("tight=1"));
   memset(&created, 0xa5, sizeof(created));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 4096, 1,
      &created);
   CHECK(created.ResourceDataSize == 100);
   CHECK(created.ResourceDataAlignment == 4096);
   CHECK(d3d12_resource_allocation_info_api_size(&created, 0, NULL) == 4096);
   memset(&existing, 0xa5, sizeof(existing));
   hResource.pDrvPrivate = resource_mem;
   core_table.pfnCheckExistingResourceAllocationInfo(hDevice, hResource,
                                                     &existing);
   CHECK(memcmp(&created, &existing, sizeof(created)) == 0);
   CHECK(d3d12_resource_allocation_info_api_size(&existing, 0, NULL) == 4096);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
}

/* ---- 分配日志的属主与放置资源的记录 --------------------------------------------
 *
 * 输入取开发板实测的形状：分配句柄 0x40000740（docs/d3d12/memory/heaps/testing.md）、
 * 堆 ByteSize 262144、对齐 65536（D12-SHR）。40 字节负载（小端，u64
 * hD3DAllocation、u64 hDxgAllocation、u64 Offset、u64 Size、u32 Usage、u32
 * Semantic）按下列字段的次序与大小相加，堆与两块放置缓冲分别是：
 *   heap_placed_base  <堆地址> 40070040 00000000 0000040000000000 0 0 （hDxg 0x40000740、大小 262144）
 *   placed_buf0       <资源地址> 40070040 00000000 00010000 1 0     （偏移 0、大小 65536）
 *   placed_buf1       <资源地址> 40070040 00010000 00010000 1 0     （偏移 65536、大小 65536）
 * 属主的两个 64 位值是运行时私有内存里对象的地址，按实际对象的地址断言；其余字段
 * 与上面的负载逐项对照。 */
static void
case_log_owner(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_buffer_desc();
   D3D12DDIARG_CREATERESOURCE_0109 second = board_buffer_desc();
   D3D12DDIARG_CREATERESOURCE_0109 bad = board_buffer_desc();
   const struct d3d12_heap *heap = (const struct d3d12_heap *)heap_mem;
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)resource_mem;
   const struct d3d12_fake_backend_owner_call *owner;
   const struct d3d12_fake_backend_memory_call *free_call;
   uint64_t second_mem[96];

   /* 1. 256 KiB 的运行时堆（只建堆）：属主设成这个堆的地址。 */
   heap_desc.ByteSize = 262144;
   heap_desc.Alignment = 65536;
   prepare();
   CHECK(create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL) == S_OK);
   CHECK(d3d12_fake_rt_allocation(&rt, 0)->allocation ==
         (D3DKMT_HANDLE)TEST_HALLOCATION);
   CHECK(d3d12_fake_backend_owner_call_count() == 1);
   owner = d3d12_fake_backend_owner_call(0);
   CHECK(owner != NULL && owner->memory == d3d12_heap_memory(heap));
   CHECK(owner != NULL && owner->owner == (uint64_t)(uintptr_t)heap_mem);

   /* 2. 偏移 0 的放置缓冲：本对象里挂一条 Packed 记录，不碰分配的属主。 */
   prepare_records();
   CHECK(create_heap_and_resource(NULL, &desc, heap_mem, resource_mem) == S_OK);
   CHECK(d3d12_fake_backend_owner_call_count() == 0);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(resource->log_rec.linked);
   CHECK(resource->log_rec.h_d3d == (uint64_t)(uintptr_t)resource_mem);
   CHECK(resource->log_rec.h_dxg == (uint64_t)TEST_HALLOCATION);
   CHECK(resource->log_rec.offset == 0);
   CHECK(resource->log_rec.size == 65536);
   CHECK(resource->log_rec.usage == PAN_UMDETW_USAGE_PACKED);
   CHECK(resource->log_rec.semantic == PAN_UMDETW_SEMANTIC_NONE);

   /* 3. 同一堆上的第二块，偏移 65536：记录的偏移与大小写资源在堆里的范围。 */
   memset(second_mem, 0, sizeof(second_mem));
   second.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 65536;
   CHECK(create_heap_and_resource(NULL, &second, heap_mem, second_mem) == S_OK);
   CHECK(((const struct d3d12_resource *)second_mem)->log_rec.linked);
   CHECK(((const struct d3d12_resource *)second_mem)->log_rec.offset == 65536);
   CHECK(((const struct d3d12_resource *)second_mem)->log_rec.size == 65536);
   CHECK(((const struct d3d12_resource *)second_mem)->log_rec.h_dxg ==
         (uint64_t)TEST_HALLOCATION);

   /* 4. 拆第一块放置缓冲：先解除记录，再拆对象；堆与另一块的记录不受影响。 */
   prepare_records();
   destroy_heap_and_resource(NULL, resource_mem);
   CHECK(!resource->log_rec.linked);
   CHECK(resource->log_rec.h_d3d == 0);
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(((const struct d3d12_resource *)second_mem)->log_rec.linked);

   /* 5. 堆连剩下的放置缓冲一起拆：资源记录先解除，堆的属主清 0 在放内存对象
    *    之前，最后放出两个放置缓冲与堆自己的 VkBuffer。 */
   destroy_heap_and_resource(heap_mem, NULL);
   CHECK(!((const struct d3d12_resource *)second_mem)->log_rec.linked);
   CHECK(count_steps("buffer:destroy") == 1);
   CHECK(count_steps("memory:free") == 1);
   CHECK(d3d12_fake_backend_owner_call_count() == 1);
   owner = d3d12_fake_backend_owner_call(0);
   free_call = last_memory_call("memory:free");
   CHECK(owner != NULL && owner->owner == 0);
   CHECK(free_call != NULL);
   CHECK(owner != NULL && free_call != NULL && owner->seq < free_call->seq);

   /* 6. 提交缓冲（堆与资源一起建）：同一分配的属主先设成堆、再改成资源；资源
    *    对象里没有 Packed 记录。 */
   prepare();
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.Alignment = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         S_OK);
   CHECK(d3d12_fake_backend_owner_call_count() == 2);
   owner = d3d12_fake_backend_owner_call(0);
   CHECK(owner != NULL && owner->owner == (uint64_t)(uintptr_t)heap_mem);
   owner = d3d12_fake_backend_owner_call(1);
   CHECK(owner != NULL && owner->owner == (uint64_t)(uintptr_t)resource_mem);
   CHECK(owner != NULL && owner->memory == d3d12_heap_memory(heap));
   CHECK(!resource->log_rec.linked);
   CHECK(resource->log_rec.h_d3d == 0);
   CHECK(d3d12_resource_allocation(resource) ==
         d3d12_heap_allocation(heap));
   prepare_records();
   destroy_heap_and_resource(heap_mem, resource_mem);
   CHECK(d3d12_fake_backend_owner_call_count() == 1);
   owner = d3d12_fake_backend_owner_call(0);
   free_call = last_memory_call("memory:free");
   CHECK(owner != NULL && owner->owner == 0);
   CHECK(free_call != NULL);
   CHECK(owner != NULL && free_call != NULL && owner->seq < free_call->seq);

   /* 7. 导入失败：分配没有建成，不设属主，也没有记录。 */
   prepare();
   d3d12_fake_backend_fail_memory_import(E_OUTOFMEMORY);
   CHECK(create_heap_and_resource(&heap_desc, &desc, heap_mem, resource_mem) ==
         E_OUTOFMEMORY);
   CHECK(d3d12_fake_backend_owner_call_count() == 0);
   CHECK(!resource->log_rec.linked);

   /* 8. 放置被拒绝（偏移没有按 64 KiB 对齐）：没有记录，堆不变。 */
   bad.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 65535;
   prepare();
   heap_desc.ByteSize = 131072;
   CHECK(create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL) == S_OK);
   prepare_records();
   CHECK(create_heap_and_resource(NULL, &bad, heap_mem, resource_mem) ==
         E_INVALIDARG);
   CHECK(!resource->log_rec.linked);
   CHECK(d3d12_fake_backend_owner_call_count() == 0);
   destroy_heap_and_resource(heap_mem, NULL);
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
   case_committed_create_and_destroy();
   case_width();
   case_invalid_fields();
   case_texture_and_protected();
   case_placement_offsets();
   case_placement_fit_size();
   case_create_at();
   case_placed_on_base_resource();
   case_placed_on_base_rejected();
   case_heap_flags();
   case_queries();
   case_allocation_answer_line();
   case_runtime_sequence();
   case_address_on_cpu_visible_heaps();
   case_backend_buffer_query();
   case_many_placed_one_entry();
   case_width_near_buffer_limit();
   case_core_allocate_failure();
   case_import_failure();
   case_buffer_create_failure();
   case_invalid_arguments();
   case_video_va32();
   case_core_0111_entries();
   case_tight_alignment();
   case_log_owner();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_resource_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
