/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 增强屏障入口的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 经 d3d12_ddi_area_command_lists 装进命令列表表之后调用被测入口，与运行时走的
 * 是同一条路：pfnBarrier（命令列表表 68）。设备用假后端与假运行时建出；缓冲与
 * 三张 64×64、4 级 mip、2 层、采样 1 的纹理（R8G8B8A8_UNORM 的渲染目标、8 个
 * 子资源；D24_UNORM_S8_UINT 的深度模板、16 个子资源；不带 RT、DS 标志的
 * R8G8B8A8_UNORM 纹理、8 个子资源）建出。期望的四个掩码由 d3d12_ebar_rules.h 的
 * 换算函数按列表的 QueueFlags 算出，不手写数值（模块文档
 * rk3588gpu-win/docs/d3d12/cmd-12x/enhanced-barriers/testing.md）。用例与模块文档的"电脑上的
 * 检查"逐条对应：
 *   1. NumBarriers 0：什么也不录，不写原因行。
 *   2. NumBarriers 1 而 pBarriers 为空：写一行 invalid argument、整次跳过；列表
 *      不在出错态，之后仍然关闭。
 *   3. 计算列表（开发板实测的 QueueFlags 0x6）上的全局屏障：同步换成计算着色器，
 *      访问按 UNORDERED_ACCESS 与 SHADER_RESOURCE 换算。
 *   4. 全局、缓冲、纹理各一项同一次调用：只录一条，四个掩码是三项的并。
 *   5. 缓冲屏障的资源是纹理：写一行原因、跳过该项；同一调用另带合法全局屏障时
 *      只录全局那一项。
 *   6. 纹理屏障的资源没有建出：写一行原因、跳过该项。
 *   7. 纹理的两个子资源区间（0xffffffff 表全部、三段展开）各一项：一条记录，
 *      不写原因。
 *   8. 纹理区间越界（mip 3 + 2 越过 4 级）：一条记录，写一行原因含 NumMipLevels。
 *   9. 计算列表上的纹理布局 LayoutAfter 为 RENDER_TARGET：一条记录，写一行原因
 *      含 LayoutAfter 与 compute；两次调用只写一行。
 *  10. 纹理布局 LayoutBefore 为内部布局 LEGACY_SHADER_RESOURCE（0x80000002）：
 *      一条记录，不写原因。
 *  11. 纹理 SyncAfter 为 SPLIT（只此一项）：不录，不写原因。
 *  12. 纹理 SyncBefore 为 SPLIT、SyncAfter 为 PIXEL_SHADING：一条记录，源阶段是
 *      全部阶段。
 *  13. 全局屏障 SyncAfter 为 SPLIT：不录，写一行原因。
 *  14. 区间屏障 Flags 为 ATOMIC_COPY：一条记录，四个掩码是 D3D12_BARRIER_ALL_*
 *      四个常量。
 *  15. Type 7 与合法全局同一次调用：只录全局那一项，写一行原因含 Type=7。
 *  16. 全局屏障的同步与传统 UAV 屏障的换算结果一致（BUILD 与 ALL_SHADING、
 *      两个光线追踪访问位与 UNORDERED_ACCESS）：一条记录，不写原因。
 *  17. 先调 pfnResourceBarrier（一个 UAV 屏障）再调 pfnBarrier（一个全局屏障）：
 *      两条记录，次序与调用次序相同。
 *  18. 注入 cmd_barrier 返回 E_OUTOFMEMORY：一条记录，列表进入出错态，运行时
 *      收到 E_OUTOFMEMORY；出错态的关闭进入已关闭态。
 *  19. 丢弃：直接列表上带 RT 或 DS 标志的纹理的对应子资源记为待清零（整资源 8
 *      项、三段区间 1 项、单子资源区间 1 项且指向子资源 1、深度模板 16 个子资源
 *      并成 8 项），兑现录 8 个清零的小通道；计算列表上有 AFBC 头部的子资源经
 *      堆的整块 VkBuffer 写零，前后各一条全阶段屏障，第二次调用复用 VkBuffer；
 *      区间越界与 LayoutBefore 不是 UNDEFINED 不待清（后者写一行原因）；不带 RT、
 *      DS 标志的纹理不待清、不写原因；同一调用里的全局屏障先于丢弃录下；两侧都
 *      是 SPLIT 的项整项跳过、不待清，只有一侧为 SPLIT 的项仍然待清。
 *  20. 计算与复制列表的写零：单子资源与三段区间、两项共享前后屏障、放置偏移、
 *      三维逐 Z 片、无 AFBC 不写、填充与建缓冲失败、未对齐、合成屏障失败，以及
 *      直接列表仍仅记待清。
 */
// 文档：D12-X12-EBAR

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_ebar.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_ebar_rules.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_copy_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdebartest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p++;
   }
   return n;
}

/* 一条原因行也没写：详细行不在这个收集器里，命中的只有关键行。 */
static int
no_reason(void)
{
   return !sink_contains("pfnBarrier:");
}

/* ---- 期望值的换算 ---------------------------------------------------------- */

static uint64_t
sync_stages(uint32_t sync, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   uint32_t unknown = 0;
   uint32_t video = 0;

   return d3d12_ebar_sync_stages(sync, queue_flags, &unknown, &video);
}

static uint64_t
access_flags(uint32_t access)
{
   uint32_t unknown = 0;
   uint32_t video = 0;
   bool no_access_mixed = false;

   return d3d12_ebar_access_flags(access, &unknown, &video, &no_access_mixed);
}

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_fill_target;
static D3D12DDIARG_OPENADAPTER open_args;

static uint64_t heap_mem[64];
static uint64_t res_mem[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
/* 列表对象内嵌根参数的两份状态（d3d12_cmd_root.h），私有内存给足。 */
static uint64_t list_mem[320];

/* 当前命令缓冲：复位取用时后端交回的那一个（丢弃用例兑现待清时要用）。 */
static void *current_cmdbuf;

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
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
}

/* ---- 缓冲与纹理 ------------------------------------------------------------ */

#define TEST_IMAGE_SIZE 65536ull
#define TEST_RT_RESOURCE 0x40000741u

static uint64_t tex_heap_mem[128];
static uint64_t tex_res_mem[96];
static uint64_t ds_tex_heap_mem[128];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t ds_tex_res_mem[96];
static uint64_t plain_tex_heap_mem[128];
static uint64_t plain_tex_res_mem[96];
static uint64_t afbc_tex_heap_mem[128];
static uint64_t afbc_tex_res_mem[96];

static HRESULT
create_buffer(void)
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
   heap_desc.ByteSize = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = 65536;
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
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                              hRTHeap, &resource_desc, NULL,
                                              session, hResource);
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

/* 建一张 64×64、4 级 mip、2 层、采样 1 的纹理：格式、资源标志与堆标志由调用方
 * 给（渲染目标与深度模板建在 RT_DS 堆上，不带这两个标志的普通纹理建在
 * NON_RT_DS 堆上）。 */
static HRESULT
create_texture_variant(uint64_t *heap_mem, uint64_t *res_mem,
                       DXGI_FORMAT format, unsigned resource_flags,
                       D3D12DDI_HEAP_FLAGS heap_flags)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 128 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = TEST_IMAGE_SIZE;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = heap_flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = 64;
   resource_desc.Height = 64;
   resource_desc.DepthOrArraySize = 2;
   resource_desc.MipLevels = 4;
   resource_desc.Format = format;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)resource_flags;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                              hRTHeap, &resource_desc, NULL,
                                              session, hResource);
}

