/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 应用级驻留与逐出的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_memory 装进设备核心表之后调用，与运行时走的是同一
 * 条路：pfnMakeResident 与 pfnEvict。设备用假后端与假运行时的核心层分配、驻留、
 * 逐出回调建出：PC 上没有本驱动的适配器，真的 kmod 设备与分页队列无法创建
 * （模块文档 docs/d3d12/memory/residency/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：memory 一区的七个入口非空，两个驻留入口指向本模块。
 *   2. 对象换算与去重：两个堆各自一个分配；同一个堆重复列出只交一次；资源与
 *      它所在的堆同时出现只交一次。分配句柄取开发板实测的形状
 *      （hAllocation=0x40000740），第二个堆按调用次序拿到下一个。
 *   3. 分页队列与输出：pRTPagingQueue[0] 原样交给核心层，
 *      D3DDDI_MAKERESIDENT.hPagingQueue 为 0、PriorityList 为空、Flags 原样；
 *      S_OK 时栅栏值照收、WaitMask 为 0，E_PENDING 时 WaitMask 为 1。
 *   4. 参数与对象类型：NumAdapters 取 0、1、2；NumObjects 取 0；对象类型取
 *      24（已建成的描述符堆，接受）、25（堆）、27（查询堆，接受并跳过）、
 *      34（缓冲资源）、19（命令队列）；空句柄、没建出的堆、资源与描述符堆、
 *      空描述与空数组。
 *   5. 核心层回调的返回值：S_OK、E_PENDING、E_OUTOFMEMORY、
 *      DXGI_ERROR_DEVICE_REMOVED；失败时不改分页栅栏值与 WaitMask。移除码
 *      （DXGI_ERROR_DEVICE_REMOVED 与 D3DDDIERR_DEVICEREMOVED）把设备的移除标志
 *      置位并记下回调名，其余返回码不置位；逐出、让出、收回各有一例
 *      D3DDDIERR_DEVICEREMOVED。每例开头清设备的移除状态。
 *   6. 逐出：对象换算与去重同驻留，Flags 原样，没有分页队列。
 *   7. 回调表缺项：pfnMakeResidentCb 或 pfnEvictCb 为空时回 E_FAIL 并写原因。
 *   8. 让出：Priority 取 0～4 与 5；映射计数不为 0 的堆不让出；核心层回四种码；
 *      失败时回滚 BO 状态；已让出的堆再 MapHeap 回 E_INVALIDARG。
 *   9. 收回：对象结果的逐对象回填（三态混合、重复对象与资源加堆的去重）、
 *      栅栏值与 WaitMask、失败时不清已让出位。
 *  10. 栅栏：只有栅栏、栅栏与堆混排、栅栏与资源混排，经驻留、逐出、让出、收回
 *      各一遍；栅栏没有分配，核心层只收到其它对象的分配，收回时栅栏的丢弃结果
 *      为 FALSE。
 *  11. 描述符堆：只有描述符堆、与堆混排、与缓冲资源混排、CPU 侧堆与着色器可见
 *      堆混排，各经驻留、逐出、让出、收回一遍。核心层收到的是内嵌堆的分配句柄
 *      （假运行时缺省从 0x40000740 起递增）。让出不交出描述符堆，收回时它的
 *      丢弃结果为 FALSE。1082 的三个上限与 d3d12_bind_layout.h 的常量相等。
 *  12. 查询堆：只有查询堆、与堆混排、与描述符堆混排，经驻留、逐出、让出、收回
 *      各一遍。查询堆背后是 kmod 的内部分配（第一次映射时经设备回调表驻留），
 *      四个入口都不调核心层，收回时丢弃结果写 FALSE。
 *  13. 对象类型表：命令分配器、命令池、管线状态与命令签名四个入口都跳过；表外的
 *      类型（命令列表、管线库、状态对象，以及枚举里没有的 0 与 26）拒绝；只有
 *      没有分配的对象时，核心层回调与后端都缺失也回 S_OK；混合一批的去重与槽位。
 *  14. 收回中途某个堆清不掉已让出位：其余的仍然清，输出照写，回 E_FAIL。
 * 文档：D12-MEM-RES
 */

#include "d3d12_adapter.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_bind_layout.h"
#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_residency.h"
#include "d3d12_resource.h"

/* 两个参数结构的字段位移，对照 d3dukmdt.h 与 d3dumddi.h：运行时与驱动按同一份
 * 结构读写，位移不同就会把旗标或栅栏值写到错误的位置。32 位下指针字段 4 字节、
 * UINT64 字段仍按 8 字节对齐，位移与 64 位不同；两支的取值都是同一份头文件编译
 * 后得到的布局，32 位一支是在 i686 上编译打印的值。 */
#if defined(_WIN64)
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, hPagingQueue) == 0,
               "D3DDDI_MAKERESIDENT.hPagingQueue offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, NumAllocations) == 4,
               "D3DDDI_MAKERESIDENT.NumAllocations offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, AllocationList) == 8,
               "D3DDDI_MAKERESIDENT.AllocationList offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, PriorityList) == 16,
               "D3DDDI_MAKERESIDENT.PriorityList offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, Flags) == 24,
               "D3DDDI_MAKERESIDENT.Flags offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, PagingFenceValue) == 32,
               "D3DDDI_MAKERESIDENT.PagingFenceValue offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, NumBytesToTrim) == 40,
               "D3DDDI_MAKERESIDENT.NumBytesToTrim offsetof");
_Static_assert(sizeof(D3DDDI_MAKERESIDENT) == 48,
               "D3DDDI_MAKERESIDENT sizeof");
_Static_assert(sizeof(D3DDDI_MAKERESIDENT_FLAGS) == 4,
               "D3DDDI_MAKERESIDENT_FLAGS sizeof");
_Static_assert(offsetof(D3DDDICB_EVICT, NumAllocations) == 0,
               "D3DDDICB_EVICT.NumAllocations offsetof");
_Static_assert(offsetof(D3DDDICB_EVICT, AllocationList) == 8,
               "D3DDDICB_EVICT.AllocationList offsetof");
_Static_assert(offsetof(D3DDDICB_EVICT, Flags) == 16,
               "D3DDDICB_EVICT.Flags offsetof");
_Static_assert(offsetof(D3DDDICB_EVICT, NumBytesToTrim) == 24,
               "D3DDDICB_EVICT.NumBytesToTrim offsetof");
_Static_assert(sizeof(D3DDDICB_EVICT) == 32, "D3DDDICB_EVICT sizeof");
_Static_assert(sizeof(D3DDDI_EVICT_FLAGS) == 4, "D3DDDI_EVICT_FLAGS sizeof");
_Static_assert(offsetof(D3D12DDIARG_OFFERRESOURCES, NumObjects) == 0,
               "D3D12DDIARG_OFFERRESOURCES.NumObjects offsetof");
_Static_assert(offsetof(D3D12DDIARG_OFFERRESOURCES, pObjects) == 8,
               "D3D12DDIARG_OFFERRESOURCES.pObjects offsetof");
_Static_assert(offsetof(D3D12DDIARG_OFFERRESOURCES, Priority) == 16,
               "D3D12DDIARG_OFFERRESOURCES.Priority offsetof");
_Static_assert(sizeof(D3D12DDIARG_OFFERRESOURCES) == 24,
               "D3D12DDIARG_OFFERRESOURCES sizeof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, NumAdapters) == 0,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.NumAdapters offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, pRTPagingQueue) == 8,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.pRTPagingQueue offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, NumObjects) == 16,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.NumObjects offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, pObjects) == 24,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.pObjects offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, pDiscarded) == 32,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.pDiscarded offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001,
                        pPagingFenceValue) == 40,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.pPagingFenceValue offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, WaitMask) == 48,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.WaitMask offsetof");
_Static_assert(sizeof(D3D12DDIARG_RECLAIMRESOURCES_0001) == 56,
               "D3D12DDIARG_RECLAIMRESOURCES_0001 sizeof");
_Static_assert(offsetof(D3D12DDICB_OFFERALLOCATIONS, NumAllocations) == 0,
               "D3D12DDICB_OFFERALLOCATIONS.NumAllocations offsetof");
_Static_assert(offsetof(D3D12DDICB_OFFERALLOCATIONS, HandleList) == 8,
               "D3D12DDICB_OFFERALLOCATIONS.HandleList offsetof");
_Static_assert(offsetof(D3D12DDICB_OFFERALLOCATIONS, Priority) == 16,
               "D3D12DDICB_OFFERALLOCATIONS.Priority offsetof");
_Static_assert(sizeof(D3D12DDICB_OFFERALLOCATIONS) == 24,
               "D3D12DDICB_OFFERALLOCATIONS sizeof");
_Static_assert(offsetof(D3D12DDICB_RECLAIMALLOCATIONS2, NumAllocations) == 0,
               "D3D12DDICB_RECLAIMALLOCATIONS2.NumAllocations offsetof");
_Static_assert(offsetof(D3D12DDICB_RECLAIMALLOCATIONS2, HandleList) == 8,
               "D3D12DDICB_RECLAIMALLOCATIONS2.HandleList offsetof");
_Static_assert(offsetof(D3D12DDICB_RECLAIMALLOCATIONS2, pDiscarded) == 16,
               "D3D12DDICB_RECLAIMALLOCATIONS2.pDiscarded offsetof");
_Static_assert(offsetof(D3D12DDICB_RECLAIMALLOCATIONS2, PagingFenceValue) == 24,
               "D3D12DDICB_RECLAIMALLOCATIONS2.PagingFenceValue offsetof");
_Static_assert(sizeof(D3D12DDICB_RECLAIMALLOCATIONS2) == 32,
               "D3D12DDICB_RECLAIMALLOCATIONS2 sizeof");
#else
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, hPagingQueue) == 0,
               "D3DDDI_MAKERESIDENT.hPagingQueue offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, NumAllocations) == 4,
               "D3DDDI_MAKERESIDENT.NumAllocations offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, AllocationList) == 8,
               "D3DDDI_MAKERESIDENT.AllocationList offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, PriorityList) == 12,
               "D3DDDI_MAKERESIDENT.PriorityList offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, Flags) == 16,
               "D3DDDI_MAKERESIDENT.Flags offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, PagingFenceValue) == 24,
               "D3DDDI_MAKERESIDENT.PagingFenceValue offsetof");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, NumBytesToTrim) == 32,
               "D3DDDI_MAKERESIDENT.NumBytesToTrim offsetof");
