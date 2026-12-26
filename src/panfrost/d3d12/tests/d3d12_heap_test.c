/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 堆对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_memory 装进设备核心表之后调用，与运行时走的是同一
 * 条路：pfnCalcPrivateHeapAndResourceSizes 的堆部分、pfnCreateHeapAndResource
 * 的建堆分支与 pfnDestroyHeapAndResource 的堆分支。设备用假后端与假运行时的
 * 核心层分配回调建出：PC 上没有本驱动的适配器，真的 kmod 设备与 PanVK 内存对象
 * 无法创建（模块文档 rk3588gpu-win/docs/d3d12/memory/heaps/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：memory 一区的三个入口非空；大小只算堆部分，资源部分为 0。
 *   2. 建堆：开发板的分配句柄形状（hAllocation=0x40000740、运行时堆资源句柄
 *      0x40000741）与地址堆起点 0x102000000 按原样输入；一个分配、这一条分配的
 *      私有数据 48 字节、资源一级的私有数据 0 字节、hResource 取运行时句柄、导入
 *      的 size/alignment/属性位与纯函数头一致；建成行写出大小、池、CPU 属性、
 *      标志、hAllocation 与 GPU 地址。
 *   3. 逐字段取值：ByteSize 取 0、1、65535、65536、65537、0xFE000000、
 *      0xFE000001；Alignment 取 0、4096、64 KiB、4 MiB、8 MiB；MemoryPool 取
 *      0、1、2；CPUPageProperty 取 0、1、2、3；Flags 逐位与非法位；两个节点掩码
 *      取 0、1、2。能收的建出再拆掉，不能收的返回 E_INVALIDARG 且没有分配。
 *      0xFE000001 取整后放不进开发板实测的地址堆：返回 E_OUTOFMEMORY，写出堆大小、
 *      对齐与地址堆区间，核心层分配与导入都不调（模块文档 memory/gpu-va/）。
 *      ByteSize 取整会回绕（开发板实测的 UINT64_MAX 与 UINT64_MAX - 65534）也返回
 *      E_OUTOFMEMORY，拒绝行写出整份堆描述；UINT64_MAX - 65535 不回绕，由
 *      容纳判定拒绝。两个入口的入参行在进程里第一次调用时写，之后只在详细
 *      开关打开时写；描述为空时只写 NULL。
 *   3b. 按给定地址建堆的判定（d3d12_heap_create_at_check）：九例（对齐、
 *      地址堆之前、末尾越过、回绕、4 MiB 对齐）逐例核对结论与原因短语。大小与
 *      对齐经 d3d12_heap_size_rounded 与
 *      d3d12_heap_gpu_va_alignment 从堆描述算出；地址堆取开发板实测的
 *      [0x102000000, 0x200000000)。
 *   4. 失败注入：核心层分配失败、后端导入失败各一次；导入失败时按相反次序收尾
 *      （分配 → 导入 → 释放），allocations 计数归零，核心层分配与释放次数相等。
 *      核心层分配回移除码（D3DDDIERR_DEVICEREMOVED）时返回值与原因行照旧，设备
 *      置位并记下 pfnAllocateCb；拆堆时核心层释放回移除码时设备置位并记下
 *      pfnDeallocateCb。
 *      假运行时照内核驱动的规则核对每条分配的私有数据：开发板上被内核驱动拒绝
 *      的形状（私有数据在资源一级、每条分配为空）与其余各条规则各输入一次。
 *   5. 销毁：内存对象交给后端释放，allocations 计数减一；空句柄与没建出的堆
 *      不改变计数。
 *   6. 两个描述都为空时返回 E_INVALIDARG 并写出原因（资源分支由资源模块
 *      接上）。两个描述都给时按堆描述里的 D3D12DDI_HEAP_FLAG_0115_IMPLICIT
 *      区分提交资源的隐含堆与"应用建堆时连带的覆盖缓冲"：前者不能当放置资源的
 *      基资源（按原因拒绝），后者照旧收下。
 *   6c. 按给定 GPU 地址建堆（能力 1087 报 TIER_1）：开发板实测的堆 262144 字节、
 *      对齐 65536、带 BUFFERS，地址 0x110000000 经同宽缓冲描述交下；假后端的
 *      memory_import_at 收到这个地址，堆与缓冲的地址都是它，memory_import 不调。
 *      错开 1 字节、整窗起点各拒绝一次，都在 pfnAllocateCb 之前；后端按给定地址
 *      导入失败时分配被拆、计数回到原值；地址为 0 时与加入重建之前相同。
 *   7. 映射：重复映射交回同一个指针且只调一次后端；计数归 0 才解除；NOT_AVAILABLE
 *      的堆返回 E_INVALIDARG；WRITE_BACK 的写合并说明只出现一次；未映射的解除映射
 *      写一行、不动作；空参数与拆掉的堆各写原因，不调后端。
 *   8. 放缓冲的堆：Flags 含 BUFFERS 的堆导入之后在整块内存上建一个 VkBuffer
 *      （偏移 0、大小为分配大小），地址查找表多一条；拆堆时先注销、再销毁
 *      VkBuffer、再放内存对象。不含 BUFFERS 的堆与 PRIMARY 堆不建。分配大小超过
 *      单个 VkBuffer 的上限（UINT32_MAX）的放缓冲的堆返回 E_OUTOFMEMORY 并写出
 *      取值，刚建的分配随之拆掉；0xFFFF0000 字节的堆建得出。建 VkBuffer 失败时
 *      同样拆掉刚建的分配。
 *   9. 整块 VkBuffer 的按需建立：放缓冲的堆直接交回建堆时的对象；只放纹理的堆
 *      第一次调用才建，不登记地址，重复调用不重建，拆堆时先放它再放内存对象；
 *      建立失败不缓存，超过 VkBuffer 上限、空堆与未建出的堆各写原因。
 *  10. 32 位视频地址：第一次被要时映射一次、重复要交回同一个地址；映射失败
 *      不缓存、原因只写第一次；两个线程同时要只映射一次；拆堆时解映射在释放
 *      内存对象之前、没映射过的堆不调内核；内嵌堆与空参数各按预期。
 *  11. 写监视堆：开发板实测的 DDI 参数（65536 字节、L0、CPU 页属性 1 与 2、
 *      Flags=0x2e）建堆，分配私有数据、内存对象属性与建成行与普通 CPU 可见堆
 *      逐项相同；DDI 标志里没有写监视位，0x200 按未知位拒绝；CPU 页属性
 *      NOT_AVAILABLE 与内存池 L1 各输入一次，建堆收下、映射按 CPU 不可见拒绝
 *      并写出对象与字段取值。
 *  12. GPU 地址从哪本账取（模块文档 memory/gpu-va/）：缺省（退路）口径下运行时堆
 *      交 app_data=1、记录名与地址与改前相同；数据窗口径下运行时堆的地址在假数据
 *      窗里、建成行写 GPU address heap=data；内嵌堆、驱动自建的堆与按给定地址
 *      重建的堆交 app_data=0；应用堆按单个数据窗判容纳，内部堆与退路口径按首窗
 *      判；导入失败行带原因与两个堆的水位，三类失败行连续 20 次只写 9 行；两个
 *      地址堆的跨档行每档一行。
 */
// 文档：D12-MEM-HEAP

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_heap_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_shared.h"
#include "d3d12_va_map.h"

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

/* 一个子串在日志里出现的次数：说明行"只写一次"的用例按它核对。 */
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

/* ---- 设备与表 -------------------------------------------------------------- */

/* 模拟的运行时、设备对象与设备核心表。设备经 d3d12_device_create 建出，两张
 * 回调表取自假运行时：建堆时 pfnAllocateCb 走假运行时的核心层记录，后端导入走
 * 假后端。 */
static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static struct d3d12_ddi_tables tables;

/* 建出设备之后三类对象里的分配数。假后端把内部逻辑设备记作一个分配，因此这个
 * 基线不是 0；建一个堆之后应比它多 1，拆掉之后回到它。 */
static UINT baseline_allocations;

/* 运行时给的堆私有内存。堆对象的大小由 d3d12_heap_private_size 回答，这里给足
 * 512 字节并核对它够用。 */
static uint64_t heap_mem[64];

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
   /* 开发板实测的 Interface 与 Version（模块文档 loading/device/）。 */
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

/* 每次用例开头清掉假后端的调用记录与两个假回调的预设返回值，并把堆对象的
 * 私有内存清零：建堆之前用。拆堆之前用 prepare_records，不能清私有内存（那里
 * 存着刚建出的堆对象）。 */
static void
prepare_records(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   sink_reset();
}

static void
prepare(void)
{
   prepare_records();
   memset(heap_mem, 0, sizeof(heap_mem));
}

/* ---- 建拆堆的辅助 ---------------------------------------------------------- */

/* 运行时堆资源句柄与假运行时交回的分配句柄：按开发板实测的 D3DKMT 句柄形状
 * （hAllocation=0x40000740），资源句柄取相邻值。 */
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u

/* 开发板实测的地址堆起点（逻辑设备的地址堆是 [0x102000000, 0x200000000)），假
 * 后端导入交回的地址取它。 */
#define TEST_GPU_ADDRESS 0x102000000ull

static HRESULT
create_heap(const D3D12DDIARG_CREATEHEAP_0001 *desc, void *hrt_resource)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = hrt_resource;

   return core_table.pfnCreateHeapAndResource(
      hDevice, desc, hHeap, hRTHeap, NULL, NULL, session, hResource);
}

static void
destroy_heap(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   core_table.pfnDestroyHeapAndResource(hDevice, hHeap, hResource);
}

/* 映射与解除映射经设备核心表调用，参数形状与运行时一致。 */
static HRESULT
map_heap(void **ptr)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   return core_table.pfnMapHeap(hDevice, hHeap, ptr);
}

static void
unmap_heap(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   core_table.pfnUnmapHeap(hDevice, hHeap);
}

/* 堆描述的 Flags 含 BUFFERS：pfnCreateHeapAndResource 在这样的堆的整块内存上
 * 建 VkBuffer。 */
static bool
buffer_heap(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   return ((unsigned)desc->Flags & (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS) != 0;
}

/* 最新一条名为 name 的内存调用记录；没有时返回 NULL。 */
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

/* 拆堆的后端步骤：放缓冲的堆先销毁 VkBuffer，再放内存对象。 */
static void
check_destroy_steps(bool buffers)
{
   if (buffers) {
      CHECK(d3d12_fake_backend_step_count() == 2);
      CHECK(strcmp(d3d12_fake_backend_step(0), "buffer:destroy") == 0);
      CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);
   } else {
      CHECK(d3d12_fake_backend_step_count() == 1);
      CHECK(strcmp(d3d12_fake_backend_step(0), "memory:free") == 0);
   }
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
}

