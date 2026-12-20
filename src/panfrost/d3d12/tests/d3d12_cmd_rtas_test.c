/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 加速结构预建信息、构建与驱动匹配标识的单测（meson test，套件 d3d12，名称按被测
 * 模块的文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_queries 与 d3d12_ddi_area_command_lists 装表之后调用，
 * 与运行时走的是同一条路：设备核心表的 pfnGetRaytracingAccelerationStructure-
 * PrebuildInfo 与 pfnCheckDriverMatchingIdentifier（d3d12_query_area.c），命令列表
 * 表下标 60 的 pfnBuildRaytracingAccelerationStructure（d3d12_cmd_rtas.c）。设备用
 * 假后端与假运行时建出：预建信息与匹配标识两项在 rt=11 时调假后端的
 * rt:build_sizes 与 rt:driver_identifier，构建经录制中的命令列表调假后端的
 * cmd:rt_build。两个层级档各核一遍：适配器回答 0（私有信息里没有硬件事实）时两项
 * 设备级查询保持不支持的回答、不调后端；回答 1.2（硬件事实有效、架构 10）时
 * 两项走真实实现。层级由打开适配器记进进程（d3d12_adapter_rt_tier），用例里按
 * 给不给硬件事实改回答的层级。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：三项入口非空，预建信息与匹配标识不是桩。
 *   2. rt=0（这次打开适配器的私有信息只带版本、没有硬件事实，适配器回答 0）的两项
 *      回答（
 *      层级为 0 时运行时也把两项交给驱动）：
 *      预建信息按开发板实测的入参（Type=1、Flags=0x3、NumDescs=2）三个字节数
 *      写 0 并写原因；匹配标识按实测输入（类型 0、GUID 与版本数据全 0）回
 *      UNSUPPORTED_TYPE；两次都不调后端；pInfo 为空不崩溃。
 *   3. rt=11 的预建信息：探针场景三个结构（底层 0、底层 1、顶层）各自调后端取
 *      大小，假后端交回的三项按原样写回；假后端记下的描述要点（类型、标志、
 *      更新位、几何个数、实例个数与实例地址）与输入一致；关键行写出结果大小与
 *      按 256 字节向上取整的值；0110 的两个 OMM 构建标志（0x40 与 0x80）收下、
 *      中立 flags 原值交下去；ALLOW_DATA_ACCESS（0x100）与已知位之外的 0x200 各
 *      三个字节数写 0 并写一行原因（字段、原值与原因）、不调后端；同一输入不再写
 *      第二行。
 *   4. rt=11 的驱动匹配标识：假后端交回 32 字节逐字节递增的固定模式（0x40 起）。
 *      表外类型 1 回 UNSUPPORTED_TYPE；标识为空回 UNRECOGNIZED；GUID 不同回
 *      UNRECOGNIZED；GUID 相同、版本数据不同回 INCOMPATIBLE_VERSION；都相同回
 *      COMPATIBLE_WITH_DEVICE；每种回答写一行（类型、GUID、版本数据与回答）。
 *   5. rt=11 的构建（地址在查找表里）：建一个 1 MiB 的堆与整段缓冲，探针场景
 *      三个结构的目标、草稿、实例描述与内联构建后信息的目标都落在里面，逐项
 *      核对假后端收到的命令缓冲、描述要点、目标与草稿的位置（堆的后端缓冲、
 *      堆内偏移、堆的大小）与两项内联构建后信息的类型、目标缓冲与偏移；原地
 *      更新（Flags=0x23、源等于目标）的源位置同目标；顶层结构的实例个数、地址与
 *      布局按原值交下去（实例描述原样进入构建）；带 OMM 链接的底层结构里 OMM 三角形
 *      几何的六个 omm_* 字段逐字段换到后端接口（T89）。
 *   6. rt=11 的构建拒绝：目标地址 +0x80（不对齐）写一行原因（不是 256 字节
 *      对齐）、不录；已知位之外的 0x200 与 ALLOW_DATA_ACCESS 的 0x100 各写一行
 *      原因、不录；三种拒绝都不调后端。
 *   7. 开发板实测的四组构建入参原样输入一遍（层级 1.1 下运行时交来的
 *      原值：底层 0、底层 1、顶层与原地更新，地址取原值）：输入核对收下之后
 *      目标地址查不到（测试设备的查找表没有这些区间），各写一行原因、不录，
 *      后端一次也不被调到。
 *   8. 状态门与空入参：已建（没有复位）与已关闭的列表各写一行原因、不录；
 *      pDesc 为空写一行原因。
 *   9. rt=11 的拷贝：克隆、压缩、序列化、反序列化与工具可视化五种模式各调一次
 *      后端（模式换成中立编号 0～4；克隆与压缩两侧都换出位置，序列化与反序列化
 *      只换出加速结构一侧、内存一侧交原地址，工具可视化交两侧并另交目的地的余下
 *      字节数）；表外模式 5 写原因、不录；源地址查不到、源地址不对齐、目标
 *      地址不对齐与目标地址查不到各写一行原因、不录。
 *  10. rt=11 的构建后信息：一个源与三个源，目标按类型字节数连续排列（压缩后
 *      大小 0、8、16 字节，序列化 0、16、32 字节）；源地址查不到与表外类型各
 *      写原因、不录。
 *  11. 加速结构缓冲的标志与堆：带 0x2000 与 UAV、默认堆收下；不带 UAV 与非
 *      默认堆拒绝（各写原因）；纹理带这一位照现有规则拒绝；不带 0x2000、初始
 *      布局 UNDEFINED 的缓冲收下。
 *  12. 待建批的纯函数六例（空批、同为底层且区间不交、底层之后接顶层、目的与
 *      草稿相交、更新源与目的相交、批里已有 64 份）与 RK_D3D12_RT_BATCH 的
 *      解析；区间右端点在 64 位饱和加法下不回绕。
 *  13～18. 旋钮为 1 时的录制：两次底层之间没有别的命令 → Close 冲刷一次 2 份；
 *      底层、ResourceBarrier、底层 → 两次调用各 1 份；底层之后接顶层 → 类型
 *      变化先冲刷；同一缓冲里区间相交 → 先冲刷；旋钮为 0 → 每次构建一次调用；
 *      Reset 丢弃待建批、销毁不调后端。
 */
// 文档：D12-ADV-RT

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rtas.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_rt_batch.h"
#include "d3d12_rt_rules.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_copy_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdrtastest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* 收集到的日志里子串出现的次数，用于核对"同一原因只写第一次"。 */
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

/* ---- 光追层级与设备 --------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_fill_target;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static D3D12DDIARG_OPENADAPTER open_args;

static struct d3d12_device_live_counts baseline;

/* 堆、缓冲、池、录制器与列表的运行时私有内存。 */
static uint64_t heap_mem[64];
static uint64_t res_mem[96];
/* 第二个缓冲的堆与资源私有内存：待建批的区间判交叠要两个不同的堆（同一堆里
 * 每个区间都到堆末尾，永远相交）。 */
static uint64_t heap2_mem[64];
static uint64_t res2_mem[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

/* 缓冲资源的运行时句柄与假运行时交回的分配句柄（d3d12_cmd_copy_test.c 同一
 * 写法）。 */
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u

/* 清除值只对纹理有意义：缓冲带着非空清除值建出（内存区的公共写法）。 */
static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

/* 进程内的光追层级：两项设备级查询按最近一次 OpenAdapter12 回答的层级判
 * （d3d12_adapter_rt_tier）。这里打开并关闭一次适配器，把层级记成要核的值：board
 * 非 0 时私有信息取开发板实测的应答（硬件事实有效、架构 10，回答 12），为 0 时取
 * 只带版本头的旧应答（没有硬件事实，回答 0）。 */
static void
record_rt_tier(int board, unsigned expect_tier)
{
   static struct d3d12_fake_rt tier_rt;
   D3D12DDIARG_OPENADAPTER args;

   d3d12_fake_rt_init(&tier_rt);
   if (!board) {
      unsigned char qai[256];
      const unsigned int n = d3d12_fake_rt_build_qai_v1(qai);

      d3d12_fake_rt_set_qai(&tier_rt, S_OK, qai, n);
   }
   CHECK(d3d12_fake_rt_open(&tier_rt, &args) == S_OK);
   CHECK(d3d12_adapter_rt_tier() == expect_tier);
   if (args.hAdapter.pDrvPrivate != NULL)
      CHECK(tier_rt.funcs.pfnCloseAdapter(args.hAdapter) == S_OK);
   d3d12_fake_rt_cleanup(&tier_rt);
}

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
   D3D12DDI_HRTTABLE hrt_table;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }

   memset(&hrt_table, 0, sizeof(hrt_table));
   hrt_table.handle = (void *)0xA11CE5u;
   {
      HRESULT hr = rt.funcs.pfnFillDDITable(
         open_args.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
         &cl_fill_target, sizeof(cl_fill_target), 0, hrt_table);

      if (FAILED(hr)) {
         fprintf(stderr, "FAIL: cannot fill the command list table\n");
         fails++;
      }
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
   memset(&queue_table, 0, sizeof(queue_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   table_list.command_queue = &queue_table;
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
   d3d12_ddi_area_queries(&table_list);
   d3d12_ddi_area_queues(&table_list);
}

static struct d3d12_device_live_counts
live_counts(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts;
}

/* ---- 堆、缓冲、池、录制器与列表 --------------------------------------------- */

/* 建一个提交缓冲（先建堆、再在偏移 0 上建缓冲），宽度由调用方给。 */
static HRESULT
create_buffer(UINT64 width)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, sizeof(heap_mem));
   memset(res_mem, 0, sizeof(res_mem));

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = width;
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
   resource_desc.CreateAtVirtualAddress = 0;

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
destroy_buffer(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 与 create_buffer 相同，堆与资源的私有内存换成第二套：待建批的区间判交叠
 * 要两个不同的堆（同一堆里每个区间都到堆末尾，永远相交）。 */
static HRESULT
create_second_buffer(UINT64 width)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap2_mem, 0, sizeof(heap2_mem));
   memset(res2_mem, 0, sizeof(res2_mem));

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = width;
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
   resource_desc.CreateAtVirtualAddress = 0;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap2_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res2_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_second_buffer(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap2_mem;
   hResource.pDrvPrivate = res2_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 第二个缓冲的 GPU 地址（同样放在堆的偏移 0）。 */
static uint64_t
second_buffer_address(void)
{
   return d3d12_resource_address((const struct d3d12_resource *)res2_mem);
}

/* 建一份提交资源（先建堆、再在偏移 0 上建资源）：堆的池、资源的类型、标志与
 * 初始布局由调用方给，其余字段取本进程的固定值。缓冲的宽度就是 Width；纹理
 * 按 64×64 的 R8G8B8A8_UNORM 建，只用于核对标志的拒绝。 */
static HRESULT
create_resource_with_page(UINT64 width, D3D12DDI_MEMORY_POOL pool,
                          D3D12DDI_CPU_PAGE_PROPERTY page,
                          D3D12DDI_RESOURCE_TYPE type,
                          D3D12DDI_RESOURCE_FLAGS_0003 flags,
                          D3D12DDI_BARRIER_LAYOUT layout)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;
   const bool is_buffer = type == D3D12DDI_RT_BUFFER;

   memset(heap_mem, 0, sizeof(heap_mem));
   memset(res_mem, 0, sizeof(res_mem));

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = is_buffer ? width : 0x10000ull;
   heap_desc.MemoryPool = pool;
   heap_desc.CPUPageProperty = page;
   heap_desc.Flags = is_buffer ? D3D12DDI_HEAP_FLAG_BUFFERS
                               : D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = type;
   resource_desc.Width = width;
   resource_desc.Height = is_buffer ? 1 : 64;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format =
      is_buffer ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R8G8B8A8_UNORM;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.Layout =
      is_buffer ? D3D12DDI_TL_ROW_MAJOR : D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = flags;
   resource_desc.InitialBarrierLayout = layout;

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

/* 按池推导页属性的入口：默认堆（L1）不能 CPU 映射；系统内存的堆按上传堆的写法给
 * 写合并。UMA 上的默认堆（L0、不能 CPU 映射）用 create_resource_with_page 直接给。 */
static HRESULT
create_resource_with(UINT64 width, D3D12DDI_MEMORY_POOL pool,
                     D3D12DDI_RESOURCE_TYPE type,
                     D3D12DDI_RESOURCE_FLAGS_0003 flags,
                     D3D12DDI_BARRIER_LAYOUT layout)
{
   return create_resource_with_page(
      width, pool,
      pool == D3D12DDI_MEMORY_POOL_L1 ? D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE
                                      : D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
      type, flags, layout);
}

/* 缓冲的 GPU 地址（放在堆的偏移 0，即堆的起始地址）。 */
static uint64_t
buffer_address(void)
{
   return d3d12_resource_address((const struct d3d12_resource *)res_mem);
}

/* 缓冲所在堆的后端缓冲句柄（查找表交出的那一个）。 */
static void *
buffer_backend(void)
{
   return d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem,
                                        NULL);
}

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

/* 建一张 3D 直接列表（hrt 借放 rt 自己）。 */
static HRESULT
create_list(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, hList, hRTList);
}