/* 拆掉 create_texture_variant 建出的纹理与堆。 */
static void
destroy_texture_variant(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 64×64、4 级 mip、2 层、R8G8B8A8_UNORM 的渲染目标纹理：子资源 8 个
 * （4 级 mip × 2 层 × 1 个平面）。 */
static HRESULT
create_texture(void)
{
   return create_texture_variant(tex_heap_mem, tex_res_mem,
                                 DXGI_FORMAT_R8G8B8A8_UNORM,
                                 D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
                                 D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES);
}

static void
destroy_texture(void)
{
   destroy_texture_variant(tex_heap_mem, tex_res_mem);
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

/* 下一次建列表用的 QueueFlags：缺省是图形列表；计算一组的用例临时改为开发板
 * 实测的计算列表取值 0x6，用完改回。 */
static D3D12DDI_COMMAND_QUEUE_FLAGS list_queue_flags =
   D3D12DDI_COMMAND_QUEUE_FLAG_3D;

static HRESULT
create_list(uint64_t *mem)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(mem, 0, 256 * sizeof(uint64_t));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = list_queue_flags;
   args.ID = 1;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, hList, hRTList);
}

static void
destroy_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   core_table.pfnDestroyCommandList(make_device(), hList);
}

static void
reset_list(uint64_t *mem)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResetCommandList(hList, &args);
}

static void
close_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnCloseCommandList(hList);
}

/* 建池、录制器与列表并复位列表：回到录制态。 */
static void
begin_recording(uint64_t *mem)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list(mem) == S_OK);
   reset_list(mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(uint64_t *mem)
{
   destroy_list(mem);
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

/* ---- 待清表、命令缓冲与绘制记录的核对辅助（丢弃用例用） --------------------- */

/* 列表句柄：按给定私有内存拼一个。 */
static D3D12DDI_HCOMMANDLIST
list_handle(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   return hList;
}

/* 当前命令缓冲：复位取用时后端交回的那一个（最近一条取用记录）。begin_recording
 * 之后、清空假后端记录之前取。 */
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

/* 列表内嵌的通道状态（含待清表）。 */
static struct d3d12_cmd_pass *
pass_state(void)
{
   return d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
}

/* 待清表的项数（表还没有分配时为 0）。 */
static uint32_t
pending_count(void)
{
   struct d3d12_cmd_pass *pass = pass_state();

   return pass != NULL && pass->pending != NULL ? pass->pending->count : 0;
}

/* 兑现待清：录下的清除经假后端的绘制记录核对。 */
static int
flush_pending(void)
{
   return d3d12_cmd_pass_flush_pending(pass_state(), list_handle(list_mem),
                                       &dev_mem, current_cmdbuf);
}

/* ---- 屏障项的构造 ---------------------------------------------------------- */

static D3D12DDIARG_BARRIER_0094
global_barrier(uint32_t sync_before, uint32_t sync_after,
               uint32_t access_before, uint32_t access_after)
{
   D3D12DDIARG_BARRIER_0094 barrier;

   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
   barrier.GlobalBarrier.SyncBefore = (D3D12DDI_BARRIER_SYNC)sync_before;
   barrier.GlobalBarrier.SyncAfter = (D3D12DDI_BARRIER_SYNC)sync_after;
   barrier.GlobalBarrier.AccessBefore = (D3D12DDI_BARRIER_ACCESS)access_before;
   barrier.GlobalBarrier.AccessAfter = (D3D12DDI_BARRIER_ACCESS)access_after;
   return barrier;
}

static D3D12DDIARG_BARRIER_0094
buffer_barrier(void *resource, uint32_t sync_before, uint32_t sync_after,
               uint32_t access_before, uint32_t access_after)
{
   D3D12DDIARG_BARRIER_0094 barrier;

   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_BARRIER_TYPE_BUFFER;
   barrier.BufferBarrier.SyncBefore = (D3D12DDI_BARRIER_SYNC)sync_before;
   barrier.BufferBarrier.SyncAfter = (D3D12DDI_BARRIER_SYNC)sync_after;
   barrier.BufferBarrier.AccessBefore =
      (D3D12DDI_BARRIER_ACCESS)access_before;
   barrier.BufferBarrier.AccessAfter = (D3D12DDI_BARRIER_ACCESS)access_after;
   barrier.BufferBarrier.hResource.pDrvPrivate = resource;
   return barrier;
}

static D3D12DDIARG_BARRIER_0094
texture_barrier(void *resource, uint32_t sync_before, uint32_t sync_after,
                uint32_t access_before, uint32_t access_after,
                uint32_t layout_before, uint32_t layout_after,
                uint32_t first_mip, uint32_t num_mips,
                uint32_t first_slice, uint32_t num_slices,
                uint32_t first_plane, uint32_t num_planes)
{
   D3D12DDIARG_BARRIER_0094 barrier;

   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_BARRIER_TYPE_TEXTURE;
   barrier.TextureBarrier.SyncBefore = (D3D12DDI_BARRIER_SYNC)sync_before;
   barrier.TextureBarrier.SyncAfter = (D3D12DDI_BARRIER_SYNC)sync_after;
   barrier.TextureBarrier.AccessBefore =
      (D3D12DDI_BARRIER_ACCESS)access_before;
   barrier.TextureBarrier.AccessAfter =
      (D3D12DDI_BARRIER_ACCESS)access_after;
   barrier.TextureBarrier.LayoutBefore =
      (D3D12DDI_BARRIER_LAYOUT)layout_before;
   barrier.TextureBarrier.LayoutAfter =
      (D3D12DDI_BARRIER_LAYOUT)layout_after;
   barrier.TextureBarrier.hResource.pDrvPrivate = resource;
   barrier.TextureBarrier.Subresources.IndexOrFirstMipLevel = first_mip;
   barrier.TextureBarrier.Subresources.NumMipLevels = num_mips;
   barrier.TextureBarrier.Subresources.FirstArraySlice = first_slice;
   barrier.TextureBarrier.Subresources.NumArraySlices = num_slices;
   barrier.TextureBarrier.Subresources.FirstPlane = first_plane;
   barrier.TextureBarrier.Subresources.NumPlanes = num_planes;
   barrier.TextureBarrier.Flags = D3D12DDI_TEXTURE_BARRIER_FLAG_NONE;
   return barrier;
}

/* 带丢弃位的纹理屏障：其余字段照 texture_barrier。 */
static D3D12DDIARG_BARRIER_0094
texture_discard_barrier(void *resource, uint32_t sync_before,
                        uint32_t sync_after, uint32_t access_before,
                        uint32_t access_after, uint32_t layout_before,
                        uint32_t layout_after, uint32_t first_mip,
                        uint32_t num_mips, uint32_t first_slice,
                        uint32_t num_slices, uint32_t first_plane,
                        uint32_t num_planes)
{
   D3D12DDIARG_BARRIER_0094 barrier = texture_barrier(
      resource, sync_before, sync_after, access_before, access_after,
      layout_before, layout_after, first_mip, num_mips, first_slice,
      num_slices, first_plane, num_planes);

   barrier.TextureBarrier.Flags = D3D12DDI_TEXTURE_BARRIER_FLAG_DISCARD;
   return barrier;
}

static D3D12DDIARG_BARRIER_0094
ranged_barrier(uint32_t flags, void *resource)
{
   D3D12DDIARG_BARRIER_0094 barrier;

   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_BARRIER_TYPE_RANGED;
   barrier.RangedBarrier.Flags = (D3D12DDI_RANGED_BARRIER_FLAGS_0094)flags;
   barrier.RangedBarrier.hResource.pDrvPrivate = resource;
   barrier.RangedBarrier.Subresource = 0;
   barrier.RangedBarrier.Range.Begin = 0;
   barrier.RangedBarrier.Range.End = TEST_IMAGE_SIZE;
   return barrier;
}

static void
call_barrier(uint64_t *mem, UINT32 count,
             const D3D12DDIARG_BARRIER_0094 *barriers)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnBarrier(hList, count, barriers);
}

/* 传统屏障入口（下标 17）的调用，用来核两种入口按调用次序录进同一个命令缓冲。 */
static void
call_legacy_barrier(uint64_t *mem, UINT32 count,
                    const D3D12DDIARG_RESOURCE_BARRIER_0022 *barriers)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResourceBarrier(hList, count, barriers);
}