/* 一个堆建出之后现场核对的内容：分配、导入、对象字段与建成行。 */
static void
check_created(const D3D12DDIARG_CREATEHEAP_0001 *desc, UINT64 rounded)
{
   const struct d3d12_fake_rt_allocation *alloc =
      d3d12_fake_rt_allocation(&rt, 0);
   const struct d3d12_fake_backend_memory_call *import =
      d3d12_fake_backend_memory_call(0);
   const struct d3d12_heap *heap = (const struct d3d12_heap *)heap_mem;
   struct d3d12_device_live_counts live;
   char expected[512];

   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   CHECK(alloc != NULL && strcmp(alloc->name, "pfnAllocateCb") == 0);
   CHECK(alloc != NULL && alloc->hr == S_OK);
   CHECK(alloc != NULL && alloc->resource == (HANDLE)TEST_RT_RESOURCE);
   CHECK(alloc != NULL && alloc->num_allocations == 1);
   /* 私有数据在每条分配里（48 字节的 RKG_ALLOC_PRIV2，Size 是取整后的大小），
    * 资源一级是共享描述（头部 56 字节加描述块 144 字节）；假运行时照内核驱动
    * 的规则核对过，没有拒绝原因。 */
   CHECK(alloc != NULL &&
         alloc->info_private_size == (UINT)sizeof(RKG_ALLOC_PRIV2));
   CHECK(alloc != NULL && alloc->info_private_size == 48);
   CHECK(alloc != NULL && alloc->info_size == rounded);
   CHECK(alloc != NULL &&
         alloc->private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(alloc != NULL && alloc->private_size == PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(alloc != NULL && alloc->reject_reason == NULL);
   CHECK(alloc != NULL && alloc->allocation == (D3DKMT_HANDLE)TEST_HALLOCATION);

   CHECK(d3d12_fake_backend_memory_call_count() ==
         (buffer_heap(desc) ? 2 : 1));
   CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
   CHECK(import != NULL && import->h_allocation == TEST_HALLOCATION);
   CHECK(import != NULL && import->h_rt_resource == (void *)TEST_RT_RESOURCE);
   CHECK(import != NULL && import->size == rounded);
   CHECK(import != NULL &&
         import->alignment == d3d12_heap_gpu_va_alignment(desc));
   CHECK(import != NULL && import->vk_memory_properties ==
                             d3d12_heap_vk_memory_properties(desc));

   CHECK(d3d12_heap_byte_size(heap) == rounded);
   CHECK(d3d12_heap_allocation(heap) == (D3DKMT_HANDLE)TEST_HALLOCATION);
   CHECK(d3d12_heap_address(heap) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(d3d12_heap_allocation_owned(heap));
   CHECK(d3d12_heap_desc(heap) != NULL);

   /* 放缓冲的堆：导入之后在整块内存上建 VkBuffer，地址查找表登记整堆一条。 */
   if (buffer_heap(desc)) {
      const struct d3d12_fake_backend_memory_call *buffer =
         d3d12_fake_backend_memory_call(1);

      CHECK(buffer != NULL && strcmp(buffer->name, "buffer:create") == 0);
      CHECK(buffer != NULL && buffer->memory == d3d12_heap_memory(heap));
      CHECK(buffer != NULL && buffer->offset == 0);
      CHECK(buffer != NULL && buffer->size == rounded);
      CHECK(d3d12_heap_backend_buffer(heap) != NULL);
      CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
      CHECK(sink_contains("covers the whole heap"));
   } else {
      CHECK(d3d12_heap_backend_buffer(heap) == NULL);
      CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   }

   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations + 1);

   snprintf(expected, sizeof(expected),
            "hAllocation=0x%08x, GPU address=0x%016llx",
            (unsigned)TEST_HALLOCATION, (unsigned long long)TEST_GPU_ADDRESS);
   CHECK(sink_contains("pfnCreateHeapAndResource: heap "));
   CHECK(sink_contains("created: size="));
   CHECK(sink_contains(expected));
}

/* 建一个堆、核对、再拆掉。用于逐字段取值里能收的那一些。 */
static void
round_trip(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   UINT64 rounded = d3d12_heap_size_rounded(desc->ByteSize);

   prepare();
   CHECK(create_heap(desc, (void *)TEST_RT_RESOURCE) == S_OK);
   check_created(desc, rounded);
   prepare_records();
   destroy_heap();
   check_destroy_steps(buffer_heap(desc));
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

/* ---- 1. 按区填表与私有内存的大小 ------------------------------------------ */

static void
case_table_and_size(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HDEVICE hDevice = make_device();

   setup_table();
   CHECK(core_table.pfnCalcPrivateHeapAndResourceSizes != NULL);
   CHECK(core_table.pfnCreateHeapAndResource != NULL);
   CHECK(core_table.pfnDestroyHeapAndResource != NULL);
   CHECK(core_table.pfnMapHeap != NULL);
   CHECK(core_table.pfnUnmapHeap != NULL);
   CHECK(d3d12_heap_private_size() <= sizeof(heap_mem));

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = 65536;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;

   memset(&session, 0, sizeof(session));
   memset(&sizes, 0, sizeof(sizes));
   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(hDevice, &desc, NULL,
                                                         session);
   CHECK(sizes.Heap == d3d12_heap_private_size());
   CHECK(sizes.Resource == 0);

   /* 堆描述为空（在已有堆上放置资源）：没有堆对象要建。 */
   sizes = core_table.pfnCalcPrivateHeapAndResourceSizes(hDevice, NULL, NULL,
                                                         session);
   CHECK(sizes.Heap == 0);
}

/* ---- 2. 建堆与销毁 -------------------------------------------------------- */

static void
case_create_and_destroy(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   const struct d3d12_heap *heap = (const struct d3d12_heap *)heap_mem;

   /* 开发板实测的分配句柄形状、运行时堆资源句柄与地址堆起点。默认堆：L1、
   * CPU 不可见、用途位为 BUFFERS，大小 64 KiB。 */
   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = 65536;
   desc.Alignment = 0;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;

   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   check_created(&desc, 65536);
   CHECK(sink_contains("MemoryPool=1, CPUPageProperty=0, Flags=0x00000004"));
   CHECK(sink_contains("allocation owned by kmod=yes"));
   CHECK(sink_contains("created: size=65536"));

   prepare_records();
   destroy_heap();
   check_destroy_steps(true);
   CHECK(sink_contains("pfnDestroyHeapAndResource: heap "));
   CHECK(sink_contains("destroyed: size=65536"));
   /* 正常销毁不再调核心层：分配已由 owned 的 BO 接管。 */
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
   /* 再拆一次：对象已经清零，不改变计数、不再放内存对象。 */
   prepare_records();
   destroy_heap();
   CHECK(d3d12_fake_backend_step_count() == 0);

   CHECK(!d3d12_heap_is_created(heap));
}

/* ---- 3. 逐字段取值 -------------------------------------------------------- */

static D3D12DDIARG_CREATEHEAP_0001
board_desc(void)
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

static void
check_rejected(const D3D12DDIARG_CREATEHEAP_0001 *desc, const char *field,
               unsigned long long value, const char *reason)
{
   char expected[512];
   char text[D3D12_HEAP_DESC_TEXT_SIZE];

   prepare();
   CHECK(create_heap(desc, (void *)TEST_RT_RESOURCE) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(d3d12_fake_backend_step_count() == 0);
   /* 拒绝行：第一个不合格的字段、原值与原因，随后是整份堆描述、运行时堆资源
    * 句柄与返回码。 */
   snprintf(expected, sizeof(expected),
            "pfnCreateHeapAndResource: heap desc rejected: %s=%llu (%s); heap "
            "desc %s; hResource=%p, return E_INVALIDARG (0x80070057)",
            field, value, reason,
            d3d12_heap_desc_text(desc, text, sizeof(text)),
            (void *)TEST_RT_RESOURCE);
   CHECK(sink_contains(expected));
}

/* ByteSize 取整会回绕的堆：返回 E_OUTOFMEMORY，分配与导入都不调，拒绝行写出
 * 字段、原值、原因、整份堆描述与返回码。 */
static void
check_overflow(UINT64 byte_size, const char *line)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();

   desc.ByteSize = byte_size;
   desc.Alignment = 65536;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(sink_contains(line));
   CHECK(!sink_contains("return E_INVALIDARG"));
}

static void
case_byte_size(void)
{
   static const UINT64 accepted[] = { 1, 65535, 65536, 65537, 0xFE000000ull };
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   size_t i;

   desc.ByteSize = 0;
   check_rejected(&desc, "ByteSize", 0, "is zero");

   for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
      desc.ByteSize = accepted[i];
      round_trip(&desc);
   }

   /* 放不进地址堆：开发板实测的地址堆是 [0x102000000, 0x200000000)，长
    * 0xFE000000。0xFE000001 字节取整后是 0xFE010000，比地址堆多 64 KiB，
    * 建堆返回 E_OUTOFMEMORY 并写出堆大小、对齐与地址堆区间（模块文档
    * memory/gpu-va/）。分配一个也不建。 */
   desc.ByteSize = 0xFE000001ull;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(sink_contains("heap desc rejected: ByteSize=4261412865 rounds to "
                       "4261478400, Alignment=0 gives the GPU address "
                       "alignment 65536"));
   CHECK(sink_contains("the device's GPU address heap is "
                       "0x0000000102000000 + 0x00000000fe000000"));
   CHECK(sink_contains("the heap does not fit, hResource="));
   CHECK(sink_contains("is not allocated, return E_OUTOFMEMORY "
                       "(0x8007000e)"));

   /* 取整会回绕。开发板实测：运行时交下 ByteSize=18446744073709551615
    * （UINT64_MAX）返回 E_OUTOFMEMORY，运行时随即移除设备。其余字段按默认堆的取值
     * （Alignment 65536、L1、不可映射、BUFFERS、
     * 两个节点掩码 1）。 */
   {
      char line[512];

      snprintf(line, sizeof(line),
               "pfnCreateHeapAndResource: heap desc rejected: "
               "ByteSize=18446744073709551615 (rounding to 64 KiB "
               "overflows); heap desc ByteSize=18446744073709551615 "
               "Alignment=65536 MemoryPool=1 CPUPageProperty=0 Flags=0x4 "
               "CreationNodeMask=1 VisibleNodeMask=1; "
               "hResource=%p, return E_OUTOFMEMORY (0x8007000e)",
               (void *)(uintptr_t)TEST_RT_RESOURCE);
      check_overflow(18446744073709551615ull, line);
   }
   /* 回绕的边界：UINT64_MAX - 65534 仍然回绕。 */
   check_overflow(18446744073709551615ull - 65534,
                  "heap desc rejected: ByteSize=18446744073709486081 "
                  "(rounding to 64 KiB overflows); heap desc "
                  "ByteSize=18446744073709486081 Alignment=65536");
   /* UINT64_MAX - 65535 取整后是它自己，不回绕；它放不进地址堆，由容纳判定
    * 回同一个码，日志是容纳判定的那一行。 */
   desc.ByteSize = 18446744073709551615ull - 65535;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(!sink_contains("rounding to 64 KiB overflows"));
   CHECK(sink_contains("ByteSize=18446744073709486080 rounds to "
                       "18446744073709486080"));
   CHECK(sink_contains("the heap does not fit, hResource="));
}

/* ---- 3b. 两个入口的入参行 --------------------------------------------------- */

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

/* 调一次 pfnCalcPrivateHeapAndResourceSizes。 */
static void
calc_sizes(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
           const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc)
{
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;

   memset(&session, 0, sizeof(session));
   (void)core_table.pfnCalcPrivateHeapAndResourceSizes(make_device(), heap_desc,
                                                       resource_desc, session);
}

static void
case_args_lines(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   D3D12DDIARG_CREATERESOURCE_0109 resource;
   char expected[768];
   char text[D3D12_HEAP_DESC_TEXT_SIZE];

   /* 开发板实测的 ByteSize（UINT64_MAX）；其余字段取默认堆的取值。 */
   desc.ByteSize = 18446744073709551615ull;
   desc.Alignment = 65536;

   /* 一份缓冲的资源描述：64 KiB、行主序。 */
   memset(&resource, 0, sizeof(resource));
   resource.ResourceType = D3D12DDI_RT_BUFFER;
   resource.Width = 65536;
   resource.Layout = D3D12DDI_TL_ROW_MAJOR;

   /* 进程里第一次调用：两个入口各写一行关键行，字段齐全。只有堆描述。 */
   prepare();
   calc_sizes(&desc, NULL);
   snprintf(expected, sizeof(expected),
            "pfnCalcPrivateHeapAndResourceSizes: args: heap desc %p %s; "
            "resource desc NULL; protected session NULL",
            (void *)&desc, d3d12_heap_desc_text(&desc, text, sizeof(text)));
   CHECK(sink_contains(expected));
   CHECK(sink_contains("heap desc "));
   CHECK(sink_contains(" ByteSize=18446744073709551615 Alignment=65536 "
                       "MemoryPool=1 CPUPageProperty=0 Flags=0x4 "
                       "CreationNodeMask=1 VisibleNodeMask=1; resource desc "
                       "NULL; protected session NULL"));

   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   snprintf(expected, sizeof(expected),
            "pfnCreateHeapAndResource: args: heap desc %p %s; "
            "hRTHeap=%p; resource desc NULL; "
            "hResource=%p; protected session NULL",
            (void *)&desc, text, (void *)(uintptr_t)TEST_RT_RESOURCE,
            (void *)NULL);
   CHECK(sink_contains(expected));
   CHECK(sink_count("pfnCalcPrivateHeapAndResourceSizes: args:") == 1);
   CHECK(sink_count("pfnCreateHeapAndResource: args:") == 1);

   /* 第二次调用：详细开关关着，不再写。 */
   calc_sizes(&desc, NULL);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(sink_count("pfnCalcPrivateHeapAndResourceSizes: args:") == 1);
   CHECK(sink_count("pfnCreateHeapAndResource: args:") == 1);

   /* 详细开关打开：每次调用都写。第一次仍是关键行，第二次是详细行。描述为空
    * 时只写 NULL，不写字段；资源描述非空时写它的四个字段。 */
   verbose_on();
   prepare();
   calc_sizes(NULL, &resource);
   calc_sizes(NULL, NULL);
   snprintf(expected, sizeof(expected),
            "pfnCalcPrivateHeapAndResourceSizes: args: heap desc NULL; "
            "resource desc %p ResourceType=1 Width=65536 Flags=0x0 Layout=1; "
            "protected session NULL",
            (void *)&resource);
   CHECK(sink_contains(expected));
   CHECK(sink_contains("pfnCalcPrivateHeapAndResourceSizes: args: heap desc "
                       "NULL; resource desc NULL; protected session NULL"));
   CHECK(sink_count("pfnCalcPrivateHeapAndResourceSizes: args:") == 2);

   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(create_heap(&desc, NULL) == E_OUTOFMEMORY);
   CHECK(sink_count("pfnCreateHeapAndResource: args:") == 2);
   snprintf(expected, sizeof(expected), "hRTHeap=%p; resource desc NULL",
            (void *)NULL);
   CHECK(sink_contains(expected));
   verbose_restore();
   prepare();
}

static void
case_alignment(void)
{
   static const UINT64 rejected[] = { 4096, 65536 + 1, 8 * 1024 * 1024,
                                      0xFFFFFFFFull };
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   size_t i;

   for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      desc.Alignment = rejected[i];
      check_rejected(&desc, "Alignment", rejected[i],
                     "is not 0, 65536 or 4194304");
   }

   desc.Alignment = 0;
   round_trip(&desc);
   desc.Alignment = D3D12_HEAP_ALIGNMENT_64K;
   round_trip(&desc);
   desc.Alignment = D3D12_HEAP_ALIGNMENT_4M;
   round_trip(&desc);
}

/* 组 3b：按给定地址建堆的判定（d3d12_heap_create_at_check）。地址堆取开发板
 * 实测的 [0x102000000, 0x200000000)；大小与对齐经现有的取整与对齐函数从堆描述
 * 算出，不直接写数。地址取九例：64 KiB 对齐与错开 1 字节、地址堆起点前与末尾后、
 * 回绕、最后 64 KiB 与首个地址、4 MiB 对齐与不对齐。 */
static void
case_create_at_check(void)
{
   const uint64_t as_start = TEST_GPU_ADDRESS;
   const uint64_t as_size = 0xFE000000ull;
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   struct d3d12_heap_create_at_error err;
   uint64_t size_256k, size_128k, size_64k, size_4m;
   uint64_t align_64k, align_4m;
   char want[D3D12_HEAP_CREATE_AT_REASON_MAX];

   /* 开发板实测的堆：ByteSize=262144、Alignment=65536。 */
   desc.ByteSize = 262144;
   desc.Alignment = D3D12_HEAP_ALIGNMENT_64K;
   size_256k = d3d12_heap_size_rounded(desc.ByteSize);
   align_64k = d3d12_heap_gpu_va_alignment(&desc);
   CHECK(size_256k == 262144);
   CHECK(align_64k == D3D12_HEAP_ALIGNMENT_64K);

   desc.ByteSize = 131072;
   size_128k = d3d12_heap_size_rounded(desc.ByteSize);
   desc.ByteSize = 65536;
   size_64k = d3d12_heap_size_rounded(desc.ByteSize);
   desc.ByteSize = D3D12_HEAP_ALIGNMENT_4M;
   desc.Alignment = D3D12_HEAP_ALIGNMENT_4M;
   size_4m = d3d12_heap_size_rounded(desc.ByteSize);
   align_4m = d3d12_heap_gpu_va_alignment(&desc);
   CHECK(size_128k == 131072 && size_64k == 65536);
   CHECK(size_4m == D3D12_HEAP_ALIGNMENT_4M);
   CHECK(align_4m == D3D12_HEAP_ALIGNMENT_4M);

   /* B1 堆 262144 字节、地址 64 KiB 对齐：通过，err 不被改动（先填成非零
    * 值再核每个字段被清掉）。 */
   memset(&err, 0xAA, sizeof(err));
   CHECK(d3d12_heap_create_at_check(0x110000000ull, size_256k, align_64k,
                                    as_start, as_size, &err) == 1);
   CHECK(err.field != NULL && strcmp(err.field, "CreateAtVirtualAddress") == 0);
   CHECK(err.value == 0x110000000ull);
   CHECK(err.key == NULL);
   CHECK(err.reason[0] == '\0');
   CHECK(err.hr == S_OK);

   /* B2 错开 1 字节：按对齐拒绝。 */
   CHECK(d3d12_heap_create_at_check(0x110000001ull, size_256k, align_64k,
                                    as_start, as_size, &err) == 0);
   snprintf(want, sizeof(want),
            "CreateAtVirtualAddress=0x%016llx is not %llu-byte aligned",
            0x110000001ull, (unsigned long long)align_64k);
   CHECK(strcmp(err.field, "CreateAtVirtualAddress") == 0);
   CHECK(err.value == 0x110000001ull);
   CHECK(err.key != NULL && strcmp(err.key, "create at misaligned") == 0);
   CHECK(strcmp(err.reason, want) == 0);
   CHECK(err.hr == E_INVALIDARG);

   /* B3 在地址堆之前（整窗的起点）、B4 末尾越过地址堆、B8 末尾回绕：按地址堆
    * 拒绝。 */
   {
      static const struct {
         uint64_t addr, size;
      } outside[] = {
         { 0x100000000ull, 0ull },
         { 0x1FFFF0000ull, 0ull },
         { 0xFFFFFFFFFFFF0000ull, 0ull },
      };

      for (unsigned i = 0; i < 3; i++) {
         uint64_t size = i == 2 ? size_128k : size_256k;

         CHECK(d3d12_heap_create_at_check(outside[i].addr, size, align_64k,
                                          as_start, as_size, &err) == 0);
         snprintf(want, sizeof(want),
                  "CreateAtVirtualAddress=0x%016llx size 0x%016llx is outside "
                  "the device's GPU address heap 0x%016llx + 0x%016llx",
                  (unsigned long long)outside[i].addr,
                  (unsigned long long)size, (unsigned long long)as_start,
                  (unsigned long long)as_size);
         CHECK(strcmp(err.field, "CreateAtVirtualAddress") == 0);
         CHECK(err.value == outside[i].addr);
         CHECK(err.key != NULL && strcmp(err.key, "create at outside heap") == 0);
         CHECK(strcmp(err.reason, want) == 0);
         CHECK(err.hr == E_INVALIDARG);
      }
   }

   /* B5 地址堆最后的 64 KiB、B9 地址堆的第一个地址：通过。 */
   CHECK(d3d12_heap_create_at_check(0x1FFFF0000ull, size_64k, align_64k,
                                    as_start, as_size, &err) == 1);
   CHECK(d3d12_heap_create_at_check(as_start, size_64k, align_64k, as_start,
                                    as_size, &err) == 1);

   /* B6 4 MiB 的堆放在 64 KiB 对齐、不是 4 MiB 对齐的地址上：按对齐拒绝；
    * B7 放在 4 MiB 对齐的地址上：通过。 */
   CHECK(d3d12_heap_create_at_check(0x110010000ull, size_4m, align_4m, as_start,
                                    as_size, &err) == 0);
   snprintf(want, sizeof(want),
            "CreateAtVirtualAddress=0x%016llx is not %llu-byte aligned",
            0x110010000ull, (unsigned long long)align_4m);
   CHECK(strcmp(err.reason, want) == 0);
   CHECK(d3d12_heap_create_at_check(0x110400000ull, size_4m, align_4m, as_start,
                                    as_size, &err) == 1);

   /* err 为空时只回结论。 */
   CHECK(d3d12_heap_create_at_check(0x1FFFF0000ull, size_256k, align_64k,
                                    as_start, as_size, NULL) == 0);
}

static void
case_memory_pool_and_cpu(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();

   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   round_trip(&desc);
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   round_trip(&desc);
   desc.MemoryPool = 2;
   check_rejected(&desc, "MemoryPool", 2,
                  "is not D3D12DDI_MEMORY_POOL_L0 or L1");
   desc.MemoryPool = 3;
   check_rejected(&desc, "MemoryPool", 3,
                  "is not D3D12DDI_MEMORY_POOL_L0 or L1");
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;

   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   round_trip(&desc);
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   round_trip(&desc);
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   round_trip(&desc);
   desc.CPUPageProperty = 3;
   check_rejected(&desc, "CPUPageProperty", 3,
                  "is not D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, "
                  "WRITE_COMBINE or WRITE_BACK");
}

static void
case_flags(void)
{
   static const UINT64 accepted[] = {
      0,
      D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
      D3D12DDI_HEAP_FLAG_BUFFERS,
      D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,
      D3D12DDI_HEAP_FLAG_0041_DENY_L0_DEMOTION,
      D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE,
      D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_BUFFERS |
         D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES |
         D3D12DDI_HEAP_FLAG_0041_DENY_L0_DEMOTION,
      /* 0115 起的隐含堆位：单独与混合 BUFFERS 都收下。 */
      D3D12DDI_HEAP_FLAG_0115_IMPLICIT,
      D3D12DDI_HEAP_FLAG_0115_IMPLICIT | D3D12DDI_HEAP_FLAG_BUFFERS,
      /* 开发板实测：CPU 不能映射的堆的 Flags。 */
      0x26,
   };
   static const UINT64 unknown[] = { 0x1, 0x100, 0x80000000ull, 0x7F };
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   size_t i;

   for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
      desc.Flags = (D3D12DDI_HEAP_FLAGS)accepted[i];
      round_trip(&desc);
   }
   for (i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++) {
      desc.Flags = (D3D12DDI_HEAP_FLAGS)unknown[i];
      check_rejected(&desc, "Flags", unknown[i], "has unknown bits");
   }
   /* 开发板实测：运行时给 CPU 能映射的堆（上传堆 CPUPageProperty=1、回读堆
    * CPUPageProperty=2）的描述，Flags=0x2e 带 COHERENT_SYSTEMWIDE，Alignment
    * 取 65536 与 4194304，MemoryPool=0，两个节点掩码 1。都建得出。 */
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc.Flags = (D3D12DDI_HEAP_FLAGS)0x2e;
   desc.Alignment = 65536;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   round_trip(&desc);
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   round_trip(&desc);
   desc.ByteSize = 4194304;
   desc.Alignment = 4194304;
   round_trip(&desc);
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   round_trip(&desc);
   CHECK(!sink_contains("heap desc rejected"));
   desc = board_desc();

   desc.Flags = D3D12DDI_HEAP_FLAG_PRIMARY;
   /* PRIMARY 堆是交换链缓冲的堆：分配要带资源一级的表面描述与私有标志，两者来自
    * 可显示计划，而计划要等同一次调用交下的资源描述（模块文档
    * present/displayable/）。没有资源描述时无法创建这份分配：写原因返回
    * E_INVALIDARG，堆不建，核心层与后端都不调，计数不变。 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(!d3d12_heap_is_created((const struct d3d12_heap *)heap_mem));
   CHECK(!d3d12_heap_allocation_pending((const struct d3d12_heap *)heap_mem));
   CHECK(sink_contains("pfnCreateHeapAndResource: invalid argument: "
                       "pResourceDesc=0 (a PRIMARY heap is created without a "
                       "resource description)"));
   CHECK(sink_contains("heap Flags=0x00000010"));
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
   /* 失败之后运行时仍可能拆这个堆：私有内存已清零，拆除不调后端、不写行、
    * 不改变计数。 */
   prepare_records();
   destroy_heap();
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(!sink_contains("pfnDestroyHeapAndResource"));
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

static void
case_node_masks(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();

   desc.CreationNodeMask = 0;
   desc.VisibleNodeMask = 0;
   round_trip(&desc);
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   round_trip(&desc);
   desc.CreationNodeMask = 2;
   check_rejected(&desc, "CreationNodeMask", 2, "is not 0 or 1");
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 2;
   check_rejected(&desc, "VisibleNodeMask", 2, "is not 0 or 1");
}

/* ---- 4. 失败注入 ---------------------------------------------------------- */

static void
case_core_allocate_failure(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   const struct d3d12_fake_rt_allocation *alloc;

   d3d12_device_clear_removed_for_test(&dev_mem);
   prepare();
   d3d12_fake_rt_set_core_alloc_hr(&rt, E_OUTOFMEMORY);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   alloc = d3d12_fake_rt_allocation(&rt, 0);
   CHECK(alloc != NULL && alloc->hr == E_OUTOFMEMORY);
   /* 分配没建成：没有分配可收，也没有导入。 */
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(sink_contains("pfnAllocateCb failed for hResource="));
   CHECK(sink_contains("size=65536 (HRESULT 0x8007000e)"));
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
   CHECK(!d3d12_device_is_removed(&dev_mem));

   /* 核心层分配回移除码：返回值与原因行照旧，设备已移除并记下回调名。 */
   prepare();
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_rt_set_core_alloc_hr(&rt, D3DDDIERR_DEVICEREMOVED);
   sink_reset();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) ==
         D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("pfnAllocateCb failed for hResource="));
   CHECK(sink_contains("size=65536 (HRESULT 0x88760870)"));
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "pfnAllocateCb") == 0);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_device_clear_removed_for_test(&dev_mem);
}