_Static_assert(sizeof(D3DDDI_MAKERESIDENT) == 40,
               "D3DDDI_MAKERESIDENT sizeof");
_Static_assert(sizeof(D3DDDI_MAKERESIDENT_FLAGS) == 4,
               "D3DDDI_MAKERESIDENT_FLAGS sizeof");
_Static_assert(offsetof(D3DDDICB_EVICT, NumAllocations) == 0,
               "D3DDDICB_EVICT.NumAllocations offsetof");
_Static_assert(offsetof(D3DDDICB_EVICT, AllocationList) == 4,
               "D3DDDICB_EVICT.AllocationList offsetof");
_Static_assert(offsetof(D3DDDICB_EVICT, Flags) == 8,
               "D3DDDICB_EVICT.Flags offsetof");
_Static_assert(offsetof(D3DDDICB_EVICT, NumBytesToTrim) == 16,
               "D3DDDICB_EVICT.NumBytesToTrim offsetof");
_Static_assert(sizeof(D3DDDICB_EVICT) == 24, "D3DDDICB_EVICT sizeof");
_Static_assert(sizeof(D3DDDI_EVICT_FLAGS) == 4, "D3DDDI_EVICT_FLAGS sizeof");
_Static_assert(offsetof(D3D12DDIARG_OFFERRESOURCES, NumObjects) == 0,
               "D3D12DDIARG_OFFERRESOURCES.NumObjects offsetof");
_Static_assert(offsetof(D3D12DDIARG_OFFERRESOURCES, pObjects) == 4,
               "D3D12DDIARG_OFFERRESOURCES.pObjects offsetof");
_Static_assert(offsetof(D3D12DDIARG_OFFERRESOURCES, Priority) == 8,
               "D3D12DDIARG_OFFERRESOURCES.Priority offsetof");
_Static_assert(sizeof(D3D12DDIARG_OFFERRESOURCES) == 12,
               "D3D12DDIARG_OFFERRESOURCES sizeof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, NumAdapters) == 0,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.NumAdapters offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, pRTPagingQueue) == 4,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.pRTPagingQueue offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, NumObjects) == 8,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.NumObjects offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, pObjects) == 12,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.pObjects offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, pDiscarded) == 16,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.pDiscarded offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001,
                        pPagingFenceValue) == 20,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.pPagingFenceValue offsetof");
_Static_assert(offsetof(D3D12DDIARG_RECLAIMRESOURCES_0001, WaitMask) == 24,
               "D3D12DDIARG_RECLAIMRESOURCES_0001.WaitMask offsetof");
_Static_assert(sizeof(D3D12DDIARG_RECLAIMRESOURCES_0001) == 28,
               "D3D12DDIARG_RECLAIMRESOURCES_0001 sizeof");
_Static_assert(offsetof(D3D12DDICB_OFFERALLOCATIONS, NumAllocations) == 0,
               "D3D12DDICB_OFFERALLOCATIONS.NumAllocations offsetof");
_Static_assert(offsetof(D3D12DDICB_OFFERALLOCATIONS, HandleList) == 4,
               "D3D12DDICB_OFFERALLOCATIONS.HandleList offsetof");
_Static_assert(offsetof(D3D12DDICB_OFFERALLOCATIONS, Priority) == 8,
               "D3D12DDICB_OFFERALLOCATIONS.Priority offsetof");
_Static_assert(sizeof(D3D12DDICB_OFFERALLOCATIONS) == 12,
               "D3D12DDICB_OFFERALLOCATIONS sizeof");
_Static_assert(offsetof(D3D12DDICB_RECLAIMALLOCATIONS2, NumAllocations) == 0,
               "D3D12DDICB_RECLAIMALLOCATIONS2.NumAllocations offsetof");
_Static_assert(offsetof(D3D12DDICB_RECLAIMALLOCATIONS2, HandleList) == 4,
               "D3D12DDICB_RECLAIMALLOCATIONS2.HandleList offsetof");
_Static_assert(offsetof(D3D12DDICB_RECLAIMALLOCATIONS2, pDiscarded) == 8,
               "D3D12DDICB_RECLAIMALLOCATIONS2.pDiscarded offsetof");
_Static_assert(offsetof(D3D12DDICB_RECLAIMALLOCATIONS2, PagingFenceValue) == 16,
               "D3D12DDICB_RECLAIMALLOCATIONS2.PagingFenceValue offsetof");
_Static_assert(sizeof(D3D12DDICB_RECLAIMALLOCATIONS2) == 24,
               "D3D12DDICB_RECLAIMALLOCATIONS2 sizeof");
#endif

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

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static struct d3d12_ddi_tables tables;

static UINT baseline_allocations;

/* 运行时给的私有内存：两个堆与一个缓冲。大小各给足 1 KiB 并核对够用。 */
static uint64_t heap1_mem[128];
static uint64_t heap2_mem[128];
static uint64_t heap3_mem[128];   /* CPU 能映射的堆，用于映射计数与已让出的判定 */
static uint64_t resource_mem[128];
/* 栅栏对象由栅栏模块建出；本模块只认对象类型、不解引用句柄，而驻留的单测排在
 * 栅栏模块之前，因此用一个不透明的非空块代替。 */
static uint64_t fence_mem[16];
/* 查询堆对象由查询堆模块建出（模块文档 docs/d3d12/commands/timestamp-queries/）；
 * 本模块同样只认对象类型、不解引用句柄，用不透明的非空块代替。 */
static uint64_t query_heap_mem[16];
/* 描述符堆的私有内存由建立时按求到的字节数分配，结束时释放。 */
static unsigned char *dheap_sv;
static unsigned char *dheap_cpu;
static unsigned char *dheap_rtv;
static unsigned char *dheap_dsv;

/* 开发板实测的分配句柄形状与两个运行时堆资源句柄。第一个建出的堆拿到
 * 0x40000740，第二个按调用次序拿到 0x40000741（见 d3d12_fake_rt.c）。 */
#define TEST_HALLOCATION 0x40000740u
#define TEST_HALLOCATION2 0x40000741u
#define TEST_HALLOCATION3 0x40000742u
/* 三块内存堆之后的第一块着色器可见描述符堆，内嵌堆拿到下一个句柄。 */
#define TEST_HALLOCATION4 0x40000743u
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_RT_RESOURCE2 0x40000743u
#define TEST_RT_RESOURCE3 0x40000745u

/* 运行时给的分页队列句柄：开发板走不到内存入口，没有实测取值，取一个不会被
 * 误当成空的值。 */
#define TEST_PAGING_QUEUE 0x60112233u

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
   d3d12_ddi_area_descriptors(&table_list);
   tables = table_list;
}

/* 只清假回调的调用记录、预设返回值与日志：已经建出的堆与缓冲留在私有内存里，
 * 用例之间只重置这些调用记录。 */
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

/* ---- 建堆与缓冲 ------------------------------------------------------------ */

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

static HRESULT
create_heap(void *heap_private, void *hrt_resource)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_heap_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hRTHeap.handle = hrt_resource;

   return core_table.pfnCreateHeapAndResource(
      make_device(), &desc, hHeap, hRTHeap, NULL, NULL, session, hResource);
}

/* CPU 能映射的堆：L0 池、写合并。让出要判映射计数，已让出的堆再映射要被拒绝，
 * 两者都只在 CPU 能映射的堆上走得到。 */
static HRESULT
create_cpu_heap(void *heap_private, void *hrt_resource)
{
   D3D12DDIARG_CREATEHEAP_0001 desc = board_heap_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hRTHeap.handle = hrt_resource;

   return core_table.pfnCreateHeapAndResource(
      make_device(), &desc, hHeap, hRTHeap, NULL, NULL, session, hResource);
}

static HRESULT
create_committed(void *heap_private, void *resource_private,
                 void *hrt_resource)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc();
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc = board_buffer_desc();
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hRTHeap.handle = hrt_resource;
   hResource.pDrvPrivate = resource_private;

   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc, NULL, session,
      hResource);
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

/* ---- 调用辅助 -------------------------------------------------------------- */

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
call_make_resident(D3D12DDI_HRTPAGINGQUEUE *queue, UINT num_adapters,
                   UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects,
                   D3DDDI_MAKERESIDENT_FLAGS flags, UINT64 *fence,
                   UINT *wait_mask){
   D3D12DDIARG_MAKERESIDENT_0001 desc;
   HRESULT hr;

   memset(&desc, 0, sizeof(desc));
   desc.NumAdapters = num_adapters;
   desc.pRTPagingQueue = queue;
   desc.NumObjects = num_objects;
   desc.pObjects = objects;
   desc.Flags = flags;
   desc.pPagingFenceValue = fence;
   desc.WaitMask = wait_mask != NULL ? *wait_mask : 0;

   hr = core_table.pfnMakeResident(make_device(), &desc);
   if (wait_mask != NULL)
      *wait_mask = desc.WaitMask;
   return hr;
}

/* 常用形状：一个适配器、一个运行时队列、旗标为 0。 */
static HRESULT
make_resident(UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects,
              UINT64 *fence, UINT *wait_mask)
{
   D3D12DDI_HRTPAGINGQUEUE queue;

   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)TEST_PAGING_QUEUE;
   return call_make_resident(&queue, 1, num_objects, objects,
                             make_resident_flags(0), fence, wait_mask);
}

static HRESULT
call_evict(UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects,
           D3DDDI_EVICT_FLAGS flags)
{
   D3D12DDIARG_EVICT desc;

   memset(&desc, 0, sizeof(desc));
   desc.NumObjects = num_objects;
   desc.pObjects = objects;
   desc.Flags = flags;
   return core_table.pfnEvict(make_device(), &desc);
}

static const struct d3d12_fake_rt_residency *
last_residency(void)
{
   return d3d12_fake_rt_residency(&rt,
                                  d3d12_fake_rt_residency_count(&rt) - 1);
}