/* 假后端记录里最后一笔；没有记录时返回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
last_cmd_call(void)
{
   int n = d3d12_fake_backend_cmd_call_count();

   return n > 0 ? d3d12_fake_backend_cmd_call(n - 1) : NULL;
}

/* 核对最后一笔记录是这次的全局屏障：名字与四个掩码。 */
static void
check_last_barrier(uint64_t src_stages, uint64_t src_access,
                   uint64_t dst_stages, uint64_t dst_access)
{
   const struct d3d12_fake_backend_cmd_call *rec = last_cmd_call();

   CHECK(rec != NULL && strcmp(rec->name, "cmd:barrier") == 0);
   CHECK(rec != NULL && rec->src_stages == src_stages);
   CHECK(rec != NULL && rec->src_access == src_access);
   CHECK(rec != NULL && rec->dst_stages == dst_stages);
   CHECK(rec != NULL && rec->dst_access == dst_access);
}

/* 写零用例按绝对记录下标核对全阶段屏障与一段填充。 */
static void
check_full_barrier_at(int index)
{
   const struct d3d12_fake_backend_cmd_call *rec =
      d3d12_fake_backend_cmd_call(index);

   CHECK(rec != NULL && strcmp(rec->name, "cmd:barrier") == 0);
   CHECK(rec != NULL && rec->src_stages == D3D12_BARRIER_ALL_SRC_STAGES);
   CHECK(rec != NULL && rec->src_access == D3D12_BARRIER_ALL_SRC_ACCESS);
   CHECK(rec != NULL && rec->dst_stages == D3D12_BARRIER_ALL_DST_STAGES);
   CHECK(rec != NULL && rec->dst_access == D3D12_BARRIER_ALL_DST_ACCESS);
}

static void
check_fill_at(int index, uint64_t offset, uint64_t size, void *cmdbuf,
              void *buffer)
{
   const struct d3d12_fake_backend_cmd_call *rec =
      d3d12_fake_backend_cmd_call(index);

   CHECK(rec != NULL && strcmp(rec->name, "cmd:fill_buffer") == 0);
   CHECK(rec != NULL && rec->offset == offset && rec->size == size);
   CHECK(rec != NULL && rec->value == 0);
   CHECK(rec != NULL && rec->cmdbuf == cmdbuf && rec->dst_buffer == buffer);
}

static int
cmd_call_count_named(const char *name)
{
   int count = d3d12_fake_backend_cmd_call_count();
   int matches = 0;
   int i;

   for (i = 0; i < count; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         matches++;
   }
   return matches;
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 1. NumBarriers 0：什么也不录，不写原因行。 */
static void
case_count_zero(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_barrier(list_mem, 0, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(no_reason());

   end_recording(list_mem);
}

/* 2. pBarriers 为空而 NumBarriers 非 0：写一行 invalid argument、整次跳过；列表
 * 不在出错态，之后仍然关闭。 */
static void
case_null_array(void)
{
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_barrier(list_mem, 1, NULL);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("invalid argument"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   end_recording(list_mem);
}

/* 3. 计算列表（开发板实测的 QueueFlags 0x6）上的全局屏障。 */
static void
case_compute_global(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   const uint32_t sync_before = D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING;
   const uint32_t sync_after = D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING;
   const uint32_t access_before = D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS;
   const uint32_t access_after = D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE;
   int n;

   list_queue_flags = (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6;
   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = global_barrier(sync_before, sync_after, access_before,
                                access_after);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(
      sync_stages(sync_before, list_queue_flags),
      access_flags(access_before),
      sync_stages(sync_after, list_queue_flags),
      access_flags(access_after));
   /* 计算列表的着色器阶段只有计算着色器；SHADER_RESOURCE 换成着色器读。 */
   CHECK(last_cmd_call()->src_stages & D3D12_CMD_STAGE_COMPUTE_SHADER);
   CHECK(last_cmd_call()->dst_access & D3D12_CMD_ACCESS_SHADER_READ);
   CHECK(no_reason());

   end_recording(list_mem);
   list_queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
}

/* 4. 全局、缓冲、纹理各一项同一次调用：一条记录，四个掩码是三项的并。 */
static void
case_three_kinds_one_call(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[3];
   uint64_t src_stages = 0;
   uint64_t src_access = 0;
   uint64_t dst_stages = 0;
   uint64_t dst_access = 0;
   int n;
   unsigned i;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = global_barrier(
      D3D12DDI_BARRIER_SYNC_COPY, D3D12DDI_BARRIER_SYNC_COPY,
      D3D12DDI_BARRIER_ACCESS_COPY_DEST,
      D3D12DDI_BARRIER_ACCESS_COPY_SOURCE);
   barriers[1] = buffer_barrier(
      res_mem, D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE);
   barriers[2] = texture_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 3, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);

   /* 三项各自按换算函数，期望是三项的按位或。 */
   for (i = 0; i < 3; i++) {
      uint32_t sb;
      uint32_t sa;
      uint32_t ab;
      uint32_t aa;

      if (barriers[i].Type == D3D12DDI_BARRIER_TYPE_GLOBAL) {
         sb = (uint32_t)barriers[i].GlobalBarrier.SyncBefore;
         sa = (uint32_t)barriers[i].GlobalBarrier.SyncAfter;
         ab = (uint32_t)barriers[i].GlobalBarrier.AccessBefore;
         aa = (uint32_t)barriers[i].GlobalBarrier.AccessAfter;
      } else if (barriers[i].Type == D3D12DDI_BARRIER_TYPE_BUFFER) {
         sb = (uint32_t)barriers[i].BufferBarrier.SyncBefore;
         sa = (uint32_t)barriers[i].BufferBarrier.SyncAfter;
         ab = (uint32_t)barriers[i].BufferBarrier.AccessBefore;
         aa = (uint32_t)barriers[i].BufferBarrier.AccessAfter;
      } else {
         sb = (uint32_t)barriers[i].TextureBarrier.SyncBefore;
         sa = (uint32_t)barriers[i].TextureBarrier.SyncAfter;
         ab = (uint32_t)barriers[i].TextureBarrier.AccessBefore;
         aa = (uint32_t)barriers[i].TextureBarrier.AccessAfter;
      }
      src_stages |= sync_stages(sb, list_queue_flags);
      src_access |= access_flags(ab);
      dst_stages |= sync_stages(sa, list_queue_flags);
      dst_access |= access_flags(aa);
   }
   check_last_barrier(src_stages, src_access, dst_stages, dst_access);
   CHECK(no_reason());

   end_recording(list_mem);
}

/* 5. 缓冲屏障的资源是纹理：写一行原因、跳过该项；同一调用另带合法全局屏障时
 * 只录全局那一项。 */
static void
case_buffer_with_texture(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[2];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = buffer_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_COPY,
      D3D12DDI_BARRIER_SYNC_COPY, D3D12DDI_BARRIER_ACCESS_COPY_DEST,
      D3D12DDI_BARRIER_ACCESS_COPY_SOURCE);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("BufferBarrier.hResource"));

   barriers[0] = buffer_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_COPY,
      D3D12DDI_BARRIER_SYNC_COPY, D3D12DDI_BARRIER_ACCESS_COPY_DEST,
      D3D12DDI_BARRIER_ACCESS_COPY_SOURCE);
   barriers[1] = global_barrier(
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE),
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS));

   end_recording(list_mem);
}