static void
destroy_list(void)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   core_table.pfnDestroyCommandList(make_device(), hList);
}

static void
reset_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   cl_table.pfnResetCommandList(hList, &args);
}

static void
close_list(void)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   cl_table.pfnCloseCommandList(hList);
}

/* 建池、录制器与列表并复位列表：回到录制态。 */
static void
begin_recording(void)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list() == S_OK);
   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(void)
{
   destroy_list();
   {
      D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
      D3D12DDI_HCOMMANDPOOL_0040 hPool;
      D3D12DDI_HDEVICE hDevice = make_device();

      memset(&hRecorder, 0, sizeof(hRecorder));
      hRecorder.pDrvPrivate = recorder_mem;
      core_table.pfnDestroyCommandRecorder(hDevice, hRecorder);
      memset(&hPool, 0, sizeof(hPool));
      hPool.pDrvPrivate = pool_mem;
      core_table.pfnDestroyCommandPool(hDevice, hPool);
   }
}

static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   return hList;
}

/* 当前命令缓冲：复位取用时后端交回的那一个（最近一条取用记录）。 */
static void *
acquired_cmdbuf(void)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0)
         return call->cmdbuf;
   }
   return NULL;
}

/* ---- 光线追踪一节的记录 ------------------------------------------------------ */

/* 假后端光线追踪一节里某个名字最后一次调用的记录；没有时回 NULL。 */
static const struct d3d12_fake_backend_rt_call *
rt_last_call(const char *name)
{
   const struct d3d12_fake_backend_rt_call *found = NULL;
   int i;

   for (i = 0; i < d3d12_fake_backend_rt_call_count(); i++) {
      const struct d3d12_fake_backend_rt_call *call =
         d3d12_fake_backend_rt_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         found = call;
   }
   return found;
}

/* ---- 探针场景的构建入参 ------------------------------------------------------ */

/* 开发板实测的地址与入参（层级 1.1 下运行时把构建调用原样交给
 * 驱动；d3d12_rt_rules_test.c 同一组原值）。 */
#define BOARD_RTAS_BLAS0_DEST 0x1fffa0000ull
#define BOARD_RTAS_BLAS0_SCRATCH 0x1fff70000ull
#define BOARD_RTAS_BLAS0_VERTEX0 0x1fffd0000ull
#define BOARD_RTAS_BLAS0_VERTEX1 0x1fffd0024ull
#define BOARD_RTAS_BLAS1_DEST 0x1fff90000ull
#define BOARD_RTAS_BLAS1_SCRATCH 0x1fff60000ull
#define BOARD_RTAS_BLAS1_AABB 0x1fffc0000ull
#define BOARD_RTAS_TLAS_DEST 0x1fff80000ull
#define BOARD_RTAS_TLAS_SCRATCH 0x1fff50000ull
#define BOARD_RTAS_TLAS_INSTANCES 0x1fffb0000ull
#define BOARD_RTAS_UPDATE_SCRATCH 0x1fff20000ull
#define BOARD_RTAS_POSTBUILD_BASE 0x1fff40000ull

/* 构造一份三角形几何（无索引、R32G32B32_FLOAT、步长 12、顶点数 3）。 */
static D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054
make_triangles(uint64_t vertex_buffer, unsigned flags)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;

   memset(&geom, 0, sizeof(geom));
   geom.Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
   geom.Flags = (D3D12DDI_RAYTRACING_GEOMETRY_FLAGS)flags;
   geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
   geom.Triangles.IndexFormat = DXGI_FORMAT_UNKNOWN;
   geom.Triangles.VertexCount = 3;
   geom.Triangles.VertexBuffer.StartAddress = vertex_buffer;
   geom.Triangles.VertexBuffer.StrideInBytes = 12;
   return geom;
}

/* 构造一份 AABB 几何（一个 AABB、步长 24）。 */
static D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054
make_aabbs(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;

   memset(&geom, 0, sizeof(geom));
   geom.Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
   geom.Flags = D3D12DDI_RAYTRACING_GEOMETRY_FLAG_NONE;
   geom.AABBs.AABBCount = 1;
   geom.AABBs.AABBs.StartAddress = BOARD_RTAS_BLAS1_AABB;
   geom.AABBs.AABBs.StrideInBytes = 24;
   return geom;
}

/* 开发板实测的底层结构 0 的两份几何：几何 0 不透明，两份几何与原地更新共用。 */
static void
make_blas0_geometries(D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom[2])
{
   geom[0] = make_triangles(BOARD_RTAS_BLAS0_VERTEX0,
                            D3D12DDI_RAYTRACING_GEOMETRY_FLAG_OPAQUE);
   geom[1] = make_triangles(BOARD_RTAS_BLAS0_VERTEX1,
                            D3D12DDI_RAYTRACING_GEOMETRY_FLAG_NONE);
}

/* 一次构建的入参骨架（地址与类型由调用方给）。 */
static D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054
make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE type, unsigned flags,
           UINT num_descs, uint64_t dest, uint64_t source, uint64_t scratch)
{
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;

   memset(&args, 0, sizeof(args));
   args.DestAccelerationStructureData = dest;
   args.SourceAccelerationStructureData = source;
   args.ScratchAccelerationStructureData = scratch;
   args.Inputs.Type = type;
   args.Inputs.Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)flags;
   args.Inputs.NumDescs = num_descs;
   args.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
   return args;
}

/* 开发板实测的四组构建入参（四组共用两份几何数组）。 */
static void
make_board_builds(D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054
                     builds[4],
                  D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2],
                  D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *aabb_geom,
                  D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
                     blas0_postbuilds[2],
                  D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
                     blas1_postbuilds[2])
{
   make_blas0_geometries(tri_geoms);
   *aabb_geom = make_aabbs();

   /* 内联构建后信息：底层 0 的两种目标是 +0x0 与 +0x8，底层 1 的是 +0x30 与
    * +0x38（四种类型里的两种，实测取值）。 */
   memset(blas0_postbuilds, 0, sizeof(*blas0_postbuilds) * 2);
   blas0_postbuilds[0].InfoType =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
   blas0_postbuilds[0].DestBuffer = BOARD_RTAS_POSTBUILD_BASE;
   blas0_postbuilds[1].InfoType =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE;
   blas0_postbuilds[1].DestBuffer = BOARD_RTAS_POSTBUILD_BASE + 0x8;
   memset(blas1_postbuilds, 0, sizeof(*blas1_postbuilds) * 2);
   blas1_postbuilds[0] = blas0_postbuilds[0];
   blas1_postbuilds[0].DestBuffer = BOARD_RTAS_POSTBUILD_BASE + 0x30;
   blas1_postbuilds[1] = blas0_postbuilds[1];
   blas1_postbuilds[1].DestBuffer = BOARD_RTAS_POSTBUILD_BASE + 0x38;

   /* 底层结构 0：Flags=0x3、两份几何、两项内联构建后信息。 */
   builds[0] = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 2,
      BOARD_RTAS_BLAS0_DEST, 0, BOARD_RTAS_BLAS0_SCRATCH);
   builds[0].Inputs.pGeometryDescs = tri_geoms;
   builds[0].NumPostbuildInfoDescs = 2;
   builds[0].pPostbuildInfoDescs = blas0_postbuilds;

   /* 底层结构 1：Flags=0x3、一个 AABB、两项内联构建后信息。 */
   builds[1] = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      BOARD_RTAS_BLAS1_DEST, 0, BOARD_RTAS_BLAS1_SCRATCH);
   builds[1].Inputs.pGeometryDescs = aabb_geom;
   builds[1].NumPostbuildInfoDescs = 2;
   builds[1].pPostbuildInfoDescs = blas1_postbuilds;

   /* 顶层结构：Flags=0x2、4 个实例。 */
   builds[2] = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL, 0x2, 4,
      BOARD_RTAS_TLAS_DEST, 0, BOARD_RTAS_TLAS_SCRATCH);
   builds[2].Inputs.InstanceDescs = BOARD_RTAS_TLAS_INSTANCES;

   /* 原地更新：Flags=0x23、源等于目标、两份几何与底层结构 0 相同。 */
   builds[3] = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x23, 2,
      BOARD_RTAS_BLAS0_DEST, BOARD_RTAS_BLAS0_DEST, BOARD_RTAS_UPDATE_SCRATCH);
   builds[3].Inputs.pGeometryDescs = tri_geoms;
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 用例 1：按区填表。 */
static void
case_table(void)
{
   CHECK(core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo != NULL);
   CHECK(core_table.pfnCheckDriverMatchingIdentifier != NULL);
   CHECK(cl_table.pfnBuildRaytracingAccelerationStructure ==
         d3d12_cmd_rtas_build);
   CHECK(cl_table.pfnEmitRaytracingAccelerationStructurePostbuildInfo ==
         d3d12_cmd_rtas_emit_postbuild_info);
   CHECK(cl_table.pfnCopyRaytracingAccelerationStructure ==
         d3d12_cmd_rtas_copy);
}

/* 用例 2：rt=0 的两项回答（开发板实测的入参原样输入），不调后端。层级 0 要显式
 * 记：这一档的适配器私有信息只带版本头，没有硬件事实。用例结束把层级记回 12，后
 * 面的用例按 1.2 回答。 */
static void
case_rt0_queries(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geoms[2];
   D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 inputs;
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_0054 prebuild;
   D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 ident;
   D3D12DDI_HDEVICE hDevice = make_device();

   /* 层级 0 要显式取：适配器不报光追管线（这里靠不给硬件事实），本用例的两项回答
    * 随之改变。 */
   record_rt_tier(0, 0);
   make_blas0_geometries(geoms);
   memset(&inputs, 0, sizeof(inputs));
   inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
   inputs.Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x3;
   inputs.NumDescs = 2;
   inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
   inputs.pGeometryDescs = geoms;

   /* 预建信息：三个字节数写 0 并写原因；后端一次也不被调到。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(&prebuild, 0xAA, sizeof(prebuild));
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(
      hDevice, &inputs, &prebuild);
   CHECK(prebuild.ResultDataMaxSizeInBytes == 0);
   CHECK(prebuild.ScratchDataSizeInBytes == 0);
   CHECK(prebuild.UpdateScratchDataSizeInBytes == 0);
   CHECK(sink_contains("raytracing is not supported, wrote zero sizes"));
   CHECK(sink_contains("Type=1 Flags=0x3 NumDescs=2"));
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   /* pInfo 为空：写一行原因、不崩溃。 */
   sink_reset();
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(hDevice,
                                                                &inputs, NULL);
   CHECK(sink_contains("wrote zero sizes"));

   /* 匹配标识：实测输入（类型 0、GUID 与版本数据全 0）回 UNSUPPORTED_TYPE。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(&ident, 0, sizeof(ident));
   CHECK(core_table.pfnCheckDriverMatchingIdentifier(
            hDevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE);
   CHECK(sink_contains("this driver has no serialized data (raytracing is not "
                       "supported)"));
   CHECK(sink_contains("return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_"
                       "UNSUPPORTED_TYPE (1)"));
   CHECK(sink_contains("DriverOpaqueGUID={00000000-0000-0000-0000-"
                       "000000000000}"));
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   /* 把进程内的层级记回 1.2：后面的用例按有硬件事实时的应答回答。 */
   record_rt_tier(1, 12);
}