static HRESULT
call_offer(UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects,
           D3DDDI_OFFER_PRIORITY priority)
{
   D3D12DDIARG_OFFERRESOURCES desc;

   memset(&desc, 0, sizeof(desc));
   desc.NumObjects = num_objects;
   desc.pObjects = objects;
   desc.Priority = priority;
   return core_table.pfnOfferResources(make_device(), &desc);
}

/* 常用形状：一个适配器、一个运行时队列。 */
static HRESULT
reclaim(UINT num_objects, const D3D12DDI_HANDLE_AND_TYPE *objects,
        BOOL *discarded, UINT64 *fence, UINT *wait_mask)
{
   D3D12DDIARG_RECLAIMRESOURCES_0001 desc;
   D3D12DDI_HRTPAGINGQUEUE queue;
   HRESULT hr;

   memset(&desc, 0, sizeof(desc));
   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)TEST_PAGING_QUEUE;
   desc.NumAdapters = 1;
   desc.pRTPagingQueue = &queue;
   desc.NumObjects = num_objects;
   desc.pObjects = objects;
   desc.pDiscarded = discarded;
   desc.pPagingFenceValue = fence;
   desc.WaitMask = wait_mask != NULL ? *wait_mask : 0;

   hr = core_table.pfnReclaimResources(make_device(), &desc);
   if (wait_mask != NULL)
      *wait_mask = desc.WaitMask;
   return hr;
}

static HRESULT
map_heap(void *heap_private, void **out_ptr)
{
   D3D12DDI_HHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_private;
   return core_table.pfnMapHeap(make_device(), hHeap, out_ptr);
}

static void
unmap_heap(void *heap_private)
{
   D3D12DDI_HHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_private;
   core_table.pfnUnmapHeap(make_device(), hHeap);
}

/* ---- 1. 按区填表 ----------------------------------------------------------- */

static void
case_table(void)
{
   reset_calls();

   CHECK(tables.device_core != NULL);
   CHECK(core_table.pfnMakeResident == d3d12_residency_make_resident);
   CHECK(core_table.pfnEvict == d3d12_residency_evict);
   CHECK(core_table.pfnOfferResources == d3d12_residency_offer);
   CHECK(core_table.pfnReclaimResources == d3d12_residency_reclaim);
   CHECK(core_table.pfnCalcPrivateHeapAndResourceSizes != NULL);
   CHECK(core_table.pfnCreateHeapAndResource != NULL);
   CHECK(core_table.pfnDestroyHeapAndResource != NULL);
   CHECK(core_table.pfnMapHeap != NULL);
   CHECK(core_table.pfnUnmapHeap != NULL);
}

/* ---- 2. 对象换算与去重 ----------------------------------------------------- */

static void
case_object_lists(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[3];
   UINT64 fence = 0;
   UINT mask = 0;

   /* 两个不同的堆：交两个分配，次序按对象列出。 */
   reset_calls();
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 1);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL);
      CHECK(rec->num_allocations == 2);
      CHECK(rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
      CHECK(rec->allocations[1] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
      CHECK(rec->paging_queue == (void *)TEST_PAGING_QUEUE);
      CHECK(rec->h_paging_queue == 0);
      CHECK(rec->priority_list_null == 1);
      CHECK(rec->flags == 0);
   }
   CHECK(mask == 0);

   /* 同一个堆重复出现：只交一次。 */
   reset_calls();
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(heap1_mem, D3D12DDI_HT_HEAP);
   CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }

   /* 资源与它所在的堆同时出现：两者换算出同一个分配，只交一次。 */
   reset_calls();
   objects[0] = object(resource_mem, D3D12DDI_HT_0012_RESOURCE);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }

   /* 只有资源：取它所在堆的分配。 */
   reset_calls();
   objects[0] = object(resource_mem, D3D12DDI_HT_0012_RESOURCE);
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }
}

/* ---- 3. 分页栅栏、WaitMask 与旗标 ------------------------------------------ */

static void
case_outputs(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[1];
   D3D12DDI_HRTPAGINGQUEUE queue;
   UINT64 fence;
   UINT mask;

   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);

   /* S_OK：栅栏值照收，等待位 0。 */
   reset_calls();
   d3d12_fake_rt_set_core_paging_fence(&rt, 0x1122334455667788ull);
   fence = 0;
   mask = 0xa5;
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(fence == 0x1122334455667788ull);
   CHECK(mask == 0);

   /* E_PENDING：栅栏值照收，等待位 1。 */
   reset_calls();
   d3d12_fake_rt_set_core_make_resident_hr(&rt, E_PENDING);
   d3d12_fake_rt_set_core_paging_fence(&rt, 0xABCDEF0123456789ull);
   fence = 0;
   mask = 0;
   CHECK(make_resident(1, objects, &fence, &mask) == E_PENDING);
   CHECK(fence == 0xABCDEF0123456789ull);
   CHECK(mask == 1);

   /* 旗标原样交给核心层。 */
   reset_calls();
   fence = 0;
   mask = 0;
   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)TEST_PAGING_QUEUE;
   CHECK(call_make_resident(&queue, 1, 1, objects,
                            make_resident_flags(3), &fence,
                            &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->flags == 3);
      CHECK(rec != NULL && rec->h_paging_queue == 0);
      CHECK(rec != NULL && rec->priority_list_null == 1);
   }
}

/* ---- 4. 参数与对象类型 ----------------------------------------------------- */

static void
case_arguments_and_types(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[2];
   D3D12DDI_HRTPAGINGQUEUE queue;
   D3D12DDIARG_MAKERESIDENT_0001 desc;
   UINT64 fence = 0;
   UINT mask = 0;

   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)TEST_PAGING_QUEUE;
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);

   /* NumAdapters 取 0 与 2：拒绝，不调核心层。 */
   reset_calls();
   CHECK(call_make_resident(&queue, 0, 1, objects,
                            make_resident_flags(0), &fence,
                            &mask) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("NumAdapters=0"));

   reset_calls();
   CHECK(call_make_resident(&queue, 2, 1, objects,
                            make_resident_flags(0), &fence,
                            &mask) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("NumAdapters=2"));

   /* NumObjects 为 0：不调核心层，栅栏值与等待位都写 0。 */
   reset_calls();
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(make_resident(0, NULL, &fence, &mask) == S_OK);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("NumObjects=0"));

   /* 描述为空、分页队列为空、栅栏值输出为空、对象数组为空。 */
   reset_calls();
   CHECK(core_table.pfnMakeResident(make_device(), NULL) == E_INVALIDARG);

   reset_calls();
   memset(&desc, 0, sizeof(desc));
   desc.NumAdapters = 1;
   desc.pRTPagingQueue = NULL;
   desc.NumObjects = 1;
   desc.pObjects = objects;
   desc.pPagingFenceValue = &fence;
   CHECK(core_table.pfnMakeResident(make_device(), &desc) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

   reset_calls();
   desc.pRTPagingQueue = &queue;
   desc.pPagingFenceValue = NULL;
   CHECK(core_table.pfnMakeResident(make_device(), &desc) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

   reset_calls();
   desc.pPagingFenceValue = &fence;
   desc.pObjects = NULL;
   CHECK(core_table.pfnMakeResident(make_device(), &desc) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

   /* 对象类型 24：已建成的着色器可见描述符堆接受，核心层收到内嵌堆的分配。 */
   reset_calls();
   objects[0] = object(dheap_sv, D3D12DDI_HT_DESCRIPTOR_HEAP);
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 1);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION4);
   }

   /* 对象类型 27：查询堆接受，与栅栏一样跳过（背后是 kmod 的内部分配）。 */
   reset_calls();
   objects[0] = object(query_heap_mem, D3D12DDI_HT_QUERY_HEAP);
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));
   CHECK(sink_contains("fences and query heaps"));

   reset_calls();
   objects[0] = object(heap1_mem, D3D12DDI_HT_COMMAND_QUEUE);
   CHECK(make_resident(1, objects, &fence, &mask) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("Type=19"));

   /* 空对象句柄、没建出的堆与资源。 */
   reset_calls();
   objects[0] = object(NULL, D3D12DDI_HT_HEAP);
   CHECK(make_resident(1, objects, &fence, &mask) == E_INVALIDARG);
   CHECK(sink_contains("NULL handle"));

   reset_calls();
   {
      uint64_t empty_heap[64];
      uint64_t empty_resource[64];

      memset(empty_heap, 0, sizeof(empty_heap));
      memset(empty_resource, 0, sizeof(empty_resource));
      objects[0] = object(empty_heap, D3D12DDI_HT_HEAP);
      CHECK(make_resident(1, objects, &fence, &mask) == E_INVALIDARG);
      CHECK(sink_contains("has not been created"));

      reset_calls();
      objects[0] = object(empty_resource, D3D12DDI_HT_0012_RESOURCE);
      CHECK(make_resident(1, objects, &fence, &mask) == E_INVALIDARG);
      CHECK(sink_contains("has not been created"));
   }

   /* 第二个对象是没建出的描述符堆：整批拒绝，核心层一次也不调。 */
   reset_calls();
   {
      unsigned char empty_dheap[64];

      memset(empty_dheap, 0, sizeof(empty_dheap));
      objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
      objects[1] = object(empty_dheap, D3D12DDI_HT_DESCRIPTOR_HEAP);
      CHECK(make_resident(2, objects, &fence, &mask) == E_INVALIDARG);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains("object 1 Type=24"));
      CHECK(sink_contains("has not been created"));
   }
}

/* ---- 5. 核心层回调的返回值 ------------------------------------------------- */