/* 6. 纹理屏障的资源没有建出：写一行原因、跳过该项。 */
static void
case_texture_not_created(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   uint64_t uncreated_mem[64];
   int n;

   memset(uncreated_mem, 0, sizeof(uncreated_mem));

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = texture_barrier(
      uncreated_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE,
      0, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_count("is not a created texture") == 1);

   end_recording(list_mem);
}

/* 7. 纹理的两个子资源区间（0xffffffff 表全部、三段展开）各一项：一条记录，
 * 不写原因。 */
static void
case_texture_ranges(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[2];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = texture_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   barriers[1] = texture_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE,
      1, 2, 0, 2, 0, 1);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(
      sync_stages(D3D12DDI_BARRIER_SYNC_RENDER_TARGET, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_RENDER_TARGET),
      sync_stages(D3D12DDI_BARRIER_SYNC_PIXEL_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE));
   CHECK(no_reason());

   end_recording(list_mem);
}

/* 8. 纹理区间越界（mip 3 + 2 越过 4 级）：一条记录，写一行原因含 NumMipLevels。 */
static void
case_texture_range_out_of_bounds(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = texture_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE,
      3, 2, 0, 1, 0, 1);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(
      sync_stages(D3D12DDI_BARRIER_SYNC_RENDER_TARGET, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_RENDER_TARGET),
      sync_stages(D3D12DDI_BARRIER_SYNC_PIXEL_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE));
   CHECK(sink_contains("NumMipLevels"));

   end_recording(list_mem);
}

/* 9. 计算列表上的纹理布局 LayoutAfter 为 RENDER_TARGET：一条记录，写一行原因
 * 含 LayoutAfter 与 compute；两次调用只写一行。 */
static void
case_texture_layout_compute(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int n;

   list_queue_flags = (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6;
   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = texture_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS,
      D3D12DDI_BARRIER_LAYOUT_COMMON,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(sink_contains("LayoutAfter"));
   CHECK(sink_contains("compute"));

   /* 第二次：同一原因只计数，不再写全行。 */
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   CHECK(sink_count("LayoutAfter") == 1);

   end_recording(list_mem);
   list_queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
}

/* 10. 计算列表上的纹理 LayoutBefore 为内部布局 LEGACY_SHADER_RESOURCE
 * （0x80000002）：一条记录，不写原因。 */
static void
case_texture_legacy_layout(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int n;

   list_queue_flags = (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6;
   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = texture_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE, 0x80000002u,
      D3D12DDI_BARRIER_LAYOUT_COMMON, D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0,
      0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS),
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE));
   CHECK(no_reason());

   end_recording(list_mem);
   list_queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
}

/* 11. 纹理 SyncAfter 为 SPLIT（只此一项）：不录，不写原因。 */
static void
case_texture_split_begin(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = texture_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_SPLIT, D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_NO_ACCESS,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12DDI_BARRIER_LAYOUT_COMMON,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(no_reason());

   end_recording(list_mem);
}

/* 12. 纹理 SyncBefore 为 SPLIT、SyncAfter 为 PIXEL_SHADING：一条记录，源阶段
 * 是全部阶段。 */
static void
case_texture_split_end(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = texture_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_SPLIT,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS,
      D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(
      D3D12_CMD_STAGE_ALL_COMMANDS,
      access_flags(D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS),
      sync_stages(D3D12DDI_BARRIER_SYNC_PIXEL_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE));
   CHECK(last_cmd_call()->src_stages == D3D12_CMD_STAGE_ALL_COMMANDS);

   end_recording(list_mem);
}

/* 13. 全局屏障 SyncAfter 为 SPLIT：不录，写一行原因。 */
static void
case_global_split(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = global_barrier(
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, D3D12DDI_BARRIER_SYNC_SPLIT,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("uses SPLIT"));

   end_recording(list_mem);
}

/* 14. 区间屏障 Flags 为 ATOMIC_COPY：一条记录，四个掩码是 D3D12_BARRIER_ALL_*
 * 四个常量。 */
static void
case_ranged_atomic_copy(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = ranged_barrier(
      D3D12DDI_RANGED_BARRIER_FLAG_ATOMIC_COPY_0094, res_mem);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(D3D12_BARRIER_ALL_SRC_STAGES,
                      D3D12_BARRIER_ALL_SRC_ACCESS,
                      D3D12_BARRIER_ALL_DST_STAGES,
                      D3D12_BARRIER_ALL_DST_ACCESS);
   CHECK(no_reason());

   end_recording(list_mem);
}

/* 15. Type 7 与合法全局同一次调用：只录全局那一项，写一行原因含 Type=7。 */
static void
case_bad_type(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[2];
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   memset(&barriers[0], 0, sizeof(barriers[0]));
   barriers[0].Type = (D3D12DDI_BARRIER_TYPE)7;
   barriers[1] = global_barrier(
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(sink_contains("Type=7"));
   check_last_barrier(
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE),
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS));

   end_recording(list_mem);
}

/* 16. 全局屏障的同步与传统 UAV 屏障的换算结果一致（BUILD 与 ALL_SHADING、两个
 * 光线追踪访问位与 UNORDERED_ACCESS）：一条记录，不写原因。 */
static void
case_legacy_uav_sync(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   const uint32_t sync_before =
      D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE |
      D3D12DDI_BARRIER_SYNC_ALL_SHADING;
   const uint32_t access_before =
      D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ |
      D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE |
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS;
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   barriers[0] = global_barrier(
      sync_before, D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, access_before,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(
      sync_stages(sync_before, list_queue_flags), access_flags(access_before),
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS));
   CHECK(no_reason());

   end_recording(list_mem);
}

/* 17. 先调 pfnResourceBarrier（一个 UAV 屏障）再调 pfnBarrier（一个全局屏障）：
 * 两条记录，次序与调用次序相同。 */