/* 拆堆时核心层释放回移除码：设备已移除并记下 pfnDeallocateCb。 */
static void
case_core_deallocate_failure(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   const struct d3d12_fake_rt_allocation *dealloc;

   /* 导入交回"分配未由 kmod 接管"，拆堆时才走到核心层 pfnDeallocateCb。 */
   prepare();
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_backend_set_import_owned(false);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, DXGI_ERROR_DEVICE_REMOVED);
   sink_reset();
   destroy_heap();
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 2);
   dealloc = d3d12_fake_rt_allocation(&rt,
                                      d3d12_fake_rt_allocation_count(&rt) - 1);
   CHECK(dealloc != NULL && strcmp(dealloc->name, "pfnDeallocateCb") == 0);
   CHECK(dealloc != NULL && dealloc->hr == DXGI_ERROR_DEVICE_REMOVED);
   CHECK(sink_contains("pfnDeallocateCb: releasing hAllocation=0x40000740 "));
   CHECK(sink_contains("failed (HRESULT 0x887a0005)"));
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "pfnDeallocateCb") == 0);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_set_import_owned(true);
   d3d12_device_clear_removed_for_test(&dev_mem);
}

static void
case_import_failure(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   const struct d3d12_fake_rt_allocation *alloc;
   const struct d3d12_fake_rt_allocation *dealloc;
   const struct d3d12_fake_backend_memory_call *import;

   prepare();
   d3d12_fake_backend_fail_memory_import(E_OUTOFMEMORY);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);

   /* 次序：核心层分配 → 后端导入 → 核心层释放。 */
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 2);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   import = d3d12_fake_backend_memory_call(0);
   CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);

   alloc = d3d12_fake_rt_allocation(&rt, 0);
   dealloc = d3d12_fake_rt_allocation(&rt, 1);
   CHECK(alloc != NULL && strcmp(alloc->name, "pfnAllocateCb") == 0);
   CHECK(alloc != NULL && alloc->hr == S_OK);
   CHECK(dealloc != NULL && strcmp(dealloc->name, "pfnDeallocateCb") == 0);
   /* 核心层分配与释放次数相等：按建分配时的运行时堆资源句柄收回，只给资源句柄、
    * 句柄表为空（两项都给时运行时返回 E_INVALIDARG）。 */
   CHECK(dealloc->hr == S_OK);
   CHECK(dealloc->reject_reason == NULL);
   CHECK(dealloc->resource == (HANDLE)TEST_RT_RESOURCE);
   CHECK(dealloc->num_allocations == 0);
   CHECK(dealloc->allocation == 0);
   CHECK(sink_contains("importing hAllocation=0x40000740 hResource="));
   CHECK(sink_contains("size=65536 alignment=65536 failed (HRESULT "
                       "0x8007000e, memory is NULL)"));

   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
   /* 失败路径上没有放内存对象。 */
   CHECK(!sink_contains("memory:free"));
}

/* ---- 4b. 假运行时照内核驱动核对每条分配的私有数据 --------------------------- */

/* 直接调假运行时的核心层 pfnAllocateCb 一次，回它的返回值；记录取最后一条。 */
static HRESULT
call_core_allocate(D3D12DDICB_ALLOCATE_0022 *allocate,
                   const struct d3d12_fake_rt_allocation **rec)
{
   D3D12DDI_HRTDEVICE hRTDevice;
   HRESULT hr;

   memset(&hRTDevice, 0, sizeof(hRTDevice));
   hRTDevice.handle = &rt;
   d3d12_fake_rt_reset_records(&rt);
   hr = rt.um_cbs.pfnAllocateCb(hRTDevice, allocate);
   *rec = d3d12_fake_rt_allocation(&rt, 0);
   return hr;
}

/* 一份合格的 RKG_ALLOC_PRIV2：64 KiB 的堆，取自纯函数头的填法。 */
static RKG_ALLOC_PRIV2
board_priv(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   RKG_ALLOC_PRIV2 priv;

   memset(&priv, 0, sizeof(priv));
   d3d12_heap_alloc_priv2(&desc, &priv);
   return priv;
}

/* 每条分配的私有数据取 priv 的前 size 字节，核对假运行时拒绝与原因。 */
static void
check_priv_rejected(const RKG_ALLOC_PRIV2 *priv, UINT size, const char *reason)
{
   D3D12DDI_ALLOCATION_INFO_0022 info;
   D3D12DDICB_ALLOCATE_0022 allocate;
   const struct d3d12_fake_rt_allocation *rec = NULL;
   RKG_ALLOC_PRIV2 copy = *priv;

   memset(&info, 0, sizeof(info));
   info.pPrivateDriverData = &copy;
   info.PrivateDriverDataSize = size;
   memset(&allocate, 0, sizeof(allocate));
   allocate.NumAllocations = 1;
   allocate.pAllocationInfo = &info;

   CHECK(call_core_allocate(&allocate, &rec) == E_INVALIDARG);
   CHECK(rec != NULL && rec->hr == E_INVALIDARG);
   CHECK(rec != NULL && rec->reject_reason != NULL &&
         strcmp(rec->reject_reason, reason) == 0);
   CHECK(rec != NULL && rec->reject_index == 0);
   CHECK(info.hAllocation == 0);
   CHECK(allocate.hKMResource == 0);
}

static void
case_fake_rt_alloc_private_data(void)
{
   D3D12DDI_ALLOCATION_INFO_0022 info;
   D3D12DDI_ALLOCATION_INFO_0022 two[2];
   D3D12DDICB_ALLOCATE_0022 allocate;
   const struct d3d12_fake_rt_allocation *rec = NULL;
   RKG_ALLOC_PRIV2 priv = board_priv();
   RKG_ALLOC_PRIV2 bad;

   prepare();

   /* 开发板实测：RKG_ALLOC_PRIV2 放在资源一级（48 字节），每条分配的私有数据
    * 为空（指针为空、0 字节），hResource 为空，1 条分配。内核驱动返回
    * "no RKG_ALLOC_PRIV private data (private data 0000000000000000, 0 bytes)"，
    * 运行时把 0x80070057 交给驱动。 */
   memset(&info, 0, sizeof(info));
   memset(&allocate, 0, sizeof(allocate));
   allocate.pPrivateDriverData = &priv;
   allocate.PrivateDriverDataSize = (UINT)sizeof(priv);
   allocate.hResource = NULL;
   allocate.NumAllocations = 1;
   allocate.pAllocationInfo = &info;
   CHECK(call_core_allocate(&allocate, &rec) == E_INVALIDARG);
   CHECK(rec != NULL && rec->private_size == 48);
   CHECK(rec != NULL && rec->info_private_size == 0);
   CHECK(rec != NULL && rec->reject_reason != NULL &&
         strcmp(rec->reject_reason, "no RKG_ALLOC_PRIV private data") == 0);
   CHECK(info.hAllocation == 0);
   CHECK(allocate.hKMResource == 0);

   /* 同一份私有数据挪到每条分配里：收下并交回句柄。 */
   info.pPrivateDriverData = &priv;
   info.PrivateDriverDataSize = (UINT)sizeof(priv);
   allocate.pPrivateDriverData = NULL;
   allocate.PrivateDriverDataSize = 0;
   CHECK(call_core_allocate(&allocate, &rec) == S_OK);
   CHECK(rec != NULL && rec->reject_reason == NULL);
   CHECK(rec != NULL && rec->info_private_size == 48);
   CHECK(rec != NULL && rec->info_size == 65536);
   CHECK(info.hAllocation == (D3DKMT_HANDLE)TEST_HALLOCATION);

   /* 内核驱动其余的规则各输入一次，次序与原因同 RkgAllocParsePriv。 */
   check_priv_rejected(&priv, (UINT)sizeof(RKG_ALLOC_PRIV) - 1,
                       "no RKG_ALLOC_PRIV private data");
   bad = priv;
   bad.Base.Magic = 0;
   check_priv_rejected(&bad, (UINT)sizeof(bad), "bad magic");
   bad = priv;
   bad.Base.Version = RKG_ALLOC_PRIV_VERSION;
   check_priv_rejected(&bad, (UINT)sizeof(bad),
                       "version 1 carries no size (use RKG_ALLOC_PRIV2, shared "
                       "header section 13)");
   bad = priv;
   bad.Base.Version = 3;
   check_priv_rejected(&bad, (UINT)sizeof(bad),
                       "unknown version or short version-2 data");
   check_priv_rejected(&priv, (UINT)sizeof(RKG_ALLOC_PRIV2) - 1,
                       "unknown version or short version-2 data");
   bad = priv;
   bad.Size = 0;
   check_priv_rejected(&bad, (UINT)sizeof(bad), "size 0 or too large");
   bad = priv;
   bad.Size = ~(uint64_t)0 - 4094;
   check_priv_rejected(&bad, (UINT)sizeof(bad), "size 0 or too large");
   bad = priv;
   bad.Alignment = 2048;
   check_priv_rejected(&bad, (UINT)sizeof(bad),
                       "alignment not 0 or a power of two >= 4 KiB");
   bad = priv;
   bad.Alignment = 4096 + 8192;
   check_priv_rejected(&bad, (UINT)sizeof(bad),
                       "alignment not 0 or a power of two >= 4 KiB");
   bad = priv;
   bad.Reserved = 1;
   check_priv_rejected(&bad, (UINT)sizeof(bad), "reserved field not 0");

   /* Alignment 取 4 KiB 与 64 KiB 都收：0 之外合格的取值。 */
   bad = priv;
   bad.Alignment = 4096;
   info.pPrivateDriverData = &bad;
   CHECK(call_core_allocate(&allocate, &rec) == S_OK);
   bad.Alignment = 65536;
   CHECK(call_core_allocate(&allocate, &rec) == S_OK);

   /* 分配信息数组为空而条数不为 0：拒绝。 */
   memset(&allocate, 0, sizeof(allocate));
   allocate.NumAllocations = 1;
   allocate.pAllocationInfo = NULL;
   CHECK(call_core_allocate(&allocate, &rec) == E_INVALIDARG);
   CHECK(rec != NULL && rec->reject_reason != NULL &&
         strcmp(rec->reject_reason,
                "NumAllocations is not 0 but pAllocationInfo is NULL") == 0);

   /* 两条分配里第 1 条不合格：整次拒绝，写出是第 1 条，两条都不交回句柄。 */
   memset(two, 0, sizeof(two));
   two[0].pPrivateDriverData = &priv;
   two[0].PrivateDriverDataSize = (UINT)sizeof(priv);
   memset(&allocate, 0, sizeof(allocate));
   allocate.NumAllocations = 2;
   allocate.pAllocationInfo = two;
   CHECK(call_core_allocate(&allocate, &rec) == E_INVALIDARG);
   CHECK(rec != NULL && rec->reject_index == 1);
   CHECK(two[0].hAllocation == 0 && two[1].hAllocation == 0);

   /* 预设的失败值优先于核对：不合格的参数也原样回预设值，不记拒绝原因。 */
   d3d12_fake_rt_set_core_alloc_hr(&rt, E_OUTOFMEMORY);
   CHECK(call_core_allocate(&allocate, &rec) == E_OUTOFMEMORY);
   CHECK(rec != NULL && rec->reject_reason == NULL);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_reset_records(&rt);
}