/* 用例 3：rt=11 的预建信息，探针场景三个结构原样写回，表外标志拒绝。 */
static void
case_rt11_prebuild(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 aabb_geom;
   D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 inputs[3];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 builds[4];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas0_postbuilds[2];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas1_postbuilds[2];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_0054 prebuild;
   D3D12DDI_HDEVICE hDevice = make_device();
   const struct d3d12_fake_backend_rt_call *call;
   unsigned i;

   make_board_builds(builds, tri_geoms, &aabb_geom, blas0_postbuilds,
                     blas1_postbuilds);
   inputs[0] = builds[0].Inputs;
   inputs[1] = builds[1].Inputs;
   inputs[2] = builds[2].Inputs;

   for (i = 0; i < 3; i++) {
      d3d12_fake_backend_reset();
      sink_reset();
      memset(&prebuild, 0xAA, sizeof(prebuild));
      core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(
         hDevice, &inputs[i], &prebuild);

      /* 假后端交回的三项按原样写回。 */
      CHECK(prebuild.ResultDataMaxSizeInBytes ==
            D3D12_FAKE_BACKEND_RT_RESULT_SIZE);
      CHECK(prebuild.ScratchDataSizeInBytes ==
            D3D12_FAKE_BACKEND_RT_BUILD_SCRATCH_SIZE);
      CHECK(prebuild.UpdateScratchDataSizeInBytes ==
            D3D12_FAKE_BACKEND_RT_UPDATE_SCRATCH_SIZE);

      /* 假后端记下的描述要点与输入一致。 */
      CHECK(d3d12_fake_backend_rt_call_count() == 1);
      call = rt_last_call("rt:build_sizes");
      CHECK(call != NULL);
      if (call != NULL) {
         CHECK(call->type == (unsigned)inputs[i].Type);
         CHECK(call->flags == (unsigned)inputs[i].Flags);
         CHECK(call->update == false);
         CHECK(call->geometry_count ==
               (i == 2 ? 0u : (i == 0 ? 2u : 1u)));
         if (i == 2) {
            CHECK(call->instance_count == 4);
            CHECK(call->instance_address == BOARD_RTAS_TLAS_INSTANCES);
         } else {
            CHECK(call->instance_count == 0);
            CHECK(call->instance_address == 0);
         }
         CHECK(call->result_size == D3D12_FAKE_BACKEND_RT_RESULT_SIZE);
      }

      /* 关键行写出结果大小与按 256 字节向上取整的值。 */
      CHECK(sink_contains("sizes result=4096 (rounded up to 4096 for the "
                          "256-byte alignment) build_scratch=8192 "
                          "update_scratch=2048"));
   }

   /* 同一结构再问一次：新的一次收集（sink_reset 清掉了"只写第一次"的登记表）
    * 里关键行只出现一次，核对本次调用写出了一行。"同一原因只写第一次"的去重
    * 断言在 case_board_build_inputs（四次构建共一行地址查不到的原因）。 */
   sink_reset();
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(
      hDevice, &inputs[0], &prebuild);
   CHECK(prebuild.ResultDataMaxSizeInBytes ==
         D3D12_FAKE_BACKEND_RT_RESULT_SIZE);
   CHECK(sink_count("sizes result=4096") == 1);

   /* 0110 的两个 OMM 构建标志（0x40 与 0x80）收下：调后端、三项按后端交回的
    * 写回，中立 flags 原值交下去（与 Vulkan 的第 6、7 位同值）。 */
   d3d12_fake_backend_reset();
   sink_reset();
   inputs[0].Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0xc0;
   memset(&prebuild, 0, sizeof(prebuild));
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(
      hDevice, &inputs[0], &prebuild);
   CHECK(prebuild.ResultDataMaxSizeInBytes == D3D12_FAKE_BACKEND_RT_RESULT_SIZE);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   call = rt_last_call("rt:build_sizes");
   CHECK(call != NULL && call->flags == 0xc0u);
   inputs[0].Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x3;

   /* ALLOW_DATA_ACCESS（0x100）拒绝：三个字节数写 0、写一行原因（字段、原值与
    * "未实现"）、不调后端。它是 D3D12 的第三位 OMM 标志，在 Vulkan 里是第 11 位
    * （0x800），绝不能当下传成第 8 位（0x100 = ALLOW_OPACITY_MICROMAP_DATA_UPDATE）。 */
   d3d12_fake_backend_reset();
   sink_reset();
   inputs[0].Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x100;
   memset(&prebuild, 0xAA, sizeof(prebuild));
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(
      hDevice, &inputs[0], &prebuild);
   CHECK(prebuild.ResultDataMaxSizeInBytes == 0);
   CHECK(prebuild.ScratchDataSizeInBytes == 0);
   CHECK(prebuild.UpdateScratchDataSizeInBytes == 0);
   CHECK(sink_contains("Flags=256: has ALLOW_DATA_ACCESS_0110 0x100, which is "
                       "not implemented"));
   CHECK(sink_contains("must not be passed down as Vulkan bit 8"));
   CHECK(sink_contains("wrote zero sizes"));
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   inputs[0].Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x3;

   /* 已知位之外（0x200）：三个字节数写 0、写一行原因、不调后端。 */
   d3d12_fake_backend_reset();
   sink_reset();
   inputs[0].Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x200;
   memset(&prebuild, 0xAA, sizeof(prebuild));
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(
      hDevice, &inputs[0], &prebuild);
   CHECK(prebuild.ResultDataMaxSizeInBytes == 0);
   CHECK(prebuild.ScratchDataSizeInBytes == 0);
   CHECK(prebuild.UpdateScratchDataSizeInBytes == 0);
   CHECK(sink_contains("Flags=512: has bits outside the known build flags "
                       "(0xff), wrote zero sizes"));
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   inputs[0].Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x3;
}