static void
case_two_entries_in_order(void)
{
   D3D12DDIARG_RESOURCE_BARRIER_0022 uav;
   D3D12DDIARG_BARRIER_0094 ebar[1];
   uint64_t uav_stages = D3D12_CMD_STAGE_NONE;
   uint64_t uav_access = D3D12_CMD_ACCESS_NONE;
   int n;

   memset(&uav, 0, sizeof(uav));
   uav.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
   uav.Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_legacy_barrier(list_mem, 1, &uav);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);

   ebar[0] = global_barrier(
      D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE);
   call_barrier(list_mem, 1, ebar);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);

   /* 第一条是传统 UAV 屏障（两侧都按 UNORDERED_ACCESS 换算），第二条是这一次
    * 全局屏障：掩码逐条对上，次序即调用次序。 */
   {
      uint64_t dst_stages = D3D12_CMD_STAGE_NONE;
      uint64_t dst_access = D3D12_CMD_ACCESS_NONE;

      d3d12_barrier_uav_masks(list_queue_flags, &uav_stages, &uav_access,
                              &dst_stages, &dst_access);
      CHECK(strcmp(d3d12_fake_backend_cmd_call(n)->name, "cmd:barrier") == 0);
      CHECK(d3d12_fake_backend_cmd_call(n)->src_stages == uav_stages);
      CHECK(d3d12_fake_backend_cmd_call(n)->src_access == uav_access);
      CHECK(d3d12_fake_backend_cmd_call(n)->dst_stages == dst_stages);
      CHECK(d3d12_fake_backend_cmd_call(n)->dst_access == dst_access);
   }
   CHECK(strcmp(d3d12_fake_backend_cmd_call(n + 1)->name, "cmd:barrier") == 0);
   CHECK(d3d12_fake_backend_cmd_call(n + 1)->src_stages ==
         sync_stages(D3D12DDI_BARRIER_SYNC_RENDER_TARGET, list_queue_flags));
   CHECK(d3d12_fake_backend_cmd_call(n + 1)->dst_stages ==
         sync_stages(D3D12DDI_BARRIER_SYNC_PIXEL_SHADING, list_queue_flags));

   end_recording(list_mem);
}

/* 18. 注入 cmd_barrier 返回 E_OUTOFMEMORY：一条记录，列表进入出错态，运行时收到
 * E_OUTOFMEMORY；出错态的关闭进入已关闭态（关闭入口没有返回值，出错态由
 * pfnSetCommandListErrorCb 报给运行时，与传统屏障用例同一判法）。 */
static void
case_backend_failure(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[1];
   int cb_at;
   int n;

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   barriers[0] = global_barrier(
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS);
   d3d12_fake_backend_fail_cmd_barrier(E_OUTOFMEMORY);
   call_barrier(list_mem, 1, barriers);
   d3d12_fake_backend_fail_cmd_barrier(S_OK);

   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_barrier(
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE),
      sync_stages(D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS));
   CHECK(sink_contains("backend cmd_barrier returned HRESULT"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_OUTOFMEMORY);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);

   /* 关闭：出错态进入已关闭态，不再报错（报告发生在失败的那一刻）。 */
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);

   end_recording(list_mem);
}

/* ---- 丢弃 ---------------------------------------------------- */

/* 假后端一张表的副本：图像查询按 AFBC 布局回答，子资源回答由 afbc_answer_mode
 * 选择缺省头部、分散区间、三维片距或未对齐偏移。 */
static struct d3d12_device_backend afbc_backend;
static struct d3d12_cmd_backend afbc_cmd;

enum afbc_answer_mode {
   AFBC_ANSWER_DEFAULT = 0,
   AFBC_ANSWER_SPREAD,
   AFBC_ANSWER_3D,
   AFBC_ANSWER_MISALIGNED,
};

static enum afbc_answer_mode afbc_answer_mode;

static HRESULT
afbc_image_query(struct d3d12_device *dev,
                 const struct d3d12_image_params *params,
                 struct d3d12_texture_info *out_info)
{
   HRESULT hr = d3d12_fake_backend_table()->image_query(dev, params, out_info);

   if (SUCCEEDED(hr) && out_info != NULL)
      out_info->layout = D3D12_IMAGE_LAYOUT_AFBC;
   return hr;
}

static HRESULT
afbc_image_subresource(
   struct d3d12_device *dev, void *image, unsigned plane, unsigned mip_level,
   unsigned array_layer, struct d3d12_texture_subresource_info *out_info)
{
   HRESULT hr = d3d12_fake_backend_table()->image_subresource(
      dev, image, plane, mip_level, array_layer, out_info);

   if (FAILED(hr) || out_info == NULL)
      return hr;

   switch (afbc_answer_mode) {
   case AFBC_ANSWER_SPREAD:
   case AFBC_ANSWER_MISALIGNED:
      out_info->offset = 256 + 4096ull *
                                  (plane * 8 + array_layer * 4 + mip_level);
      out_info->size = 2048;
      if (afbc_answer_mode == AFBC_ANSWER_MISALIGNED)
         out_info->offset += 2;
      out_info->afbc_header_offset = out_info->offset;
      out_info->afbc_header_size = 1024;
      break;
   case AFBC_ANSWER_3D:
      out_info->offset = 256;
      out_info->size = 32768;
      out_info->depth_pitch = 8192;
      out_info->afbc_header_offset = out_info->offset;
      out_info->afbc_header_size = 1024;
      break;
   case AFBC_ANSWER_DEFAULT:
   default:
      if (out_info->size > 4096) {
         out_info->afbc_header_offset = out_info->offset;
         out_info->afbc_header_size = 4096;
      }
      break;
   }
   return hr;
}

/* 19. 丢弃：直接列表上带 RT 或 DS 标志的纹理的对应子资源记为待清零；计算列表上
 * 有 AFBC 头部的子资源写一次原因；LayoutBefore 不是 UNDEFINED 与不带 RT、DS 标志
 * 的纹理不待清。 */