static void
case_callback_results(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[1];
   static const HRESULT results[] = {
      S_OK, E_PENDING, E_OUTOFMEMORY, DXGI_ERROR_DEVICE_REMOVED
   };
   HRESULT (APIENTRY *saved)(D3D12DDI_HRTDEVICE, D3D12DDI_HRTPAGINGQUEUE,
                             D3DDDI_MAKERESIDENT *);
   UINT64 fence;
   UINT mask;
   UINT i;

   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);

   for (i = 0; i < sizeof(results) / sizeof(results[0]); i++) {
      reset_calls();
      d3d12_device_clear_removed_for_test(&dev_mem);
      d3d12_fake_rt_set_core_make_resident_hr(&rt, results[i]);
      d3d12_fake_rt_set_core_paging_fence(&rt, 0x55AA55AA55AA55AAull);
      fence = 0xDEADBEEFDEADBEEFull;
      mask = 0x5;
      CHECK(make_resident(1, objects, &fence, &mask) == results[i]);
      if (results[i] == S_OK) {
         CHECK(fence == 0x55AA55AA55AA55AAull);
         CHECK(mask == 0);
      } else if (results[i] == E_PENDING) {
         CHECK(fence == 0x55AA55AA55AA55AAull);
         CHECK(mask == 1);
      } else {
         /* 失败时不改两个输出，与参考实现一致。 */
         CHECK(fence == 0xDEADBEEFDEADBEEFull);
         CHECK(mask == 0x5);
      }
      /* 移除码置设备的移除标志并记下回调名，其余返回码不置位。 */
      if (results[i] == DXGI_ERROR_DEVICE_REMOVED) {
         CHECK(d3d12_device_is_removed(&dev_mem));
         CHECK(dev_mem.removed_where != NULL &&
               strcmp(dev_mem.removed_where, "pfnMakeResidentCb") == 0);
      } else {
         CHECK(!d3d12_device_is_removed(&dev_mem));
      }
   }
   d3d12_device_clear_removed_for_test(&dev_mem);

   /* 回调表缺项：回 E_FAIL，写原因。 */
   reset_calls();
   saved = dev_mem.um_callbacks.pfnMakeResidentCb;
   dev_mem.um_callbacks.pfnMakeResidentCb = NULL;
   CHECK(make_resident(1, objects, &fence, &mask) == E_FAIL);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("no pfnMakeResidentCb"));
   dev_mem.um_callbacks.pfnMakeResidentCb = saved;
}

/* ---- 6. 逐出 --------------------------------------------------------------- */

static void
case_evict(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[2];
   D3D12DDIARG_EVICT desc;

   /* 两个堆：两个分配；Flags 原样。 */
   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   CHECK(call_evict(2, objects,
                    evict_flags(1)) == S_OK);
   CHECK(!d3d12_device_is_removed(&dev_mem));
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 2);
      CHECK(rec != NULL && rec->flags == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
      CHECK(rec != NULL &&
            rec->allocations[1] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
      CHECK(rec != NULL && rec->paging_queue == NULL);
   }

   /* 同一个堆重复列出：只交一次。 */
   reset_calls();
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(heap1_mem, D3D12DDI_HT_HEAP);
   CHECK(call_evict(2, objects,
                    evict_flags(0)) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
   }

   /* 资源与它的堆一起出现：只交一次。 */
   reset_calls();
   objects[0] = object(resource_mem, D3D12DDI_HT_0012_RESOURCE);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   CHECK(call_evict(2, objects,
                    evict_flags(0)) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }

   /* NumObjects 为 0：S_OK，不调核心层。 */
   reset_calls();
   CHECK(call_evict(0, NULL, evict_flags(0)) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("NumObjects=0"));

   /* 回调返回值原样交回；移除码置设备的移除标志并记下回调名，其余不置位。 */
   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_rt_set_core_evict_hr(&rt, E_OUTOFMEMORY);
   CHECK(call_evict(1, objects, evict_flags(0)) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("pfnEvictCb failed"));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_rt_set_core_evict_hr(&rt, E_PENDING);
   CHECK(call_evict(1, objects, evict_flags(0)) == E_PENDING);
   CHECK(!d3d12_device_is_removed(&dev_mem));

   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_rt_set_core_evict_hr(&rt, DXGI_ERROR_DEVICE_REMOVED);
   CHECK(call_evict(1, objects, evict_flags(0)) ==
         DXGI_ERROR_DEVICE_REMOVED);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "pfnEvictCb") == 0);

   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_rt_set_core_evict_hr(&rt, D3DDDIERR_DEVICEREMOVED);
   CHECK(call_evict(1, objects, evict_flags(0)) == D3DDDIERR_DEVICEREMOVED);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "pfnEvictCb") == 0);
   d3d12_fake_rt_set_core_evict_hr(&rt, S_OK);
   d3d12_device_clear_removed_for_test(&dev_mem);

   /* 描述为空、对象数组为空、对象类型不认识、回调表缺项。 */
   reset_calls();
   CHECK(core_table.pfnEvict(make_device(), NULL) == E_INVALIDARG);

   reset_calls();
   memset(&desc, 0, sizeof(desc));
   desc.NumObjects = 1;
   desc.pObjects = NULL;
   CHECK(core_table.pfnEvict(make_device(), &desc) == E_INVALIDARG);

   /* 对象类型 27：查询堆接受，与栅栏一样跳过。 */
   reset_calls();
   objects[0] = object(query_heap_mem, D3D12DDI_HT_QUERY_HEAP);
   CHECK(call_evict(1, objects, evict_flags(0)) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   /* 回调表缺项用例回到普通堆：查询堆的一批在判回调之前就按没有对象返回。 */
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   {
      HRESULT (APIENTRY *saved)(D3D12DDI_HRTDEVICE, const D3DDDICB_EVICT *);

      saved = dev_mem.um_callbacks.pfnEvictCb;
      dev_mem.um_callbacks.pfnEvictCb = NULL;
      CHECK(call_evict(1, objects, evict_flags(0)) == E_FAIL);
      CHECK(sink_contains("no pfnEvictCb"));
      dev_mem.um_callbacks.pfnEvictCb = saved;
   }
}

/* ---- 8. 让出 --------------------------------------------------------------- */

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

static void
case_offer(void)
{
   static const D3DDDI_OFFER_PRIORITY accepted[] = {
      D3DDDI_OFFER_PRIORITY_LOW,
      D3DDDI_OFFER_PRIORITY_NORMAL,
      D3DDDI_OFFER_PRIORITY_HIGH,
      D3DDDI_OFFER_PRIORITY_AUTO,
   };
   static const D3DDDI_OFFER_PRIORITY rejected[] = {
      D3DDDI_OFFER_PRIORITY_NONE,
      (D3DDDI_OFFER_PRIORITY)5,
   };
   D3D12DDI_HANDLE_AND_TYPE objects[2];
   BOOL discarded[2];
   UINT64 fence = 0;
   UINT mask = 0;
   void *ptr = NULL;
   unsigned i;

   /* Priority 0（NONE，不让出）与 5（越界）拒绝，不调核心层。 */
   objects[0] = object(heap3_mem, D3D12DDI_HT_HEAP);
   for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      reset_calls();
      CHECK(call_offer(1, objects, rejected[i]) == E_INVALIDARG);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains("Priority="));
   }

   /* Priority 1～4 接受，优先级原样交给核心层。 */
   for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
      reset_calls();
      CHECK(call_offer(1, objects, accepted[i]) == S_OK);
      {
         const struct d3d12_fake_rt_residency *rec = last_residency();

         CHECK(rec != NULL && strcmp(rec->name, "pfnOfferAllocationsCb") == 0);
         CHECK(rec != NULL && rec->num_allocations == 1);
         CHECK(rec != NULL && rec->allocations[0] ==
                                      (D3DKMT_HANDLE)TEST_HALLOCATION3);
         CHECK(rec != NULL && rec->priority == (UINT)accepted[i]);
         CHECK(rec != NULL && rec->paging_queue == NULL);
      }
      CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap3_mem));
      CHECK(memory_call_name_count("memory:offer") == 1);
   }
   reset_calls();
   CHECK(reclaim(1, objects, discarded, &fence, &mask) == S_OK);
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap3_mem));

   /* 两个堆：两个分配，次序按对象列出。 */
   reset_calls();
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   CHECK(call_offer(2, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 2);
      CHECK(rec != NULL && rec->allocations[0] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION);
      CHECK(rec != NULL && rec->allocations[1] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }
   CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));
   CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap2_mem));
   reset_calls();
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);

   /* 资源与它所在的堆同时出现：换算出同一个分配，只交一次。 */
   reset_calls();
   objects[0] = object(resource_mem, D3D12DDI_HT_0012_RESOURCE);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   CHECK(call_offer(2, objects, D3DDDI_OFFER_PRIORITY_HIGH) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL && rec->allocations[0] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }
   reset_calls();
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);

   /* 映射计数不为 0 的堆不让出：拒绝并写出计数。 */
   reset_calls();
   objects[0] = object(heap3_mem, D3D12DDI_HT_HEAP);
   CHECK(map_heap(heap3_mem, &ptr) == S_OK);
   CHECK(ptr != NULL);
   CHECK(d3d12_heap_map_count((const struct d3d12_heap *)heap3_mem) == 1);
   CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_LOW) == E_INVALIDARG);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map count=1"));
   unmap_heap(heap3_mem);

   /* 让出成功之后不能再映射；收回之后可以。 */
   reset_calls();
   objects[0] = object(heap3_mem, D3D12DDI_HT_HEAP);
   CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_LOW) == S_OK);
   reset_calls();
   ptr = NULL;
   CHECK(map_heap(heap3_mem, &ptr) == E_INVALIDARG);
   CHECK(sink_contains("is offered"));
   reset_calls();
   fence = 0;
   mask = 0;
   CHECK(reclaim(1, objects, discarded, &fence, &mask) == S_OK);
   reset_calls();
   ptr = NULL;
   CHECK(map_heap(heap3_mem, &ptr) == S_OK);
   CHECK(ptr != NULL);
   unmap_heap(heap3_mem);

   /* 参数：描述为空、对象数组为空、对象类型不认识、空句柄、没建出的堆。 */
   reset_calls();
   CHECK(core_table.pfnOfferResources(make_device(), NULL) == E_INVALIDARG);

   reset_calls();
   CHECK(call_offer(1, NULL, D3DDDI_OFFER_PRIORITY_LOW) == E_INVALIDARG);
   CHECK(sink_contains("but pObjects is NULL"));

   /* 对象类型 27：查询堆不让出，与栅栏一样跳过。 */
   reset_calls();
   objects[0] = object(query_heap_mem, D3D12DDI_HT_QUERY_HEAP);
   CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_LOW) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   objects[0] = object(NULL, D3D12DDI_HT_HEAP);
   CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_LOW) == E_INVALIDARG);
   CHECK(sink_contains("NULL handle"));

   reset_calls();
   {
      uint64_t empty_heap[64];

      memset(empty_heap, 0, sizeof(empty_heap));
      objects[0] = object(empty_heap, D3D12DDI_HT_HEAP);
      CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_LOW) == E_INVALIDARG);
      CHECK(sink_contains("has not been created"));
   }

   /* NumObjects 为 0：S_OK，不调核心层。 */
   reset_calls();
   CHECK(call_offer(0, NULL, D3DDDI_OFFER_PRIORITY_LOW) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("NumObjects=0"));

   /* 核心层回调回四种码：S_OK 让出成功；其余（含 E_PENDING）按失败处理并回滚，
    * 堆不算已让出。移除码（DXGI 与 D3DDDI 各一）置设备的移除标志并记下回调名，
    * 其余返回码不置位。 */
   {
      static const HRESULT results[] = {
         E_PENDING, E_OUTOFMEMORY, DXGI_ERROR_DEVICE_REMOVED,
         D3DDDIERR_DEVICEREMOVED
      };

      objects[0] = object(heap3_mem, D3D12DDI_HT_HEAP);
      for (i = 0; i < sizeof(results) / sizeof(results[0]); i++) {
         reset_calls();
         d3d12_device_clear_removed_for_test(&dev_mem);
         d3d12_fake_rt_set_core_offer_hr(&rt, results[i]);
         CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_NORMAL) ==
               results[i]);
         CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap3_mem));
         CHECK(memory_call_name_count("memory:offer") == 1);
         CHECK(memory_call_name_count("memory:reclaim") == 1);
         if (results[i] == DXGI_ERROR_DEVICE_REMOVED ||
             results[i] == D3DDDIERR_DEVICEREMOVED) {
            CHECK(d3d12_device_is_removed(&dev_mem));
            CHECK(dev_mem.removed_where != NULL &&
                  strcmp(dev_mem.removed_where, "pfnOfferAllocationsCb") == 0);
         } else {
            CHECK(!d3d12_device_is_removed(&dev_mem));
         }
      }
      d3d12_device_clear_removed_for_test(&dev_mem);

      reset_calls();
      CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
      CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap3_mem));
      reset_calls();
      CHECK(reclaim(1, objects, discarded, &fence, &mask) == S_OK);
   }

   /* 回调表缺项：回 E_FAIL，写原因，不建 BO 状态。 */
   reset_calls();
   {
      HRESULT (APIENTRY *saved)(
         D3D12DDI_HRTDEVICE, CONST D3D12DDICB_OFFERALLOCATIONS *);

      saved = dev_mem.um_callbacks.pfnOfferAllocationsCb;
      dev_mem.um_callbacks.pfnOfferAllocationsCb = NULL;
      objects[0] = object(heap3_mem, D3D12DDI_HT_HEAP);
      CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == E_FAIL);
      CHECK(memory_call_name_count("memory:offer") == 0);
      CHECK(sink_contains("no pfnOfferAllocationsCb"));
      dev_mem.um_callbacks.pfnOfferAllocationsCb = saved;
   }
}