/* 用例 4：rt=11 的驱动匹配标识，四种状态与表外类型。 */
static void
case_rt11_identifier(void)
{
   D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 ident;
   D3D12DDI_HDEVICE hDevice = make_device();
   unsigned char driver_id[D3D12_RT_IDENTIFIER_BYTES];
   unsigned i;

   for (i = 0; i < sizeof(driver_id); i++)
      driver_id[i] = (unsigned char)(0x40u + i);

   /* 表外类型 2：UNSUPPORTED_TYPE，不取后端的标识。类型 1 是应用特定驱动状态，
    * 按那一种数据块的标识回答，也不取后端的光线追踪标识。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(&ident, 0, sizeof(ident));
   CHECK(core_table.pfnCheckDriverMatchingIdentifier(
            hDevice, (D3D12DDI_SERIALIZED_DATA_TYPE)2, &ident) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE);
   CHECK(core_table.pfnCheckDriverMatchingIdentifier(
            hDevice, D3D12DDI_SERIALIZED_DATA_APPLICATION_SPECIFIC_DRIVER_STATE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("SerializedDataType=2"));
   CHECK(sink_contains("return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_"
                       "UNSUPPORTED_TYPE (1)"));

   /* 标识为空：UNRECOGNIZED（后端被调到一次）。 */
   sink_reset();
   CHECK(core_table.pfnCheckDriverMatchingIdentifier(
            hDevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            NULL) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED);
   CHECK(rt_last_call("rt:driver_identifier") != NULL);
   CHECK(sink_contains("pIdentifier=NULL"));
   CHECK(sink_contains(
      "return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED (2)"));

   /* GUID 不同：UNRECOGNIZED。 */
   sink_reset();
   memset(&ident, 0, sizeof(ident));
   CHECK(core_table.pfnCheckDriverMatchingIdentifier(
            hDevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED);
   CHECK(sink_contains(
      "return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED (2)"));

   /* GUID 相同（后端标识的前 16 字节）、版本数据不同：INCOMPATIBLE_VERSION。 */
   sink_reset();
   memcpy(&ident.DriverOpaqueGUID, driver_id, sizeof(GUID));
   CHECK(core_table.pfnCheckDriverMatchingIdentifier(
            hDevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION);
   CHECK(sink_contains("return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_"
                       "INCOMPATIBLE_VERSION (3)"));

   /* 版本数据也相同：COMPATIBLE_WITH_DEVICE。 */
   sink_reset();
   memcpy(ident.DriverOpaqueVersioningData, driver_id + sizeof(GUID), 16);
   CHECK(core_table.pfnCheckDriverMatchingIdentifier(
            hDevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &ident) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE);
   CHECK(sink_contains("return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_"
                       "COMPATIBLE_WITH_DEVICE (0)"));

   /* OMM 数组的序列化数据也走类型 0（DDI 与 Agility 1.620.2 的
    * D3D12_SERIALIZED_DATA_TYPE 只有 0/1）：GUID 与加速结构相同、版本数据换成 OMM
    * 格式的兼容 UUID（假后端的 OMM 标识 0x80 起）时，第二次比较认下，回答
    * COMPATIBLE_WITH_DEVICE。 */
   sink_reset();
   memcpy(&ident.DriverOpaqueGUID, driver_id, sizeof(GUID));
   for (i = 0; i < 16; i++)
      ident.DriverOpaqueVersioningData[i] = (BYTE)(0x80u + sizeof(GUID) + i);
   CHECK(core_table.pfnCheckDriverMatchingIdentifier(
            hDevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &ident) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE);
   CHECK(rt_last_call("rt:omm_driver_identifier") != NULL);
   CHECK(sink_contains("return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_"
                       "COMPATIBLE_WITH_DEVICE (0)"));
}

/* 用例 5：rt=11 的构建，地址在查找表里，假后端收到的各项与换出的一致。 */
static void
case_rt11_build_recorded(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 aabb_geom;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 builds[4];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas0_postbuilds[2];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas1_postbuilds[2];
   /* OMM 三角形几何的两份描述（几何 1 的 pTriangles 与 pOmmLinkage 指它们）。 */
   D3D12DDI_RAYTRACING_GEOMETRY_TRIANGLES_DESC_0054 omm_tri;
   D3D12DDI_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC_0110 omm_link;
   /* 测试缓冲（1 MiB）里的位置：目标与草稿按 256 对齐，实例描述按 16 对齐，
    * 内联构建后信息的目标按实测的 +0x0 与 +0x8。 */
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base;
   void *backend;
   void *cmdbuf;
   const struct d3d12_fake_backend_rt_call *call;
   char want[128];

   make_board_builds(builds, tri_geoms, &aabb_geom, blas0_postbuilds,
                     blas1_postbuilds);
   d3d12_fake_backend_reset();
   CHECK(create_buffer(buffer_size) == S_OK);
   base = buffer_address();
   backend = buffer_backend();
   CHECK(base != 0);
   CHECK(backend != NULL);
   begin_recording();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);

   /* 底层结构 0：目标 +0x0、草稿 +0x400、两项内联构建后信息的目标 +0x5000 与
    * +0x5008（构建后信息描述经 const 指针交下，改的是本地的数组）。 */
   builds[0].DestAccelerationStructureData = base;
   builds[0].ScratchAccelerationStructureData = base + 0x400;
   blas0_postbuilds[0].DestBuffer = base + 0x5000;
   blas0_postbuilds[1].DestBuffer = base + 0x5008;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);

   /* 入参行保留：写出运行时交来的原值（目标、草稿、两份几何与两项
    * 内联构建后信息）。 */
   snprintf(want, sizeof(want),
            "Dest=0x%llx Source=0x0 Scratch=0x%llx Inputs.Type=1 (BOTTOM_LEVEL)"
            " Flags=0x3 NumDescs=2",
            (unsigned long long)base, (unsigned long long)(base + 0x400));
   CHECK(sink_contains(want));
   CHECK(sink_contains("VertexBuffer=0x"));
   CHECK(sink_contains("postbuild[0] InfoType=0 (COMPACTED_SIZE)"));
   CHECK(sink_contains("postbuild[1] InfoType=3 (CURRENT_SIZE)"));

   call = rt_last_call("cmd:rt_build");
   CHECK(call != NULL);
   if (call != NULL) {
      CHECK(call->cmdbuf == cmdbuf);
      CHECK(call->type == 1u);
      CHECK(call->flags == 0x3u);
      CHECK(call->update == false);
      CHECK(call->geometry_count == 2);
      CHECK(call->dest.buffer == backend);
      CHECK(call->dest.offset == 0);
      CHECK(call->dest.size == buffer_size);
      CHECK(call->scratch.buffer == backend);
      CHECK(call->scratch.offset == 0x400);
      CHECK(call->src.buffer == NULL);
      CHECK(call->postbuild_count == 2);
      CHECK(call->postbuilds[0].info_type == 0u);
      CHECK(call->postbuilds[0].dest_buffer == backend);
      CHECK(call->postbuilds[0].dest_offset == 0x5000);
      CHECK(call->postbuilds[1].info_type == 3u);
      CHECK(call->postbuilds[1].dest_buffer == backend);
      CHECK(call->postbuilds[1].dest_offset == 0x5008);
   }
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 底层结构 1：一个 AABB。 */
   builds[1].DestAccelerationStructureData = base + 0x2000;
   builds[1].ScratchAccelerationStructureData = base + 0x2400;
   blas1_postbuilds[0].DestBuffer = base + 0x5010;
   blas1_postbuilds[1].DestBuffer = base + 0x5018;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[1]);
   CHECK(d3d12_fake_backend_rt_call_count() == 2);
   call = rt_last_call("cmd:rt_build");
   CHECK(call != NULL && call->geometry_count == 1);
   CHECK(call != NULL && call->dest.offset == 0x2000);

   /* 顶层结构：4 个实例，实例描述数组在 +0x3000。 */
   builds[2].DestAccelerationStructureData = base + 0x4000;
   builds[2].ScratchAccelerationStructureData = base + 0x4400;
   builds[2].Inputs.InstanceDescs = base + 0x3000;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[2]);
   CHECK(d3d12_fake_backend_rt_call_count() == 3);
   call = rt_last_call("cmd:rt_build");
   CHECK(call != NULL && call->type == 0u);
   CHECK(call != NULL && call->instance_count == 4);
   CHECK(call != NULL && call->instance_address == base + 0x3000);
   CHECK(call != NULL && call->instance_array_of_pointers == false);
   CHECK(call != NULL && call->dest.offset == 0x4000);
   /* 实例描述原样进入构建：个数、地址与布局都按运行时交来的原值交给后端，前端
    * 不读实例数据、不改写实例标志（六个实例标志连同两个 OMM 位都在 GPU 的实例
    * 描述里，由 T85 的遍历侧按同位取值判）。 */
   CHECK(sink_contains("Type=0 (TOP_LEVEL) Flags=0x2 NumDescs=4"));

   /* 原地更新：Flags=0x23、源等于目标（+0x0），源位置同目标。 */
   builds[3].DestAccelerationStructureData = base;
   builds[3].SourceAccelerationStructureData = base;
   builds[3].ScratchAccelerationStructureData = base + 0x800;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[3]);
   CHECK(d3d12_fake_backend_rt_call_count() == 4);
   call = rt_last_call("cmd:rt_build");
   CHECK(call != NULL && call->update == true);
   CHECK(call != NULL && call->flags == 0x3u);
   CHECK(call != NULL && call->src.buffer == backend);
   CHECK(call != NULL && call->src.offset == 0);
   CHECK(call != NULL && call->src.size == buffer_size);

   /* 带 OMM 链接的底层结构（T89）：几何 0 是普通三角形，几何 1 是类型 2 的 OMM
    * 三角形。构建入口把两份几何逐字段换到后端接口，几何 1 的六个 omm_* 字段跟着
    * 过去，几何 0 的六个保持 0；构建标志 0x40（ALLOW_OMM_UPDATE）原值下传。 */
   omm_tri = tri_geoms[1].Triangles;
   memset(&omm_link, 0, sizeof(omm_link));
   omm_link.OpacityMicromapIndexBuffer.StartAddress = base + 0x10000;
   omm_link.OpacityMicromapIndexBuffer.StrideInBytes = 4;
   omm_link.OpacityMicromapIndexFormat = DXGI_FORMAT_R32_UINT;
   omm_link.OpacityMicromapBaseLocation = 3;
   omm_link.OpacityMicromapArray = base + 0x20000;
   tri_geoms[1].Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_0110;
   tri_geoms[1].OMMTriangles.pTriangles = &omm_tri;
   tri_geoms[1].OMMTriangles.pOmmLinkage = &omm_link;
   builds[0].DestAccelerationStructureData = base + 0x6000;
   builds[0].ScratchAccelerationStructureData = base + 0x6400;
   builds[0].Inputs.Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x43;
   sink_reset();
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 5);
   call = rt_last_call("cmd:rt_build");
   CHECK(call != NULL);
   if (call != NULL) {
      CHECK(call->flags == 0x43u);
      CHECK(call->geometry_count == 2);
      CHECK(call->geometry_recorded == 2);
      CHECK(call->geometries[0].type == 0u);
      CHECK(call->geometries[0].omm_linked == false);
      CHECK(call->geometries[0].omm_array_address == 0);
      CHECK(call->geometries[0].omm_index_address == 0);
      CHECK(call->geometries[0].omm_base_location == 0);
      /* 中立结构里 OMM 三角形仍是类型 0（三角形），六个 omm_* 字段是那份链接。 */
      CHECK(call->geometries[1].type == 0u);
      CHECK(call->geometries[1].flags == 0u);
      CHECK(call->geometries[1].vertex_address ==
            tri_geoms[1].OMMTriangles.pTriangles->VertexBuffer.StartAddress);
      CHECK(call->geometries[1].vertex_stride == 12);
      CHECK(call->geometries[1].vertex_count == 3);
      CHECK(call->geometries[1].index_type == (unsigned)D3D12_RT_INDEX_TYPE_NONE);
      CHECK(call->geometries[1].primitive_count == 1);
      CHECK(call->geometries[1].max_vertex == 2);
      CHECK(call->geometries[1].omm_linked == true);
      CHECK(call->geometries[1].omm_array_address == base + 0x20000);
      CHECK(call->geometries[1].omm_index_address == base + 0x10000);
      CHECK(call->geometries[1].omm_index_stride == 4);
      CHECK(call->geometries[1].omm_index_type ==
            (unsigned)D3D12_RT_OMM_INDEX_U32);
      CHECK(call->geometries[1].omm_base_location == 3);
   }
   /* 入参行写出几何 1 的类型名与四个链接字段。 */
   CHECK(sink_contains("geometry[1] Type=2 (OMM_TRIANGLES)"));
   CHECK(sink_contains("OmmIndexFormat=42 (R32_UINT)"));
   CHECK(sink_contains("OmmIndexStride=4"));
   CHECK(sink_contains("OmmBaseLocation=3"));

   end_recording();
   destroy_buffer();
}

/* 用例 6：rt=11 的构建拒绝（目标不对齐与表外标志），都不录、不调后端。 */
static void
case_rt11_build_rejections(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 aabb_geom;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 builds[4];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas0_postbuilds[2];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas1_postbuilds[2];
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base;

   make_board_builds(builds, tri_geoms, &aabb_geom, blas0_postbuilds,
                     blas1_postbuilds);
   d3d12_fake_backend_reset();
   CHECK(create_buffer(buffer_size) == S_OK);
   base = buffer_address();
   begin_recording();

   /* 目标地址 +0x80（不对齐）：写一行原因（字段与取值）、不录。 */
   builds[0].DestAccelerationStructureData = base + 0x80;
   builds[0].ScratchAccelerationStructureData = base + 0x400;
   sink_reset();
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("DestAccelerationStructureData=0x"));
   CHECK(sink_contains("is not 256-byte aligned, the call is not recorded"));

   /* 草稿地址不对齐：同理。 */
   sink_reset();
   builds[0].DestAccelerationStructureData = base;
   builds[0].ScratchAccelerationStructureData = base + 0x180;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("ScratchAccelerationStructureData=0x"));
   CHECK(sink_contains("is not 256-byte aligned, the call is not recorded"));

   /* 实例描述数组不对齐（顶层结构，个数不为 0）。 */
   sink_reset();
   builds[2].DestAccelerationStructureData = base + 0x4000;
   builds[2].ScratchAccelerationStructureData = base + 0x4400;
   builds[2].Inputs.InstanceDescs = base + 0x3008;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[2]);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("InstanceDescs=0x"));
   CHECK(sink_contains("is not 16-byte aligned, the call is not recorded"));

   /* AABB 数组地址不对齐。 */
   sink_reset();
   aabb_geom.AABBs.AABBs.StartAddress = BOARD_RTAS_BLAS1_AABB + 4;
   builds[1].DestAccelerationStructureData = base + 0x2000;
   builds[1].ScratchAccelerationStructureData = base + 0x2400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[1]);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("AABBs.StartAddress=0x"));
   CHECK(sink_contains("is not 8-byte aligned, the call is not recorded"));
   aabb_geom.AABBs.AABBs.StartAddress = BOARD_RTAS_BLAS1_AABB;

   /* 表外标志位 0x200：输入核对拒绝（目标对齐与否不影响先后）。 */
   sink_reset();
   builds[0].Inputs.Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x200;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("Flags=512: has bits outside the known build flags "
                       "(0xff), the call is not recorded"));
   builds[0].Inputs.Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x3;

   /* ALLOW_DATA_ACCESS（0x100）同样拒绝、不录：原因行写字段、原值与"未实现"，
    * 不是"已知位之外"那一条。 */
   sink_reset();
   builds[0].Inputs.Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x100;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("Flags=256: has ALLOW_DATA_ACCESS_0110 0x100, which is "
                       "not implemented"));
   CHECK(sink_contains("the call is not recorded"));
   builds[0].Inputs.Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)0x3;

   /* 列表仍在录制态，后端一次也没被调到。 */
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   end_recording();
   destroy_buffer();
}

/* 用例 7：开发板实测的四组构建入参原样输入一遍——输入核对收下，目标地址
 * 查不到（查找表没有实测的区间），各写一行原因、不录、不调后端。 */