static void
case_discard(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[2];
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_cmd_pass_clear *item;
   int n;
   unsigned k;

   /* 1. 直接列表、整资源丢弃（UNDEFINED → RENDER_TARGET）：8 个子资源逐项记为
    * 待清（与 pfnDiscardResource 的同一判法），兑现录 8 个清零的小通道。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, D3D12_BARRIER_ALL_SUBRESOURCES, 0,
      0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(cmd_call_count_named("cmd:fill_buffer") == 0);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pending_count() == 8);
   for (k = 0; k < 8; k++) {
      item = &pass_state()->pending->clears[k];
      CHECK(!item->is_dsv);
      CHECK(item->aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(item->rec.format == DXGI_FORMAT_R8G8B8A8_UNORM);
      CHECK(item->rec.mip == k % 4);
      CHECK(item->rec.base_layer == k / 4);
      CHECK(item->rec.layer_count == 1);
      CHECK(item->rec.width == 64u >> (k % 4));
      CHECK(item->color[0] == 0.0f && item->color[1] == 0.0f &&
            item->color[2] == 0.0f && item->color[3] == 0.0f);
   }
   CHECK(no_reason());
   CHECK(flush_pending());
   CHECK(d3d12_fake_backend_draw_call_count() == 16);
   for (k = 0; k < 8; k++) {
      call = d3d12_fake_backend_draw_call(2 * k);
      CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
      CHECK(call->color_count == 1);
      CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
      CHECK(call->color_clears[0][0] == 0.0f &&
            call->color_clears[0][1] == 0.0f &&
            call->color_clears[0][2] == 0.0f &&
            call->color_clears[0][3] == 0.0f);
      CHECK(call->area_width == 64u >> (k % 4));
      call = d3d12_fake_backend_draw_call(2 * k + 1);
      CHECK(call != NULL && strcmp(call->name, "draw:end_rendering") == 0);
   }
   CHECK(pending_count() == 0);
   end_recording(list_mem);

   /* 2. 三段区间 {mip 1+1, 层 1+1, 平面 0+1}：只记 1 项，是子资源
    * mip 1、层 1（下标 1 + 1 × 4）。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, 1, 1, 1, 1, 0, 1);
   call_barrier(list_mem, 1, barriers);
   CHECK(pending_count() == 1);
   item = &pass_state()->pending->clears[0];
   CHECK(item->rec.mip == 1 && item->rec.base_layer == 1);
   CHECK(item->rec.width == 32);
   end_recording(list_mem);

   /* 3. 深度模板、整资源（16 个子资源）：同一子资源的两面并成一项，8 项待清，
    * 与 pfnDiscardResource 对同一纹理整资源丢弃的结果相同。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   barriers[0] = texture_discard_barrier(
      ds_tex_res_mem, D3D12DDI_BARRIER_SYNC_DEPTH_STENCIL,
      D3D12DDI_BARRIER_SYNC_DEPTH_STENCIL,
      D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_WRITE,
      D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_READ,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
      D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(pending_count() == 8);
   for (k = 0; k < 8; k++) {
      item = &pass_state()->pending->clears[k];
      CHECK(item->is_dsv);
      CHECK(item->aspects ==
            (D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL));
      CHECK(item->depth == 0.0f && item->stencil == 0u);
      CHECK(item->rec.format == DXGI_FORMAT_D24_UNORM_S8_UINT);
   }
   end_recording(list_mem);

   /* 4. LayoutBefore 为 COMMON：写一次原因、不丢弃。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE, D3D12DDI_BARRIER_LAYOUT_COMMON,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, D3D12_BARRIER_ALL_SUBRESOURCES, 0,
      0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(pending_count() == 0);
   CHECK(sink_contains("LayoutBefore"));
   CHECK(sink_contains("is not UNDEFINED"));
   end_recording(list_mem);

   /* 5. 不带 RT、DS 标志的纹理：不待清，只写详细行（收集器里没有原因行）。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   barriers[0] = texture_discard_barrier(
      plain_tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED, D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(pending_count() == 0);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(no_reason());
   end_recording(list_mem);

   /* 6. 计算列表、AFBC 布局的渲染目标：8 个子资源各填一段，前后各一条全阶段
    * 屏障；第二次复用同一个按需 VkBuffer，不再建对象。 */
   {
      const struct d3d12_fake_backend_memory_call *memory;
      struct d3d12_heap *heap = (struct d3d12_heap *)afbc_tex_heap_mem;
      void *whole;

      afbc_answer_mode = AFBC_ANSWER_DEFAULT;
      afbc_backend = *d3d12_fake_backend_table();
      afbc_backend.image_query = afbc_image_query;
      afbc_backend.image_subresource = afbc_image_subresource;
      dev_mem.backend = &afbc_backend;
      CHECK(create_texture_variant(afbc_tex_heap_mem, afbc_tex_res_mem,
                                  DXGI_FORMAT_R8G8B8A8_UNORM,
                                  D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
                                  D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
      list_queue_flags = (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6;
      begin_recording(list_mem);
      current_cmdbuf = acquired_cmdbuf();
      d3d12_fake_backend_reset();
      sink_reset();
      n = d3d12_fake_backend_cmd_call_count();
      barriers[0] = texture_discard_barrier(
         afbc_tex_res_mem, D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
         D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
         D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS,
         D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
         D3D12DDI_BARRIER_LAYOUT_UNDEFINED, D3D12DDI_BARRIER_LAYOUT_COMMON,
         D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
      call_barrier(list_mem, 1, barriers);
      CHECK(pending_count() == 0);
      CHECK(d3d12_fake_backend_cmd_call_count() == n + 11);
      CHECK(d3d12_fake_backend_memory_call_count() == 1);
      memory = d3d12_fake_backend_memory_call(0);
      CHECK(memory != NULL && strcmp(memory->name, "buffer:create") == 0);
      CHECK(memory != NULL && memory->memory == d3d12_heap_memory(heap));
      CHECK(memory != NULL && memory->offset == 0 && memory->size == 65536);
      whole = d3d12_heap_whole_buffer(&dev_mem, heap);
      CHECK(whole != NULL);
      CHECK(d3d12_fake_backend_memory_call_count() == 1);
      check_full_barrier_at(n + 1);
      for (k = 0; k < 8; k++)
         check_fill_at(n + 2 + k, 256, 4096, current_cmdbuf, whole);
      check_full_barrier_at(n + 10);
      call_barrier(list_mem, 1, barriers);
      CHECK(d3d12_fake_backend_cmd_call_count() == n + 22);
      CHECK(d3d12_fake_backend_memory_call_count() == 1);
      check_full_barrier_at(n + 12);
      check_full_barrier_at(n + 21);
      CHECK(!sink_contains("does not initialize " "compression metadata"));
      CHECK(!sink_contains("is not zeroed"));
      end_recording(list_mem);
      list_queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
      destroy_texture_variant(afbc_tex_heap_mem, afbc_tex_res_mem);
      dev_mem.backend = d3d12_fake_backend_table();
   }

   /* 7. 区间越界的丢弃项与一个合法全局项：一条屏障记录，不待清。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, 3, 2, 0, 1, 0, 1);
   barriers[1] = global_barrier(
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(pending_count() == 0);
   CHECK(sink_contains("NumMipLevels"));
   end_recording(list_mem);

   /* 8. 同一调用里一项丢弃与一项全局屏障：合成一条屏障记录在前（调用返回时还
    * 没有绘制记录），丢弃的 8 项在兑现时才录成小通道。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, D3D12_BARRIER_ALL_SUBRESOURCES, 0,
      0, 0, 0, 0);
   barriers[1] = global_barrier(
      D3D12DDI_BARRIER_SYNC_COPY, D3D12DDI_BARRIER_SYNC_COPY,
      D3D12DDI_BARRIER_ACCESS_COPY_DEST,
      D3D12DDI_BARRIER_ACCESS_COPY_SOURCE);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   check_last_barrier(
      sync_stages(D3D12DDI_BARRIER_SYNC_RENDER_TARGET, list_queue_flags) |
         sync_stages(D3D12DDI_BARRIER_SYNC_COPY, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_RENDER_TARGET) |
         access_flags(D3D12DDI_BARRIER_ACCESS_COPY_DEST),
      sync_stages(D3D12DDI_BARRIER_SYNC_PIXEL_SHADING, list_queue_flags) |
         sync_stages(D3D12DDI_BARRIER_SYNC_COPY, list_queue_flags),
      access_flags(D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE) |
         access_flags(D3D12DDI_BARRIER_ACCESS_COPY_SOURCE));
   CHECK(pending_count() == 8);
   CHECK(flush_pending());
   CHECK(d3d12_fake_backend_draw_call_count() == 16);
   CHECK(pending_count() == 0);
   end_recording(list_mem);

   /* 9. 单子资源区间（NumMipLevels 为 0、IndexOrFirstMipLevel=1）：待清 1 项，
    * 指向子资源 1。本驱动的下标公式 mip 最快（mip + 层 × mip 数 + 平面 × mip 数 ×
    * 层数），子资源 1 是 mip 1、层 0；按平面最快的分解重算会落到子资源 4（mip 0、
    * 层 1），该 mip 的宽也不同，两项都核。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED, D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      1, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(pending_count() == 1);
   item = &pass_state()->pending->clears[0];
   CHECK(item->rec.mip == 1 && item->rec.base_layer == 0);
   CHECK(item->rec.layer_count == 1);
   CHECK(item->rec.width == 32);
   end_recording(list_mem);

   /* 10. 两侧都是 SPLIT 的 DISCARD 项：整项跳过——0 条屏障记录、
    * 不待清、一行原因。丢弃的判定在拆分判定之后，这一项不记。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_SPLIT, D3D12DDI_BARRIER_SYNC_SPLIT,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED, D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pending_count() == 0);
   CHECK(sink_contains("both use SPLIT"));
   end_recording(list_mem);

   /* 11. 只有一侧是 SPLIT 的 DISCARD 项仍然记：SyncAfter 为 SPLIT（延后不录，
    * 0 条屏障记录）与 SyncBefore 为 SPLIT（源阶段按全部阶段，1 条记录）都待清 8
    * 项；两项都核对，确认丢弃的判定没有被拆分判定挪掉。 */
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_RENDER_TARGET,
      D3D12DDI_BARRIER_SYNC_SPLIT, D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_NO_ACCESS, D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
      D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, D3D12_BARRIER_ALL_SUBRESOURCES, 0,
      0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(pending_count() == 8);
   end_recording(list_mem);

   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   barriers[0] = texture_discard_barrier(
      tex_res_mem, D3D12DDI_BARRIER_SYNC_SPLIT,
      D3D12DDI_BARRIER_SYNC_PIXEL_SHADING,
      D3D12DDI_BARRIER_ACCESS_RENDER_TARGET,
      D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED, D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET,
      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(pending_count() == 8);
   end_recording(list_mem);
}

/* ---- 20. 计算与复制列表的 AFBC 头部写零 ----------------------------------- */

static uint64_t fill_tex_heap_mem[128];
static uint64_t fill_tex_res_mem[96];

/* 建提交或放置的 RGBA 渲染目标，形状与堆大小由写零用例给定。 */
static HRESULT
create_texture_shape(uint64_t *heap_private, uint64_t *resource_private,
                     D3D12DDI_RESOURCE_TYPE type, unsigned depth_or_layers,
                     unsigned mips, uint64_t heap_size,
                     D3D12DDI_HEAP_FLAGS heap_flags, bool placed,
                     uint64_t offset)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;
   HRESULT hr;

   memset(heap_private, 0, 128 * sizeof(uint64_t));
   memset(resource_private, 0, 64 * sizeof(uint64_t));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = heap_size;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = heap_flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = type;
   resource_desc.Width = 64;
   resource_desc.Height = 64;
   resource_desc.DepthOrArraySize = (UINT16)depth_or_layers;
   resource_desc.MipLevels = (UINT16)mips;
   resource_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   resource_desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hResource.pDrvPrivate = resource_private;
   hRTHeap.handle = (void *)(uintptr_t)TEST_RT_RESOURCE;
   if (!placed)
      return core_table.pfnCreateHeapAndResource(
         make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc, NULL,
         session, hResource);

   hr = core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                            hRTHeap, NULL, NULL, session,
                                            hResource);
   if (FAILED(hr))
      return hr;
   hRTHeap.handle = NULL;
   return core_table.pfnCreateHeapAndResource(
      make_device(), NULL, hHeap, hRTHeap, &resource_desc, NULL, session,
      hResource);
}

static void
setup_afbc_backend(enum afbc_answer_mode mode)
{
   afbc_answer_mode = mode;
   afbc_backend = *d3d12_fake_backend_table();
   afbc_backend.image_query = afbc_image_query;
   afbc_backend.image_subresource = afbc_image_subresource;
   dev_mem.backend = &afbc_backend;
}

static void
begin_fill_recording(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   list_queue_flags = queue_flags;
   begin_recording(list_mem);
   current_cmdbuf = acquired_cmdbuf();
   d3d12_fake_backend_reset();
   sink_reset();
}

static void
finish_fill_recording(uint64_t *heap_private, uint64_t *resource_private)
{
   end_recording(list_mem);
   list_queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   destroy_texture_variant(heap_private, resource_private);
   dev_mem.backend = d3d12_fake_backend_table();
   afbc_answer_mode = AFBC_ANSWER_DEFAULT;
}

static D3D12DDIARG_BARRIER_0094
fill_discard_barrier(void *resource, uint32_t first_mip, uint32_t num_mips,
                     uint32_t first_slice, uint32_t num_slices,
                     uint32_t first_plane, uint32_t num_planes)
{
   return texture_discard_barrier(
      resource, D3D12DDI_BARRIER_SYNC_NONE, D3D12DDI_BARRIER_SYNC_COPY,
      D3D12DDI_BARRIER_ACCESS_NO_ACCESS, D3D12DDI_BARRIER_ACCESS_COPY_DEST,
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED, D3D12DDI_BARRIER_LAYOUT_COMMON,
      first_mip, num_mips, first_slice, num_slices, first_plane, num_planes);
}

static void
check_fill_series(int first, const uint64_t *offsets, unsigned count,
                  uint64_t size, void *buffer)
{
   unsigned i;

   for (i = 0; i < count; i++)
      check_fill_at(first + i, offsets[i], size, current_cmdbuf, buffer);
}

/* 先让假后端记一条填充，再注入失败，核对前端停止后续命令并报告同一 HRESULT。 */
static HRESULT
failing_fill_buffer(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                    uint64_t offset, uint64_t size, uint32_t value)
{
   (void)d3d12_fake_backend_table()->cmd->cmd_fill_buffer(dev, cmdbuf, buffer,
                                                     offset, size, value);
   return E_OUTOFMEMORY;
}

static void
case_discard_fill(void)
{
   D3D12DDIARG_BARRIER_0094 barriers[2];
   const struct d3d12_fake_backend_memory_call *memory;
   void *whole;
   int cb_at;

   /* F1：复制列表、分散回答的单下标 5。 */
   setup_afbc_backend(AFBC_ANSWER_SPREAD);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x4);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem, 5, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 4);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   whole = d3d12_heap_whole_buffer(
      &dev_mem, (struct d3d12_heap *)afbc_tex_heap_mem);
   check_full_barrier_at(1);
   check_fill_at(2, 20736, 1024, current_cmdbuf, whole);
   check_full_barrier_at(3);
   CHECK(no_reason());
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);

   /* F2：两项共享一对前后屏障；A 用建堆时的 VkBuffer，B 按需建一个。 */
   setup_afbc_backend(AFBC_ANSWER_SPREAD);
   CHECK(create_texture_shape(
            fill_tex_heap_mem, fill_tex_res_mem, D3D12DDI_RT_TEXTURE2D, 2, 4,
            65536,
            (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_BUFFERS |
                                  D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES |
                                  D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES),
            false, 0) == S_OK);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6);
   barriers[0] = fill_discard_barrier(fill_tex_res_mem, 1, 2, 0, 2, 0, 1);
   barriers[1] = fill_discard_barrier(afbc_tex_res_mem, 7, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 2, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 8);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   memory = d3d12_fake_backend_memory_call(0);
   CHECK(memory != NULL && strcmp(memory->name, "buffer:create") == 0);
   CHECK(memory != NULL &&
         memory->memory == d3d12_heap_memory(
                              (struct d3d12_heap *)afbc_tex_heap_mem));
   {
      static const uint64_t offsets[] = { 4352, 8448, 20736, 24832 };
      void *buffer_a = d3d12_heap_backend_buffer(
         (struct d3d12_heap *)fill_tex_heap_mem);

      CHECK(buffer_a != NULL);
      check_full_barrier_at(1);
      check_fill_series(2, offsets, 4, 1024, buffer_a);
      whole = d3d12_heap_whole_buffer(
         &dev_mem, (struct d3d12_heap *)afbc_tex_heap_mem);
      check_fill_at(6, 28928, 1024, current_cmdbuf, whole);
      check_full_barrier_at(7);
   }
   end_recording(list_mem);
   list_queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   destroy_texture_variant(fill_tex_heap_mem, fill_tex_res_mem);
   destroy_texture_variant(afbc_tex_heap_mem, afbc_tex_res_mem);
   dev_mem.backend = d3d12_fake_backend_table();

   /* F3：放置偏移 65536 加进填充偏移，整块 VkBuffer 覆盖 131072 字节的堆。 */
   setup_afbc_backend(AFBC_ANSWER_SPREAD);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 131072,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, true,
                              65536) == S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem, 0, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 4);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   memory = d3d12_fake_backend_memory_call(0);
   CHECK(memory != NULL && memory->size == 131072);
   whole = d3d12_heap_whole_buffer(
      &dev_mem, (struct d3d12_heap *)afbc_tex_heap_mem);
   check_fill_at(2, 65792, 1024, current_cmdbuf, whole);
   check_full_barrier_at(3);
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);

   /* F4：三维 64×64×4 的一个子资源按四个 Z 片写零。 */
   setup_afbc_backend(AFBC_ANSWER_3D);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE3D, 4, 1, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem,
                                      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0,
                                      0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 7);
   whole = d3d12_heap_whole_buffer(
      &dev_mem, (struct d3d12_heap *)afbc_tex_heap_mem);
   {
      static const uint64_t offsets[] = { 256, 8448, 16640, 24832 };

      check_full_barrier_at(1);
      check_fill_series(2, offsets, 4, 1024, whole);
      check_full_barrier_at(6);
   }
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);

   /* F5：假后端缺省的线性布局没有头部，仅录合成屏障。 */
   dev_mem.backend = d3d12_fake_backend_table();
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem,
                                      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0,
                                      0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 1);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(cmd_call_count_named("cmd:fill_buffer") == 0);
   CHECK(no_reason());
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);

   /* F6：第一段填充记录后失败，不录后屏障，列表进入出错态。 */
   setup_afbc_backend(AFBC_ANSWER_DEFAULT);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6);
   afbc_cmd = *afbc_backend.cmd;
   afbc_cmd.cmd_fill_buffer = failing_fill_buffer;
   afbc_backend.cmd = &afbc_cmd;
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem,
                                      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0,
                                      0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 3);
   CHECK(strcmp(d3d12_fake_backend_cmd_call(0)->name, "cmd:barrier") == 0);
   check_full_barrier_at(1);
   CHECK(cmd_call_count_named("cmd:fill_buffer") == 1);
   CHECK(sink_contains("backend cmd_fill_buffer returned HRESULT 0x8007000e"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_OUTOFMEMORY);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   close_list(list_mem);
   afbc_cmd = *afbc_backend.cmd;
   afbc_cmd.cmd_fill_buffer = d3d12_fake_backend_table()->cmd->cmd_fill_buffer;
   afbc_backend.cmd = &afbc_cmd;
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);

   /* F7：按需建缓冲失败仅写原因；恢复后同一输入可以重试并成功。 */
   setup_afbc_backend(AFBC_ANSWER_DEFAULT);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x4);
   d3d12_fake_backend_fail_buffer_create(E_OUTOFMEMORY);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem, 0, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 1);
   CHECK(sink_contains("the AFBC header is not zeroed"));
   CHECK(sink_contains("d3d12_heap_whole_buffer: creating the VkBuffer over "
                       "heap"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   d3d12_fake_backend_fail_buffer_create(S_OK);
   CHECK(d3d12_fake_backend_memory_call_count() == 1);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 5);
   CHECK(d3d12_fake_backend_memory_call_count() == 2);
   whole = d3d12_heap_whole_buffer(
      &dev_mem, (struct d3d12_heap *)afbc_tex_heap_mem);
   check_full_barrier_at(2);
   check_fill_at(3, 256, 4096, current_cmdbuf, whole);
   check_full_barrier_at(4);
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);

   /* F8：头部偏移未按 4 字节对齐，不录前后屏障与填充。 */
   setup_afbc_backend(AFBC_ANSWER_MISALIGNED);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem, 0, 0, 0, 0, 0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 1);
   CHECK(sink_contains("is not 4-byte aligned"));
   CHECK(cmd_call_count_named("cmd:fill_buffer") == 0);
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);

   /* F9：合成屏障失败时还没有处理丢弃，不建 VkBuffer、不录填充。 */
   setup_afbc_backend(AFBC_ANSWER_DEFAULT);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6);
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_barrier(E_OUTOFMEMORY);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem,
                                      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0,
                                      0, 0);
   call_barrier(list_mem, 1, barriers);
   d3d12_fake_backend_fail_cmd_barrier(S_OK);
   CHECK(d3d12_fake_backend_cmd_call_count() == 1);
   CHECK(d3d12_fake_backend_memory_call_count() == 0);
   CHECK(cmd_call_count_named("cmd:fill_buffer") == 0);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_OUTOFMEMORY);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   close_list(list_mem);
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);

   /* F10：直接列表仍记 8 项待清，不录任何填充。 */
   setup_afbc_backend(AFBC_ANSWER_DEFAULT);
   CHECK(create_texture_shape(afbc_tex_heap_mem, afbc_tex_res_mem,
                              D3D12DDI_RT_TEXTURE2D, 2, 4, 65536,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, false, 0) ==
         S_OK);
   begin_fill_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   barriers[0] = fill_discard_barrier(afbc_tex_res_mem,
                                      D3D12_BARRIER_ALL_SUBRESOURCES, 0, 0, 0,
                                      0, 0);
   call_barrier(list_mem, 1, barriers);
   CHECK(d3d12_fake_backend_cmd_call_count() == 1);
   CHECK(cmd_call_count_named("cmd:fill_buffer") == 0);
   CHECK(pending_count() == 8);
   finish_fill_recording(afbc_tex_heap_mem, afbc_tex_res_mem);
}