/* ---- 5. 空句柄与没有建出的堆 ---------------------------------------------- */

static void
case_invalid_destroy(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HDEVICE hDevice = make_device();

   /* 两个句柄都为空：没有对象可拆，不碰后端。 */
   prepare();
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   core_table.pfnDestroyHeapAndResource(hDevice, hHeap, hResource);
   CHECK(d3d12_fake_backend_step_count() == 0);

   /* 私有内存是零值：没有建出的堆，什么也不做。 */
   hHeap.pDrvPrivate = heap_mem;
   prepare();
   core_table.pfnDestroyHeapAndResource(hDevice, hHeap, hResource);
   CHECK(d3d12_fake_backend_step_count() == 0);
}

/* ---- 6. 两个描述都为空 ---------------------------------------------------- */

static void
case_resource_and_placement(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;

   /* 堆描述与资源描述都为空：没有东西可建，写出原因。 */
   prepare();
   CHECK(core_table.pfnCreateHeapAndResource(hDevice, NULL, hHeap, hRTHeap,
                                             NULL, NULL, session,
                                             hResource) == E_INVALIDARG);
   CHECK(sink_contains("heap desc is NULL and resource desc is NULL"));
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
}

/* ---- 6b. 0115 起的隐含堆位：提交资源不当放置资源的基资源 -------------------- */

/* 提交资源与"应用建 ID3D12Heap 时连带的、覆盖整个堆的缓冲"都是堆描述与资源
 * 描述都给。DDI 0115 起运行时给前者的堆描述带 D3D12DDI_HEAP_FLAG_0115_IMPLICIT，
 * 驱动的放置基资源判定据此区分：提交缓冲的堆是运行时替应用建的隐含堆，不归
 * 应用，不能当放置资源的基资源（按原因拒绝）；不带这一位的照旧当覆盖缓冲收下。 */

/* 堆描述与资源描述一起给：堆与资源同时建出，资源建在堆的偏移 0 上。 */
static HRESULT
create_together(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc,
                void *resource_private)
{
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
   hResource.pDrvPrivate = resource_private;

   return core_table.pfnCreateHeapAndResource(make_device(), heap_desc, hHeap,
                                              hRTHeap, resource_desc, NULL,
                                              session, hResource);
}

/* 放置缓冲：三个与堆有关的入参都为空，堆只由基资源指明（偏移 0、4 KiB）。 */
static HRESULT
create_placed_on(void *base, void *resource_private)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = 4096;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate = base;
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_private;

   return core_table.pfnCreateHeapAndResource(make_device(), NULL, hHeap,
                                              hRTHeap, &desc, NULL, session,
                                              hResource);
}

static void
case_implicit_heap(void)
{
   static uint64_t committed_mem[96];
   static uint64_t placed_mem[96];
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HDEVICE hDevice = make_device();

   CHECK(sizeof(committed_mem) >= d3d12_resource_private_size());
   CHECK(sizeof(placed_mem) >= d3d12_resource_private_size());

   /* 提交资源：堆描述的 Flags 是 BUFFERS 与 0x80（IMPLICIT），资源描述是同宽
    * 缓冲。两份描述一起给，堆与资源同时建出；堆记下的描述带这一位。 */
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_BUFFERS |
                                           D3D12DDI_HEAP_FLAG_0115_IMPLICIT);
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = heap_desc.ByteSize;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;

   prepare();
   memset(committed_mem, 0, sizeof(committed_mem));
   CHECK(create_together(&heap_desc, &desc, committed_mem) == S_OK);
   CHECK(d3d12_heap_is_created((const struct d3d12_heap *)heap_mem));
   CHECK(d3d12_resource_is_created((const struct d3d12_resource *)committed_mem));
   {
      const D3D12DDIARG_CREATEHEAP_0001 *recorded =
         d3d12_heap_desc((const struct d3d12_heap *)heap_mem);

      CHECK(recorded != NULL);
      if (recorded != NULL) {
         CHECK(recorded->Flags == heap_desc.Flags);
         CHECK(d3d12_heap_desc_implicit(recorded));
      }
   }

   /* 用这个提交缓冲当放置的基资源：它的堆是隐含堆，按原因拒绝；堆不建、分配
    * 计数不变。 */
   memset(placed_mem, 0, sizeof(placed_mem));
   sink_reset();
   CHECK(create_placed_on(committed_mem, placed_mem) == E_INVALIDARG);
   CHECK(sink_contains("the base resource is a committed resource (its heap has "
                       "D3D12DDI_HEAP_FLAG_0115_IMPLICIT), the base resource "
                       "must be the buffer created with an explicit heap"));
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   CHECK(!d3d12_resource_is_created((const struct d3d12_resource *)placed_mem));

   /* 拆掉提交资源与它的隐含堆。 */
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = committed_mem;
   core_table.pfnDestroyHeapAndResource(hDevice, hHeap, hResource);

   /* 不带 0x80 的堆描述：应用建的堆与覆盖整个堆的缓冲，基资源是那块缓冲，
    * 放置照旧收下。 */
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   prepare();
   memset(committed_mem, 0, sizeof(committed_mem));
   CHECK(create_together(&heap_desc, &desc, committed_mem) == S_OK);
   {
      const D3D12DDIARG_CREATEHEAP_0001 *recorded =
         d3d12_heap_desc((const struct d3d12_heap *)heap_mem);

      CHECK(recorded != NULL);
      CHECK(!d3d12_heap_desc_implicit(recorded));
   }
   memset(placed_mem, 0, sizeof(placed_mem));
   CHECK(create_placed_on(committed_mem, placed_mem) == S_OK);
   CHECK(!sink_contains("is a committed resource"));
   CHECK(d3d12_resource_is_created((const struct d3d12_resource *)placed_mem));
   /* 放置宽度 4096 按 64 KiB 取整成 65536；地址是堆的地址加偏移 0。 */
   CHECK(d3d12_resource_size((const struct d3d12_resource *)placed_mem) ==
         65536);
   CHECK(d3d12_resource_offset((const struct d3d12_resource *)placed_mem) == 0);
   CHECK(d3d12_resource_address((const struct d3d12_resource *)placed_mem) ==
         d3d12_heap_address((const struct d3d12_heap *)heap_mem));

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = committed_mem;
   core_table.pfnDestroyHeapAndResource(hDevice, hHeap, hResource);
}

/* ---- 6c. 按给定 GPU 地址建堆（重建，能力 1087 报 TIER_1） ------------------ */

/* 与堆一起交下的缓冲描述：应用建 ID3D12Heap 时运行时连带交下一块同宽的缓冲，
 * 重建时地址经它的 CreateAtVirtualAddress 交下。 */
static D3D12DDIARG_CREATERESOURCE_0109
create_at_buffer_desc(uint64_t width, uint64_t address)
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
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.CreateAtVirtualAddress = address;
   return desc;
}

/* 拆掉一起建出的堆与缓冲：两个句柄都给。 */
static void
destroy_together(void *resource_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = resource_private;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 用例取 3b 的九例：开发板实测的堆 262144 字节、对齐 65536，地址取
 * 0x110000000（落在地址堆里、64 KiB 对齐）与两个不在的取值。 */
static void
case_create_at(void)
{
   static uint64_t res_mem[96];
   const struct d3d12_heap *heap = (const struct d3d12_heap *)heap_mem;
   const struct d3d12_resource *res = (const struct d3d12_resource *)res_mem;
   const struct d3d12_fake_backend_memory_call *at;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_device_live_counts live;

   CHECK(sizeof(res_mem) >= d3d12_resource_private_size());
   heap_desc.ByteSize = 262144;
   heap_desc.Alignment = D3D12_HEAP_ALIGNMENT_64K;

   /* 建在 0x110000000 上：假后端的 memory_import_at 收到这个地址并原样交回，
    * memory_import 一次也不调；堆与覆盖它的缓冲的地址都是它。 */
   desc = create_at_buffer_desc(heap_desc.ByteSize, 0x110000000ull);
   prepare();
   memset(res_mem, 0, sizeof(res_mem));
   CHECK(create_together(&heap_desc, &desc, res_mem) == S_OK);
   CHECK(d3d12_heap_is_created(heap));
   CHECK(d3d12_heap_address(heap) == 0x110000000ull);
   CHECK(d3d12_heap_byte_size(heap) == 262144);
   CHECK(d3d12_resource_is_created(res));
   CHECK(d3d12_resource_address(res) == 0x110000000ull);
   at = last_memory_call("memory:import_at");
   CHECK(at != NULL && at->address == 0x110000000ull);
   CHECK(at != NULL && at->size == 262144);
   CHECK(at != NULL && at->alignment == D3D12_HEAP_ALIGNMENT_64K);
   CHECK(last_memory_call("memory:import") == NULL);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations + 1);

   prepare_records();
   destroy_together(res_mem);
   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);

   /* 错开 1 字节：按对齐拒绝，建分配之前（pfnAllocateCb 0 次）。 */
   desc = create_at_buffer_desc(heap_desc.ByteSize, 0x110000001ull);
   prepare();
   CHECK(create_together(&heap_desc, &desc, NULL) == E_INVALIDARG);
   CHECK(sink_contains("CreateAtVirtualAddress=0x0000000110000001 is not "
                       "65536-byte aligned"));
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(!d3d12_heap_is_created(heap));
   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);

   /* 整窗的起点（在地址堆之前）：按地址堆拒绝，原因行写出地址堆区间。 */
   desc = create_at_buffer_desc(heap_desc.ByteSize, 0x100000000ull);
   prepare();
   CHECK(create_together(&heap_desc, &desc, NULL) == E_INVALIDARG);
   CHECK(sink_contains("is outside the device's GPU address heap "
                       "0x0000000102000000 + 0x00000000fe000000"));
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(!d3d12_heap_is_created(heap));

   /* 后端的按给定地址导入失败（地址已被占用）：分配已建出，按导入失败的收尾
    * 拆掉（核心层分配与释放成对，分配计数回到原值）。 */
   desc = create_at_buffer_desc(heap_desc.ByteSize, 0x110000000ull);
   prepare();
   d3d12_fake_backend_fail_memory_import_at(E_INVALIDARG);
   CHECK(create_together(&heap_desc, &desc, NULL) == E_INVALIDARG);
   d3d12_fake_backend_fail_memory_import_at(S_OK);
   CHECK(sink_contains("at CreateAtVirtualAddress=0x0000000110000000"));
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 2);
   {
      const struct d3d12_fake_rt_allocation *alloc =
         d3d12_fake_rt_allocation(&rt, 0);
      const struct d3d12_fake_rt_allocation *dealloc =
         d3d12_fake_rt_allocation(&rt, 1);

      CHECK(alloc != NULL && strcmp(alloc->name, "pfnAllocateCb") == 0);
      CHECK(alloc != NULL && alloc->hr == S_OK);
      CHECK(dealloc != NULL && strcmp(dealloc->name, "pfnDeallocateCb") == 0);
      /* 按建分配时的运行时堆资源句柄收回：只给资源句柄，句柄表为空。 */
      CHECK(alloc != NULL && dealloc != NULL && alloc->resource != NULL &&
            dealloc->resource == alloc->resource);
      CHECK(dealloc != NULL && dealloc->hr == S_OK &&
            dealloc->num_allocations == 0);
   }
   CHECK(!d3d12_heap_is_created(heap));
   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);

   /* 地址为 0：与加入重建之前相同，memory_import 调一次，memory_import_at 不调。 */
   desc = create_at_buffer_desc(heap_desc.ByteSize, 0);
   prepare();
   memset(res_mem, 0, sizeof(res_mem));
   CHECK(create_together(&heap_desc, &desc, res_mem) == S_OK);
   CHECK(d3d12_heap_address(heap) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(d3d12_resource_address(res) == (UINT64)TEST_GPU_ADDRESS);
   CHECK(last_memory_call("memory:import") != NULL);
   CHECK(last_memory_call("memory:import_at") == NULL);
   prepare_records();
   destroy_together(res_mem);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
}

/* ---- 7. 映射与解除映射 ---------------------------------------------------- */