static void
case_board_build_inputs(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 aabb_geom;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 builds[4];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas0_postbuilds[2];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas1_postbuilds[2];
   unsigned i;

   make_board_builds(builds, tri_geoms, &aabb_geom, blas0_postbuilds,
                     blas1_postbuilds);
   d3d12_fake_backend_reset();
   begin_recording();
   sink_reset();

   for (i = 0; i < 4; i++)
      cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(),
                                                       &builds[i]);

   /* 四次都拒绝在同一处（目标地址查不到），原因只写第一次。 */
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_count("is not inside any created buffer") == 1);
   CHECK(sink_contains("DestAccelerationStructureData address "
                       "0x00000001fffa0000"));
   CHECK(sink_contains("the call is not recorded"));
   /* 入参行保留：顶层与底层各一种记录，各写第一次（详细开关关闭时其余
    * 构建不再写）。 */
   CHECK(sink_count("Inputs.Type=1 (BOTTOM_LEVEL) Flags=0x3 NumDescs=2") == 1);
   CHECK(sink_contains("Inputs.Type=0 (TOP_LEVEL) Flags=0x2 NumDescs=4"));
   CHECK(sink_contains("geometry[0] Type=0 (TRIANGLES) Flags=0x1 "
                       "VertexFormat=6 IndexFormat=0 IndexCount=0 "
                       "VertexCount=3 IndexBuffer=0x0 "
                       "VertexBuffer=0x1fffd0000 StrideInBytes=12 "
                       "Transform=0x0"));
   CHECK(sink_contains("postbuild[0] InfoType=0 (COMPACTED_SIZE) "
                       "DestBuffer=0x1fff40000"));
   CHECK(sink_contains("postbuild[1] InfoType=3 (CURRENT_SIZE) "
                       "DestBuffer=0x1fff40008"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   end_recording();
}

/* 用例 8：状态门与空入参。 */
static void
case_build_state_gates(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 aabb_geom;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 builds[4];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas0_postbuilds[2];
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054
      blas1_postbuilds[2];
   uint64_t base;

   make_board_builds(builds, tri_geoms, &aabb_geom, blas0_postbuilds,
                     blas1_postbuilds);
   d3d12_fake_backend_reset();
   CHECK(create_buffer(0x100000ull) == S_OK);
   base = buffer_address();

   /* 已建（没有复位）：写一行原因、不录。 */
   sink_reset();
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list() == S_OK);
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("pfnBuildRaytracingAccelerationStructure"));

   /* 复位到录制态后成功录一次（目标与草稿放在测试缓冲里），随后关闭：已关闭
    * 的列表写一行原因、不录。 */
   builds[0].DestAccelerationStructureData = base;
   builds[0].ScratchAccelerationStructureData = base + 0x400;
   builds[0].NumPostbuildInfoDescs = 0;
   builds[0].pPostbuildInfoDescs = NULL;
   sink_reset();
   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   close_list();
   sink_reset();
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &builds[0]);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   CHECK(sink_contains("pfnBuildRaytracingAccelerationStructure"));
   destroy_list();
   {
      D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
      D3D12DDI_HCOMMANDPOOL_0040 hPool;
      D3D12DDI_HDEVICE hDevice = make_device();

      memset(&hRecorder, 0, sizeof(hRecorder));
      hRecorder.pDrvPrivate = recorder_mem;
      core_table.pfnDestroyCommandRecorder(hDevice, hRecorder);
      memset(&hPool, 0, sizeof(hPool));
      hPool.pDrvPrivate = pool_mem;
      core_table.pfnDestroyCommandPool(hDevice, hPool);
   }

   /* 没有建出的列表句柄（全零）：写一行原因、不崩溃、不录。 */
   {
      D3D12DDI_HCOMMANDLIST null_list;

      memset(&null_list, 0, sizeof(null_list));
      sink_reset();
      cl_table.pfnBuildRaytracingAccelerationStructure(null_list, &builds[0]);
      CHECK(d3d12_fake_backend_rt_call_count() == 1);
      CHECK(sink_contains("pfnBuildRaytracingAccelerationStructure"));
   }

   /* pDesc 为空：写一行原因、不崩溃。 */
   begin_recording();
   sink_reset();
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), NULL);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   CHECK(sink_count(": pDesc is NULL, the call is ignored") == 1);
   end_recording();
   destroy_buffer();
}

/* 用例 9：rt=11 的拷贝，五种录制模式各调一次后端，表外模式拒绝。开发板在拷贝
 * 之前失败，拷贝的入参没有取到；这里的地址取自动建出的测试缓冲，
 * 模式与对齐的规则照 DXR 的 CopyRaytracingAccelerationStructure 一节。 */
static void
case_rt11_copy(void)
{
   D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 desc;
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base;
   void *backend;
   void *cmdbuf;
   const struct d3d12_fake_backend_rt_call *call;

   d3d12_fake_backend_reset();
   CHECK(create_buffer(buffer_size) == S_OK);
   base = buffer_address();
   backend = buffer_backend();
   CHECK(base != 0);
   CHECK(backend != NULL);
   begin_recording();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);

   /* 克隆：两侧都是加速结构，各换出堆内的位置。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + 0x400;
   desc.SourceAccelerationStructureData = base;
   desc.Mode = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   call = rt_last_call("cmd:rt_copy");
   CHECK(call != NULL);
   if (call != NULL) {
      CHECK(call->cmdbuf == cmdbuf);
      CHECK(call->mode == 0u);
      CHECK(call->dst_as.buffer == backend);
      CHECK(call->dst_as.offset == 0x400);
      CHECK(call->src_as.buffer == backend);
      CHECK(call->src_as.offset == 0);
      CHECK(call->src_address == 0);
      CHECK(call->dst_address == 0);
   }
   /* 入参行保留。 */
   CHECK(sink_contains("Dest=0x"));
   CHECK(sink_contains("Mode=0 (CLONE)"));

   /* 压缩：同克隆，中立编号 1。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + 0x800;
   desc.SourceAccelerationStructureData = base;
   desc.Mode = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 2);
   call = rt_last_call("cmd:rt_copy");
   CHECK(call != NULL && call->mode == 1u);
   CHECK(call != NULL && call->dst_as.offset == 0x800);

   /* 序列化：源是加速结构，目的地是普通内存地址（原地址交后端）。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + 0xC00;
   desc.SourceAccelerationStructureData = base;
   desc.Mode = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 3);
   call = rt_last_call("cmd:rt_copy");
   CHECK(call != NULL && call->mode == 2u);
   CHECK(call != NULL && call->src_as.offset == 0);
   CHECK(call != NULL && call->dst_as.buffer == NULL);
   CHECK(call != NULL && call->dst_address == base + 0xC00);

   /* 反序列化：源是普通内存地址，目的地是加速结构。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + 0x1000;
   desc.SourceAccelerationStructureData = base + 0x800;
   desc.Mode = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 4);
   call = rt_last_call("cmd:rt_copy");
   CHECK(call != NULL && call->mode == 3u);
   CHECK(call != NULL && call->dst_as.offset == 0x1000);
   CHECK(call != NULL && call->src_as.buffer == NULL);
   CHECK(call != NULL && call->src_address == base + 0x800);
   CHECK(sink_contains("Mode=4 (DESERIALIZE)"));

   /* 工具可视化（2）：源是加速结构，目的地是普通内存地址，另交目的缓冲与从偏移
    * 起的余下字节数；中立编号是本驱动自己的 4。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + 0x1400;
   desc.SourceAccelerationStructureData = base + 0x400;
   desc.Mode =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 5);
   call = rt_last_call("cmd:rt_copy");
   CHECK(call != NULL && call->mode == 4u);
   CHECK(call != NULL && call->src_as.buffer == backend);
   CHECK(call != NULL && call->src_as.offset == 0x400);
   CHECK(call != NULL && call->dst_as.buffer == backend);
   CHECK(call != NULL && call->dst_as.offset == 0x1400);
   /* 余下字节数是缓冲总大小减偏移，不是缓冲总大小。 */
   CHECK(call != NULL && call->dst_as.size == buffer_size - 0x1400);
   CHECK(call != NULL && call->dst_address == base + 0x1400);
   CHECK(call != NULL && call->src_address == 0);
   CHECK(sink_contains("Mode=2 (VISUALIZATION_DECODE_FOR_TOOLS)"));

   /* 表外模式 5：写原因、不录、不调后端。 */
   sink_reset();
   desc.Mode = (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE)5;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 5);
   CHECK(sink_contains("Mode=5: is not a raytracing copy mode, the call is not "
                       "recorded"));

   /* 源地址落在测试缓冲之外：写原因、不录。 */
   sink_reset();
   desc.SourceAccelerationStructureData = base + buffer_size + 0x400;
   desc.Mode = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 5);
   CHECK(sink_contains("SourceAccelerationStructureData address 0x"));
   CHECK(sink_contains("is not inside any created buffer"));

   /* 目标地址 +0x40（不是 128 的倍数）：写原因、不录。工具可视化同样先核对齐。
    * 拷贝入口只给地址，加速结构与 OMM 数组共用，对齐取两者中较松的 128（256 的
    * 加速结构也满足 128）。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + 0x40;
   desc.SourceAccelerationStructureData = base;
   desc.Mode = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 5);
   CHECK(sink_contains("DestAccelerationStructureData=0x"));
   CHECK(sink_contains("is not 128-byte aligned, the call is not recorded"));

   /* 源地址 +0x40（不是 128 的倍数）：写原因、不录。与目标一侧的核对是两个分支，
    * 这里各取一例。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + 0x400;
   desc.SourceAccelerationStructureData = base + 0x40;
   desc.Mode = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 5);
   CHECK(sink_contains("SourceAccelerationStructureData=0x"));
   CHECK(sink_contains("is not 128-byte aligned, the call is not recorded"));
   CHECK(!sink_contains("DestAccelerationStructureData=0x"));

   /* OMM 数组的拷贝：两个地址都按 128 字节对齐、按 256 字节不对齐时收下（OMM
    * 数组的目标与源只要求 128）。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + 0x80;
   desc.SourceAccelerationStructureData = base + 0x180;
   desc.Mode = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 6);
   call = rt_last_call("cmd:rt_copy");
   CHECK(call != NULL && call->mode == 0u);
   CHECK(call != NULL && call->dst_as.offset == 0x80);
   CHECK(call != NULL && call->src_as.offset == 0x180);

   /* 工具可视化的目标地址落在这个缓冲之外：写原因、不录。 */
   sink_reset();
   desc.DestAccelerationStructureData = base + buffer_size + 0x200;
   desc.SourceAccelerationStructureData = base;
   desc.Mode =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS;
   cl_table.pfnCopyRaytracingAccelerationStructure(list_handle(), &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 6);
   CHECK(sink_contains("DestAccelerationStructureData address 0x"));
   CHECK(sink_contains("is not inside any created buffer"));

   end_recording();
   destroy_buffer();
}

/* 用例 10：rt=11 的构建后信息，一个源与三个源，目标按类型字节数连续排列。 */
static void
case_rt11_postbuild(void)
{
   D3D12DDIARG_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_0054 desc;
   D3D12DDI_GPU_VIRTUAL_ADDRESS sources[3];
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base;
   void *backend;
   void *cmdbuf;
   const struct d3d12_fake_backend_rt_call *call;
   UINT i;

   d3d12_fake_backend_reset();
   CHECK(create_buffer(buffer_size) == S_OK);
   base = buffer_address();
   backend = buffer_backend();
   CHECK(base != 0);
   CHECK(backend != NULL);
   begin_recording();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);

   /* 一个源、压缩后大小：目标在 +0x2000。 */
   sources[0] = base;
   memset(&desc, 0, sizeof(desc));
   desc.Desc.InfoType =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
   desc.Desc.DestBuffer = base + 0x2000;
   desc.NumSourceAccelerationStructures = 1;
   desc.pSourceAccelerationStructureData = sources;
   sink_reset();
   cl_table.pfnEmitRaytracingAccelerationStructurePostbuildInfo(list_handle(),
                                                                &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   call = rt_last_call("cmd:rt_postbuild_info");
   CHECK(call != NULL);
   if (call != NULL) {
      CHECK(call->cmdbuf == cmdbuf);
      CHECK(call->info_type == 0u);
      CHECK(call->dest_buffer == backend);
      CHECK(call->dest_offset == 0x2000);
      CHECK(call->source_count == 1);
      CHECK(call->sources[0].buffer == backend);
      CHECK(call->sources[0].offset == 0);
   }
   /* 入参行与源地址行保留。 */
   CHECK(sink_contains("Desc.InfoType=0 (COMPACTED_SIZE) Desc.DestBuffer=0x"));
   CHECK(sink_contains("NumSourceAccelerationStructures=1"));
   CHECK(sink_contains("source[0]=0x"));

   /* 三个源、压缩后大小：每个目标 8 字节，偏移是 +0x2000、+0x2008、+0x2010。 */
   sources[1] = base + 0x1000;
   sources[2] = base + 0x200;
   desc.NumSourceAccelerationStructures = 3;
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnEmitRaytracingAccelerationStructurePostbuildInfo(list_handle(),
                                                                &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 3);
   for (i = 0; i < 3; i++) {
      call = d3d12_fake_backend_rt_call((int)i);
      CHECK(call != NULL && strcmp(call->name, "cmd:rt_postbuild_info") == 0);
      if (call != NULL) {
         CHECK(call->cmdbuf == cmdbuf);
         CHECK(call->info_type == 0u);
         CHECK(call->dest_buffer == backend);
         CHECK(call->dest_offset == 0x2000u + (uint64_t)i * 8u);
         CHECK(call->source_count == 1);
         CHECK(call->sources[0].buffer == backend);
      }
   }
   call = rt_last_call("cmd:rt_postbuild_info");
   CHECK(call != NULL && call->sources[0].offset == 0x200);

   /* 三个源、序列化：每个目标 16 字节，偏移是 +0x3000、+0x3010、+0x3020。 */
   desc.Desc.InfoType =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION;
   desc.Desc.DestBuffer = base + 0x3000;
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnEmitRaytracingAccelerationStructurePostbuildInfo(list_handle(),
                                                                &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 3);
   for (i = 0; i < 3; i++) {
      call = d3d12_fake_backend_rt_call((int)i);
      CHECK(call != NULL && call->info_type == 2u);
      CHECK(call != NULL && call->dest_offset == 0x3000u + (uint64_t)i * 16u);
      CHECK(call != NULL && call->source_count == 1);
   }

   /* 源地址落在测试缓冲之外：写原因、不录、不调后端。 */
   desc.Desc.InfoType =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
   desc.Desc.DestBuffer = base + 0x2000;
   desc.NumSourceAccelerationStructures = 1;
   sources[0] = base + buffer_size + 0x400;
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnEmitRaytracingAccelerationStructurePostbuildInfo(list_handle(),
                                                                &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("source acceleration structure address 0x"));
   CHECK(sink_contains("is not inside any created buffer"));

   /* 目标地址 8 字节不对齐（%8 = 4）：写原因、不录、不调后端。 */
   desc.Desc.InfoType =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
   desc.Desc.DestBuffer = base + 0x2004;
   desc.NumSourceAccelerationStructures = 1;
   sources[0] = base;
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnEmitRaytracingAccelerationStructurePostbuildInfo(list_handle(),
                                                                &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("is not 8-byte aligned, the call is not recorded"));

   /* 三个源、序列化：第三个目标（+0x100000）越过测试缓冲的尾端。解析与校验
    * 先做完一遍，所以前两个源也不录（目标检查全部通过前一个源都不调后端）。 */
   desc.Desc.InfoType =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION;
   desc.Desc.DestBuffer = base + buffer_size - 0x20;
   desc.NumSourceAccelerationStructures = 3;
   sources[0] = base;
   sources[1] = base + 0x1000;
   sources[2] = base + 0x200;
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnEmitRaytracingAccelerationStructurePostbuildInfo(list_handle(),
                                                                &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("postbuild DestBuffer address 0x"));
   CHECK(sink_contains("is not inside any created buffer"));

   /* 表外类型 4：写原因、不录、不调后端。 */
   desc.Desc.InfoType =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TYPE)4;
   sources[0] = base;
   sink_reset();
   cl_table.pfnEmitRaytracingAccelerationStructurePostbuildInfo(list_handle(),
                                                                &desc);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("Desc.InfoType=4 is not a raytracing postbuild info "
                       "type"));

   end_recording();
   destroy_buffer();
}