/* 装表：pfnBarrier（下标 68）就是被测入口。 */
static void
case_table_entry(void)
{
   CHECK(cl_table.pfnBarrier != NULL);
   CHECK(cl_table.pfnBarrier == d3d12_cmd_list_barrier);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);

   create_device();
   setup_table();
   CHECK(create_buffer() == S_OK);
   CHECK(create_texture() == S_OK);
   CHECK(create_texture_variant(ds_tex_heap_mem, ds_tex_res_mem,
                                DXGI_FORMAT_D24_UNORM_S8_UINT,
                                D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
                                D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture_variant(plain_tex_heap_mem, plain_tex_res_mem,
                                DXGI_FORMAT_R8G8B8A8_UNORM,
                                D3D12DDI_RESOURCE_FLAG_0003_NONE,
                                D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);

   case_table_entry();
   case_count_zero();
   case_null_array();
   case_compute_global();
   case_three_kinds_one_call();
   case_buffer_with_texture();
   case_texture_not_created();
   case_texture_ranges();
   case_texture_range_out_of_bounds();
   case_texture_layout_compute();
   case_texture_legacy_layout();
   case_texture_split_begin();
   case_texture_split_end();
   case_global_split();
   case_ranged_atomic_copy();
   case_bad_type();
   case_legacy_uav_sync();
   case_two_entries_in_order();
   case_backend_failure();
   case_discard();
   case_discard_fill();

   destroy_texture_variant(plain_tex_heap_mem, plain_tex_res_mem);
   destroy_texture_variant(ds_tex_heap_mem, ds_tex_res_mem);
   destroy_texture();
   destroy_buffer();
   destroy_device();

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_cmd_ebar_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