static void
case_map_arguments(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HDEVICE null_device;
   void *ptr = (void *)0x1;

   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);

   /* 私有内存为空：不映射，也不调后端。 */
   memset(&hHeap, 0, sizeof(hHeap));
   CHECK(core_table.pfnMapHeap(make_device(), hHeap, &ptr) == E_INVALIDARG);
   CHECK(sink_contains("pfnMapHeap: invalid argument: hHeap.pDrvPrivate is "
                       "NULL"));
   CHECK(d3d12_fake_backend_memory_call_count() == 2);

   /* 输出指针为空。 */
   hHeap.pDrvPrivate = heap_mem;
   CHECK(core_table.pfnMapHeap(make_device(), hHeap, NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnMapHeap: invalid argument: ppData is NULL"));

   /* 设备为空。 */
   memset(&null_device, 0, sizeof(null_device));
   CHECK(core_table.pfnMapHeap(null_device, hHeap, &ptr) == E_INVALIDARG);
   CHECK(sink_contains("pfnMapHeap: invalid argument: hDevice is NULL"));
   CHECK(d3d12_fake_backend_memory_call_count() == 2);

   /* 解除映射的两个空参数只写一行，不动作。 */
   core_table.pfnUnmapHeap(null_device, hHeap);
   CHECK(sink_contains("pfnUnmapHeap: invalid argument: hDevice is NULL"));
   memset(&hHeap, 0, sizeof(hHeap));
   core_table.pfnUnmapHeap(make_device(), hHeap);
   CHECK(sink_contains("pfnUnmapHeap: invalid argument: hHeap.pDrvPrivate is "
                       "NULL"));
   CHECK(d3d12_fake_backend_memory_call_count() == 2);

   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* 拆掉之后再映射：堆对象已清零，写原因并返回 E_INVALIDARG。 */
   prepare_records();
   ptr = NULL;
   CHECK(map_heap(&ptr) == E_INVALIDARG);
   CHECK(sink_contains("has not been created"));
   CHECK(d3d12_fake_backend_step_count() == 0);
}

static void
case_map_and_unmap(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   const struct d3d12_fake_backend_memory_call *map_call;
   const struct d3d12_fake_backend_memory_call *unmap_call;
   void *first = NULL;
   void *second = NULL;

   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);

   /* 第一次映射调后端，交回一个非空指针。前两项是导入与建 VkBuffer。 */
   CHECK(map_heap(&first) == S_OK);
   CHECK(first != NULL);
   CHECK(d3d12_fake_backend_memory_call_count() == 3);
   map_call = d3d12_fake_backend_memory_call(2);
   CHECK(map_call != NULL && strcmp(map_call->name, "memory:map") == 0);

   /* 同一个堆再映射一次：计数加一，交回同一个指针，不再调后端。 */
   CHECK(map_heap(&second) == S_OK);
   CHECK(second == first);
   CHECK(d3d12_fake_backend_memory_call_count() == 3);

   /* 解除一次只减计数：计数不为 0 时不解除映射。 */
   unmap_heap();
   CHECK(d3d12_fake_backend_memory_call_count() == 3);
   CHECK(!sink_contains("is not mapped"));

   /* 计数归 0 才调后端解除映射，解除的是同一个内存对象。 */
   unmap_heap();
   CHECK(d3d12_fake_backend_memory_call_count() == 4);
   unmap_call = d3d12_fake_backend_memory_call(3);
   CHECK(unmap_call != NULL && strcmp(unmap_call->name, "memory:unmap") == 0);
   CHECK(map_call != NULL && unmap_call->memory == map_call->memory);

   /* 已经解除之后再来一次：写一行、不动作。 */
   unmap_heap();
   CHECK(d3d12_fake_backend_memory_call_count() == 4);
   CHECK(sink_count("is not mapped (map count 0)") == 1);

   prepare_records();
   destroy_heap();
   check_destroy_steps(true);
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

static void
case_unmap_not_mapped(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();

   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(d3d12_fake_backend_memory_call_count() == 2);

   /* 从没映射过的堆解除映射：写一行，不调后端；第二次只计数。 */
   unmap_heap();
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   CHECK(sink_count("is not mapped (map count 0)") == 1);
   unmap_heap();
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   CHECK(sink_count("is not mapped (map count 0)") == 1);

   prepare_records();
   destroy_heap();
   check_destroy_steps(true);
}

static void
case_map_not_available(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   void *ptr = NULL;

   /* 开发板上建设备时的默认堆：L1、CPU 不可见、用途位为 BUFFERS。 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(map_heap(&ptr) == E_INVALIDARG);
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   CHECK(sink_contains("CPUPageProperty=0 "
                       "(D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE), the heap "
                       "is not CPU visible, return E_INVALIDARG (0x80070057)"));

   prepare_records();
   destroy_heap();
   check_destroy_steps(true);
}

static void
case_write_back_explanation(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   void *ptr = NULL;

   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;

   /* 同一个写回堆反复映射、两次映射两个写回堆：说明行只在第一次出现。 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(map_heap(&ptr) == S_OK);
   unmap_heap();
   CHECK(map_heap(&ptr) == S_OK);
   CHECK(map_heap(&ptr) == S_OK);
   unmap_heap();
   unmap_heap();
   CHECK(sink_count("is mapped write-combined") == 1);
   CHECK(sink_contains("CPU writes are correct and CPU reads are slow"));

   destroy_heap();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(map_heap(&ptr) == S_OK);
   CHECK(sink_count("is mapped write-combined") == 1);
   unmap_heap();
   destroy_heap();

   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

/* ---- 7b. 写监视堆在 DDI 上的参数 ----------------------------------------- */

/* 写监视堆在 DDI 上看到的参数。运行时的 ALLOW_WRITE_WATCH（0x200）与
 * ALLOW_ONLY_BUFFERS（0xc0）在 DDI 上换成 0x2e（BUFFERS、NON_RT_DS_TEXTURES、
 * RT_DS_TEXTURES、COHERENT_SYSTEMWIDE），DDI 的堆标志里没有写监视位。开发板
 * 实测（11_0）：upload、readback、custom_wc、custom_wb 四种堆建成，GetWriteWatch
 * 报出写入的三页；upload 与 readback 两种的建堆行是 ByteSize=65536、
 * Alignment=65536、MemoryPool=0、CPUPageProperty=1 或 2、Flags=0x2e。
 *
 * 本用例按这组原文建堆：写监视堆与普通 CPU 可见堆的判据相同（两级私有数据、
 * VkBuffer、内存对象属性与建成行逐项相同）；DDI 描述里没有写监视位，取掉它再
 * 输入一次得到同一结果；运行时若把 0x200 直传给驱动，驱动按未知位拒绝并写出
 * 字段与取值。CPUPageProperty=NOT_AVAILABLE 与 MemoryPool=L1 各输入一次：两者是
 * DDI 的合法取值，建堆收下，映射按 CPU 不可见拒绝并写出对象与字段取值（运行时
 * 在调用驱动之前就拒绝默认堆上的写监视，日志里没有该堆的入口行）。 */
static void
case_write_watch_heaps(void)
{
   D3D12DDIARG_CREATEHEAP_0001 upload_desc = board_desc();
   D3D12DDIARG_CREATEHEAP_0001 readback_desc;
   D3D12DDIARG_CREATEHEAP_0001 plain_desc;
   RKG_ALLOC_PRIV2 upload_priv;
   RKG_ALLOC_PRIV2 readback_priv;
   RKG_ALLOC_PRIV2 plain_priv;
   void *ptr = NULL;

   /* 开发板实测的写监视上传堆描述（DDI 值）。 */
   upload_desc.ByteSize = 65536;
   upload_desc.Alignment = 65536;
   upload_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   upload_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   upload_desc.Flags = (D3D12DDI_HEAP_FLAGS)0x2e;
   upload_desc.CreationNodeMask = 1;
   upload_desc.VisibleNodeMask = 1;
   readback_desc = upload_desc;
   readback_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   /* 没有写监视位、其余参数与普通上传堆相同的描述。 */
   plain_desc = upload_desc;

   /* 两者走同一组纯函数：分配私有数据、取整后的大小、GPU 地址对齐、CPU 能否
    * 映射与内存对象属性逐项相同。 */
   memset(&upload_priv, 0, sizeof(upload_priv));
   memset(&readback_priv, 0, sizeof(readback_priv));
   memset(&plain_priv, 0, sizeof(plain_priv));
   d3d12_heap_alloc_priv2(&upload_desc, &upload_priv);
   d3d12_heap_alloc_priv2(&readback_desc, &readback_priv);
   d3d12_heap_alloc_priv2(&plain_desc, &plain_priv);
   CHECK(memcmp(&upload_priv, &plain_priv, sizeof(upload_priv)) == 0);
   CHECK(memcmp(&readback_priv, &upload_priv, sizeof(readback_priv)) == 0);
   CHECK(upload_priv.Size == 65536u);
   CHECK(upload_priv.Alignment == 0u);
   /* CPU 可映射的堆不带 NO_CPU_VISIBLE。 */
   CHECK(upload_priv.Base.Flags == 0u);
   CHECK(d3d12_heap_size_rounded(upload_desc.ByteSize) == 65536u);
   CHECK(d3d12_heap_gpu_va_alignment(&upload_desc) == 65536u);
   CHECK(d3d12_heap_cpu_visible(&upload_desc));
   CHECK(d3d12_heap_cpu_visible(&readback_desc));
   CHECK(d3d12_heap_vk_memory_properties(&upload_desc) ==
         (D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL |
          D3D12_HEAP_VK_MEMORY_HOST_VISIBLE |
          D3D12_HEAP_VK_MEMORY_HOST_COHERENT));
   CHECK(d3d12_heap_vk_memory_properties(&readback_desc) ==
         d3d12_heap_vk_memory_properties(&upload_desc));

   /* 写监视上传堆照原样建出：建成行写出池、CPU 页属性与标志；映射成功。 */
   prepare();
   CHECK(create_heap(&upload_desc, (void *)TEST_RT_RESOURCE) == S_OK);
   check_created(&upload_desc, 65536);
   CHECK(sink_contains("MemoryPool=0, CPUPageProperty=1, Flags=0x0000002e"));
   CHECK(map_heap(&ptr) == S_OK && ptr != NULL);
   unmap_heap();
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* 写监视回读堆。 */
   prepare();
   CHECK(create_heap(&readback_desc, (void *)TEST_RT_RESOURCE) == S_OK);
   check_created(&readback_desc, 65536);
   CHECK(sink_contains("MemoryPool=0, CPUPageProperty=2, Flags=0x0000002e"));
   CHECK(map_heap(&ptr) == S_OK && ptr != NULL);
   unmap_heap();
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* 没有写监视位、参数与普通 CPU 可见堆相同的一份：同一结果。 */
   prepare();
   CHECK(create_heap(&plain_desc, (void *)TEST_RT_RESOURCE) == S_OK);
   check_created(&plain_desc, 65536);
   CHECK(sink_contains("MemoryPool=0, CPUPageProperty=1, Flags=0x0000002e"));
   CHECK(!sink_contains("heap desc rejected"));
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* DDI 标志里没有写监视位：0x200 单独出现或与 0x2e 混合都按未知位拒绝，
    * 拒绝行写出对象、字段与取值。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 ww_bit = upload_desc;

      ww_bit.Flags = (D3D12DDI_HEAP_FLAGS)0x200;
      check_rejected(&ww_bit, "Flags", 0x200, "has unknown bits");
      ww_bit.Flags = (D3D12DDI_HEAP_FLAGS)0x22e;
      check_rejected(&ww_bit, "Flags", 0x22e, "has unknown bits");
   }

   /* CPUPageProperty=NOT_AVAILABLE（0）：堆描述合法，建堆收下，映射拒绝。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 no_cpu = upload_desc;

      no_cpu.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
      no_cpu.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
      prepare();
      CHECK(create_heap(&no_cpu, (void *)TEST_RT_RESOURCE) == S_OK);
      check_created(&no_cpu, 65536);
      CHECK(sink_contains("MemoryPool=0, CPUPageProperty=0, Flags=0x0000002e"));
      CHECK(map_heap(&ptr) == E_INVALIDARG);
      CHECK(sink_contains("pfnMapHeap: heap "));
      CHECK(sink_contains("hAllocation=0x40000740 CPUPageProperty=0 "
                          "(D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE), the "
                          "heap is not CPU visible, return E_INVALIDARG "
                          "(0x80070057)"));
      prepare_records();
      destroy_heap();
      check_destroy_steps(true);
   }

   /* MemoryPool=L1（1）：同样是合法的 DDI 取值。这个平台上默认堆的描述是
    * L0 + NOT_AVAILABLE + 0x26（开发板实测），L1 只在驱动自己或运行时给出的
    * 描述里出现；堆仍然建出，映射仍按 CPU 页属性拒绝，拒绝行写出对象与字段
    * 取值。L1 本身不要求驱动多做什么（同一个池在 case_memory_pool_and_cpu 里
    * 已按 CPU 可见的堆建出过）。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 l1 = upload_desc;

      l1.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
      l1.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
      prepare();
      CHECK(create_heap(&l1, (void *)TEST_RT_RESOURCE) == S_OK);
      check_created(&l1, 65536);
      CHECK(sink_contains("MemoryPool=1, CPUPageProperty=0, Flags=0x0000002e"));
      CHECK(map_heap(&ptr) == E_INVALIDARG);
      CHECK(sink_contains("hAllocation=0x40000740 CPUPageProperty=0 "
                          "(D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE), the "
                          "heap is not CPU visible, return E_INVALIDARG "
                          "(0x80070057)"));
      prepare_records();
      destroy_heap();
      check_destroy_steps(true);
   }

   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
}

/* ---- 8. 放缓冲的堆 ------------------------------------------------------- */

static void
case_buffer_heap(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   const struct d3d12_heap *heap = (const struct d3d12_heap *)heap_mem;
   struct d3d12_device_backend wide_backend;
   void *buffer;

   _Static_assert(D3D12_HEAP_MAX_BUFFER_SIZE == 0xFFFFFFFFull,
                  "the VkBuffer limit is PANVK_MAX_BUFFER_SIZE (UINT32_MAX)");
   CHECK(d3d12_heap_buffer_size_fits(0xFFFF0000ull));
   CHECK(d3d12_heap_buffer_size_fits(0xFFFFFFFFull));
   CHECK(!d3d12_heap_buffer_size_fits(0x100000000ull));

   /* 地址查找表里的一条就是整个堆：首地址与末 4 字节都查到堆的 VkBuffer。 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 1);
   {
      uint64_t offset = 0;
      uint64_t size = 0;

      buffer = NULL;
      CHECK(d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS + 65532,
                                &buffer, &offset, &size));
      CHECK(buffer == d3d12_heap_backend_buffer(heap));
      CHECK(offset == 65532 && size == 65536);
      CHECK(!d3d12_va_map_lookup(&dev_mem.va_map, TEST_GPU_ADDRESS + 65536,
                                 &buffer, &offset, &size));
   }
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* 只放纹理的堆：不建 VkBuffer、不登记。 */
   desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   CHECK(d3d12_heap_backend_buffer(heap) == NULL);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   prepare_records();
   destroy_heap();
   check_destroy_steps(false);

   /* PRIMARY 堆即使带 BUFFERS 也不在建堆入口建（分配留给资源入口）；只建堆、
    * 没有资源描述时被拒绝，VkBuffer 与内存对象都不建。 */
   desc.Flags = (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_PRIMARY |
                                      D3D12DDI_HEAP_FLAG_BUFFERS);
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_INVALIDARG);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(d3d12_heap_backend_buffer(heap) == NULL);
   prepare_records();
   destroy_heap();
   desc = board_desc();

   /* 0xFFFF0000 字节：不超过单个 VkBuffer 的上限，建得出。开发板实测的地址堆
    * 长 0xFE000000 放不下它，这里换一张不回答地址堆区间的后端表（读不到区间时
    * 容纳判定跳过），只看 VkBuffer 的上限。 */
   wide_backend = *d3d12_fake_backend_table();
   wide_backend.address_range = NULL;
   dev_mem.backend = &wide_backend;
   desc.ByteSize = 0xFFFF0000ull;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   {
      const struct d3d12_fake_backend_memory_call *rec =
         d3d12_fake_backend_memory_call(1);

      CHECK(rec != NULL && strcmp(rec->name, "buffer:create") == 0);
      CHECK(rec != NULL && rec->size == 0xFFFF0000ull);
   }
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* 4 GiB 的缓冲堆（运行时直接按 ByteSize 建堆；缓冲的 Width 上限 0xFFFF0000
    * 已使提交缓冲不会要这么大的堆）：超过单个 VkBuffer 的上限，返回 E_OUTOFMEMORY
    * 并写出取值；刚建的分配随之放掉，计数不变。 */
   desc.ByteSize = 0x100000000ull;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(sink_contains("the buffer heap is larger than a single VkBuffer"));
   CHECK(sink_contains("ByteSize=4294967296 allocates 4294967296 bytes, "
                       "Flags=0x00000004 has D3D12DDI_HEAP_FLAG_BUFFERS, the "
                       "VkBuffer limit is 4294967295 bytes"));
   CHECK(d3d12_fake_backend_step_count() == 2);
   CHECK(strcmp(d3d12_fake_backend_step(0), "memory:import") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "memory:free") == 0);
   CHECK(!d3d12_heap_is_created(heap));
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   {
      struct d3d12_device_live_counts live;

      d3d12_device_live_objects(&dev_mem, &live);
      CHECK(live.allocations == baseline_allocations);
   }
   /* 同样大小的只放纹理的堆不受这一条限制。 */
   desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   prepare_records();
   destroy_heap();
   dev_mem.backend = d3d12_fake_backend_table();
   desc = board_desc();

   /* 建 VkBuffer 失败：回它的 HRESULT，刚建的分配随之放掉。 */
   prepare();
   d3d12_fake_backend_fail_buffer_create(E_OUTOFMEMORY);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(sink_contains("creating the VkBuffer over heap"));
   CHECK(strcmp(d3d12_fake_backend_step(0), "memory:import") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(1), "buffer:create") == 0);
   CHECK(strcmp(d3d12_fake_backend_step(2), "memory:free") == 0);
   CHECK(!d3d12_heap_is_created(heap));
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
}