/* ---- 9. 收回 --------------------------------------------------------------- */

static void
case_reclaim(void)
{
   static const D3DDDI_OFFER_PRIORITY offer_priority =
      D3DDDI_OFFER_PRIORITY_NORMAL;
   D3D12DDI_HANDLE_AND_TYPE objects[3];
   D3D12DDIARG_RECLAIMRESOURCES_0001 desc;
   D3D12DDI_HRTPAGINGQUEUE queue;
   BOOL discarded[3];
   UINT64 fence;
   UINT mask;

   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);

   /* S_OK：逐对象回填三态混合的结果；栅栏值照收、等待位 0；两个堆都清掉已让出
    * 位。分配 1 被丢弃、分配 0 内容完好。 */
   reset_calls();
   CHECK(call_offer(2, objects, offer_priority) == S_OK);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, FALSE);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 1, TRUE);
   d3d12_fake_rt_set_core_reclaim_fence(&rt, 0x1122334455667788ull);
   discarded[0] = 0xA5;
   discarded[1] = 0xA5;
   fence = 0;
   mask = 0x5;
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);
   CHECK(fence == 0x1122334455667788ull);
   CHECK(mask == 0);
   CHECK(discarded[0] == FALSE);
   CHECK(discarded[1] == TRUE);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL &&
            strcmp(rec->name, "pfnReclaimAllocations2Cb") == 0);
      CHECK(rec != NULL && rec->paging_queue == (void *)TEST_PAGING_QUEUE);
      CHECK(rec != NULL && rec->num_allocations == 2);
      CHECK(rec != NULL && rec->discarded_null == 0);
      CHECK(rec != NULL && rec->allocations[0] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION);
      CHECK(rec != NULL && rec->allocations[1] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap2_mem));

   /* E_PENDING：栅栏值照收、等待位 1，BO 也不再算已让出。 */
   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   CHECK(call_offer(2, objects, offer_priority) == S_OK);
   d3d12_fake_rt_set_core_reclaim_hr(&rt, E_PENDING);
   d3d12_fake_rt_set_core_reclaim_fence(&rt, 0xABCDEF0123456789ull);
   fence = 0;
   mask = 0;
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == E_PENDING);
   CHECK(fence == 0xABCDEF0123456789ull);
   CHECK(mask == 1);
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   /* 失败：不改栅栏值、等待位与 pDiscarded，也不清已让出位。 */
   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   CHECK(call_offer(2, objects, offer_priority) == S_OK);
   d3d12_fake_rt_set_core_reclaim_hr(&rt, E_OUTOFMEMORY);
   discarded[0] = 0x11;
   discarded[1] = 0x22;
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x3;
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == E_OUTOFMEMORY);
   CHECK(fence == 0xDEADBEEFDEADBEEFull);
   CHECK(mask == 0x3);
   CHECK(discarded[0] == 0x11 && discarded[1] == 0x22);
   CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));
   CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap2_mem));
   CHECK(sink_contains("the BOs stay offered"));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_rt_set_core_reclaim_hr(&rt, DXGI_ERROR_DEVICE_REMOVED);
   CHECK(reclaim(2, objects, discarded, &fence, &mask) ==
         DXGI_ERROR_DEVICE_REMOVED);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "pfnReclaimAllocations2Cb") == 0);

   reset_calls();
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_rt_set_core_reclaim_hr(&rt, D3DDDIERR_DEVICEREMOVED);
   CHECK(reclaim(2, objects, discarded, &fence, &mask) ==
         D3DDDIERR_DEVICEREMOVED);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "pfnReclaimAllocations2Cb") == 0);

   d3d12_fake_rt_set_core_reclaim_hr(&rt, S_OK);
   d3d12_device_clear_removed_for_test(&dev_mem);
   reset_calls();
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);

   /* 资源与它的堆同时出现：核心层只收回一个分配，结果按去重映射回两个对象。 */
   reset_calls();
   objects[0] = object(resource_mem, D3D12DDI_HT_0012_RESOURCE);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   CHECK(call_offer(2, objects, offer_priority) == S_OK);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, TRUE);
   discarded[0] = 0xA5;
   discarded[1] = 0xA5;
   fence = 0;
   mask = 0x5;
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL && rec->allocations[0] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }
   CHECK(discarded[0] == TRUE && discarded[1] == TRUE);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, FALSE);

   /* 三个堆：三个分配，丢弃结果逐项混合（真、假、真）。 */
   reset_calls();
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   objects[2] = object(heap3_mem, D3D12DDI_HT_HEAP);
   CHECK(call_offer(3, objects, offer_priority) == S_OK);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, TRUE);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 1, FALSE);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 2, TRUE);
   discarded[0] = 0xA5;
   discarded[1] = 0xA5;
   discarded[2] = 0xA5;
   fence = 0;
   mask = 0x5;
   CHECK(reclaim(3, objects, discarded, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 3);
      CHECK(rec != NULL && rec->allocations[0] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION);
      CHECK(rec != NULL && rec->allocations[1] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION2);
      CHECK(rec != NULL && rec->allocations[2] ==
                                   (D3DKMT_HANDLE)TEST_HALLOCATION3);
   }
   CHECK(discarded[0] == TRUE);
   CHECK(discarded[1] == FALSE);
   CHECK(discarded[2] == TRUE);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, FALSE);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 2, FALSE);

   /* NumObjects 为 0：不调核心层，栅栏值与等待位都写 0。 */
   reset_calls();
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(reclaim(0, NULL, NULL, &fence, &mask) == S_OK);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("NumObjects=0"));

   /* 参数：描述为空、NumAdapters 0 与 2、分页队列为空、栅栏值输出为空、
    * pDiscarded 为空、对象数组为空、对象类型不认识。 */
   reset_calls();
   CHECK(core_table.pfnReclaimResources(make_device(), NULL) == E_INVALIDARG);

   memset(&desc, 0, sizeof(desc));
   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)TEST_PAGING_QUEUE;
   desc.NumAdapters = 1;
   desc.pRTPagingQueue = &queue;
   desc.NumObjects = 1;
   desc.pObjects = objects;
   desc.pDiscarded = discarded;
   desc.pPagingFenceValue = &fence;

   reset_calls();
   desc.NumAdapters = 0;
   CHECK(core_table.pfnReclaimResources(make_device(), &desc) == E_INVALIDARG);
   CHECK(sink_contains("NumAdapters=0"));
   reset_calls();
   desc.NumAdapters = 2;
   CHECK(core_table.pfnReclaimResources(make_device(), &desc) == E_INVALIDARG);
   CHECK(sink_contains("NumAdapters=2"));
   desc.NumAdapters = 1;

   reset_calls();
   desc.pRTPagingQueue = NULL;
   CHECK(core_table.pfnReclaimResources(make_device(), &desc) == E_INVALIDARG);
   CHECK(sink_contains("pRTPagingQueue is NULL"));
   desc.pRTPagingQueue = &queue;

   reset_calls();
   desc.pPagingFenceValue = NULL;
   CHECK(core_table.pfnReclaimResources(make_device(), &desc) == E_INVALIDARG);
   CHECK(sink_contains("pPagingFenceValue is NULL"));
   desc.pPagingFenceValue = &fence;

   reset_calls();
   desc.pDiscarded = NULL;
   CHECK(core_table.pfnReclaimResources(make_device(), &desc) == E_INVALIDARG);
   CHECK(sink_contains("pDiscarded is NULL"));
   desc.pDiscarded = discarded;

   reset_calls();
   desc.pObjects = NULL;
   CHECK(core_table.pfnReclaimResources(make_device(), &desc) == E_INVALIDARG);
   CHECK(sink_contains("but pObjects is NULL"));
   desc.pObjects = objects;

   /* 对象类型 27：查询堆接受，与栅栏一样跳过，丢弃结果写 FALSE。这一组直接带
    * desc 调用，等待位看 desc.WaitMask（reclaim 辅助才把它抄回 mask）。 */
   reset_calls();
   objects[0] = object(query_heap_mem, D3D12DDI_HT_QUERY_HEAP);
   discarded[0] = 0xA5;
   fence = 0xDEADBEEFDEADBEEFull;
   desc.WaitMask = 0x5;
   CHECK(core_table.pfnReclaimResources(make_device(), &desc) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(discarded[0] == FALSE);
   CHECK(fence == 0);
   CHECK(desc.WaitMask == 0);
   CHECK(sink_contains("map to 0 allocations"));

   /* 回调表缺项：回 E_FAIL，写原因。 */
   reset_calls();
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   {
      HRESULT (APIENTRY *saved)(
         D3D12DDI_HRTDEVICE, D3D12DDI_HRTPAGINGQUEUE,
         D3D12DDICB_RECLAIMALLOCATIONS2 *);

      saved = dev_mem.um_callbacks.pfnReclaimAllocations2Cb;
      dev_mem.um_callbacks.pfnReclaimAllocations2Cb = NULL;
      CHECK(core_table.pfnReclaimResources(make_device(), &desc) == E_FAIL);
      CHECK(sink_contains("no pfnReclaimAllocations2Cb"));
      dev_mem.um_callbacks.pfnReclaimAllocations2Cb = saved;
   }
}