/* 用例 11：加速结构缓冲的标志与堆。带 0x2000 时同一份
 * 标志要带 UNORDERED_ACCESS（0x80）、堆要是默认堆（L1）；不带 0x2000 时不拒
 * 绝，初始布局不核对。纹理带这一位照现有规则拒绝。 */
static void
case_rtas_resource_flags(void)
{
   const D3D12DDI_RESOURCE_FLAGS_0003 as_only =
      (D3D12DDI_RESOURCE_FLAGS_0003)
         D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE;
   /* 开发板实测的加速结构缓冲标志 0x90 的 DDI 写法：0x90 即 DDI 的
    * SHADER_RESOURCE 0x10 ｜ UAV 0x80，资源标志里要核对的是 UAV 的 0x80。 */
   const D3D12DDI_RESOURCE_FLAGS_0003 as_uav =
      (D3D12DDI_RESOURCE_FLAGS_0003)(
         (unsigned)D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE |
         (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);

   d3d12_fake_backend_reset();

   /* 1. 带加速结构标志与 UAV、默认堆：收下。 */
   sink_reset();
   CHECK(create_resource_with(0x100000ull, D3D12DDI_MEMORY_POOL_L1,
                              D3D12DDI_RT_BUFFER, as_uav,
                              D3D12DDI_BARRIER_LAYOUT_UNDEFINED) == S_OK);
   destroy_buffer();

   /* 2. 默认堆上仅带加速结构标志、不带 UAV：收下（Windows 11 D3D12Core 对
    * CreateCommittedResource3 的该组合直接放行到 pfnCreateHeapAndResource，
    * 且 ProcessDriverErrors 只允许 S_OK/E_OUTOFMEMORY；回 E_INVALIDARG 会移除
    * 设备，与 WARP、NVIDIA 一致收下不移除设备）。 */
   sink_reset();
   CHECK(create_resource_with(0x100000ull, D3D12DDI_MEMORY_POOL_L1,
                              D3D12DDI_RT_BUFFER, as_only,
                              D3D12DDI_BARRIER_LAYOUT_UNDEFINED) == S_OK);
   CHECK(!sink_contains("raytracing acceleration structure buffer rejected"));
   destroy_buffer();

   /* 3. CPU 可见的堆（上传堆：系统内存 L0、写合并）：拒绝，原因写页属性。 */
   sink_reset();
   CHECK(create_resource_with(0x100000ull, D3D12DDI_MEMORY_POOL_L0,
                              D3D12DDI_RT_BUFFER, as_uav,
                              D3D12DDI_BARRIER_LAYOUT_UNDEFINED) == E_INVALIDARG);
   CHECK(sink_contains("is CPU visible"));
   CHECK(sink_contains("CPUPageProperty=1"));

   /* 3b. UMA 上的默认堆：L0、CPU 不可访问。开发板实测 vkd3d-proton
    * test_raytracing_acceleration_structure_validation 的默认堆到达驱动时就是
    * MemoryPool=0；只带加速结构位（不带 UAV）也收下，不写拒绝行。 */
   sink_reset();
   CHECK(create_resource_with_page(0x100000ull, D3D12DDI_MEMORY_POOL_L0,
                                   D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                                   D3D12DDI_RT_BUFFER, as_only,
                                   D3D12DDI_BARRIER_LAYOUT_UNDEFINED) == S_OK);
   CHECK(!sink_contains("raytracing acceleration structure buffer rejected"));
   destroy_buffer();

   sink_reset();
   CHECK(create_resource_with_page(0x100000ull, D3D12DDI_MEMORY_POOL_L0,
                                   D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                                   D3D12DDI_RT_BUFFER, as_uav,
                                   D3D12DDI_BARRIER_LAYOUT_UNDEFINED) == S_OK);
   destroy_buffer();

   /* 4. 纹理带这一位：照现有规则拒绝（按纹理模块写的原因）。 */
   sink_reset();
   CHECK(create_resource_with(64, D3D12DDI_MEMORY_POOL_L1,
                              D3D12DDI_RT_TEXTURE2D, as_uav,
                              D3D12DDI_BARRIER_LAYOUT_UNDEFINED) == E_INVALIDARG);
   CHECK(sink_contains("raytracing acceleration structures are not supported"));

   /* 5. 不带 0x2000、初始布局 UNDEFINED 的缓冲：收下（不核对初始状态）。 */
   sink_reset();
   CHECK(create_resource_with(0x100000ull, D3D12DDI_MEMORY_POOL_L1,
                              D3D12DDI_RT_BUFFER,
                              D3D12DDI_RESOURCE_FLAG_0003_NONE,
                              D3D12DDI_BARRIER_LAYOUT_UNDEFINED) == S_OK);
   destroy_buffer();
}

/* ---- 用例 12～17：待建批（RK_D3D12_RT_BATCH） ------------------------------ */

/* 建列表时读 RK_D3D12_RT_BATCH：value 为空表示未设。 */
static void
set_rt_batch_env(const char *value)
{
   SetEnvironmentVariableA("RK_D3D12_RT_BATCH", value);
}

/* 往批里放一份只有类型与三段区间的构建（纯函数用例不分配几何）。 */
static void
batch_entry_set(struct d3d12_rt_batch *batch, uint32_t index,
                enum d3d12_rt_structure_type type, uint64_t dest,
                uint64_t dest_size, uint64_t scratch, uint64_t scratch_size,
                uint64_t src, uint64_t src_size)
{
   struct d3d12_rt_batch_entry *entry;

   if (index >= D3D12_RT_BATCH_MAX) {
      CHECK(0);
      return;
   }

   entry = &batch->entries[index];
   memset(entry, 0, sizeof(*entry));
   entry->type = type;
   entry->ranges[0] =
      (struct d3d12_rt_batch_range){ .address = dest, .size = dest_size };
   entry->ranges[1] =
      (struct d3d12_rt_batch_range){ .address = scratch, .size = scratch_size };
   entry->ranges[2] =
      (struct d3d12_rt_batch_range){ .address = src, .size = src_size };
   batch->count = index + 1;
}

/* 候选的三段区间（与 batch_entry_set 同一格式）。 */
static void
batch_ranges(struct d3d12_rt_batch_range ranges[3], uint64_t dest,
             uint64_t dest_size, uint64_t scratch, uint64_t scratch_size,
             uint64_t src, uint64_t src_size)
{
   ranges[0] =
      (struct d3d12_rt_batch_range){ .address = dest, .size = dest_size };
   ranges[1] =
      (struct d3d12_rt_batch_range){ .address = scratch, .size = scratch_size };
   ranges[2] =
      (struct d3d12_rt_batch_range){ .address = src, .size = src_size };
}

/* 假后端记下的 cmd:rt_build 记录按后端调用分组：每次调用的份数从 info_index
 * 归零的那一条记下，返回调用次数（最多写 max_calls 个份数）。 */
static int
rt_build_calls(uint32_t *sizes, int max_calls)
{
   int calls = 0;
   int total = d3d12_fake_backend_rt_call_count();
   int i;

   for (i = 0; i < total; i++) {
      const struct d3d12_fake_backend_rt_call *call =
         d3d12_fake_backend_rt_call(i);

      if (call == NULL || strcmp(call->name, "cmd:rt_build") != 0)
         continue;
      CHECK(call->info_count >= 1);
      CHECK(call->info_index < call->info_count);
      if (call->info_index == 0) {
         if (calls < max_calls)
            sizes[calls] = call->info_count;
         calls++;
      }
   }
   return calls;
}

/* 用例 12：纯函数六例与 RK_D3D12_RT_BATCH 的解析。 */
static void
case_rt_batch_rules(void)
{
   struct d3d12_rt_batch *batch = d3d12_rt_batch_create();
   struct d3d12_rt_batch_range ranges[3];
   bool invalid = false;
   uint32_t i;

   CHECK(batch != NULL);
   if (batch == NULL)
      return;

   /* 未设与空串取 0（缺省）；"0"/"1" 各取自己；其余取 0 并置 invalid。 */
   /* 缺省值 1：未设、空串与非法原文都取 1 */
   CHECK(D3D12_RT_BATCH_DEFAULT == 1);
   CHECK(d3d12_rt_batch_parse_env(NULL, &invalid) == 1 && !invalid);
   CHECK(d3d12_rt_batch_parse_env("", &invalid) == 1 && !invalid);
   CHECK(d3d12_rt_batch_parse_env("0", &invalid) == 0 && !invalid);
   CHECK(d3d12_rt_batch_parse_env("1", &invalid) == 1 && !invalid);
   CHECK(d3d12_rt_batch_parse_env("on", &invalid) == 1 && invalid);

   /* 1. 空批 → 追加。 */
   batch_ranges(ranges, 0x1000, 0x100, 0x2000, 0x100, 0, 0);
   CHECK(d3d12_rt_batch_can_append(batch, D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                                   ranges) == D3D12_RT_BATCH_APPEND);

   /* 2. 同为底层、区间不交 → 追加。 */
   batch_entry_set(batch, 0, D3D12_RT_STRUCTURE_BOTTOM_LEVEL, 0x1000, 0x100,
                   0x2000, 0x100, 0, 0);
   batch_ranges(ranges, 0x3000, 0x100, 0x4000, 0x100, 0, 0);
   CHECK(d3d12_rt_batch_can_append(batch, D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                                   ranges) == D3D12_RT_BATCH_APPEND);

   /* 3. 底层之后接顶层 → 先冲刷（类型变化）。 */
   CHECK(d3d12_rt_batch_can_append(batch, D3D12_RT_STRUCTURE_TOP_LEVEL,
                                   ranges) == D3D12_RT_BATCH_FLUSH_TYPE);

   /* 4. 本份目的与批里一份的草稿相交 → 先冲刷（区间相交）。 */
   batch_ranges(ranges, 0x2050, 0x100, 0x4000, 0x100, 0, 0);
   CHECK(d3d12_rt_batch_can_append(batch, D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                                   ranges) == D3D12_RT_BATCH_FLUSH_RANGE);

   /* 5. 更新模式的源与批里一份的目的相交 → 先冲刷（区间相交）。 */
   batch_ranges(ranges, 0x8000, 0x100, 0x9000, 0x100, 0x1050, 0x100);
   CHECK(d3d12_rt_batch_can_append(batch, D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                                   ranges) == D3D12_RT_BATCH_FLUSH_RANGE);

   /* 6. 批里已有 64 份 → 先冲刷（批满）。 */
   for (i = 0; i < D3D12_RT_BATCH_MAX; i++) {
      batch_entry_set(batch, i, D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                      0x10000 + (uint64_t)i * 0x1000, 0x100,
                      0x80000 + (uint64_t)i * 0x1000, 0x100, 0, 0);
   }
   batch_ranges(ranges, 0x1000, 0x100, 0x2000, 0x100, 0, 0);
   CHECK(d3d12_rt_batch_can_append(batch, D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                                   ranges) == D3D12_RT_BATCH_FLUSH_FULL);

   /* 区间的右端点是 64 位饱和加法：地址加长度越过 UINT64_MAX 时取
    * UINT64_MAX，不回绕。起点在最高端的区间与低端区间因此不相交。 */
   CHECK(d3d12_rt_batch_range_end(UINT64_MAX - 0x100, 0x400) == UINT64_MAX);
   batch_entry_set(batch, 0, D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                   UINT64_MAX - 0x100, 0x400, 0x2000, 0x100, 0, 0);
   batch_ranges(ranges, 0x0, 0x200, 0x4000, 0x100, 0, 0);
   CHECK(d3d12_rt_batch_can_append(batch, D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                                   ranges) == D3D12_RT_BATCH_APPEND);

   d3d12_rt_batch_destroy(&batch);
   CHECK(batch == NULL);
}

/* 用例 13：旋钮为 1，两次底层构建之间没有别的命令 → Close 冲刷一次、2 份。 */
static void
case_rt_batch_two_blas_close(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 build;
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base1, base2;
   uint32_t sizes[8];

   make_blas0_geometries(tri_geoms);
   build = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
                      0x3, 2, 0, 0, 0);
   build.Inputs.pGeometryDescs = tri_geoms;

   set_rt_batch_env("1");
   d3d12_fake_backend_reset();
   /* 假后端的默认不透明分配给所有堆同一个 GPU 地址；打开可写映射让两个堆拿到
    * 递增的两个地址（待建批的区间判交叠要两个不同的堆）。 */
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_buffer(buffer_size) == S_OK);
   CHECK(create_second_buffer(buffer_size) == S_OK);
   base1 = buffer_address();
   base2 = second_buffer_address();
   begin_recording();
   sink_reset();

   /* 第一份：缓冲 1。攒进批，后端还没有被调到。 */
   build.DestAccelerationStructureData = base1;
   build.ScratchAccelerationStructureData = base1 + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   /* 第二份：缓冲 2。区间与第一份不相交，追加进同一批。 */
   build.DestAccelerationStructureData = base2;
   build.ScratchAccelerationStructureData = base2 + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   /* Close 冲刷：一次后端调用、2 份；日志写出份数与原因。 */
   sink_reset();
   close_list();
   CHECK(rt_build_calls(sizes, 8) == 1);
   CHECK(sizes[0] == 2);
   CHECK(d3d12_fake_backend_rt_call_count() == 2);
   CHECK(sink_contains("pfnCloseCommandList: command list "));
   CHECK(sink_contains("2 raytracing build(s) recorded in one call "
                       "(pfnCloseCommandList)"));

   end_recording();
   destroy_second_buffer();
   destroy_buffer();
   d3d12_fake_backend_set_writable_mapping(0);
   set_rt_batch_env("0");
}