/* ---- 9. 不放缓冲的堆按需建整块 VkBuffer ------------------------------------ */

static void
case_whole_buffer(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   struct d3d12_heap *heap = (struct d3d12_heap *)heap_mem;
   struct d3d12_device_backend wide_backend;
   const struct d3d12_fake_backend_memory_call *rec;
   void *whole;
   void *again;

   /* H1：建堆时已有 VkBuffer 的堆直接交回它，不再调建缓冲后端。 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   whole = d3d12_heap_whole_buffer(&dev_mem, heap);
   CHECK(whole != NULL && whole == d3d12_heap_backend_buffer(heap));
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* H2～H5：RT_DS 堆第一次调用才建；第二次交回同一个对象；地址表始终为空。 */
   desc.Flags = D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   CHECK(d3d12_heap_backend_buffer(heap) == NULL);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   whole = d3d12_heap_whole_buffer(&dev_mem, heap);
   CHECK(whole != NULL);
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   rec = d3d12_fake_backend_memory_call(1);
   CHECK(rec != NULL && strcmp(rec->name, "buffer:create") == 0);
   CHECK(rec != NULL && rec->memory == d3d12_heap_memory(heap));
   CHECK(rec != NULL && rec->offset == 0 && rec->size == 65536);
   CHECK(d3d12_heap_backend_buffer(heap) == NULL);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   CHECK(sink_contains("created over the whole heap"));
   again = d3d12_heap_whole_buffer(&dev_mem, heap);
   CHECK(again == whole);
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* H6：DENY_BUFFERS 对应的两个纹理类别位同样走按需建立与销毁。 */
   desc.Flags = (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES |
                                      D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES);
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   whole = d3d12_heap_whole_buffer(&dev_mem, heap);
   CHECK(whole != NULL);
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   rec = d3d12_fake_backend_memory_call(1);
   CHECK(rec != NULL && strcmp(rec->name, "buffer:create") == 0);
   CHECK(rec != NULL && rec->offset == 0 && rec->size == 65536);
   CHECK(d3d12_va_map_entry_count(&dev_mem.va_map) == 0);
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* H7：失败不缓存；恢复后端之后，同一个堆可以再建成功。 */
   desc.Flags = D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   d3d12_fake_backend_fail_buffer_create(E_OUTOFMEMORY);
   CHECK(d3d12_heap_whole_buffer(&dev_mem, heap) == NULL);
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   rec = d3d12_fake_backend_memory_call(1);
   CHECK(rec != NULL && strcmp(rec->name, "buffer:create") == 0);
   CHECK(sink_contains("d3d12_heap_whole_buffer: creating the VkBuffer over "
                       "heap"));
   CHECK(sink_contains("0x8007000e"));
   d3d12_fake_backend_fail_buffer_create(S_OK);
   CHECK(d3d12_heap_whole_buffer(&dev_mem, heap) != NULL);
   CHECK(d3d12_fake_backend_memory_call_count() == 3);
   prepare_records();
   destroy_heap();
   check_destroy_steps(true);

   /* H8：只放纹理的大堆可以建出，但超过 VkBuffer 上限时不调建缓冲后端。 */
   wide_backend = *d3d12_fake_backend_table();
   wide_backend.address_range = NULL;
   dev_mem.backend = &wide_backend;
   desc.ByteSize = 0x100000000ull;
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(d3d12_heap_whole_buffer(&dev_mem, heap) == NULL);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   rec = d3d12_fake_backend_memory_call(0);
   CHECK(rec != NULL && strcmp(rec->name, "memory:import") == 0);
   CHECK(sink_contains("more than the VkBuffer limit"));
   CHECK(sink_contains("4294967296"));
   CHECK(sink_contains("4294967295"));
   prepare_records();
   destroy_heap();
   check_destroy_steps(false);
   dev_mem.backend = d3d12_fake_backend_table();

   /* H9：空堆与私有内存全零、尚未建出分配的堆都写原因并返回空。 */
   prepare();
   CHECK(d3d12_heap_whole_buffer(&dev_mem, NULL) == NULL);
   CHECK(d3d12_heap_whole_buffer(&dev_mem, heap) == NULL);
   CHECK(sink_contains("no VkBuffer is returned"));
}

/* ---- 10. 32 位视频地址 ----------------------------------------------------- */

/* steps 里一个名字的下标：用例按它核对解映射发生在释放内存对象之前。找不到时
 * 返回 -1，用例判两个都找到了再比大小。 */
static int
step_index(const char *name)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_step_count(); i++) {
      if (strcmp(d3d12_fake_backend_step(i), name) == 0)
         return i;
   }
   return -1;
}

/* 两个线程同时要同一个堆的 32 位地址：堆内的锁把检查与映射串行化，两个线程
 * 拿到同一个地址。 */
struct video_va32_arg {
   struct d3d12_device *dev;
   struct d3d12_heap *heap;
   uint64_t va;
   int fails;
};

static DWORD WINAPI
video_va32_thread(void *param)
{
   struct video_va32_arg *arg = param;
   HRESULT hr;

   hr = d3d12_heap_video_va32(arg->dev, arg->heap, &arg->va);
   if (FAILED(hr) || arg->va != D3D12_FAKE_BACKEND_VIDEO_VA32_BASE)
      arg->fails++;
   return 0;
}

static void
case_video_va32(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   struct d3d12_heap *heap = (struct d3d12_heap *)heap_mem;
   const struct d3d12_fake_backend_video_call *vrec;
   D3D12DDI_HHEAP hHeap;
   struct video_va32_arg a1, a2;
   uint64_t va = 0;
   HANDLE t1, t2;
   HRESULT hr;
   void *map;
   int i;

   /* V1：一个堆连续要三次，映射只做一次，三次地址相同（假 map32 第一次成功
    * 交回 0x10000000），分配句柄与字节数原样交到后端。 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   for (i = 0; i < 3; i++) {
      va = 0;
      CHECK(d3d12_heap_video_va32(&dev_mem, heap, &va) == S_OK);
      CHECK(va == D3D12_FAKE_BACKEND_VIDEO_VA32_BASE);
   }
   CHECK(d3d12_fake_backend_video_call_count() == 1);
   vrec = d3d12_fake_backend_video_call(0);
   CHECK(vrec != NULL && strcmp(vrec->name, "video:map32") == 0);
   CHECK(vrec != NULL && vrec->h_allocation == (uint32_t)TEST_HALLOCATION);
   CHECK(vrec != NULL && vrec->bytes == d3d12_heap_byte_size(heap));
   CHECK(vrec != NULL && vrec->returned);
   CHECK(sink_contains("at 32-bit video address 0x10000000"));

   /* V2：另建一个堆并注入第一次映射失败：失败回注入的 HRESULT、写一行原因
    * （堆、分配句柄、字节数与返回码）；失败不缓存，再要一次重新映射成功，
    * 原因行不再写。V1 的堆先拆掉，它带着映射，顺带核对解映射。 */
   prepare_records();
   destroy_heap();
   CHECK(step_index("video:unmap32") >= 0);
   CHECK(step_index("video:unmap32") < step_index("memory:free"));
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   d3d12_fake_backend_fail_video_map32(1, E_OUTOFMEMORY);
   va = 1;
   hr = d3d12_heap_video_va32(&dev_mem, heap, &va);
   CHECK(hr == E_OUTOFMEMORY && va == 0);
   CHECK(sink_count("to a 32-bit video address failed") == 1);
   CHECK(sink_contains("hAllocation=0x40000740"));
   CHECK(sink_contains("0x8007000e"));
   CHECK(d3d12_fake_backend_video_call_count() == 1);
   va = 0;
   CHECK(d3d12_heap_video_va32(&dev_mem, heap, &va) == S_OK);
   CHECK(va == D3D12_FAKE_BACKEND_VIDEO_VA32_BASE);
   CHECK(d3d12_fake_backend_video_call_count() == 2);
   CHECK(sink_count("to a 32-bit video address failed") == 1);

   /* V3：拆映射过的堆：解映射在释放内存对象之前，地址与字节数与映射时相同
    * （65536 是堆 ByteSize 取整后的分配大小）；拆没映射过的堆不调内核。 */
   prepare_records();
   destroy_heap();
   CHECK(step_index("video:unmap32") >= 0 && step_index("memory:free") >= 0);
   CHECK(step_index("video:unmap32") < step_index("memory:free"));
   vrec = d3d12_fake_backend_video_call(0);
   CHECK(vrec != NULL && strcmp(vrec->name, "video:unmap32") == 0);
   CHECK(vrec != NULL && vrec->va32 == D3D12_FAKE_BACKEND_VIDEO_VA32_BASE);
   CHECK(vrec != NULL && vrec->bytes == 65536);

   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(d3d12_fake_backend_video_call_count() == 0);
   prepare_records();
   destroy_heap();
   CHECK(step_index("video:unmap32") == -1);
   CHECK(step_index("memory:free") >= 0);

   /* V4：内嵌堆（描述符堆的 GPU 一侧那一对入口建出的）同普通堆：要地址映射
    * 一次，拆堆（先解除 CPU 映射再销毁堆）同样先解 32 位映射再放内存对象。
    * 可写映射打开：embedded 的建堆入口把整块内存清零，假后端缺省交回的哨兵
    * 不能写（描述符堆的用例同样先打开它）。 */
   prepare();
   d3d12_fake_backend_set_writable_mapping(1);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   CHECK(d3d12_heap_create_embedded(make_device(), hHeap, 65536,
                                    "heap test video va32", "heap test",
                                    (const void *)0x1234, false,
                                    &map) == S_OK);
   va = 0;
   CHECK(d3d12_heap_video_va32(&dev_mem, heap, &va) == S_OK);
   CHECK(va == D3D12_FAKE_BACKEND_VIDEO_VA32_BASE);
   CHECK(d3d12_fake_backend_video_call_count() == 1);
   prepare_records();
   d3d12_heap_destroy_embedded(make_device(), hHeap);
   CHECK(step_index("video:unmap32") >= 0 && step_index("memory:free") >= 0);
   CHECK(step_index("video:unmap32") < step_index("memory:free"));
   vrec = d3d12_fake_backend_video_call(0);
   CHECK(vrec != NULL && strcmp(vrec->name, "video:unmap32") == 0);
   CHECK(vrec != NULL && vrec->va32 == D3D12_FAKE_BACKEND_VIDEO_VA32_BASE);
   CHECK(vrec != NULL && vrec->bytes == 65536);

   /* V5：两个线程同时对一个堆要地址：假 map32 只被调一次，两个地址相同。
    * prepare 把可写映射恢复到关。 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   a1.dev = &dev_mem;
   a1.heap = heap;
   a1.va = 0;
   a1.fails = 0;
   a2 = a1;
   t1 = CreateThread(NULL, 0, video_va32_thread, &a1, 0, NULL);
   t2 = CreateThread(NULL, 0, video_va32_thread, &a2, 0, NULL);
   CHECK(t1 != NULL && t2 != NULL);
   if (t1 != NULL && t2 != NULL) {
      WaitForSingleObject(t1, INFINITE);
      WaitForSingleObject(t2, INFINITE);
   }
   if (t1 != NULL)
      CloseHandle(t1);
   if (t2 != NULL)
      CloseHandle(t2);
   CHECK(a1.fails == 0 && a2.fails == 0);
   CHECK(a1.va == D3D12_FAKE_BACKEND_VIDEO_VA32_BASE);
   CHECK(a2.va == D3D12_FAKE_BACKEND_VIDEO_VA32_BASE);
   CHECK(d3d12_fake_backend_video_call_count() == 1);
   prepare_records();
   destroy_heap();

   /* V6：空参数与没建出的堆写原因并返回 E_INVALIDARG，不调后端。 */
   prepare();
   CHECK(d3d12_heap_video_va32(&dev_mem, heap, &va) == E_INVALIDARG);
   CHECK(d3d12_heap_video_va32(NULL, heap, &va) == E_INVALIDARG);
   CHECK(d3d12_heap_video_va32(&dev_mem, NULL, &va) == E_INVALIDARG);
   CHECK(d3d12_heap_video_va32(&dev_mem, heap, NULL) == E_INVALIDARG);
   CHECK(sink_contains("d3d12_heap_video_va32: invalid argument"));
   CHECK(d3d12_fake_backend_video_call_count() == 0);
}

/* ---- 驻留归属 ------------------------------------------------------------------
 *
 * 导入时交给后端的 runtime_residency：带运行时堆句柄的堆（运行时建立时驻留）为
 * 真，驱动自己建的堆为假，内嵌堆取调用方给的值；建成行与销毁行写出归属。分配
 * 句柄形状与运行时堆资源句柄取开发板实测值（见 TEST_HALLOCATION 的注）。 */