/* ---- 11. 描述符堆 ---------------------------------------------------------- */

static HRESULT
create_dheap(unsigned type, unsigned flags, unsigned char **out)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;
   HRESULT hr;

   *out = NULL;
   memset(&desc, 0, sizeof(desc));
   desc.Type = (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type;
   desc.NumDescriptors = 4;
   desc.Flags = (D3D12DDI_DESCRIPTOR_HEAP_FLAGS)flags;
   desc.NodeMask = 1;
   if ((flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0)
      d3d12_fake_backend_set_writable_mapping(1);
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(), &desc);
   if (bytes == 0)
      return E_FAIL;
   *out = (unsigned char *)calloc(1, bytes);
   if (*out == NULL)
      return E_OUTOFMEMORY;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = *out;
   hr = core_table.pfnCreateDescriptorHeap(make_device(), &desc, hHeap);
   if (FAILED(hr)) {
      free(*out);
      *out = NULL;
   }
   return hr;
}

static void
destroy_dheap(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   if (mem == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
   free(mem);
}

static void
check_allocs(UINT expect_n, D3DKMT_HANDLE a, D3DKMT_HANDLE b)
{
   const struct d3d12_fake_rt_residency *rec = last_residency();

   CHECK(rec != NULL && rec->num_allocations == expect_n);
   if (expect_n >= 1)
      CHECK(rec != NULL && rec->allocations[0] == a);
   if (expect_n >= 2)
      CHECK(rec != NULL && rec->allocations[1] == b);
}

/* 驻留与逐出应看到 resident_n 个分配；让出与收回不交出描述符堆。with_heap 非 0
 * 时让出与收回还带一块普通堆，核心层只收到那一块的分配，收回时描述符堆的丢弃
 * 结果仍是 FALSE、普通堆照收 TRUE。offer_heap 非空时，在让出返回后、下一次
 * 清日志之前核对该堆的“不让出”行。 */
static void
run_dheap_ops(const D3D12DDI_HANDLE_AND_TYPE *objects, UINT n,
              UINT resident_n, D3DKMT_HANDLE a, D3DKMT_HANDLE b,
              int with_heap, D3DKMT_HANDLE heap_alloc, UINT heap_index,
              void *offer_heap)
{
   BOOL discarded[4];
   UINT64 fence;
   UINT mask;
   UINT i;

   reset_calls();
   fence = 0;
   mask = 0;
   CHECK(make_resident(n, objects, &fence, &mask) == S_OK);
   if (resident_n == 0) {
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(fence == 0);
      CHECK(mask == 0);
      CHECK(sink_contains("map to 0 allocations"));
   } else {
      check_allocs(resident_n, a, b);
   }

   reset_calls();
   CHECK(call_evict(n, objects, evict_flags(0)) == S_OK);
   if (resident_n == 0) {
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains("map to 0 allocations"));
   } else {
      check_allocs(resident_n, a, b);
   }

   reset_calls();
   CHECK(call_offer(n, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   if (!with_heap) {
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains("map to 0 allocations"));
   } else {
      check_allocs(1, heap_alloc, 0);
   }
   if (offer_heap != NULL) {
      char line[160];

      snprintf(line, sizeof(line),
               "descriptor heap %p is not offered (it stays mapped for "
               "descriptor writes)",
               offer_heap);
      CHECK(sink_contains(line));
   }

   reset_calls();
   if (with_heap)
      d3d12_fake_rt_set_reclaim_discarded(&rt, 0, TRUE);
   for (i = 0; i < n; i++)
      discarded[i] = 0xA5;
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(reclaim(n, objects, discarded, &fence, &mask) == S_OK);
   for (i = 0; i < n; i++) {
      if (with_heap && i == heap_index)
         CHECK(discarded[i] == TRUE);
      else
         CHECK(discarded[i] == FALSE);
   }
   if (!with_heap) {
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(fence == 0);
      CHECK(mask == 0);
   } else {
      check_allocs(1, heap_alloc, 0);
      d3d12_fake_rt_set_reclaim_discarded(&rt, 0, FALSE);
   }
}

static void
case_descriptor_heap(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[4];
   const struct d3d12_heap *embedded;
   struct d3d12_caps_switches in;
   struct d3d12_caps_switch_state sw;
   unsigned char buf[sizeof(D3D12DDI_OPTIONS_DATA_0102)];
   D3D12DDIARG_GETCAPS caps;
   D3D12DDI_OPTIONS_DATA_0102 *data;

   embedded = d3d12_descriptor_heap_embedded(
      (const struct d3d12_descriptor_heap *)dheap_sv);
   CHECK(embedded != NULL);
   CHECK(d3d12_heap_allocation(embedded) == (D3DKMT_HANDLE)TEST_HALLOCATION4);
   CHECK(d3d12_descriptor_heap_embedded(
            (const struct d3d12_descriptor_heap *)dheap_cpu) == NULL);
   CHECK(d3d12_descriptor_heap_embedded(
            (const struct d3d12_descriptor_heap *)dheap_rtv) == NULL);
   CHECK(d3d12_descriptor_heap_embedded(
            (const struct d3d12_descriptor_heap *)dheap_dsv) == NULL);

   /* 只有着色器可见描述符堆：驻留与逐出交内嵌堆的分配，让出与收回不交。
    * 这一次让出是本设备第一次跳过描述符堆，日志写出该堆的地址。 */
   objects[0] = object(dheap_sv, D3D12DDI_HT_DESCRIPTOR_HEAP);
   run_dheap_ops(objects, 1, 1, (D3DKMT_HANDLE)TEST_HALLOCATION4, 0, 0, 0, 0,
                 dheap_sv);
   reset_calls();
   CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   CHECK(!sink_contains("is not offered"));

   /* 只有 CPU 侧、RTV、DSV：四次入口都不调核心层。 */
   objects[0] = object(dheap_cpu, D3D12DDI_HT_DESCRIPTOR_HEAP);
   objects[1] = object(dheap_rtv, D3D12DDI_HT_DESCRIPTOR_HEAP);
   objects[2] = object(dheap_dsv, D3D12DDI_HT_DESCRIPTOR_HEAP);
   run_dheap_ops(objects, 3, 0, 0, 0, 0, 0, 0, NULL);

   /* 描述符堆与普通堆混排。驻留两个分配；让出只交普通堆。 */
   objects[0] = object(dheap_sv, D3D12DDI_HT_DESCRIPTOR_HEAP);
   objects[1] = object(heap1_mem, D3D12DDI_HT_HEAP);
   run_dheap_ops(objects, 2, 2, (D3DKMT_HANDLE)TEST_HALLOCATION4,
                 (D3DKMT_HANDLE)TEST_HALLOCATION, 1,
                 (D3DKMT_HANDLE)TEST_HALLOCATION, 1, NULL);

   /* 与缓冲资源混排。资源的分配是它所在堆的句柄。 */
   objects[0] = object(dheap_sv, D3D12DDI_HT_DESCRIPTOR_HEAP);
   objects[1] = object(resource_mem, D3D12DDI_HT_0012_RESOURCE);
   run_dheap_ops(objects, 2, 2, (D3DKMT_HANDLE)TEST_HALLOCATION4,
                 (D3DKMT_HANDLE)TEST_HALLOCATION2, 1,
                 (D3DKMT_HANDLE)TEST_HALLOCATION2, 1, NULL);

   /* CPU 侧堆与着色器可见堆混排。核心层只收到着色器可见堆的分配。 */
   objects[0] = object(dheap_cpu, D3D12DDI_HT_DESCRIPTOR_HEAP);
   objects[1] = object(dheap_sv, D3D12DDI_HT_DESCRIPTOR_HEAP);
   run_dheap_ops(objects, 2, 1, (D3DKMT_HANDLE)TEST_HALLOCATION4, 0, 0, 0, 0,
                 NULL);

   /* 描述符堆与它的内嵌堆一起列出：同一个分配只交一次。 */
   objects[0] = object(dheap_sv, D3D12DDI_HT_DESCRIPTOR_HEAP);
   objects[1] = object((void *)embedded, D3D12DDI_HT_HEAP);
   reset_calls();
   {
      UINT64 fence = 0;
      UINT mask = 0;

      CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
      check_allocs(1, (D3DKMT_HANDLE)TEST_HALLOCATION4, 0);
   }

   /* 1082 的回答与布局常量相等，摘要串的数字不变。开关原文先清零：判定会读
    * level、compute_only 与 markers 三项，未用的指针不能是未初始化的值。 */
   memset(&in, 0, sizeof(in));
   in.level = NULL;
   in.compute_only = NULL;
   d3d12_caps_switches_decide(&in, &sw);
   memset(buf, 0, sizeof(buf));
   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_OPTIONS_0102;
   caps.pData = buf;
   caps.DataSize = sizeof(buf);
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   data = (D3D12DDI_OPTIONS_DATA_0102 *)buf;
   CHECK(data->MaxSamplerDescriptorHeapSize ==
         D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS);
   CHECK(data->MaxSamplerDescriptorHeapSizeWithStaticSamplers ==
         D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS_WITH_STATIC);
   CHECK(data->MaxViewDescriptorHeapSize ==
         D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS);
   CHECK(data->SupportedSampleCountsWithNoOutputs == 0);
   CHECK(D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS == 4080u);
   CHECK(D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS_WITH_STATIC == 2048u);
   CHECK(D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS == 1000000u);
}

/* ---- 10. 栅栏（没有分配的对象） -------------------------------------------- */

static void
case_fence(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[3];
   BOOL discarded[3];
   UINT64 fence;
   UINT mask;

   /* 只有栅栏：四个入口都不调核心层。驻留与收回把栅栏值与等待位写 0，收回把
    * 丢弃结果写 FALSE。 */
   objects[0] = object(fence_mem, D3D12DDI_HT_FENCE);

   reset_calls();
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   CHECK(call_evict(1, objects, evict_flags(0)) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   discarded[0] = 0xA5;
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(reclaim(1, objects, discarded, &fence, &mask) == S_OK);
   CHECK(discarded[0] == FALSE);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   /* 栅栏与堆混排：核心层只收到堆的分配。四个入口各一遍。 */
   objects[0] = object(fence_mem, D3D12DDI_HT_FENCE);
   objects[1] = object(heap1_mem, D3D12DDI_HT_HEAP);

   reset_calls();
   CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }

   reset_calls();
   CHECK(call_evict(2, objects, evict_flags(0)) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }

   reset_calls();
   CHECK(call_offer(2, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }
   CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));

   /* 收回：核心层把分配 0 报为已丢弃，堆照收 TRUE，栅栏仍写 FALSE。 */
   reset_calls();
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, TRUE);
   discarded[0] = 0xA5;
   discarded[1] = 0xA5;
   fence = 0;
   mask = 0x5;
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);
   CHECK(discarded[0] == FALSE);
   CHECK(discarded[1] == TRUE);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, FALSE);

   /* 栅栏与资源混排：资源换算出它所在堆的分配（第二个堆）。 */
   objects[0] = object(resource_mem, D3D12DDI_HT_0012_RESOURCE);
   objects[1] = object(fence_mem, D3D12DDI_HT_FENCE);

   reset_calls();
   CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }

   reset_calls();
   CHECK(call_evict(2, objects, evict_flags(0)) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }

   reset_calls();
   CHECK(call_offer(2, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }

   reset_calls();
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, TRUE);
   discarded[0] = 0xA5;
   discarded[1] = 0xA5;
   fence = 0;
   mask = 0x5;
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);
   CHECK(discarded[0] == TRUE);
   CHECK(discarded[1] == FALSE);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, FALSE);

   /* 栅栏夹在两个堆之间：分配次序按非栅栏对象列出，去重不受栅栏影响。 */
   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(fence_mem, D3D12DDI_HT_FENCE);
   objects[2] = object(heap2_mem, D3D12DDI_HT_HEAP);

   reset_calls();
   CHECK(make_resident(3, objects, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 2);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
      CHECK(rec != NULL &&
            rec->allocations[1] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
   }
}