/* 用例 14：底层、ResourceBarrier、底层 → 两次调用各 1 份。 */
static void
case_rt_batch_barrier_flush(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 build;
   const UINT64 buffer_size = 0x100000ull;
   struct d3d12_device *dev;
   void *cmdbuf;
   uint64_t base1, base2;
   uint32_t sizes[8];

   make_blas0_geometries(tri_geoms);
   build = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
                      0x3, 2, 0, 0, 0);
   build.Inputs.pGeometryDescs = tri_geoms;

   set_rt_batch_env("1");
   d3d12_fake_backend_reset();
   /* 假后端的默认不透明分配给所有堆同一个 GPU 地址；打开可写映射让两个堆拿到
    * 递增的两个地址（待建批的区间判交叠要两个不同的堆）。 */
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_buffer(buffer_size) == S_OK);
   CHECK(create_second_buffer(buffer_size) == S_OK);
   base1 = buffer_address();
   base2 = second_buffer_address();
   begin_recording();
   sink_reset();

   build.DestAccelerationStructureData = base1;
   build.ScratchAccelerationStructureData = base1 + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   /* 别的写命令缓冲的入口（屏障走同一个解析）把批一次交出。 */
   sink_reset();
   CHECK(d3d12_cmd_list_recording_target(list_handle(), "pfnResourceBarrier",
                                          &dev, &cmdbuf));
   CHECK(rt_build_calls(sizes, 8) == 1);
   CHECK(sizes[0] == 1);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   CHECK(sink_contains("pfnResourceBarrier: command list "));
   CHECK(sink_contains("1 raytracing build(s) recorded in one call "
                       "(pfnResourceBarrier)"));

   /* 第二份攒进新的一批，Close 再冲刷一次。 */
   build.DestAccelerationStructureData = base2;
   build.ScratchAccelerationStructureData = base2 + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   sink_reset();
   close_list();
   CHECK(rt_build_calls(sizes, 8) == 2);
   CHECK(sizes[0] == 1 && sizes[1] == 1);
   CHECK(d3d12_fake_backend_rt_call_count() == 2);

   end_recording();
   destroy_second_buffer();
   destroy_buffer();
   d3d12_fake_backend_set_writable_mapping(0);
   set_rt_batch_env("0");
}

/* 用例 15：底层之后接顶层 → 类型变化先冲刷；两份各一次调用。 */
static void
case_rt_batch_type_change(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 blas, tlas;
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base1, base2;
   uint32_t sizes[8];

   make_blas0_geometries(tri_geoms);
   blas = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
                     0x3, 2, 0, 0, 0);
   blas.Inputs.pGeometryDescs = tri_geoms;
   tlas = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL,
                     0x2, 4, 0, 0, 0);

   set_rt_batch_env("1");
   d3d12_fake_backend_reset();
   /* 假后端的默认不透明分配给所有堆同一个 GPU 地址；打开可写映射让两个堆拿到
    * 递增的两个地址（待建批的区间判交叠要两个不同的堆）。 */
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_buffer(buffer_size) == S_OK);
   CHECK(create_second_buffer(buffer_size) == S_OK);
   base1 = buffer_address();
   base2 = second_buffer_address();
   begin_recording();
   sink_reset();

   blas.DestAccelerationStructureData = base1;
   blas.ScratchAccelerationStructureData = base1 + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &blas);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   sink_reset();
   tlas.DestAccelerationStructureData = base2 + 0x4000;
   tlas.ScratchAccelerationStructureData = base2 + 0x4400;
   tlas.Inputs.InstanceDescs = base2 + 0x3000;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &tlas);
   CHECK(rt_build_calls(sizes, 8) == 1);
   CHECK(sizes[0] == 1);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   CHECK(sink_contains("1 raytracing build(s) recorded in one call "
                       "(type change)"));

   sink_reset();
   close_list();
   CHECK(rt_build_calls(sizes, 8) == 2);
   CHECK(sizes[1] == 1);
   CHECK(d3d12_fake_backend_rt_call_count() == 2);

   end_recording();
   destroy_second_buffer();
   destroy_buffer();
   d3d12_fake_backend_set_writable_mapping(0);
   set_rt_batch_env("0");
}

/* 用例 16：同一缓冲里两份构建的区间相交 → 先冲刷（range overlap）。 */
static void
case_rt_batch_range_overlap(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 build;
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base;
   uint32_t sizes[8];

   make_blas0_geometries(tri_geoms);
   build = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
                      0x3, 2, 0, 0, 0);
   build.Inputs.pGeometryDescs = tri_geoms;

   set_rt_batch_env("1");
   d3d12_fake_backend_reset();
   CHECK(create_buffer(buffer_size) == S_OK);
   base = buffer_address();
   begin_recording();
   sink_reset();

   build.DestAccelerationStructureData = base;
   build.ScratchAccelerationStructureData = base + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   /* 同一堆里第二份的目标落在第一份"从地址到堆末尾"的区间里。 */
   sink_reset();
   build.DestAccelerationStructureData = base + 0x2000;
   build.ScratchAccelerationStructureData = base + 0x2400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(rt_build_calls(sizes, 8) == 1);
   CHECK(sizes[0] == 1);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   CHECK(sink_contains("1 raytracing build(s) recorded in one call "
                       "(range overlap)"));

   close_list();
   CHECK(d3d12_fake_backend_rt_call_count() == 2);

   end_recording();
   destroy_buffer();
   set_rt_batch_env("0");
}

/* 用例 17：旋钮为 0（缺省）→ 每次构建一次后端调用，与起点相同。 */
static void
case_rt_batch_off(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 build;
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base1, base2;
   uint32_t sizes[8];

   make_blas0_geometries(tri_geoms);
   build = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
                      0x3, 2, 0, 0, 0);
   build.Inputs.pGeometryDescs = tri_geoms;

   set_rt_batch_env("0");
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_buffer(buffer_size) == S_OK);
   CHECK(create_second_buffer(buffer_size) == S_OK);
   base1 = buffer_address();
   base2 = second_buffer_address();
   sink_reset();
   begin_recording();
   /* 建成行写出旋钮的取值。 */
   CHECK(sink_contains("RK_D3D12_RT_BATCH=0"));

   build.DestAccelerationStructureData = base1;
   build.ScratchAccelerationStructureData = base1 + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);

   build.DestAccelerationStructureData = base2;
   build.ScratchAccelerationStructureData = base2 + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 2);
   CHECK(rt_build_calls(sizes, 8) == 2);
   CHECK(sizes[0] == 1 && sizes[1] == 1);

   close_list();
   CHECK(d3d12_fake_backend_rt_call_count() == 2);

   end_recording();
   destroy_second_buffer();
   destroy_buffer();
   d3d12_fake_backend_set_writable_mapping(0);
   set_rt_batch_env("0");
}

/* 用例 18：Reset 之后待建批为空；销毁列表丢弃待建批、不调后端。 */
static void
case_rt_batch_reset(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 build;
   const UINT64 buffer_size = 0x100000ull;
   struct d3d12_rt_batch *batch;
   uint64_t base;

   make_blas0_geometries(tri_geoms);
   build = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
                      0x3, 2, 0, 0, 0);
   build.Inputs.pGeometryDescs = tri_geoms;

   set_rt_batch_env("1");
   d3d12_fake_backend_reset();
   CHECK(create_buffer(buffer_size) == S_OK);
   base = buffer_address();
   sink_reset();
   begin_recording();
   CHECK(sink_contains("RK_D3D12_RT_BATCH=1"));

   build.DestAccelerationStructureData = base;
   build.ScratchAccelerationStructureData = base + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   /* Close 先冲刷一次。 */
   sink_reset();
   close_list();
   CHECK(d3d12_fake_backend_rt_call_count() == 1);

   /* Reset 丢弃待建批：批为空，不调后端。 */
   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   batch = d3d12_cmd_list_rt_batch_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(batch != NULL && batch->count == 0);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);

   /* 复位后攒一份但不关闭：销毁列表时丢弃，仍不调后端。 */
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   batch = d3d12_cmd_list_rt_batch_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(batch != NULL && batch->count == 1);
   end_recording();
   CHECK(d3d12_fake_backend_rt_call_count() == 1);

   destroy_buffer();
   set_rt_batch_env("0");
}