static void
case_residency_owner(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE h_rt;
   const struct d3d12_fake_backend_memory_call *import;
   void *map = NULL;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = 65536;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;

   /* 1. 运行时的堆：驻留归运行时，kmod 第一次映射时不驻留 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   import = d3d12_fake_backend_memory_call(0);
   CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
   CHECK(import != NULL && import->runtime_residency);
   CHECK(sink_contains("allocation owned by kmod=yes, residency=runtime"));
   prepare_records();
   destroy_heap();
   CHECK(sink_contains("allocations="));
   CHECK(sink_contains(", residency=runtime"));

   /* 2. 驱动自己建的堆（运行时堆句柄为空）：驻留归 kmod */
   prepare();
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&h_rt, 0, sizeof(h_rt));
   hHeap.pDrvPrivate = heap_mem;
   CHECK(d3d12_heap_create(make_device(), hHeap, h_rt, &desc) == S_OK);
   import = d3d12_fake_backend_memory_call(0);
   CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
   CHECK(import != NULL && !import->runtime_residency);
   CHECK(sink_contains("residency=kmod"));
   prepare_records();
   destroy_heap();
   CHECK(sink_contains(", residency=kmod"));

   /* 3. 内嵌堆：调用方给的归属原样交给后端（着色器可见描述符堆传真，根签名
    *    与视频编码堆传假）。可写映射打开：建立时整块清零。 */
   for (int i = 0; i < 2; i++) {
      const bool runtime = i == 0;

      prepare();
      d3d12_fake_backend_set_writable_mapping(1);
      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = heap_mem;
      CHECK(d3d12_heap_create_embedded(make_device(), hHeap, 65536,
                                       "heap test residency", "heap test",
                                       (const void *)0x1234, runtime,
                                       &map) == S_OK);
      import = d3d12_fake_backend_memory_call(0);
      CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
      CHECK(import != NULL && import->runtime_residency == runtime);
      CHECK(sink_contains(runtime ? "residency=runtime" : "residency=kmod"));
      d3d12_heap_destroy_embedded(make_device(), hHeap);
   }

   /* 4. 运行时的 PRIMARY 堆（交换链缓冲的堆）：建堆入口只记下描述，分配推迟到
    *    资源入口（d3d12_heap_create_displayable）才建、才导入；推迟导入时交给
    *    后端的仍是建堆时定下的"驻留归运行时"。 */
   {
      struct d3d12_heap_alloc_extras extras;
      D3D12DDIARG_CREATEHEAP_0001 primary = desc;

      primary.Flags = D3D12DDI_HEAP_FLAG_PRIMARY;
      prepare();
      memset(&hHeap, 0, sizeof(hHeap));
      memset(&h_rt, 0, sizeof(h_rt));
      hHeap.pDrvPrivate = heap_mem;
      h_rt.handle = (HANDLE)TEST_RT_RESOURCE;
      CHECK(d3d12_heap_create_runtime(make_device(), hHeap, h_rt, &primary,
                                      NULL) == S_OK);
      CHECK(d3d12_heap_allocation_pending((const struct d3d12_heap *)heap_mem));
      CHECK(d3d12_fake_backend_memory_call_count() == 0);
      memset(&extras, 0, sizeof(extras));
      extras.min_size = 65536;
      CHECK(d3d12_heap_create_displayable(make_device(), hHeap, &extras) ==
            S_OK);
      import = d3d12_fake_backend_memory_call(0);
      CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
      CHECK(import != NULL && import->runtime_residency);
      CHECK(sink_contains("residency=runtime"));
      d3d12_heap_destroy(make_device(), hHeap);
   }
}

/* ---- 分配日志的属主 ------------------------------------------------------------
 *
 * 运行时建的堆与打开的堆在导入成功之后把 BO 的属主设成堆的地址；驱动自己建的堆不
 * 设；销毁时在放掉内存对象之前把属主清 0。属主记在 kmod 的 BO 记录里，本模块经
 * 后端表的 memory_set_log_owner 交值，假后端按调用记下取值与序号。输入取开发板
 * 实测的形状：分配句柄 0x40000740、堆大小 262144、对齐 65536
 * （rk3588gpu-win/docs/d3d12/memory/heaps/testing.md）。 */
static void
case_log_owner(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE h_rt;
   const struct d3d12_heap *heap = (const struct d3d12_heap *)heap_mem;
   const struct d3d12_fake_backend_owner_call *owner;
   const struct d3d12_fake_backend_memory_call *free_call;
   void *memory;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = 262144;
   desc.Alignment = 65536;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;

   /* 1. 运行时建的堆：建成时把属主设成本堆的地址。 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(d3d12_fake_backend_owner_call_count() == 1);
   owner = d3d12_fake_backend_owner_call(0);
   CHECK(owner != NULL && owner->memory == d3d12_heap_memory(heap));
   CHECK(owner != NULL && owner->owner == (uint64_t)(uintptr_t)heap_mem);

   /* 2. 销毁：先清 0，再放内存对象。 */
   memory = d3d12_heap_memory(heap);
   prepare_records();
   destroy_heap();
   CHECK(d3d12_fake_backend_owner_call_count() == 1);
   owner = d3d12_fake_backend_owner_call(0);
   free_call = last_memory_call("memory:free");
   CHECK(owner != NULL && owner->owner == 0);
   CHECK(owner != NULL && owner->memory == memory);
   CHECK(free_call != NULL);
   CHECK(owner != NULL && free_call != NULL && owner->seq < free_call->seq);

   /* 3. 驱动自己建的堆（运行时堆句柄为空）：不设属主，销毁时也不清。 */
   prepare();
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&h_rt, 0, sizeof(h_rt));
   hHeap.pDrvPrivate = heap_mem;
   CHECK(d3d12_heap_create(make_device(), hHeap, h_rt, &desc) == S_OK);
   CHECK(d3d12_fake_backend_owner_call_count() == 0);
   prepare_records();
   destroy_heap();
   CHECK(d3d12_fake_backend_owner_call_count() == 0);

   /* 4. 打开的堆：打开成功之后设为这个堆的地址，销毁时清 0。 */
   prepare();
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   CHECK(d3d12_heap_open(make_device(), hHeap, &desc,
                         (D3DKMT_HANDLE)TEST_HALLOCATION,
                         (D3DKMT_HANDLE)TEST_RT_RESOURCE, 262144, 0x2e,
                         false) == S_OK);
   CHECK(d3d12_fake_backend_owner_call_count() == 1);
   owner = d3d12_fake_backend_owner_call(0);
   CHECK(owner != NULL && owner->memory == d3d12_heap_memory(heap));
   CHECK(owner != NULL && owner->owner == (uint64_t)(uintptr_t)heap_mem);
   prepare_records();
   destroy_heap();
   CHECK(d3d12_fake_backend_owner_call_count() == 1);
   owner = d3d12_fake_backend_owner_call(0);
   free_call = last_memory_call("memory:free");
   CHECK(owner != NULL && owner->owner == 0);
   CHECK(owner != NULL && free_call != NULL && owner->seq < free_call->seq);

   /* 5. 导入失败：分配没有建成，不设属主。 */
   prepare();
   d3d12_fake_backend_fail_memory_import(E_OUTOFMEMORY);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(d3d12_fake_backend_owner_call_count() == 0);
}

/* 运行时为本进程这次打开给的堆资源句柄（hRTHeap），取一个与运行时建堆的句柄
 * 不同的非空值。 */
#define TEST_OPEN_RT_HEAP ((HANDLE)(uintptr_t)0x5a5a0740u)

static HRESULT
open_heap(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   D3D12DDI_HHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   return d3d12_heap_open(make_device(), hHeap, desc,
                          (D3DKMT_HANDLE)TEST_HALLOCATION,
                          (D3DKMT_HANDLE)TEST_RT_RESOURCE, 65536, 0x2e, true);
}

/* 打开的堆交出这次打开（d3d12_heap_adopt_open）：
 *   1. 没交出（打开失败的收尾就是这种）：销毁只放内存对象，不调 pfnDeallocateCb。
 *   2. 交出空句柄：写一行原因，不记，销毁时也不调。
 *   3. 交出运行时堆资源句柄：销毁时放掉内存对象，再按这个句柄调一次
 *      pfnDeallocateCb，句柄表是打开的分配句柄；分配计数不变。
 *   4. 运行时建的堆不是打开的堆：调了也不改它的运行时堆资源句柄。 */
static void
case_open_adopt(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   struct d3d12_heap *heap = (struct d3d12_heap *)heap_mem;
   const struct d3d12_fake_rt_allocation *dealloc;
   struct d3d12_device_live_counts live;

   /* 1. 没交出。 */
   prepare();
   CHECK(open_heap(&desc) == S_OK);
   CHECK(d3d12_heap_is_opened(heap));
   prepare_records();
   destroy_heap();
   CHECK(last_memory_call("memory:free") != NULL);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);

   /* 2. 空句柄。 */
   prepare();
   CHECK(open_heap(&desc) == S_OK);
   d3d12_heap_adopt_open(heap, NULL);
   CHECK(sink_contains("pfnOpenHeapAndResource: hRTHeap is NULL, the open of "
                       "hAllocation=0x40000740 is not closed"));
   prepare_records();
   destroy_heap();
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);

   /* 3. 交出运行时堆资源句柄。 */
   prepare();
   CHECK(open_heap(&desc) == S_OK);
   d3d12_heap_adopt_open(heap, TEST_OPEN_RT_HEAP);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   prepare_records();
   destroy_heap();
   CHECK(last_memory_call("memory:free") != NULL);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   dealloc = d3d12_fake_rt_allocation(&rt, 0);
   CHECK(dealloc != NULL && strcmp(dealloc->name, "pfnDeallocateCb") == 0);
   CHECK(dealloc != NULL && dealloc->resource == TEST_OPEN_RT_HEAP);
   /* 只给资源句柄，句柄表为空：运行时按它关掉为本进程打开的整份内核资源。 */
   CHECK(dealloc != NULL && dealloc->hr == S_OK);
   CHECK(dealloc != NULL && dealloc->num_allocations == 0);
   CHECK(dealloc != NULL && dealloc->allocation == 0);
   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);

   /* 4. 运行时建的堆：分配不归 kmod 时销毁仍按建堆时的句柄收回。 */
   prepare();
   d3d12_fake_backend_set_import_owned(false);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   d3d12_heap_adopt_open(heap, TEST_OPEN_RT_HEAP);
   prepare_records();
   destroy_heap();
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 1);
   dealloc = d3d12_fake_rt_allocation(&rt, 0);
   CHECK(dealloc != NULL && dealloc->resource == (HANDLE)TEST_RT_RESOURCE);
   d3d12_fake_backend_set_import_owned(true);

   /* 空堆对象不动作。 */
   d3d12_heap_adopt_open(NULL, TEST_OPEN_RT_HEAP);
}

/* 在 hHeap 指明的堆上放一块缓冲（Width、偏移由调用方给），参数形状与运行时
 * 一致：堆描述为空，资源描述带放置偏移。 */
static HRESULT
place_on_heap(UINT64 width, UINT64 offset, void *resource_private)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = width;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = resource_private;
   return core_table.pfnCreateHeapAndResource(make_device(), NULL, hHeap,
                                              hRTHeap, &desc, NULL, session,
                                              hResource);
}

/* 页大小的打开堆上放置缓冲（开发板 12-27：UE 的 GPU 崩溃追踪用
 * OpenExistingHeapFromAddress 打开 4096 字节的跨适配器堆，在偏移 0 放 1536 字节
 * 的缓冲，运行时已核对收下；驱动按 64 KiB 取整的分配大小判"偏移加大小超过堆"
 * 拒绝，运行时把 E_INVALIDARG 转成移除设备，游戏随后崩溃）：
 *   1. 打开的堆字节数是 4096，Flags 含 BUFFERS，建了覆盖整堆的 VkBuffer；
 *   2. Width=1536 放在偏移 0：建出，地址是堆的地址，分配大小截到 4096（拷贝与
 *      解析按它核对范围，不越过堆的 VkBuffer）；
 *   3. Width=8192 放不下：照旧按"偏移加大小超过堆"拒绝，不建资源。 */
static void
case_placed_on_page_heap(void)
{
   static uint64_t placed_mem[96];
   const struct d3d12_resource *placed =
      (const struct d3d12_resource *)placed_mem;
   const struct d3d12_heap *heap = (const struct d3d12_heap *)heap_mem;
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   CHECK(sizeof(placed_mem) >= d3d12_resource_private_size());
   desc.ByteSize = 4096;

   /* 1. 打开 4096 字节的堆。 */
   prepare();
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   CHECK(d3d12_heap_open(make_device(), hHeap, &desc,
                         (D3DKMT_HANDLE)TEST_HALLOCATION,
                         (D3DKMT_HANDLE)TEST_RT_RESOURCE, 4096, 0x2e,
                         true) == S_OK);
   CHECK(d3d12_heap_byte_size(heap) == 4096);
   CHECK(d3d12_heap_backend_buffer(heap) != NULL);

   /* 2. Width=1536，偏移 0：建出，分配大小截到堆的 4096。 */
   memset(placed_mem, 0, sizeof(placed_mem));
   sink_reset();
   CHECK(place_on_heap(1536, 0, placed_mem) == S_OK);
   CHECK(!sink_contains("buffer placement rejected"));
   CHECK(d3d12_resource_is_created(placed));
   CHECK(d3d12_resource_offset(placed) == 0);
   CHECK(d3d12_resource_size(placed) == 4096);
   CHECK(d3d12_resource_address(placed) == d3d12_heap_address(heap));
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = placed_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);

   /* 3. Width=8192 放不下 4096 字节的堆：按放不下拒绝（E_OUTOFMEMORY，不让运行时
    *    移除设备）。 */
   memset(placed_mem, 0, sizeof(placed_mem));
   sink_reset();
   CHECK(place_on_heap(8192, 0, placed_mem) == E_OUTOFMEMORY);
   CHECK(sink_contains("buffer placement rejected: "
                       "ReuseBufferGPUVA.BaseAddress.UMD.Offset=0 "
                       "(offset plus size exceeds the heap), Width=8192"));
   CHECK(!d3d12_resource_is_created(placed));

   destroy_heap();
}

/* ---- 12. GPU 地址从哪本账取（D12-MEM-GVA，模块文档 memory/gpu-va/） ---------
 *
 * 应用堆（create_at 为 0 且带运行时堆句柄）导入时交 app_data，地址从数据窗取；
 * 内嵌堆、驱动自建的堆与按给定地址重建的堆交 app_data=0。假后端缺省是退路口径
 * （data_window_size 为 0），读数与加数据窗之前相同；第 1、4、6 例涉及数据窗的
 * 部分先打开数据窗口径（d3d12_fake_backend_set_data_windows），末尾关掉。 */

/* 假数据窗 [0x200000000, 0x300000000) 与假首窗 [0x102000000, 0x200000000) */
#define GVA_DATA_START 0x200000000ull
#define GVA_DATA_END 0x300000000ull
#define GVA_FIRST_START 0x102000000ull
#define GVA_FIRST_END 0x200000000ull

/* 驱动自建的堆：运行时堆句柄为空 */
static HRESULT
gva_create_internal(const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE h_rt;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&h_rt, 0, sizeof(h_rt));
   hHeap.pDrvPrivate = heap_mem;
   return d3d12_heap_create(make_device(), hHeap, h_rt, desc);
}

/* 0. 缺省口径：运行时堆照样交 app_data=1，记录名、地址与改前相同 */
static void
case_gva_default(void)
{
   const struct d3d12_fake_backend_memory_call *import;
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();

   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   import = d3d12_fake_backend_memory_call(0);
   CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
   CHECK(import != NULL && import->via_ex && import->app_data);
   CHECK(import != NULL && import->requested_address == 0);
   CHECK(import != NULL && import->address == TEST_GPU_ADDRESS);
   CHECK(d3d12_heap_address((const struct d3d12_heap *)heap_mem) ==
         TEST_GPU_ADDRESS);
   CHECK(sink_contains("GPU address=0x0000000102000000"));
   CHECK(sink_contains("residency=runtime, GPU address heap=first"));
   prepare_records();
   destroy_heap();
}

/* 1. 数据窗口径：运行时堆交 app_data=1，地址在数据窗里，建成行写 heap=data */
static void
case_gva_app_heap_data(void)
{
   const struct d3d12_fake_backend_memory_call *import;
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   uint64_t address;

   prepare();
   d3d12_fake_backend_set_data_windows(true);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   import = d3d12_fake_backend_memory_call(0);
   address = d3d12_heap_address((const struct d3d12_heap *)heap_mem);
   CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
   CHECK(import != NULL && import->via_ex && import->app_data);
   CHECK(address >= GVA_DATA_START && address + 65536 <= GVA_DATA_END);
   CHECK(import != NULL && import->address == address);
   CHECK(sink_contains("residency=runtime, GPU address heap=data"));
   prepare_records();
   destroy_heap();
   d3d12_fake_backend_set_data_windows(false);
}