/* ---- 12. 查询堆（背后是 kmod 的内部分配，按栅栏的做法跳过） ---------------- */

static void
case_query_heap(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[3];
   BOOL discarded[3];
   UINT64 fence;
   UINT mask;

   /* 只有查询堆：四个入口都不调核心层。驻留与收回把栅栏值与等待位写 0，收回
    * 把丢弃结果写 FALSE。 */
   objects[0] = object(query_heap_mem, D3D12DDI_HT_QUERY_HEAP);

   reset_calls();
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));
   CHECK(sink_contains("fences and query heaps"));

   reset_calls();
   CHECK(call_evict(1, objects, evict_flags(0)) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   discarded[0] = 0xA5;
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(reclaim(1, objects, discarded, &fence, &mask) == S_OK);
   CHECK(discarded[0] == FALSE);
   CHECK(fence == 0);
   CHECK(mask == 0);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   /* 查询堆与堆混排：核心层只收到堆的分配。四个入口各一遍。 */
   objects[0] = object(query_heap_mem, D3D12DDI_HT_QUERY_HEAP);
   objects[1] = object(heap1_mem, D3D12DDI_HT_HEAP);

   reset_calls();
   CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }

   reset_calls();
   CHECK(call_evict(2, objects, evict_flags(0)) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }

   reset_calls();
   CHECK(call_offer(2, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }
   CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));

   /* 收回：核心层把分配 0 报为已丢弃，堆照收 TRUE，查询堆仍写 FALSE。 */
   reset_calls();
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, TRUE);
   discarded[0] = 0xA5;
   discarded[1] = 0xA5;
   fence = 0;
   mask = 0x5;
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);
   CHECK(discarded[0] == FALSE);
   CHECK(discarded[1] == TRUE);
   {
      const struct d3d12_fake_rt_residency *rec = last_residency();

      CHECK(rec != NULL && rec->num_allocations == 1);
      CHECK(rec != NULL &&
            rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
   }
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));
   d3d12_fake_rt_set_reclaim_discarded(&rt, 0, FALSE);

   /* 查询堆与着色器可见描述符堆混排：驻留与逐出交描述符堆内嵌堆的分配；让出
    * 与收回两者都不交出，丢弃结果都写 FALSE。 */
   objects[0] = object(query_heap_mem, D3D12DDI_HT_QUERY_HEAP);
   objects[1] = object(dheap_sv, D3D12DDI_HT_DESCRIPTOR_HEAP);

   reset_calls();
   fence = 0;
   mask = 0;
   CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
   check_allocs(1, (D3DKMT_HANDLE)TEST_HALLOCATION4, 0);

   reset_calls();
   CHECK(call_evict(2, objects, evict_flags(0)) == S_OK);
   check_allocs(1, (D3DKMT_HANDLE)TEST_HALLOCATION4, 0);

   reset_calls();
   CHECK(call_offer(2, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("map to 0 allocations"));

   reset_calls();
   discarded[0] = 0xA5;
   discarded[1] = 0xA5;
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(reclaim(2, objects, discarded, &fence, &mask) == S_OK);
   CHECK(discarded[0] == FALSE);
   CHECK(discarded[1] == FALSE);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(fence == 0);
   CHECK(mask == 0);
}

/* ---- 13. 对象类型表与一遍换算 ---------------------------------------------- */

/* 每种对象类型按表换算：命令分配器、0040 版起的命令池、管线状态与命令签名跳过
 * （背后是 kmod 的内部分配或没有分配），不解引用句柄；表外的类型拒绝。没有分配
 * 的一批在核心层回调与后端都缺失时也回 S_OK：换算出 0 个分配就先返回。 */