/* 用例 18：不设 RK_D3D12_RT_BATCH 时取缺省值 1，建成行写 =1，构建进待建批、
 * Close 时一次交给后端。 */
static void
case_rt_batch_default(void)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 tri_geoms[2];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 build;
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base;

   make_blas0_geometries(tri_geoms);
   build = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
                      0x3, 2, 0, 0, 0);
   build.Inputs.pGeometryDescs = tri_geoms;

   set_rt_batch_env(NULL);
   d3d12_fake_backend_reset();
   CHECK(create_buffer(buffer_size) == S_OK);
   base = buffer_address();
   sink_reset();
   begin_recording();
   CHECK(sink_contains("RK_D3D12_RT_BATCH=1"));

   build.DestAccelerationStructureData = base;
   build.ScratchAccelerationStructureData = base + 0x400;
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);

   close_list();
   CHECK(d3d12_fake_backend_rt_call_count() == 1);

   end_recording();
   destroy_buffer();
   set_rt_batch_env("0");
}

/* 用例：OMM 数组的预建信息（结构类型 2）。直方图换成 26 个"细分级 × 格式"组，
 * 后端交回结果大小与构建草稿（更新草稿为 0）；越界的细分级、未知格式与表外标志
 * 拒绝，三个字节数写 0、不调后端。 */
static void
case_rt11_omm_prebuild(void)
{
   D3D12DDI_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY_0110 histogram[3];
   D3D12DDI_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC_0110 omm;
   D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 inputs;
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_0054 prebuild;
   D3D12DDI_HDEVICE hDevice = make_device();
   const struct d3d12_fake_backend_rt_call *call;

   memset(histogram, 0, sizeof(histogram));
   histogram[0] = (D3D12DDI_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY_0110){
      .Count = 3,
      .SubdivisionLevel = 2,
      .Format = D3D12DDI_RAYTRACING_OPACITY_MICROMAP_FORMAT_OC1_4_STATE,
   };
   histogram[1] = (D3D12DDI_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY_0110){
      .Count = 1,
      .SubdivisionLevel = 0,
      .Format = D3D12DDI_RAYTRACING_OPACITY_MICROMAP_FORMAT_OC1_2_STATE,
   };
   histogram[2] = (D3D12DDI_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY_0110){
      .Count = 1,
      .SubdivisionLevel = 12,
      .Format = D3D12DDI_RAYTRACING_OPACITY_MICROMAP_FORMAT_OC1_4_STATE,
   };

   memset(&omm, 0, sizeof(omm));
   omm.NumOmmHistogramEntries = 3;
   omm.pOmmHistogram = histogram;
   omm.InputBuffer = 0x1000;
   omm.PerOmmDescs.StartAddress = 0x2000;
   omm.PerOmmDescs.StrideInBytes = 8;

   memset(&inputs, 0, sizeof(inputs));
   inputs.Type =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY_0110;
   inputs.Flags =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
   inputs.NumDescs = 1;
   inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
   inputs.pOpacityMicromapArrayDesc = &omm;

   /* 三项由后端交回：结果 512、构建草稿 104、更新草稿 0。描述要点按中立结构记
    * 下（组数 5 是三项之和）。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(&prebuild, 0xAA, sizeof(prebuild));
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(hDevice, &inputs,
                                                               &prebuild);
   CHECK(prebuild.ResultDataMaxSizeInBytes ==
         D3D12_FAKE_BACKEND_RT_OMM_RESULT_SIZE);
   CHECK(prebuild.ScratchDataSizeInBytes ==
         D3D12_FAKE_BACKEND_RT_OMM_BUILD_SCRATCH_SIZE);
   CHECK(prebuild.UpdateScratchDataSizeInBytes == 0);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   call = rt_last_call("rt:omm_build_sizes");
   CHECK(call != NULL);
   if (call != NULL) {
      CHECK(call->type ==
            (unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY_0110);
      CHECK(call->omm_triangle_count == 5);
      CHECK(call->omm_input_buffer == 0x1000);
      CHECK(call->omm_desc_address == 0x2000);
      CHECK(call->omm_desc_stride == 8);
   }
   CHECK(sink_contains("Type=2 (OPACITY_MICROMAP_ARRAY)"));
   CHECK(sink_contains("sizes result=512 (rounded up to 512 for the 128-byte "
                       "alignment) build_scratch=104 update_scratch=0 "
                       "triangles=5"));

   /* 越界的细分级 13：拒绝，三个字节数写 0，不调后端。 */
   histogram[0].SubdivisionLevel = 13;
   d3d12_fake_backend_reset();
   sink_reset();
   memset(&prebuild, 0xAA, sizeof(prebuild));
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(hDevice, &inputs,
                                                               &prebuild);
   CHECK(prebuild.ResultDataMaxSizeInBytes == 0);
   CHECK(prebuild.ScratchDataSizeInBytes == 0);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("Histogram.SubdivisionLevel=13: exceeds 12"));
   histogram[0].SubdivisionLevel = 2;

   /* 未知格式 3：拒绝。 */
   histogram[1].Format = (D3D12DDI_RAYTRACING_OPACITY_MICROMAP_FORMAT)3;
   d3d12_fake_backend_reset();
   sink_reset();
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(hDevice, &inputs,
                                                               &prebuild);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("Histogram.Format=3: is not an opacity micromap format"));
   histogram[1].Format =
      D3D12DDI_RAYTRACING_OPACITY_MICROMAP_FORMAT_OC1_2_STATE;

   /* 输入缓冲不是 128 字节对齐：拒绝。 */
   omm.InputBuffer = 0x1040;
   d3d12_fake_backend_reset();
   sink_reset();
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(hDevice, &inputs,
                                                               &prebuild);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("InputBuffer=4160: is not 128-byte aligned"));
   omm.InputBuffer = 0x1000;

   /* ALLOW_UPDATE（0x1）与 PERFORM_UPDATE（0x20）对 OMM 数组构建无效：拒绝。 */
   inputs.Flags =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
   d3d12_fake_backend_reset();
   sink_reset();
   core_table.pfnGetRaytracingAccelerationStructurePrebuildInfo(hDevice, &inputs,
                                                               &prebuild);
   CHECK(d3d12_fake_backend_rt_call_count() == 0);
   CHECK(sink_contains("Flags=1: has bits outside the known opacity micromap "
                       "build flags (0x1e"));
   inputs.Flags =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
}

/* 用例：OMM 数组的构建录制（结构类型 2）。目标、草稿与内联构建后信息的目标经
 * 地址查找表换出，后端收下直方图与两个 GPU 地址；目标不按 128 字节对齐时拒绝。 */
static void
case_rt11_omm_build(void)
{
   D3D12DDI_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY_0110 histogram[1];
   D3D12DDI_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC_0110 omm;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 build;
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054 pb;
   const UINT64 buffer_size = 0x100000ull;
   uint64_t base;
   void *backend;
   void *cmdbuf;
   const struct d3d12_fake_backend_rt_call *call;

   d3d12_fake_backend_reset();
   CHECK(create_buffer(buffer_size) == S_OK);
   base = buffer_address();
   backend = buffer_backend();
   CHECK(base != 0);
   CHECK(backend != NULL);
   begin_recording();
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);

   histogram[0] = (D3D12DDI_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY_0110){
      .Count = 2,
      .SubdivisionLevel = 1,
      .Format = D3D12DDI_RAYTRACING_OPACITY_MICROMAP_FORMAT_OC1_4_STATE,
   };
   memset(&omm, 0, sizeof(omm));
   omm.NumOmmHistogramEntries = 1;
   omm.pOmmHistogram = histogram;
   omm.InputBuffer = base + 0x1000;
   omm.PerOmmDescs.StartAddress = base + 0x2000;
   omm.PerOmmDescs.StrideInBytes = 8;

   pb.DestBuffer = base + 0x40000;
   pb.InfoType =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE;

   memset(&build, 0, sizeof(build));
   build.DestAccelerationStructureData = base;
   build.Inputs.Type =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY_0110;
   build.Inputs.Flags =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
   build.Inputs.NumDescs = 1;
   build.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
   build.Inputs.pOpacityMicromapArrayDesc = &omm;
   build.SourceAccelerationStructureData = 0;
   build.ScratchAccelerationStructureData = base + 0x8000;
   build.NumPostbuildInfoDescs = 1;
   build.pPostbuildInfoDescs = &pb;

   sink_reset();
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   call = rt_last_call("cmd:rt_omm_build");
   CHECK(call != NULL);
   if (call != NULL) {
      CHECK(call->cmdbuf == cmdbuf);
      CHECK(call->type ==
            (unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY_0110);
      CHECK(call->omm_triangle_count == 2);
      CHECK(call->omm_input_buffer == base + 0x1000);
      CHECK(call->omm_desc_address == base + 0x2000);
      CHECK(call->omm_desc_stride == 8);
      CHECK(call->dest.buffer == backend);
      CHECK(call->dest.offset == 0);
      CHECK(call->scratch.buffer == backend);
      CHECK(call->scratch.offset == 0x8000);
      CHECK(call->postbuild_count == 1);
      CHECK(call->postbuilds[0].info_type == 3);
      CHECK(call->postbuilds[0].dest_buffer == backend);
      CHECK(call->postbuilds[0].dest_offset == 0x40000);
   }
   CHECK(sink_contains("Inputs.Type=2 (OPACITY_MICROMAP_ARRAY)"));
   CHECK(sink_contains("InputBuffer=0x"));
   CHECK(sink_contains("PerOmmDescs=0x"));

   /* 目标 +0x40（不是 128 的倍数）：写原因、不录。 */
   build.DestAccelerationStructureData = base + 0x40;
   sink_reset();
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   CHECK(sink_contains("DestAccelerationStructureData=0x"));
   CHECK(sink_contains("is not 128-byte aligned, the call is not recorded"));

   /* 源地址不为 0：OMM 数组不更新，拒绝。 */
   build.DestAccelerationStructureData = base;
   build.SourceAccelerationStructureData = base + 0x100;
   sink_reset();
   cl_table.pfnBuildRaytracingAccelerationStructure(list_handle(), &build);
   CHECK(d3d12_fake_backend_rt_call_count() == 1);
   CHECK(sink_contains("is not 0; an opacity micromap array is not updated in "
                       "place"));
   build.SourceAccelerationStructureData = 0;

   end_recording();
   destroy_buffer();
}

int
main(void)
{
   /* 用例 1～11 与批量合并以外的各例照起点按"立即录"核对：全程设 "0"，缺省值 1
    * 由用例 12 的解析与用例 18 单独核对。 */
   set_rt_batch_env("0");
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);

   create_device();
   setup_table();
   baseline = live_counts();

   case_table();
   case_rt0_queries();
   case_rt11_prebuild();
   case_rt11_identifier();
   case_rt11_omm_prebuild();
   case_rt11_omm_build();
   case_rt11_build_recorded();
   case_rt11_build_rejections();
   case_board_build_inputs();
   case_build_state_gates();
   case_rt11_copy();
   case_rt11_postbuild();
   case_rtas_resource_flags();
   case_rt_batch_rules();
   case_rt_batch_two_blas_close();
   case_rt_batch_barrier_flush();
   case_rt_batch_type_change();
   case_rt_batch_range_overlap();
   case_rt_batch_off();
   case_rt_batch_reset();
   case_rt_batch_default();

   {
      struct d3d12_device_live_counts live = live_counts();

      CHECK(live.allocations == baseline.allocations);
      CHECK(live.contexts == baseline.contexts);
      CHECK(live.sync_objects == baseline.sync_objects);
   }

   destroy_device();
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_cmd_rtas_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