/* 2. 内嵌堆与驱动自建的普通堆交 app_data=0，地址在首窗里（数据窗口径下也是） */
static void
case_gva_internal_heaps(void)
{
   const struct d3d12_fake_backend_memory_call *import;
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   D3D12DDI_HHEAP hHeap;
   void *map = NULL;
   uint64_t address;

   for (int on = 0; on < 2; on++) {
      prepare();
      d3d12_fake_backend_set_data_windows(on != 0);
      d3d12_fake_backend_set_writable_mapping(1);
      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = heap_mem;
      CHECK(d3d12_heap_create_embedded(make_device(), hHeap, 65536,
                                       "heap test gva", "heap test",
                                       (const void *)0x1234, true,
                                       &map) == S_OK);
      import = d3d12_fake_backend_memory_call(0);
      address = d3d12_heap_address((const struct d3d12_heap *)heap_mem);
      CHECK(import != NULL && import->via_ex && !import->app_data);
      CHECK(address >= GVA_FIRST_START && address + 65536 <= GVA_FIRST_END);
      CHECK(sink_contains("GPU address heap=first"));
      d3d12_heap_destroy_embedded(make_device(), hHeap);

      prepare();
      d3d12_fake_backend_set_data_windows(on != 0);
      CHECK(gva_create_internal(&desc) == S_OK);
      import = d3d12_fake_backend_memory_call(0);
      address = d3d12_heap_address((const struct d3d12_heap *)heap_mem);
      CHECK(import != NULL && strcmp(import->name, "memory:import") == 0);
      CHECK(import != NULL && import->via_ex && !import->app_data);
      CHECK(address >= GVA_FIRST_START && address + 65536 <= GVA_FIRST_END);
      CHECK(sink_contains("residency=kmod, GPU address heap=first"));
      prepare_records();
      d3d12_heap_destroy(make_device(), hHeap);
   }
   d3d12_fake_backend_set_data_windows(false);
}

/* 3. 按给定地址建的堆交 app_data=0、address=create_at。数据窗口径下首窗外的地址
 *    只判对齐与回绕，交给后端（PanVK 按预留范围与数据窗判）。 */
static void
case_gva_create_at(void)
{
   static uint64_t res_mem[96];
   const struct d3d12_fake_backend_memory_call *at;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_desc();
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   heap_desc.ByteSize = 262144;
   heap_desc.Alignment = D3D12_HEAP_ALIGNMENT_64K;
   desc = create_at_buffer_desc(heap_desc.ByteSize, 0x110000000ull);
   prepare();
   memset(res_mem, 0, sizeof(res_mem));
   CHECK(create_together(&heap_desc, &desc, res_mem) == S_OK);
   at = last_memory_call("memory:import_at");
   CHECK(at != NULL && at->via_ex && !at->app_data);
   CHECK(at != NULL && at->requested_address == 0x110000000ull &&
         at->address == 0x110000000ull);
   CHECK(last_memory_call("memory:import") == NULL);
   prepare_records();
   destroy_together(res_mem);

   /* 缺省口径：首窗外的地址照旧按地址堆拒绝 */
   desc = create_at_buffer_desc(heap_desc.ByteSize, 0x310000000ull);
   prepare();
   CHECK(create_together(&heap_desc, &desc, NULL) == E_INVALIDARG);
   CHECK(sink_contains("is outside the device's GPU address heap "
                       "0x0000000102000000 + 0x00000000fe000000"));
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);

   /* 数据窗口径：同一个地址交给后端，按给定地址导入，地址原样交回 */
   prepare();
   d3d12_fake_backend_set_data_windows(true);
   memset(res_mem, 0, sizeof(res_mem));
   CHECK(create_together(&heap_desc, &desc, res_mem) == S_OK);
   at = last_memory_call("memory:import_at");
   CHECK(at != NULL && at->via_ex && !at->app_data &&
         at->requested_address == 0x310000000ull);
   CHECK(d3d12_heap_address((const struct d3d12_heap *)heap_mem) ==
         0x310000000ull);
   prepare_records();
   destroy_together(res_mem);
   /* 数据窗口径下错开 1 字节照旧按对齐拒绝 */
   desc = create_at_buffer_desc(heap_desc.ByteSize, 0x310000001ull);
   prepare();
   d3d12_fake_backend_set_data_windows(true);
   CHECK(create_together(&heap_desc, &desc, NULL) == E_INVALIDARG);
   CHECK(sink_contains("CreateAtVirtualAddress=0x0000000310000001 is not "
                       "65536-byte aligned"));
   d3d12_fake_backend_set_data_windows(false);
}

/* 4. 容纳判定：应用堆在数据窗口径下按单个数据窗判，内部堆与退路口径按首窗判 */
static void
case_gva_fits(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   uint64_t address;

   /* 0xFE010000 字节比首窗多 64 KiB：应用堆在数据窗口径下建得出 */
   desc.ByteSize = 0xFE010000ull;
   prepare();
   d3d12_fake_backend_set_data_windows(true);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
   address = d3d12_heap_address((const struct d3d12_heap *)heap_mem);
   CHECK(address >= GVA_DATA_START && address + desc.ByteSize <= GVA_DATA_END);
   CHECK(sink_contains("GPU address heap=data"));
   prepare_records();
   destroy_heap();

   /* 4 GiB + 64 KiB 放不进一个数据窗：E_OUTOFMEMORY，行里写数据窗口径 */
   desc.ByteSize = 0x100010000ull;
   prepare();
   d3d12_fake_backend_set_data_windows(true);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(sink_contains("the heap does not fit, hResource="));
   CHECK(sink_contains("checked against one data window of "
                       "0x0000000100000000 bytes; failure #1"));

   /* 内部堆 0xFE010000：数据窗口径下照旧按首窗拒绝 */
   desc.ByteSize = 0xFE010000ull;
   prepare();
   d3d12_fake_backend_set_data_windows(true);
   CHECK(gva_create_internal(&desc) == E_OUTOFMEMORY);
   CHECK(sink_contains("checked against the first-window GPU address heap of "
                       "0x00000000fe000000 bytes"));
   d3d12_fake_backend_set_data_windows(false);

   /* 退路口径（data_window_size 为 0）：应用堆 0xFE010000 按首窗拒绝 */
   prepare();
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   CHECK(sink_contains("the device's GPU address heap is "
                       "0x0000000102000000 + 0x00000000fe000000"));
   CHECK(sink_contains("checked against the first-window GPU address heap of "
                       "0x00000000fe000000 bytes"));
}

/* 失败行限频的核对：第 1～8 次与第 16 次各一行，最后一行是 failure #16 */
static void
gva_check_burst(const char *line_sub)
{
   char text[32];

   CHECK(sink_count(line_sub) == 9);
   CHECK(sink_count("; failure #") == 9);
   for (int i = 1; i <= 20; i++) {
      const bool want = i <= 8 || i == 16;

      snprintf(text, sizeof(text), "failure #%d", i);
      if (want)
         CHECK(sink_contains(text));
      else if (i >= 9)
         CHECK(!sink_contains(text));
   }
}

/* 5. 失败行：导入失败带原因与两个堆的水位；三类失败行前 8 次逐条写、之后在 2 的
 *    幂次写 */
static void
case_gva_failure_lines(void)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   struct d3d12_address_stats st;

   /* 文明 6 那一刻的形状：首窗只剩 0x1E19A000（481.6 MiB），最大空洞 24.4 MiB，
    * 数据窗四个都开了也用尽 */
   memset(&st, 0, sizeof(st));
   st.as_start = 0x102000000ull;
   st.as_size = 0xFE000000ull;
   st.as_used = 0xDFE66000ull;
   st.as_peak = 0xE0000000ull;
   st.as_largest_free = 0x1866000ull;
   st.data_windows = 4;
   st.data_window_max = 4;
   st.data_size = 0x400000000ull;
   st.data_used = 0x3F8000000ull;
   st.data_peak = 0x3FC000000ull;
   st.data_largest_free = 0x2000000ull;
   st.data_window_size = 0x100000000ull;

   prepare();
   d3d12_fake_backend_inject_import_ex_failure(E_OUTOFMEMORY,
                                               D3D12_MEMORY_IMPORT_FAIL_VA_HEAP,
                                               D3D12_MEMORY_VA_HEAP_DATA, &st);
   CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   /* 原文逐字保留，原因与水位追加在后面 */
   CHECK(sink_contains("size=65536 alignment=65536 failed (HRESULT "
                       "0x8007000e, memory is NULL); reason=va_heap "
                       "heap=data+first; first window 0x0000000102000000+"
                       "0xfe000000 used 0xdfe66000 peak 0xe0000000 largest "
                       "free 0x1866000; data heap windows 4/4 size 0x400000000 "
                       "used 0x3f8000000 peak 0x3fc000000 largest free "
                       "0x2000000; failure #1"));
   /* E 级（行前缀里的级别字母） */
   CHECK(sink_contains(" E pfnCreateHeapAndResource: importing hAllocation="));
   CHECK(!d3d12_heap_is_created((const struct d3d12_heap *)heap_mem));

   /* 连续失败 20 次只写 9 行。计数随日志模块的重置清零，循环里不调 prepare。 */
   prepare();
   d3d12_fake_backend_inject_import_ex_failure(E_OUTOFMEMORY,
                                               D3D12_MEMORY_IMPORT_FAIL_VA_HEAP,
                                               D3D12_MEMORY_VA_HEAP_DATA, &st);
   for (int i = 0; i < 20; i++) {
      d3d12_fake_rt_reset_records(&rt);
      memset(heap_mem, 0, sizeof(heap_mem));
      CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   }
   gva_check_burst("reason=va_heap heap=data+first");
   d3d12_fake_backend_inject_import_ex_failure(S_OK, 0, 0, NULL);

   /* 按给定地址导入失败：原因 va_at、取址来源 pool */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_desc();
      D3D12DDIARG_CREATERESOURCE_0109 rdesc;

      heap_desc.ByteSize = 262144;
      heap_desc.Alignment = D3D12_HEAP_ALIGNMENT_64K;
      rdesc = create_at_buffer_desc(heap_desc.ByteSize, 0x110000000ull);
      prepare();
      d3d12_fake_backend_inject_import_ex_failure(
         E_INVALIDARG, D3D12_MEMORY_IMPORT_FAIL_VA_AT,
         D3D12_MEMORY_VA_HEAP_POOL, NULL);
      CHECK(create_together(&heap_desc, &rdesc, NULL) == E_INVALIDARG);
      CHECK(sink_contains("at CreateAtVirtualAddress=0x0000000110000000"));
      CHECK(sink_contains("outside the device's GPU address heap; "
                          "reason=va_at heap=pool; first window "
                          "0x0000000102000000+0xfe000000 used 0x0"));
      d3d12_fake_backend_inject_import_ex_failure(S_OK, 0, 0, NULL);
   }

   /* pfnAllocateCb 失败：同样的限频 */
   prepare();
   d3d12_fake_rt_set_core_alloc_hr(&rt, E_OUTOFMEMORY);
   for (int i = 0; i < 20; i++) {
      d3d12_fake_rt_reset_records(&rt);
      memset(heap_mem, 0, sizeof(heap_mem));
      CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   }
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   gva_check_burst("pfnAllocateCb failed for hResource=");
   CHECK(sink_contains("size=65536 (HRESULT 0x8007000e), no allocation was "
                       "created, return 0x8007000e; failure #1"));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   /* 放不下：同样的限频 */
   desc.ByteSize = 0xFE010000ull;
   prepare();
   for (int i = 0; i < 20; i++) {
      memset(heap_mem, 0, sizeof(heap_mem));
      CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == E_OUTOFMEMORY);
   }
   gva_check_burst("the heap does not fit, hResource=");
}

/* 跨档行的条数：子串出现几次 */
static int
gva_level_lines(const char *which)
{
   char text[96];

   snprintf(text, sizeof(text), "GPU address heap level: %s used", which);
   return sink_count(text);
}

/* 6. 跨档行：两个地址堆的已用量第一次跨过 50/75/90/95% 各写一行，再建不多写 */
static void
case_gva_levels(void)
{
   static const unsigned percents[] = {49, 51, 74, 76, 91, 96, 96};
   D3D12DDIARG_CREATEHEAP_0001 desc = board_desc();
   const uint64_t first_size = 0xFE000000ull;
   const uint64_t data_capacity = 4ull * 0x100000000ull;
   int lines = 0;
   int crossed[4] = {0};

   /* 首窗：退路口径即可（data_window_size 为 0 时不算数据堆的档） */
   dev_mem.va_levels_logged = 0;
   for (size_t i = 0; i < sizeof(percents) / sizeof(percents[0]); i++) {
      prepare();
      d3d12_fake_backend_set_address_used(first_size / 100 * percents[i], 0);
      CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
      lines += gva_level_lines("first window");
      crossed[0] += sink_count("crossed 50%");
      crossed[1] += sink_count("crossed 75%");
      crossed[2] += sink_count("crossed 90%");
      crossed[3] += sink_count("crossed 95%");
      if (percents[i] == 51)
         CHECK(sink_contains(" K pfnCreateHeapAndResource: GPU address heap "
                             "level: first window used 0x818a3d50 of "
                             "0xfe000000 (50%) crossed 50%: peak 0x818a3d50, "
                             "largest free 0x7c75c2b0, data windows 0/4; "
                             "after heap "));
      CHECK(gva_level_lines("data heap") == 0);
      prepare_records();
      destroy_heap();
   }
   CHECK(lines == 4);
   CHECK(crossed[0] == 1 && crossed[1] == 1 && crossed[2] == 1 &&
         crossed[3] == 1);

   /* 数据堆：数据窗口径下按 data_window_max × data_window_size 算容量 */
   lines = 0;
   memset(crossed, 0, sizeof(crossed));
   for (size_t i = 0; i < sizeof(percents) / sizeof(percents[0]); i++) {
      prepare();
      d3d12_fake_backend_set_data_windows(true);
      d3d12_fake_backend_set_address_used(0,
                                          data_capacity / 100 * percents[i]);
      CHECK(create_heap(&desc, (void *)TEST_RT_RESOURCE) == S_OK);
      lines += gva_level_lines("data heap");
      crossed[0] += sink_count("crossed 50%");
      crossed[1] += sink_count("crossed 75%");
      crossed[2] += sink_count("crossed 90%");
      crossed[3] += sink_count("crossed 95%");
      CHECK(gva_level_lines("first window") == 0);
      prepare_records();
      destroy_heap();
   }
   CHECK(lines == 4);
   CHECK(crossed[0] == 1 && crossed[1] == 1 && crossed[2] == 1 &&
         crossed[3] == 1);
   d3d12_fake_backend_set_data_windows(false);
   dev_mem.va_levels_logged = 0;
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
   case_create_and_destroy();
   case_byte_size();
   case_args_lines();
   case_alignment();
   case_create_at_check();
   case_memory_pool_and_cpu();
   case_flags();
   case_node_masks();
   case_core_allocate_failure();
   case_core_deallocate_failure();
   case_import_failure();
   case_fake_rt_alloc_private_data();
   case_invalid_destroy();
   case_resource_and_placement();
   case_implicit_heap();
   case_create_at();
   case_map_arguments();
   case_map_and_unmap();
   case_unmap_not_mapped();
   case_map_not_available();
   case_write_back_explanation();
   case_write_watch_heaps();
   case_buffer_heap();
   case_whole_buffer();
   case_video_va32();
   case_residency_owner();
   case_log_owner();
   case_open_adopt();
   case_placed_on_page_heap();
   case_gva_default();
   case_gva_app_heap_data();
   case_gva_internal_heaps();
   case_gva_create_at();
   case_gva_fits();
   case_gva_failure_lines();
   case_gva_levels();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_heap_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