static void
case_type_table(void)
{
   static const D3D12DDI_HANDLETYPE skipped[] = {
      D3D12DDI_HT_COMMAND_ALLOCATOR,
      D3D12DDI_HT_0040_COMMAND_POOL,
      D3D12DDI_HT_PIPELINE_STATE,
      D3D12DDI_HT_COMMAND_SIGNATURE,
   };
   /* 表外的取值：命令列表（不是 ID3D12Pageable）、尚未实现的管线库与状态对象、
    * 枚举里没有的 0 与 26。 */
   static const D3D12DDI_HANDLETYPE rejected[] = {
      D3D12DDI_HT_COMMAND_LIST,
      D3D12DDI_HT_0010_PIPELINE_LIBRARY,
      D3D12DDI_HT_0054_STATE_OBJECT,
      (D3D12DDI_HANDLETYPE)0,
      (D3D12DDI_HANDLETYPE)26,
   };
   /* 不透明的非空块：跳过的类型不解引用句柄。 */
   static uint64_t opaque_mem[16];
   D3D12DDI_HANDLE_AND_TYPE objects[4];
   const struct d3d12_device_backend *saved_backend;
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 saved_cbs;
   BOOL discarded[4];
   UINT64 fence;
   UINT mask;
   unsigned i;

   for (i = 0; i < sizeof(skipped) / sizeof(skipped[0]); i++) {
      objects[0] = object(opaque_mem, skipped[i]);

      reset_calls();
      fence = 0xDEADBEEFDEADBEEFull;
      mask = 0x5;
      CHECK(make_resident(1, objects, &fence, &mask) == S_OK);
      CHECK(fence == 0 && mask == 0);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains("NumObjects=1 map to 0 allocations"));

      reset_calls();
      CHECK(call_evict(1, objects, evict_flags(0)) == S_OK);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

      reset_calls();
      CHECK(call_offer(1, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(memory_call_name_count("memory:offer") == 0);

      reset_calls();
      discarded[0] = 0xA5;
      CHECK(reclaim(1, objects, discarded, &fence, &mask) == S_OK);
      CHECK(discarded[0] == FALSE);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

      /* 与堆混排：核心层只收到堆的分配。 */
      reset_calls();
      objects[1] = object(heap1_mem, D3D12DDI_HT_HEAP);
      CHECK(make_resident(2, objects, &fence, &mask) == S_OK);
      check_allocs(1, (D3DKMT_HANDLE)TEST_HALLOCATION, 0);
   }

   for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      char text[32];

      objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
      objects[1] = object(opaque_mem, rejected[i]);
      snprintf(text, sizeof(text), "object 1 Type=%u", (unsigned)rejected[i]);

      reset_calls();
      CHECK(make_resident(2, objects, &fence, &mask) == E_INVALIDARG);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
      CHECK(sink_contains(text));
      CHECK(sink_contains("unhandled type"));

      reset_calls();
      CHECK(call_offer(2, objects, D3DDDI_OFFER_PRIORITY_NORMAL) ==
            E_INVALIDARG);
      CHECK(memory_call_name_count("memory:offer") == 0);
      CHECK(sink_contains(text));
   }

   /* 只有没有分配的对象（栅栏、查询堆、CPU 侧描述符堆、管线状态）：核心层四个
    * 回调与后端都缺失时，四个入口仍回 S_OK。 */
   objects[0] = object(fence_mem, D3D12DDI_HT_FENCE);
   objects[1] = object(query_heap_mem, D3D12DDI_HT_QUERY_HEAP);
   objects[2] = object(dheap_cpu, D3D12DDI_HT_DESCRIPTOR_HEAP);
   objects[3] = object(opaque_mem, D3D12DDI_HT_PIPELINE_STATE);
   saved_cbs = dev_mem.um_callbacks;
   saved_backend = dev_mem.backend;
   dev_mem.um_callbacks.pfnMakeResidentCb = NULL;
   dev_mem.um_callbacks.pfnEvictCb = NULL;
   dev_mem.um_callbacks.pfnOfferAllocationsCb = NULL;
   dev_mem.um_callbacks.pfnReclaimAllocations2Cb = NULL;
   dev_mem.backend = NULL;

   reset_calls();
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(make_resident(4, objects, &fence, &mask) == S_OK);
   CHECK(fence == 0 && mask == 0);
   CHECK(call_evict(4, objects, evict_flags(0)) == S_OK);
   CHECK(call_offer(4, objects, D3DDDI_OFFER_PRIORITY_LOW) == S_OK);
   for (i = 0; i < 4; i++)
      discarded[i] = 0xA5;
   fence = 0xDEADBEEFDEADBEEFull;
   mask = 0x5;
   CHECK(reclaim(4, objects, discarded, &fence, &mask) == S_OK);
   CHECK(fence == 0 && mask == 0);
   for (i = 0; i < 4; i++)
      CHECK(discarded[i] == FALSE);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(!sink_contains("return E_FAIL"));

   dev_mem.um_callbacks = saved_cbs;
   dev_mem.backend = saved_backend;

   /* 混合一批的去重与槽位：堆 1、栅栏、堆 2 上的资源、着色器可见描述符堆、堆 1
    * 重复、堆 2。驻留得到三个分配，次序按第一次出现；收回逐对象回填。 */
   {
      D3D12DDI_HANDLE_AND_TYPE mixed[6];
      BOOL out[6];
      unsigned k;

      mixed[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
      mixed[1] = object(fence_mem, D3D12DDI_HT_FENCE);
      mixed[2] = object(resource_mem, D3D12DDI_HT_0012_RESOURCE);
      mixed[3] = object(dheap_sv, D3D12DDI_HT_DESCRIPTOR_HEAP);
      mixed[4] = object(heap1_mem, D3D12DDI_HT_HEAP);
      mixed[5] = object(heap2_mem, D3D12DDI_HT_HEAP);

      reset_calls();
      CHECK(make_resident(6, mixed, &fence, &mask) == S_OK);
      {
         const struct d3d12_fake_rt_residency *rec = last_residency();

         CHECK(rec != NULL && rec->num_allocations == 3);
         CHECK(rec != NULL &&
               rec->allocations[0] == (D3DKMT_HANDLE)TEST_HALLOCATION);
         CHECK(rec != NULL &&
               rec->allocations[1] == (D3DKMT_HANDLE)TEST_HALLOCATION2);
         CHECK(rec != NULL &&
               rec->allocations[2] == (D3DKMT_HANDLE)TEST_HALLOCATION4);
      }

      /* 让出不交描述符堆：两个分配（堆 1、堆 2）。收回时核心层把分配 1（堆 2）
       * 报为丢弃，资源与堆 2 两个对象都得 TRUE。 */
      reset_calls();
      CHECK(call_offer(6, mixed, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);
      check_allocs(2, (D3DKMT_HANDLE)TEST_HALLOCATION,
                   (D3DKMT_HANDLE)TEST_HALLOCATION2);
      reset_calls();
      d3d12_fake_rt_set_reclaim_discarded(&rt, 1, TRUE);
      for (k = 0; k < 6; k++)
         out[k] = 0xA5;
      CHECK(reclaim(6, mixed, out, &fence, &mask) == S_OK);
      CHECK(out[0] == FALSE);
      CHECK(out[1] == FALSE);
      CHECK(out[2] == TRUE);
      CHECK(out[3] == FALSE);
      CHECK(out[4] == FALSE);
      CHECK(out[5] == TRUE);
      CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));
      CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap2_mem));
      d3d12_fake_rt_set_reclaim_discarded(&rt, 1, FALSE);
   }
}

/* 收回已受理之后某个堆的已让出位清不掉：其余的堆仍然清，输出照写，回 E_FAIL 并
 * 写出失败的个数与第一个失败的堆。 */
static void
case_reclaim_partial_failure(void)
{
   D3D12DDI_HANDLE_AND_TYPE objects[3];
   BOOL discarded[3];
   UINT64 fence;
   UINT mask;

   objects[0] = object(heap1_mem, D3D12DDI_HT_HEAP);
   objects[1] = object(heap2_mem, D3D12DDI_HT_HEAP);
   objects[2] = object(heap3_mem, D3D12DDI_HT_HEAP);

   reset_calls();
   CHECK(call_offer(3, objects, D3DDDI_OFFER_PRIORITY_NORMAL) == S_OK);

   /* 第二个堆（下标 1）清不掉。 */
   reset_calls();
   d3d12_fake_backend_fail_memory_reclaim_at(1);
   d3d12_fake_rt_set_reclaim_discarded(&rt, 2, TRUE);
   d3d12_fake_rt_set_core_reclaim_fence(&rt, 0x0102030405060708ull);
   discarded[0] = 0xA5;
   discarded[1] = 0xA5;
   discarded[2] = 0xA5;
   fence = 0;
   mask = 0x5;
   CHECK(reclaim(3, objects, discarded, &fence, &mask) == E_FAIL);
   CHECK(memory_call_name_count("memory:reclaim") == 3);
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap1_mem));
   CHECK(d3d12_heap_is_offered((const struct d3d12_heap *)heap2_mem));
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap3_mem));
   CHECK(fence == 0x0102030405060708ull);
   CHECK(mask == 0);
   CHECK(discarded[0] == FALSE);
   CHECK(discarded[1] == FALSE);
   CHECK(discarded[2] == TRUE);
   CHECK(sink_contains("failed for 1 of 3 allocations"));
   CHECK(sink_contains("first hAllocation=0x40000741"));

   /* 再收回一次，留下的那一块清掉。 */
   reset_calls();
   CHECK(reclaim(1, &objects[1], discarded, &fence, &mask) == S_OK);
   CHECK(!d3d12_heap_is_offered((const struct d3d12_heap *)heap2_mem));
}

/* ---- 主函数 ---------------------------------------------------------------- */

int
main(void)
{
   struct d3d12_device_live_counts live;

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
   setup_table();

   memset(heap1_mem, 0, sizeof(heap1_mem));
   memset(heap2_mem, 0, sizeof(heap2_mem));
   memset(heap3_mem, 0, sizeof(heap3_mem));
   memset(resource_mem, 0, sizeof(resource_mem));
   reset_calls();

   CHECK(create_heap(heap1_mem, (void *)TEST_RT_RESOURCE) == S_OK);
   CHECK(create_committed(heap2_mem, resource_mem,
                          (void *)TEST_RT_RESOURCE2) == S_OK);
   CHECK(create_cpu_heap(heap3_mem, (void *)TEST_RT_RESOURCE3) == S_OK);
   CHECK(d3d12_heap_allocation((const struct d3d12_heap *)heap1_mem) ==
         (D3DKMT_HANDLE)TEST_HALLOCATION);
   CHECK(d3d12_heap_allocation((const struct d3d12_heap *)heap2_mem) ==
         (D3DKMT_HANDLE)TEST_HALLOCATION2);
   CHECK(d3d12_heap_allocation((const struct d3d12_heap *)heap3_mem) ==
         (D3DKMT_HANDLE)TEST_HALLOCATION3);
   CHECK(d3d12_resource_allocation((const struct d3d12_resource *)resource_mem) ==
         (D3DKMT_HANDLE)TEST_HALLOCATION2);
   /* 不在这里 reset_calls：它会把下一条分配句柄拨回 0x40000740。着色器可见堆
    * 的内嵌堆要接在三块内存堆后面，拿到 0x40000743。 */
   CHECK(create_dheap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                      D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                      &dheap_sv) == S_OK);
   CHECK(create_dheap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                      D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE,
                      &dheap_cpu) == S_OK);
   CHECK(create_dheap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                      D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE,
                      &dheap_rtv) == S_OK);
   CHECK(create_dheap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV,
                      D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE,
                      &dheap_dsv) == S_OK);

   case_table();
   case_object_lists();
   case_outputs();
   case_arguments_and_types();
   case_callback_results();
   case_evict();
   case_offer();
   case_reclaim();
   case_fence();
   case_descriptor_heap();
   case_query_heap();
   case_type_table();
   case_reclaim_partial_failure();

   reset_calls();
   destroy_dheap(dheap_dsv);
   destroy_dheap(dheap_rtv);
   destroy_dheap(dheap_cpu);
   destroy_dheap(dheap_sv);
   destroy_heap_and_resource(heap3_mem, NULL);
   destroy_heap_and_resource(heap2_mem, resource_mem);
   destroy_heap_and_resource(heap1_mem, NULL);

   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_residency_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
