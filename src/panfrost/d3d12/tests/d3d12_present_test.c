/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 翻页呈现的单测（meson test，套件 d3d12，名称 D12-PRES-FLIP；框架约定见模块
 * 文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_present_area.c 与 d3d12_present.c，面与出参的判定在纯函数头
 * d3d12_present_rules.h。用例与模块文档 docs/d3d12/present/flip-present/ 的
 * design.md 逐条对应：
 *   1. 经呈现区装表：设备核心表的 pfnGetPresentPrivateDriverDataSize 与命令列表
 *      表的 pfnPresent 是实现，相邻的 pfnBlt 也是实现。
 *   2. 三个出参逐字段：源与目的各写各资源所在堆的分配句柄，AddedGpuWork 为假、
 *      BackBufferMultiplicity 为 1、同步间隔不覆盖；hContext 是队列的运行时上下
 *      文、BroadcastContextCount 为 0；有硬件队列时 BroadcastQueueCount 为 1、
 *      hHwQueues[0] 是它。数组其余各项与没写的字段都是 0（出参每次先清零）。
 *      FlipInterval 0～5、VidPnSourceID 0、1 与 D3DDDI_ID_UNINITIALIZED、Flags
 *      的 0 与 AllowTearing 各输入一遍。
 *   3. 两个可空出参为空：hContext 与硬件队列不写，其余照填。
 *   4. 硬件队列有与无：没有时 BroadcastQueueCount 为 0；后端说有时句柄为 0 也
 *      按没有处理并写一行原因。
 *   5. hDstResource 为空：目的句柄一项不写。
 *   6. 拒绝各一次：面数组为空、面句柄为空、面数 0、面数 2、源子资源 1、源未建、
 *      源不是可显示资源、源没有分配、目的未建、目的不是可显示资源、目的子资源
 *      1、队列句柄为空、队列没有建出、队列的呈现句柄取不到、已关闭的列表与还
 *      没有复位的 Bundle 列表。三个出参保持 0；除命令列表一侧的两处状态拒绝
 *      （还没有复位的 Bundle 与已关闭）不报列表错误外，各记一次命令列表错误
 *      （E_INVALIDARG）。
 *   7. 私有数据大小恒 0，入参为空也回 0。
 *   8. 同步间隔与撕裂：FlipInterval 0～5、6 与 0xFFFFFFFF 都收下（表外值按 ONE
 *      处理、写一行原因，每次呈现只写一次），间隔不改写（SyncIntervalOverrideValid
 *      为假）；Flags 的每一位与保留位都收下；AllowTearing 与间隔的四种组合各一遍，
 *      不一致的两种写一行。
 *   9. 脏矩形与 OptimizeForComposition：只在详细行出现，0、1、4 个与数组为空
 *      各一遍；全参数行不带这两项。
 *   10. 开发板事实第 3 条的内核能力：两项翻转能力都为 1 时运行时交的间隔 5 加
 *      AllowTearing 收下且不写不一致行；没有硬件队列（HwSch 不存在）时上下文的
 *      计数与队列计数照写。
 *   11. 日志节奏：前 8 次写全参数行，第 9 次不写；参数变化写一行；第 600 次写
 *      一行计数；详细开关下每次都写。
 *   12. Blt 呈现的判定（纯函数）：Blt × 源（可显示、线性独占、AFBC、分块、放置于
 *      偏移 0x10000、多重采样）→ 可显示的直接交出，其余经中转资源（多重采样按
 *      解析）；缓冲、无类型格式与子资源越界拒绝；翻页 × 非可显示源照旧拒绝。中转
 *      格式表、中转资源计划（行距、大小、私有标志、表面描述、堆描述）、复用与
 *      释放的判据。
 *   13. Blt 呈现经入口：拷贝模板同一队列只登记一次；源不是可显示资源时录一次拷贝
 *      进中转资源、交出中转资源的分配、AddedGpuWork 为真；同尺寸两次只建一次；
 *      尺寸变化时重建，旧的在换下时记的提交点完成之后才释放；登记失败时本帧回错、
 *      原因只写一次；可显示的源直接交出；拆队列释放全部中转资源。
 *
 * Blt 呈现的输入取开发板原文（映射层 D3D9On12 的窗口呈现）：Flags=0x1、
 * VidPnSourceID=0xFFFFFFFF、源 ResourceType=3、所在堆 Flags=0x26、SubResourceIndex=0；
 * 源格式取 D3D9 后备缓冲常见的 B8G8R8X8_UNORM（88）与 B8G8R8A8_UNORM（87）。
 *
 * 输入说明：限制：pfnPresent 尚无开发板实收参数（开发板判据第 3 步取回），因此
 * 按头文件把 FlipInterval 与 VidPnSourceID 的每个取值（含
 * D3DDDI_ID_UNINITIALIZED）、Flags 的每一位与保留位输入一遍；资源的堆描述、资源
 * 描述与分配句柄取开发板实测的取值（堆 Flags=0x36 含 PRIMARY、资源 Layout=1、
 * Flags=0x11、分配句柄 0x40000740 起）。设备、命令池、录制器、列表、队列与两只堆
 * 都用假运行时与假后端建出。
 * 文档：D12-PRES-FLIP
 */

#include "d3d12_present.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_displayable.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_present_rules.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                     \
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

/* 只清收集缓冲，不碰日志模块的状态：详细开关与"同一原因只写第一次"的记账都要
 * 留着，才能核一条原因只出现一次。 */
static void
sink_clear(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 一个子串在日志里出现的次数：核"同一原因只写第一次"与日志节奏。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t len = strlen(sub);
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* ---- 设备、表与对象 -------------------------------------------------------- */

/* 放行门固定放行、能力回答的两个实验开关取缺省（与命令列表的单测同一写法）：
 * OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12presenttest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
   NULL, NULL, NULL, NULL,
};
static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_fill_target;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_stub_table;
static D3D12DDIARG_OPENADAPTER open_args;
static struct d3d12_ddi_tables tables;

/* 运行时给的私有内存。列表对象内嵌根参数与渲染通道的状态，按 320 个 uint64_t
 * 给足；资源对象内嵌可显示计划，按 96 个给足（两处都核对够用）。 */
#define LIST_MEM_U64 320
#define RESOURCE_MEM_U64 96
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[LIST_MEM_U64];
static uint64_t queue_mem[64];
static uint64_t queue_zero_mem[64];
static uint64_t heap_mem_a[64];
static uint64_t heap_mem_b[64];
static uint64_t resource_src_mem[RESOURCE_MEM_U64];
static uint64_t resource_dst_mem[RESOURCE_MEM_U64];
static uint64_t resource_plain_mem[RESOURCE_MEM_U64];
static uint64_t resource_noalloc_mem[RESOURCE_MEM_U64];
static uint64_t resource_zero_mem[RESOURCE_MEM_U64];
static uint64_t resource_blt_mem[RESOURCE_MEM_U64];
static uint64_t resource_blt_small_mem[RESOURCE_MEM_U64];
static uint64_t resource_blt_msaa_mem[RESOURCE_MEM_U64];
static uint64_t queue_blt_mem[64];

/* 开发板实测的交换链缓冲堆描述：Flags=0x36 含 PRIMARY（0x10）。 */
static void
board_heap_desc(D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ByteSize = 65536;
   desc->Alignment = 65536;
   desc->MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc->CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc->Flags = (D3D12DDI_HEAP_FLAGS)0x36;
   desc->CreationNodeMask = 1;
   desc->VisibleNodeMask = 1;
}

/* 普通堆：不带 PRIMARY，建出的那一条分配照样有核心层句柄。 */
static void
plain_heap_desc(D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   board_heap_desc(desc);
   desc->Flags = (D3D12DDI_HEAP_FLAGS)0x26;
}

/* 开发板实测的交换链缓冲资源描述：二维、单 mip、单层、单采样、Layout=ROW_MAJOR、
 * Flags=0x11。宽高取 64：计划的两种布局行距都是 256。 */
static void
board_resource_desc(D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc->Width = 64;
   desc->Height = 64;
   desc->DepthOrArraySize = 1;
   desc->MipLevels = 1;
   desc->Format = (DXGI_FORMAT)D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM;
   desc->SampleDesc.Count = 1;
   desc->Layout = D3D12DDI_TL_ROW_MAJOR;
   desc->Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x11;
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
   d3d12_log_set_sink(sink_collect, NULL);

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }

   /* 建列表时的选表回调要经适配器取回填表记下的句柄（命令列表的单测同一
    * 做法），所以先用运行时的填表入口填一次命令列表表。 */
   memset(&hrt_table, 0, sizeof(hrt_table));
   hrt_table.handle = (void *)(UINT_PTR)0xA11CE5;
   if (FAILED(rt.funcs.pfnFillDDITable(
         open_args.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
         &cl_fill_target, sizeof(cl_fill_target), 0, hrt_table))) {
      fprintf(stderr, "FAIL: cannot fill the command list table\n");
      fails++;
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
   d3d12_device_destroy(make_device());
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

/* 命令列表、命令队列与呈现三个区的按区填表：先像运行时那样把三张表填满桩，
 * 再按次序交给三个区——呈现区把本节的两项装上，另外两个区提供建池、录制器、
 * 列表与队列的入口。 */
static void
setup_tables(void)
{
   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&queue_table, 0, sizeof(queue_table));
   d3d12_ddi_stubs_device_core(&core_table);
   d3d12_ddi_stubs_command_list(&cl_table);
   d3d12_ddi_stubs_command_queue(&queue_table);
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
   tables.command_list = &cl_table;
   tables.command_queue = &queue_table;
   d3d12_ddi_area_command_lists(&tables);
   d3d12_ddi_area_queues(&tables);
   d3d12_ddi_area_present(&tables);
}

/* ---- 建拆池、录制器、列表与队列 -------------------------------------------- */

static HRESULT
create_pool(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&args, 0, sizeof(args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   return core_table.pfnCreateCommandPool(make_device(), &args, hPool);
}

static void
destroy_pool(void)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnDestroyCommandPool(make_device(), hPool);
}

static HRESULT
create_recorder(void)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   return core_table.pfnCreateCommandRecorder(make_device(), &args, hRecorder);
}

static void
destroy_recorder(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
}

/* 录制器的目标池：复位时从它取用命令缓冲。 */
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

/* 一张命令列表。type 取 Bundle 时建出的是 Bundle 列表，与直接列表用同一张命令
 * 列表表。 */
static HRESULT
create_list_at(D3D12DDI_COMMAND_LIST_TYPE type)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = type;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, hList, hRTList);
}

static D3D12DDI_HCOMMANDLIST
make_list(void)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   return hList;
}

static void
reset_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList = make_list();

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   tables.command_list->pfnResetCommandList(hList, &args);
}

static void
close_list(D3D12DDI_HCOMMANDLIST hList)
{
   tables.command_list->pfnCloseCommandList(hList);
}

static void
destroy_list(void)
{
   core_table.pfnDestroyCommandList(make_device(), make_list());
}

/* 一张录制中的直接列表；池、录制器与目标池在 main 里建好。拒绝的用例各用一张
 * 新列表：出错态的列表不能再复位，每张列表的错误也只报一次。 */
static D3D12DDI_HCOMMANDLIST
recording_list(void)
{
   CHECK(create_list_at(D3D12DDI_COMMAND_LIST_TYPE_DIRECT) == S_OK);
   reset_list();
   CHECK(d3d12_cmd_list_state((const struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   return make_list();
}

static D3D12DDI_HCOMMANDQUEUE
make_queue(void)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   return hQueue;
}

/* 队列对象由假后端建出：PC 上没有本驱动的适配器，真的 PanVK 队列无法创建。 */
static void
create_queue(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;

   memset(queue_mem, 0, sizeof(queue_mem));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = (void *)(UINT_PTR)0x9a9b9c9d;
   CHECK(core_table.pfnCreateCommandQueue(make_device(), &args, hQueue,
                                          hRTQueue) == S_OK);
   CHECK(d3d12_queue_is_created((const struct d3d12_queue *)queue_mem));
}

static void
destroy_queue(void)
{
   core_table.pfnDestroyCommandQueue(make_device(), make_queue());
}

/* ---- 堆与资源 -------------------------------------------------------------- */

static D3D12DDI_HHEAP
create_plain_heap(uint64_t *mem, void *rt_handle)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;

   memset(mem, 0, 64 * sizeof(uint64_t));
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   hRTHeap.handle = rt_handle;
   plain_heap_desc(&desc);
   CHECK(d3d12_heap_create(make_device(), hHeap, hRTHeap, &desc) == S_OK);
   return hHeap;
}

static void
destroy_heap(D3D12DDI_HHEAP hHeap)
{
   d3d12_heap_destroy(make_device(), hHeap);
}

/* 私有内存到堆句柄：堆对象就地构造在这块内存里。 */
static D3D12DDI_HHEAP
mem_handle(uint64_t *mem)
{
   D3D12DDI_HHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   return hHeap;
}

/* 一只手工填好的资源对象：建出的二维纹理，所在堆由调用方给（heap 为 NULL 时
 * 没有堆，即没有分配句柄）。displayable 为真时按同一份开发板实测描述算可显示
 * 计划填进去；image 为空时对象算没有建出。 */
static struct d3d12_resource *
fill_resource(uint64_t *mem, struct d3d12_heap *heap, int displayable,
              int created)
{
   struct d3d12_resource *resource = (struct d3d12_resource *)mem;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;

   memset(resource, 0, RESOURCE_MEM_U64 * sizeof(uint64_t));
   if (!created)
      return resource;
   resource->type = D3D12DDI_RT_TEXTURE2D;
   resource->size = 65536;
   resource->heap = heap;
   resource->texture.image = (void *)(UINT_PTR)0x71000000;
   resource->texture.format = DXGI_FORMAT_B8G8R8A8_UNORM;
   if (displayable) {
      board_heap_desc(&heap_desc);
      board_resource_desc(&resource_desc);
      resource->texture.displayable =
         d3d12_displayable_plan(&heap_desc, &resource_desc,
                                D3D12_DISPLAYABLE_MODE_SEG2);
   }
   return resource;
}

/* 一只 Blt 呈现的源：建出的二维纹理，不是可显示资源（映射层交来的应用纹理），
 * 描述按给定的宽高、格式与采样数填。所在堆是普通堆（开发板实测 Flags=0x26）。 */
static struct d3d12_resource *
fill_blt_resource(uint64_t *mem, struct d3d12_heap *heap, unsigned width,
                  unsigned height, unsigned format, unsigned samples)
{
   struct d3d12_resource *resource = fill_resource(mem, heap, 0, 1);

   resource->desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource->desc.Width = width;
   resource->desc.Height = height;
   resource->desc.DepthOrArraySize = 1;
   resource->desc.MipLevels = 1;
   resource->desc.Format = (DXGI_FORMAT)format;
   resource->desc.SampleDesc.Count = samples;
   resource->desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource->desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x1;
   return resource;
}

/* ---- 呈现参数的构造 -------------------------------------------------------- */

/* 两个面槽：立体放在第二个，只用第一个。 */
static D3D12DDI_ARG_PRESENTSURFACE present_surfaces[2];

/* 开发板实测的呈现参数形状：一个源面、没有目的、同步间隔 1、源号 0。 */
static void
present_args(D3D12DDIARG_PRESENT_0001 *args, struct d3d12_resource *src,
             struct d3d12_resource *dst)
{
   memset(present_surfaces, 0, sizeof(present_surfaces));
   memset(args, 0, sizeof(*args));
   args->phSurfacesToPresent = present_surfaces;
   args->SurfacesToPresent = 1;
   if (src != NULL)
      present_surfaces[0].hSurface.pDrvPrivate = src;
   args->FlipInterval = DXGI_DDI_FLIP_INTERVAL_ONE;
   if (dst != NULL)
      args->hDstResource.pDrvPrivate = dst;
}

/* 三个出参先填满 0x5A：核对"每次先清零"与"没写的字段是 0"。 */
static void
poison_outputs(D3D12DDI_PRESENT_0051 *present,
               D3D12DDI_PRESENT_CONTEXTS_0051 *contexts,
               D3D12DDI_PRESENT_HWQUEUES_0051 *hwqueues)
{
   memset(present, 0x5A, sizeof(*present));
   if (contexts != NULL)
      memset(contexts, 0x5A, sizeof(*contexts));
   if (hwqueues != NULL)
      memset(hwqueues, 0x5A, sizeof(*hwqueues));
}

/* 三个出参都是 0：结构里的每个字节，含两个数组的其余项。 */
static int
outputs_zero(const D3D12DDI_PRESENT_0051 *present,
             const D3D12DDI_PRESENT_CONTEXTS_0051 *contexts,
             const D3D12DDI_PRESENT_HWQUEUES_0051 *hwqueues)
{
   D3D12DDI_PRESENT_0051 zero;
   D3D12DDI_PRESENT_CONTEXTS_0051 zero_ctx;
   D3D12DDI_PRESENT_HWQUEUES_0051 zero_hw;

   memset(&zero, 0, sizeof(zero));
   memset(&zero_ctx, 0, sizeof(zero_ctx));
   memset(&zero_hw, 0, sizeof(zero_hw));
   if (memcmp(present, &zero, sizeof(zero)) != 0)
      return 0;
   if (contexts != NULL && memcmp(contexts, &zero_ctx, sizeof(zero_ctx)) != 0)
      return 0;
   if (hwqueues != NULL && memcmp(hwqueues, &zero_hw, sizeof(zero_hw)) != 0)
      return 0;
   return 1;
}

/* 经表里的 pfnPresent 调用一次。 */
static void
call_present(D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HCOMMANDQUEUE hQueue,
             const D3D12DDIARG_PRESENT_0001 *args,
             D3D12DDI_PRESENT_0051 *present,
             D3D12DDI_PRESENT_CONTEXTS_0051 *contexts,
             D3D12DDI_PRESENT_HWQUEUES_0051 *hwqueues)
{
   CHECK(tables.command_list->pfnPresent != NULL);
   tables.command_list->pfnPresent(hList, hQueue, args, present, contexts,
                                   hwqueues);
}

/* ---- 1. 装表 --------------------------------------------------------------- */

static void
case_table(void)
{
   memset(&cl_stub_table, 0, sizeof(cl_stub_table));
   d3d12_ddi_stubs_command_list(&cl_stub_table);

   CHECK(tables.device_core->pfnGetPresentPrivateDriverDataSize ==
         d3d12_present_private_data_size);
   CHECK(tables.command_list->pfnPresent == d3d12_present_present);
   /* Blt 也由呈现区装上。 */
   CHECK(tables.command_list->pfnBlt == d3d12_present_blt);
}

/* ---- 2. 三个出参逐字段 ------------------------------------------------------ */

static void
case_outputs(void)
{
   static const DXGI_DDI_FLIP_INTERVAL_TYPE intervals[] = {
      DXGI_DDI_FLIP_INTERVAL_IMMEDIATE,
      DXGI_DDI_FLIP_INTERVAL_ONE,
      DXGI_DDI_FLIP_INTERVAL_TWO,
      DXGI_DDI_FLIP_INTERVAL_THREE,
      DXGI_DDI_FLIP_INTERVAL_FOUR,
      DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING,
   };
   static const D3DDDI_VIDEO_PRESENT_SOURCE_ID sources[] = {
      0, 1, D3DDDI_ID_UNINITIALIZED,
   };
   static const UINT32 flags[] = {0x0, 0x10};
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   struct d3d12_resource *dst = (struct d3d12_resource *)resource_dst_mem;
   const struct d3d12_heap *heap_a = (const struct d3d12_heap *)heap_mem_a;
   const struct d3d12_heap *heap_b = (const struct d3d12_heap *)heap_mem_b;
   D3DKMT_HANDLE alloc_a = d3d12_heap_allocation(heap_a);
   D3DKMT_HANDLE alloc_b = d3d12_heap_allocation(heap_b);
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   unsigned i, j, k;

   /* 两只堆的分配句柄互不相同：源与目的各取自己的那一只。 */
   CHECK(alloc_a != 0 && alloc_b != 0 && alloc_a != alloc_b);
   present_args(&args, src, dst);

   for (i = 0; i < sizeof(intervals) / sizeof(intervals[0]); i++) {
      for (j = 0; j < sizeof(sources) / sizeof(sources[0]); j++) {
         for (k = 0; k < sizeof(flags) / sizeof(flags[0]); k++) {
            args.FlipInterval = intervals[i];
            args.VidPnSourceID = sources[j];
            args.Flags.Value = flags[k];
            poison_outputs(&present, &contexts, &hwqueues);
            sink_reset();
            call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);

            CHECK(present.BroadcastSrcAllocation[0] == alloc_a);
            CHECK(present.BroadcastDstAllocation[0] == alloc_b);
            CHECK(present.AddedGpuWork == FALSE);
            CHECK(present.BackBufferMultiplicity == 1);
            CHECK(present.SyncIntervalOverrideValid == FALSE);
            CHECK(present.SyncIntervalOverride ==
                  DXGI_DDI_FLIP_INTERVAL_IMMEDIATE);

            /* 数组其余各项不写：两个数组各 65 项，只有第 0 项有值。 */
            {
               unsigned n;

               for (n = 1; n < D3DDDI_MAX_BROADCAST_CONTEXT + 1; n++) {
                  CHECK(present.BroadcastSrcAllocation[n] == 0);
                  CHECK(present.BroadcastDstAllocation[n] == 0);
               }
            }

            CHECK(contexts.hContext == D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT);
            CHECK(contexts.BroadcastContextCount == 0);
            CHECK(hwqueues.BroadcastQueueCount == 1);
            CHECK(hwqueues.hHwQueues[0] ==
                  (HANDLE)(UINT_PTR)D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE);
            CHECK(sink_contains("AddedGpuWork=0 BackBufferMultiplicity=1 "
                                "SyncIntervalOverrideValid=0"));
         }
      }
   }

   /* 数组长度的头文件取值：DXGI 与 D3D 广播上下文的上限是 64，数组因此 65 项。 */
   CHECK(D3DDDI_MAX_BROADCAST_CONTEXT == 64);

   destroy_list();
}

/* ---- 3. 两个可空出参为空 ---------------------------------------------------- */

static void
case_nullable_outputs(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3DKMT_HANDLE allocation =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_a);
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();

   present_args(&args, src, NULL);
   sink_reset();

   /* 两个都为空：照填第一个出参，不写另外两个。 */
   poison_outputs(&present, NULL, NULL);
   call_present(hList, hQueue, &args, &present, NULL, NULL);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(present.BroadcastDstAllocation[0] == 0);
   CHECK(present.AddedGpuWork == FALSE);
   CHECK(present.BackBufferMultiplicity == 1);

   /* 只留上下文出参。 */
   poison_outputs(&present, &contexts, NULL);
   call_present(hList, hQueue, &args, &present, &contexts, NULL);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(contexts.hContext == D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT);
   CHECK(contexts.BroadcastContextCount == 0);

   /* 只留硬件队列出参。 */
   poison_outputs(&present, NULL, &hwqueues);
   call_present(hList, hQueue, &args, &present, NULL, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(hwqueues.BroadcastQueueCount == 1);
   CHECK(hwqueues.hHwQueues[0] ==
         (HANDLE)(UINT_PTR)D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE);

   destroy_list();
}

/* ---- 4. 硬件队列有与无 ------------------------------------------------------ */

static void
case_hardware_queue(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3DKMT_HANDLE allocation =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_a);
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();

   present_args(&args, src, NULL);

   /* 没有硬件队列：BroadcastQueueCount 与句柄都是 0，上下文照写。 */
   d3d12_fake_backend_set_present_handles(D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT,
                                          0, false);
   sink_reset();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(contexts.hContext == D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT);
   CHECK(contexts.BroadcastContextCount == 0);
   CHECK(hwqueues.BroadcastQueueCount == 0);
   CHECK(hwqueues.hHwQueues[0] == 0);

   /* 后端说有时句柄为 0：按没有处理，写一行原因。 */
   d3d12_fake_backend_set_present_handles(D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT,
                                          0, true);
   sink_reset();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(hwqueues.BroadcastQueueCount == 0);
   CHECK(hwqueues.hHwQueues[0] == 0);
   CHECK(sink_contains("reports a hardware queue with handle 0"));
   CHECK(sink_contains("(field hHwQueue)"));

   d3d12_fake_backend_reset();

   /* 有硬件队列：句柄原样转交。 */
   sink_reset();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(hwqueues.BroadcastQueueCount == 1);
   CHECK(hwqueues.hHwQueues[0] ==
         (HANDLE)(UINT_PTR)D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE);
   CHECK(sink_contains("hHwQueue="));

   destroy_list();
}

/* ---- 5. hDstResource 为空：目的句柄一项不写 --------------------------------- */

static void
case_no_dst(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3DKMT_HANDLE allocation =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_a);
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();

   present_args(&args, src, NULL);
   args.DstSubResourceIndex = 3; /* 目的不存在时这个字段不看 */
   sink_reset();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(present.BroadcastDstAllocation[0] == 0);
   CHECK(!sink_contains("is not a created resource"));
   destroy_list();
}

/* ---- 6. 拒绝 --------------------------------------------------------------- */

/* 一次拒绝的期望：三个出参都是 0、日志里出现原因行（reason 为空时不查，用于
 * 同一原因已经写过的第二次调用）、命令列表错误记了几条（0 或 1）与它的错误码。 */
struct reject_case {
   const char *reason; /* 日志里的原因片段；为空时不查 */
   int reports;        /* 期望的命令列表错误条数 */
   HRESULT hr;         /* 期望的命令列表错误码 */
   const char *label;  /* 失败时打出来的用例名 */
};

static void
check_reject(const struct reject_case *test, D3D12DDI_HCOMMANDLIST hList,
             D3D12DDI_HCOMMANDQUEUE hQueue,
             const D3D12DDIARG_PRESENT_0001 *args)
{
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int after;

   poison_outputs(&present, &contexts, &hwqueues);
   sink_reset();
   /* 记录表有条数上限：每次核对前清空，条数即这一次调用的记录。 */
   d3d12_fake_rt_reset_records(&rt);
   call_present(hList, hQueue, args, &present, &contexts, &hwqueues);
   if (!outputs_zero(&present, &contexts, &hwqueues)) {
      fprintf(stderr, "FAIL %s: the three outputs are not zero\n", test->label);
      fails++;
   }
   if (test->reason != NULL && !sink_contains(test->reason)) {
      fprintf(stderr, "FAIL %s: the reason line is missing: %s\n", test->label,
              test->reason);
      fails++;
   }
   after = d3d12_fake_rt_cmdlist_count(&rt);
   if (after != test->reports) {
      fprintf(stderr, "FAIL %s: %d command list errors, want %d\n", test->label,
              after, test->reports);
      fails++;
   }
   if (test->reports == 1) {
      cb = d3d12_fake_rt_cmdlist(&rt, after - 1);
      if (cb == NULL || cb->hr != test->hr || cb->table != NULL) {
         fprintf(stderr, "FAIL %s: the command list error is not 0x%08lx\n",
                 test->label, (unsigned long)test->hr);
         fails++;
      }
   }
}

/* 面数为 2（立体呈现）：收下不了，但原因行要写出对象、字段与取值。两个面句柄都
 * 写出来，命令队列也在行里；三个出参保持零值，记一次命令列表错误。 */
static void
case_stereo(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   struct d3d12_resource *dst = (struct d3d12_resource *)resource_dst_mem;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int after;

   present_args(&args, src, NULL);
   present_surfaces[1].hSurface.pDrvPrivate = dst;
   args.SurfacesToPresent = 2;

   poison_outputs(&present, &contexts, &hwqueues);
   sink_reset();
   d3d12_fake_rt_reset_records(&rt);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);

   CHECK(outputs_zero(&present, &contexts, &hwqueues));
   CHECK(sink_contains("SurfacesToPresent=2 (field SurfacesToPresent)"));
   CHECK(sink_contains("does not present stereo"));
   CHECK(sink_contains("object: surfaces[0]="));
   CHECK(sink_contains("surfaces[1]="));
   after = d3d12_fake_rt_cmdlist_count(&rt);
   CHECK(after == 1);
   cb = d3d12_fake_rt_cmdlist(&rt, after - 1);
   CHECK(cb != NULL && cb->hr == E_INVALIDARG && cb->table == NULL);

   destroy_list();
}

static void
case_rejects(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   struct d3d12_resource *dst = (struct d3d12_resource *)resource_dst_mem;
   struct d3d12_resource *plain = (struct d3d12_resource *)resource_plain_mem;
   struct d3d12_resource *noalloc =
      (struct d3d12_resource *)resource_noalloc_mem;
   struct d3d12_resource *zero = (struct d3d12_resource *)resource_zero_mem;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   D3D12DDI_HCOMMANDQUEUE hNullQueue;
   D3D12DDI_HCOMMANDQUEUE hZeroQueue;
   static const struct reject_case cases[] = {
      {"phSurfacesToPresent is NULL (field phSurfacesToPresent)", 1,
       E_INVALIDARG, "surface array is NULL"},
      {"phSurfacesToPresent[0].hSurface is NULL (field "
       "phSurfacesToPresent[0].hSurface)", 1, E_INVALIDARG,
       "surface handle is NULL"},
      {"SurfacesToPresent=0 (field SurfacesToPresent)", 1, E_INVALIDARG,
       "surface count 0"},
      /* 面数 2 的原因行由 case_stereo 写过（同一原因只写第一次），这一次只核
       * 出参保持零值与错误回报。 */
      {NULL, 1, E_INVALIDARG, "surface count 2"},
      {"SubResourceIndex=1 (field phSurfacesToPresent[0].SubResourceIndex)", 1,
       E_INVALIDARG, "source sub-resource"},
      {"is not a created resource (field phSurfacesToPresent[0].hSurface)", 1,
       E_INVALIDARG, "source not created"},
      {"is not a displayable resource (field "
       "phSurfacesToPresent[0].hSurface)", 1, E_INVALIDARG,
       "source not displayable"},
      {"has no allocation handle (field "
       "phSurfacesToPresent[0].hAllocation=0)", 1, E_INVALIDARG,
       "source no allocation"},
      {"is not a created resource (field hDstResource)", 1, E_INVALIDARG,
       "destination not created"},
      {"is not a displayable resource (field hDstResource)", 1, E_INVALIDARG,
       "destination not displayable"},
      {"DstSubResourceIndex=1 (field DstSubResourceIndex)", 1, E_INVALIDARG,
       "destination sub-resource"},
   };
   unsigned i;

   memset(&hNullQueue, 0, sizeof(hNullQueue));
   memset(queue_zero_mem, 0, sizeof(queue_zero_mem));
   memset(&hZeroQueue, 0, sizeof(hZeroQueue));
   hZeroQueue.pDrvPrivate = queue_zero_mem;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      hList = recording_list();
      present_args(&args, src, NULL);
      switch (i) {
      case 0:
         args.phSurfacesToPresent = NULL;
         break;
      case 1:
         present_surfaces[0].hSurface.pDrvPrivate = NULL;
         break;
      case 2:
         args.SurfacesToPresent = 0;
         break;
      case 3:
         args.SurfacesToPresent = 2;
         break;
      case 4:
         present_surfaces[0].SubResourceIndex = 1;
         break;
      case 5:
         present_surfaces[0].hSurface.pDrvPrivate = zero;
         break;
      case 6:
         present_surfaces[0].hSurface.pDrvPrivate = plain;
         break;
      case 7:
         present_surfaces[0].hSurface.pDrvPrivate = noalloc;
         break;
      case 8:
         args.hDstResource.pDrvPrivate = zero;
         break;
      case 9:
         args.hDstResource.pDrvPrivate = plain;
         break;
      case 10:
         args.hDstResource.pDrvPrivate = dst;
         args.DstSubResourceIndex = 1;
         break;
      default:
         break;
      }
      check_reject(&cases[i], hList, hQueue, &args);
      destroy_list();
   }

   /* 队列句柄为空与没有建出：各一次，都记一次命令列表错误。原因行只在第一次
    * 写（同一原因的键相同），第二张列表因此只核错误回报。 */
   {
      /* 队列句柄用 %p 写出，位宽随架构（64 位 16 位十六进制，32 位 8 位）。 */
      char null_line[128];
      struct reject_case null_queue;
      const struct reject_case zero_queue = {
         NULL, 1, E_INVALIDARG, "zero queue"};

      snprintf(null_line, sizeof(null_line),
               "hCommandQueue=%p (field hCommandQueue, "
               "not a created queue)", (void *)NULL);
      null_queue.reason = null_line;
      null_queue.reports = 1;
      null_queue.hr = E_INVALIDARG;
      null_queue.label = "null queue";

      hList = recording_list();
      present_args(&args, src, NULL);
      check_reject(&null_queue, hList, hNullQueue, &args);
      destroy_list();

      hList = recording_list();
      present_args(&args, src, NULL);
      check_reject(&zero_queue, hList, hZeroQueue, &args);
      destroy_list();
   }
}

/* 队列的呈现句柄取不到：后端注入失败，呈现拒绝并记一次命令列表错误。 */
static void
case_queue_handles_failure(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();

   present_args(&args, src, NULL);
   d3d12_fake_backend_fail_present_handles(E_FAIL);
   {
      static const struct reject_case failing = {
         "the present handles of queue", 1, E_FAIL, "queue handles"};
      check_reject(&failing, hList, hQueue, &args);
   }
   CHECK(sink_contains("cannot be read (field hCommandQueue)"));
   d3d12_fake_backend_fail_present_handles(S_OK);
   destroy_list();
}

/* 后端取句柄成功、交回的运行时上下文为空：hContext 是这一帧所在的上下文，为空
 * 时交下去出不了画面，拒绝并记一次命令列表错误，三个出参保持 0。 */
static void
case_null_runtime_context(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();

   present_args(&args, src, NULL);
   d3d12_fake_backend_set_present_handles(NULL, 0, false);
   {
      static const struct reject_case no_context = {
         "has no runtime context (field hContext)", 1, E_FAIL,
         "null runtime context"};
      check_reject(&no_context, hList, hQueue, &args);
   }
   d3d12_fake_backend_reset();
   destroy_list();
}

/* 命令列表一侧的两种状态拒绝：还没有复位的 Bundle 列表与已关闭的列表都不在录制
 * 态。两者都由公共解析写原因，出参保持 0，且都没有可报的列表错误（状态拒绝不
 * 经 pfnSetCommandListErrorCb）。 */
static void
case_list_rejects(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   static const struct reject_case bundle = {
      "is created, the call is rejected", 0, S_OK, "created bundle list"};
   static const struct reject_case closed = {
      "the call is rejected", 0, S_OK, "closed list"};

   present_args(&args, src, NULL);

   /* Bundle：列表建出但不复位（运行时建列表之后才复位），呈现被拒。 */
   CHECK(create_list_at(D3D12DDI_COMMAND_LIST_TYPE_BUNDLE) == S_OK);
   hList = make_list();
   check_reject(&bundle, hList, hQueue, &args);
   destroy_list();

   /* 已关闭的列表：关掉之后呈现被拒。 */
   hList = recording_list();
   close_list(hList);
   check_reject(&closed, hList, hQueue, &args);
   destroy_list();
}

/* ---- 7. 私有数据大小 ------------------------------------------------------- */

static void
case_private_data_size(void)
{
   D3D12DDIARG_PRESENT_0001 args;
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   UINT size;

   /* 有面：回 0，一行写出标志与面数。 */
   present_args(&args, src, NULL);
   args.Flags.Value = 0x10;
   sink_reset();
   size = tables.device_core->pfnGetPresentPrivateDriverDataSize(
      make_device(), &args);
   CHECK(size == 0);
   CHECK(sink_contains("Flags=0x10 SurfacesToPresent=1"));
   CHECK(sink_contains("the driver asks for no private data, return 0"));

   /* 头文件的"未定/未指定"取值与表外取值：照样回 0。 */
   args.Flags.Value = 0xFFFFFFFFu;
   args.SurfacesToPresent = 0xFFFFFFFFu;
   args.FlipInterval = (DXGI_DDI_FLIP_INTERVAL_TYPE)0xFFFFFFFFu;
   args.VidPnSourceID = D3DDDI_ID_UNINITIALIZED;
   CHECK(tables.device_core->pfnGetPresentPrivateDriverDataSize(
            make_device(), &args) == 0);

   /* 入参为空：回 0 并写一行原因。 */
   sink_reset();
   CHECK(tables.device_core->pfnGetPresentPrivateDriverDataSize(
            make_device(), NULL) == 0);
   CHECK(sink_contains("pArgs is NULL, no private data is asked, return 0"));
}

/* ---- 8. 同步间隔与撕裂 ------------------------------------------------------ */

static void
case_interval_and_tearing(void)
{
   static const DXGI_DDI_FLIP_INTERVAL_TYPE table[] = {
      DXGI_DDI_FLIP_INTERVAL_IMMEDIATE,
      DXGI_DDI_FLIP_INTERVAL_ONE,
      DXGI_DDI_FLIP_INTERVAL_TWO,
      DXGI_DDI_FLIP_INTERVAL_THREE,
      DXGI_DDI_FLIP_INTERVAL_FOUR,
      DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING,
   };
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3DKMT_HANDLE allocation =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_a);
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   unsigned i;

   /* 原因行与"presented"计数都从头算。之后各段只用 sink_clear 清缓冲：一条原因
    * 只写第一次的记账要跨调用留着，才能核到"不再写第二行"。 */
   d3d12_present_reset_log_for_test();
   sink_reset();
   present_args(&args, src, NULL);

   /* 表内 0～5：收下，出参照填，不写原因行。 */
   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      args.FlipInterval = table[i];
      args.Flags.Value = 0;
      poison_outputs(&present, &contexts, &hwqueues);
      call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
      CHECK(present.BroadcastSrcAllocation[0] == allocation);
      CHECK(present.SyncIntervalOverrideValid == FALSE);
   }
   CHECK(sink_count("is not one of DXGI_DDI_FLIP_INTERVAL_IMMEDIATE (0)") ==
         0);

   /* 表外值 6：收下，写一行原因，全参数行标 out-of-table；间隔不改写、不覆盖，
    * 运行时与内核收到原值。 */
   args.FlipInterval = (DXGI_DDI_FLIP_INTERVAL_TYPE)6;
   args.Flags.Value = 0;
   sink_clear();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(present.SyncIntervalOverrideValid == FALSE);
   CHECK(sink_count("FlipInterval=6 (field FlipInterval, Flags=0x0 "
                    "AllowTearing=0)") == 1);
   CHECK(sink_contains("the value goes to the runtime and the kernel as is, "
                       "this driver does not override it "
                       "(SyncIntervalOverrideValid=0)"));
   CHECK(present.SyncIntervalOverride == DXGI_DDI_FLIP_INTERVAL_IMMEDIATE);
   CHECK(sink_contains("FlipInterval=6 (out-of-table)"));

   /* 表外值 0xFFFFFFFF 与 7：同样收下，但原因行不再写第二、三次（缓冲里仍只有
    * 第 6 次那一行）。 */
   args.FlipInterval = (DXGI_DDI_FLIP_INTERVAL_TYPE)0xFFFFFFFFu;
   sink_clear();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(sink_count("is not one of DXGI_DDI_FLIP_INTERVAL_IMMEDIATE (0)") ==
         0);
   CHECK(sink_contains("FlipInterval=4294967295 (out-of-table)"));

   args.FlipInterval = (DXGI_DDI_FLIP_INTERVAL_TYPE)7;
   sink_clear();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);

   /* 撕裂与间隔的四种组合。上面表内那一轮里"间隔 5、不置撕裂位"已经写过一次这个
    * 原因，所以先把记账清零，再逐个组合核。第一种与第四种一致，不写行；第二种
    * （置撕裂位、间隔 0）先写一行；第三种（不置撕裂位、间隔 5）与第二种同一原因，
    * 不再写。 */
   d3d12_log_reset_for_test();
   sink_clear();
   args.FlipInterval = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING;
   args.Flags.Value = 0x10;
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(sink_count("needs AllowTearing together with") == 0);

   /* 第二种：这一行写出来之后清一次缓冲，后两种只核"不再写第二行"。 */
   args.FlipInterval = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE;
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(sink_count("needs AllowTearing together with") == 1);
   CHECK(sink_contains("Flags.AllowTearing=1 with FlipInterval=0 (immediate)"));
   sink_clear();

   args.FlipInterval = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING;
   args.Flags.Value = 0;
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(sink_count("needs AllowTearing together with") == 0);

   args.FlipInterval = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE;
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(sink_count("needs AllowTearing together with") == 0);

   destroy_list();
}

/* ---- 9. 脏矩形与 OptimizeForComposition ------------------------------------ */

/* 详细开关的开与关按环境变量 RK_D3D12_VERBOSE，读法与 case_verbose_switch
 * 相同。开关关时两项不写行；开时每次一行，0、1、4 个与数组为空各一遍。 */
static void
case_dirty_rects(void)
{
   static RECT rects[4] = {
      {0, 0, 16, 16}, {32, 32, 48, 48}, {64, 64, 80, 80}, {96, 96, 112, 112},
   };
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   char saved[8];
   DWORD n;
   unsigned i;

   n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved, sizeof(saved));
   if (n >= sizeof(saved)) {
      fprintf(stderr, "FAIL: RK_D3D12_VERBOSE is longer than the buffer\n");
      fails++;
      n = 0;
   }
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL) != 0);
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(!d3d12_log_verbose_enabled());

   /* 开关关：全参数行不带这两项，详细行不写。 */
   present_args(&args, src, NULL);
   args.pDirtyRects = rects;
   args.DirtyRects = 1;
   args.OptimizeForComposition = TRUE;
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(sink_contains("present #"));
   CHECK(!sink_contains("OptimizeForComposition"));
   CHECK(!sink_contains("DirtyRects"));

   /* 开关开：每次呈现一行详细行。 */
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(d3d12_log_verbose_enabled());
   d3d12_present_reset_log_for_test();

   for (i = 0; i < 4; i++) {
      args.pDirtyRects = i == 3 ? NULL : rects;
      args.DirtyRects = i;
      args.OptimizeForComposition = i == 2 ? TRUE : FALSE;
      poison_outputs(&present, &contexts, &hwqueues);
      call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   }
   CHECK(sink_count("OptimizeForComposition=") == 4);
   CHECK(sink_contains("OptimizeForComposition=0 DirtyRects=0 pDirtyRects="));
   CHECK(sink_contains("DirtyRects=1 pDirtyRects="));
   CHECK(sink_contains("OptimizeForComposition=1 DirtyRects=2 pDirtyRects="));
   {
      char want[128];

      snprintf(want, sizeof(want),
               "DirtyRects=3 pDirtyRects=%p (DirtyRects is "
               "not zero but the array is NULL", (void *)NULL);
      CHECK(sink_contains(want));
   }

   /* 4 个脏矩形。 */
   args.pDirtyRects = rects;
   args.DirtyRects = 4;
   args.OptimizeForComposition = FALSE;
   sink_clear();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(sink_contains("DirtyRects=4 pDirtyRects="));
   CHECK(!sink_contains("the array is NULL"));

   if (n > 0 && n < sizeof(saved))
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", saved);
   else
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(!d3d12_log_verbose_enabled());

   destroy_list();
}

/* ---- 10. 开发板事实第 3 条的内核能力 ---------------------------------------- */

/* 开发板实测（d3d11probe -presentcaps）：qai_dflip（类型 19 直接翻转）
 * 与 qai_iflip（类型 28 独立翻转）都 Supported=1；GpuDisplay=1；Mpo、HwSch、
 * ScanSegMB、FlipTrace 都不存在。前两项让运行时报 tearing 支持（探针
 * present_factory allow_tearing=1），会交间隔 5 加 AllowTearing 这一组；HwSch
 * 不存在表示队列没有硬件队列，假后端的缺省回答正是这一种。呈现入口对这两件事
 * 都要仍然收下：间隔不改写、不一致行不写；硬件队列的计数与上下文照写。 */
static void
case_kernel_flip_caps(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3DKMT_HANDLE allocation =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_a);
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();

   hList = recording_list();
   present_args(&args, src, NULL);

   /* 没有硬件队列：上下文写出、BroadcastContextCount 与队列计数为 0。 */
   d3d12_fake_backend_set_present_handles(D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT,
                                          0, false);
   args.FlipInterval = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING;
   args.Flags.Value = 0x10;
   args.VidPnSourceID = 0;
   sink_reset();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(present.SyncIntervalOverrideValid == FALSE);
   CHECK(present.SyncIntervalOverride == DXGI_DDI_FLIP_INTERVAL_IMMEDIATE);
   CHECK(contexts.hContext == D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT);
   CHECK(contexts.BroadcastContextCount == 0);
   CHECK(hwqueues.BroadcastQueueCount == 0);
   CHECK(hwqueues.hHwQueues[0] == 0);
   CHECK(!sink_contains("needs AllowTearing together with"));
   CHECK(!sink_contains("is not one of DXGI_DDI_FLIP_INTERVAL_IMMEDIATE (0)"));
   CHECK(sink_contains("FlipInterval=5 (immediate-allow-tearing)"));
   CHECK(sink_contains("AllowTearing=1"));
   destroy_list();

   /* 应用按 Present(0, 0) 提交（间隔 0、不置撕裂位）：同样收下。 */
   hList = recording_list();
   args.FlipInterval = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE;
   args.Flags.Value = 0;
   sink_reset();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == allocation);
   CHECK(!sink_contains("needs AllowTearing together with"));
   destroy_list();

   d3d12_fake_backend_reset();
}

/* ---- 11. 日志节奏 ----------------------------------------------------------- */

/* 日志里全参数行的条数："present #" 每行一次。 */
static int
full_line_count(void)
{
   return sink_count("present #");
}

static void
case_log_rhythm(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   struct d3d12_resource *dst = (struct d3d12_resource *)resource_dst_mem;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   unsigned i;

   present_args(&args, src, NULL);
   d3d12_present_reset_log_for_test();
   sink_reset();

   /* 前 8 次：每次都写全参数行。 */
   for (i = 0; i < 8; i++) {
      poison_outputs(&present, &contexts, &hwqueues);
      call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   }
   CHECK(full_line_count() == 8);

   /* 第 9 次：参数没变，不写。 */
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(full_line_count() == 8);

   /* 第 10 次：参数变化（换成有目的资源的呈现），写一行。 */
   poison_outputs(&present, &contexts, &hwqueues);
   args.hDstResource.pDrvPrivate = dst;
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(full_line_count() == 9);

   /* 一直呈现到第 599 次：参数没变，一行也不写。计数器不在这里复位（复位会把
    * 呈现的次数从头算），只把日志的收集缓冲清空。 */
   sink_len = 0;
   sink_buf[0] = '\0';
   for (i = 0; i < 589; i++) {
      poison_outputs(&present, &contexts, &hwqueues);
      call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   }
   CHECK(full_line_count() == 0);
   CHECK(sink_count("presents so far") == 0);

   /* 第 600 次：写一行计数。 */
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(full_line_count() == 0);
   CHECK(sink_count("600 presents so far") == 1);

   destroy_list();
}

/* 详细开关打开时每次都写全参数行：开关取环境变量 RK_D3D12_VERBOSE，与模块文档
 * loading/logging/ 的读法相同。 */
static void
case_verbose_switch(void)
{
   struct d3d12_resource *src = (struct d3d12_resource *)resource_src_mem;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList = recording_list();
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   char saved[8];
   DWORD n;
   unsigned i;

   n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved, sizeof(saved));
   if (n >= sizeof(saved)) {
      fprintf(stderr, "FAIL: RK_D3D12_VERBOSE is longer than the buffer\n");
      fails++;
      n = 0;
   }
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
   d3d12_present_reset_log_for_test();
   sink_reset();
   CHECK(d3d12_log_verbose_enabled());

   present_args(&args, src, NULL);
   for (i = 0; i < 12; i++) {
      poison_outputs(&present, &contexts, &hwqueues);
      call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   }
   /* 详细开关打开：12 次都写全参数行（前 8 次之外也写）。 */
   CHECK(full_line_count() == 12);

   if (n > 0 && n < sizeof(saved))
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", saved);
   else
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
   sink_reset();
   CHECK(!d3d12_log_verbose_enabled());

   destroy_list();
}

/* 规则表逐个取值：判定原因与两个分配句柄。 */
static void
case_check_table(void)
{
   struct d3d12_present_surface src, dst;
   struct d3d12_present_check check;

   memset(&src, 0, sizeof(src));
   memset(&dst, 0, sizeof(dst));

   check = d3d12_present_check(false, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_NULL_SURFACES);
   CHECK(check.hr == E_INVALIDARG);
   check = d3d12_present_check(true, 0, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_NO_SURFACE);
   check = d3d12_present_check(true, 2, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_COUNT);
   check = d3d12_present_check(true, 0xFFFFFFFFu, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_COUNT);
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_NULL_SURFACE);

   src.handle_present = true;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_NOT_CREATED);
   src.created = true;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_NOT_DISPLAYABLE);
   src.displayable = true;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_NO_ALLOCATION);
   src.allocation = 0x40000740;
   src.subresource = 1;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_SUBRESOURCE);
   src.subresource = 0;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_OK);
   CHECK(check.hr == S_OK);
   CHECK(check.src_allocation == 0x40000740);
   CHECK(check.dst_allocation == 0);
   CHECK(check.has_dst == false);

   /* 目的：非空时同样核；为空时目的字段一律不看。 */
   dst.handle_present = true;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_DST_NOT_CREATED);
   dst.created = true;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_DST_NOT_DISPLAYABLE);
   dst.displayable = true;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_DST_NO_ALLOCATION);
   dst.allocation = 0x40000741;
   dst.subresource = 1;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_REJECT_DST_SUBRESOURCE);
   dst.subresource = 0;
   check = d3d12_present_check(true, 1, src, dst);
   CHECK(check.reason == D3D12_PRESENT_OK);
   CHECK(check.src_allocation == 0x40000740);
   CHECK(check.dst_allocation == 0x40000741);
   CHECK(check.has_dst == true);

   /* 原因串：每条都非空且互不相同。 */
   CHECK(strcmp(d3d12_present_reject_name(D3D12_PRESENT_REJECT_NULL_SURFACES),
                d3d12_present_reject_name(D3D12_PRESENT_REJECT_NULL_SURFACE)) !=
         0);
   CHECK(strcmp(d3d12_present_reject_name(D3D12_PRESENT_REJECT_SURFACE_COUNT),
                "only one surface can be presented at a time") == 0);
}

/* ---- 12. Blt 呈现的判定（纯函数） ----------------------------------------- */

/* 一个面的判定输入：开发板原文的源（ResourceType=3、单 mip 单层、子资源 0）。 */
static struct d3d12_present_surface
blt_surface(bool displayable, unsigned format, unsigned samples)
{
   struct d3d12_present_surface surface;

   memset(&surface, 0, sizeof(surface));
   surface.handle_present = true;
   surface.created = true;
   surface.displayable = displayable;
   surface.subresource = 0;
   surface.allocation = (D3DKMT_HANDLE)0x40000741;
   surface.resource_type = D3D12DDI_RT_TEXTURE2D;
   surface.format = format;
   surface.samples = samples;
   surface.mip_levels = 1;
   surface.array_size = 1;
   return surface;
}

static void
case_blt_rules(void)
{
   static const struct {
      unsigned in;
      unsigned out;
   } formats[] = {
      {87, 87}, {88, 87}, {91, 91}, {93, 91}, {28, 28}, {29, 29}, {24, 24},
      /* 无类型、16 位浮点与"未指定" */
      {90, 0},  {27, 0},  {23, 0},  {10, 0},  {0, 0},
   };
   struct d3d12_present_surface none, src;
   struct d3d12_present_check check;
   struct d3d12_present_staging_plan sp;
   unsigned i;

   memset(&none, 0, sizeof(none));

   for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
      CHECK(d3d12_present_blt_staging_format(formats[i].in) == formats[i].out);

   /* 可显示资源：直接交出，不经中转。 */
   check = d3d12_present_check_route(true, true, 1, blt_surface(true, 87, 1),
                                     none);
   CHECK(check.hr == S_OK && !check.staging &&
         check.src_allocation == 0x40000741);

   /* 线性独占分配、AFBC、分块、放置于偏移 0x10000：判定的输入只有描述（布局与
    * 放置不改变结论），一律经中转资源，交出时源分配为 0、由入口换成中转的。 */
   check = d3d12_present_check_route(true, true, 1, blt_surface(false, 88, 1),
                                     none);
   CHECK(check.hr == S_OK && check.staging && !check.resolve &&
         check.staging_format == 87 && check.src_allocation == 0 &&
         check.src_mip == 0 && check.src_layer == 0);

   /* 多重采样：经中转，按解析。 */
   check = d3d12_present_check_route(true, true, 1, blt_surface(false, 87, 4),
                                     none);
   CHECK(check.hr == S_OK && check.staging && check.resolve);

   /* 子资源：3 级 mip × 2 层的第 4 个是 mip 1、层 1；第 6 个越界。 */
   src = blt_surface(false, 28, 1);
   src.mip_levels = 3;
   src.array_size = 2;
   src.subresource = 4;
   check = d3d12_present_check_route(true, true, 1, src, none);
   CHECK(check.hr == S_OK && check.staging && check.src_mip == 1 &&
         check.src_layer == 1 && check.staging_format == 28);
   src.subresource = 6;
   check = d3d12_present_check_route(true, true, 1, src, none);
   CHECK(check.hr == E_INVALIDARG &&
         check.reason == D3D12_PRESENT_REJECT_BLT_SOURCE_SUBRESOURCE &&
         !check.staging);

   /* 缓冲与无类型格式拒绝。 */
   src = blt_surface(false, 87, 1);
   src.resource_type = D3D12DDI_RT_BUFFER;
   check = d3d12_present_check_route(true, true, 1, src, none);
   CHECK(check.reason == D3D12_PRESENT_REJECT_BLT_SOURCE_TYPE &&
         check.hr == E_INVALIDARG);
   check = d3d12_present_check_route(true, true, 1, blt_surface(false, 90, 1),
                                     none);
   CHECK(check.reason == D3D12_PRESENT_REJECT_BLT_SOURCE_FORMAT);

   /* 翻页 × 非可显示：照旧拒绝，原因不变。 */
   check = d3d12_present_check_route(false, true, 1, blt_surface(false, 87, 1),
                                     none);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_NOT_DISPLAYABLE &&
         check.hr == E_INVALIDARG && !check.staging);
   check = d3d12_present_check(true, 1, blt_surface(false, 87, 1), none);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_NOT_DISPLAYABLE);

   /* Blt 的前几条与翻页相同：面为空、没有建出。 */
   src = blt_surface(false, 87, 1);
   src.created = false;
   check = d3d12_present_check_route(true, true, 1, src, none);
   CHECK(check.reason == D3D12_PRESENT_REJECT_SURFACE_NOT_CREATED);
   check = d3d12_present_check_route(true, false, 1, src, none);
   CHECK(check.reason == D3D12_PRESENT_REJECT_NULL_SURFACES);

   /* 中转资源计划：64×64 B8G8R8A8 行距 256、大小 16384；私有标志 0、MiscFlags 0、
    * 线性修饰符、BindFlags 0x88（着色器资源与 PRESENT）；堆按 64 KiB 取整、只放
    * 非渲染目标纹理、CPU 不可见。1920×1080 行距 7680（开发板实测应用缓冲同值）。 */
   sp = d3d12_present_staging_plan(87, 64, 64);
   CHECK(sp.plan.displayable && sp.plan.pitch == 256 && sp.plan.size == 16384);
   CHECK(sp.plan.priv_flags == 0 && !sp.plan.allocation_primary);
   CHECK(sp.plan.surface.MiscFlags == 0 &&
         sp.plan.surface.Modifier == RKG_SURF_MOD_LINEAR &&
         sp.plan.surface.BindFlags == 0x88 && sp.plan.surface.Format == 87 &&
         sp.plan.surface.Width == 64 && sp.plan.surface.Height == 64);
   CHECK(sp.heap_desc.ByteSize == 65536 && sp.heap_desc.Alignment == 65536 &&
         (unsigned)sp.heap_desc.Flags == 0x2 &&
         sp.heap_desc.CPUPageProperty ==
            D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   CHECK(sp.resource_desc.ResourceType == D3D12DDI_RT_TEXTURE2D &&
         sp.resource_desc.MipLevels == 1 &&
         sp.resource_desc.SampleDesc.Count == 1);
   sp = d3d12_present_staging_plan(87, 1920, 1080);
   CHECK(sp.plan.displayable && sp.plan.pitch == 7680 &&
         sp.plan.size == 7680ull * 1080ull);
   sp = d3d12_present_staging_plan(24, 256, 256);
   CHECK(sp.plan.displayable && sp.plan.pitch == 1024);
   sp = d3d12_present_staging_plan(88, 64, 64);
   CHECK(!sp.plan.displayable);
   sp = d3d12_present_staging_plan(87, 16385, 64);
   CHECK(!sp.plan.displayable);

   CHECK(d3d12_present_staging_reusable(87, 64, 64, 87, 64, 64));
   CHECK(!d3d12_present_staging_reusable(87, 64, 64, 87, 48, 64));
   CHECK(!d3d12_present_staging_reusable(87, 64, 64, 28, 64, 64));
   CHECK(d3d12_present_staging_releasable(S_OK));
   CHECK(d3d12_present_staging_releasable(DXGI_ERROR_DEVICE_REMOVED));
   CHECK(!d3d12_present_staging_releasable(S_FALSE));
   CHECK(!d3d12_present_staging_releasable(E_FAIL));
}

/* ---- 13. Blt 呈现经入口 ----------------------------------------------------- */

/* 开发板原文的 Blt 呈现参数：Flags=0x1、VidPnSourceID=0xFFFFFFFF、间隔 0。 */
static void
blt_args(D3D12DDIARG_PRESENT_0001 *args, struct d3d12_resource *src)
{
   present_args(args, src, NULL);
   args->Flags.Value = 0x1;
   args->VidPnSourceID = D3DDDI_ID_UNINITIALIZED;
   args->FlipInterval = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE;
}

/* 最近一条拷贝记录的源与目的图像；没有时回假。 */
static bool
last_copy(void **out_src, void **out_dst)
{
   int i;

   for (i = d3d12_fake_backend_draw_call_count() - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && strcmp(rec->name, "draw:copy_image") == 0) {
         *out_src = rec->copy_src_image;
         *out_dst = rec->copy_dst_image;
         return true;
      }
   }
   return false;
}

/* 步骤记录里最后一条名为 name 的下标；没有时回 -1。 */
static int
last_step(const char *name)
{
   int i;

   for (i = d3d12_fake_backend_step_count() - 1; i >= 0; i--) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0)
         return i;
   }
   return -1;
}

/* 最近一条屏障记录；没有时回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
last_barrier(void)
{
   int i;

   for (i = d3d12_fake_backend_cmd_call_count() - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && strcmp(rec->name, "cmd:barrier") == 0)
         return rec;
   }
   return NULL;
}

/* 最近一条名为 name 的命令项记录；没有时回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
last_cmd_call(const char *name)
{
   int i;

   for (i = d3d12_fake_backend_cmd_call_count() - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         return rec;
   }
   return NULL;
}

/* 呈现次序一项（cmd:present_order，ISS-D12-LAYR-ON12-T525）录在拷贝前屏障与拷贝
 * （或解析）之前，交的是同一张命令缓冲。 */
static bool
order_before_barrier(const char *copy_step)
{
   const struct d3d12_fake_backend_cmd_call *order =
      last_cmd_call("cmd:present_order");
   const struct d3d12_fake_backend_cmd_call *barrier = last_barrier();
   int o = last_step("cmd:present_order");
   int b = last_step("cmd:barrier");
   int c = last_step(copy_step);

   return order != NULL && barrier != NULL && o >= 0 && b > o && c > b &&
          order->cmdbuf == barrier->cmdbuf;
}

/* 拷贝之前的那道全屏障：源 ALL_COMMANDS 与 MEMORY_WRITE，目的 ALL_COMMANDS 与
 * MEMORY_READ|MEMORY_WRITE，录在拷贝（或解析）之前。 */
static bool
barrier_before(const char *copy_step)
{
   const struct d3d12_fake_backend_cmd_call *rec = last_barrier();
   int barrier = last_step("cmd:barrier");
   int copy = last_step(copy_step);

   return rec != NULL && barrier >= 0 && copy > barrier &&
          rec->src_stages == D3D12_CMD_STAGE_ALL_COMMANDS &&
          rec->src_access == D3D12_CMD_ACCESS_MEMORY_WRITE &&
          rec->dst_stages == D3D12_CMD_STAGE_ALL_COMMANDS &&
          rec->dst_access ==
             (D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE);
}

/* 关闭列表并交给队列执行一次，回交之后队列的最后一个提交点。 */
static uint64_t
submit_list(D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HCOMMANDQUEUE hQueue)
{
   close_list(hList);
   CHECK(d3d12_cmd_list_state((const struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   queue_table.pfnExecuteCommandLists(hQueue, 1, &hList);
   return d3d12_queue_last_point((const struct d3d12_queue *)hQueue.pDrvPrivate);
}

static void
case_blt_present(void)
{
   struct d3d12_resource *big = (struct d3d12_resource *)resource_blt_mem;
   struct d3d12_resource *small = (struct d3d12_resource *)resource_blt_small_mem;
   struct d3d12_resource *msaa = (struct d3d12_resource *)resource_blt_msaa_mem;
   struct d3d12_resource *disp = (struct d3d12_resource *)resource_src_mem;
   D3DKMT_HANDLE alloc_a =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_a);
   struct d3d12_present_staging_counts c0, c;
   D3D12DDIARG_PRESENT_0001 args;
   D3D12DDI_PRESENT_0051 present;
   D3D12DDI_PRESENT_CONTEXTS_0051 contexts;
   D3D12DDI_PRESENT_HWQUEUES_0051 hwqueues;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HCOMMANDQUEUE hQueue = make_queue();
   D3D12DDI_HCOMMANDQUEUE hBltQueue;
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 qargs;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;
   const struct d3d12_queue *bq = (const struct d3d12_queue *)queue_blt_mem;
   D3DKMT_HANDLE first_staging, small_staging = 0;
   void *copy_src = NULL, *copy_dst = NULL;
   uint64_t point;
   char expect[96];
   unsigned i;
   int calls;

   d3d12_fake_backend_reset();
   d3d12_present_reset_log_for_test();
   fill_blt_resource(resource_blt_mem, (struct d3d12_heap *)heap_mem_a, 64, 64,
                     88, 1);
   fill_blt_resource(resource_blt_small_mem, (struct d3d12_heap *)heap_mem_a,
                     48, 32, 88, 1);
   fill_blt_resource(resource_blt_msaa_mem, (struct d3d12_heap *)heap_mem_a,
                     64, 64, 87, 4);

   /* 一条新队列：登记按队列记，第一次 Blt 呈现在它上面登记。 */
   memset(queue_blt_mem, 0, sizeof(queue_blt_mem));
   memset(&hBltQueue, 0, sizeof(hBltQueue));
   hBltQueue.pDrvPrivate = queue_blt_mem;
   memset(&qargs, 0, sizeof(qargs));
   qargs.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = (void *)(UINT_PTR)0x9a9b9c9e;
   CHECK(core_table.pfnCreateCommandQueue(make_device(), &qargs, hBltQueue,
                                          hRTQueue) == S_OK);

   d3d12_present_staging_counts_for_test(bq, &c0);

   /* 登记失败：仍然交出（可显示的源直接交出它的分配），不报命令列表错误，原因
    * 只写一次；第二帧再试，原因不重写。报错误会让运行时移除设备（开发板实测首次
    * Present 回 0x80004005、之后 0x88760827），内核对没有登记的上下文回
    * STATUS_NOT_SUPPORTED，只丢这一帧。 */
   d3d12_fake_backend_fail_present_blt_register(E_FAIL, 0xC00000BBu);
   blt_args(&args, disp);
   hList = recording_list();
   poison_outputs(&present, &contexts, &hwqueues);
   sink_reset();
   d3d12_fake_rt_reset_records(&rt);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == alloc_a);
   CHECK(present.AddedGpuWork == FALSE);
   CHECK(sink_count("the copy program is not registered with the context") ==
         1);
   CHECK(sink_contains("status 0xc00000bb"));
   CHECK(sink_contains("the device is kept"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 0);
   CHECK(d3d12_cmd_list_state((const struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   sink_clear();
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == alloc_a);
   CHECK(sink_count("the copy program is not registered with the context") ==
         0);
   CHECK(d3d12_fake_backend_present_blt_register_calls() == 2);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 0);
   destroy_list();
   d3d12_fake_backend_fail_present_blt_register(S_OK, 0);

   /* 第一帧：登记一次，先录一道全屏障再把源拷进中转资源，交出中转资源的分配，
    * AddedGpuWork 为真。上面的用例清过假运行时的记录（分配句柄随之从头给），这里
    * 把下一个分配句柄拨开，中转资源的分配因此与源所在堆的分配可分。 */
   rt.next_allocation = 0x50000000u;
   blt_args(&args, big);
   hList = recording_list();
   poison_outputs(&present, &contexts, &hwqueues);
   sink_reset();
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(d3d12_fake_backend_present_blt_register_calls() == 3);
   CHECK(c.created == c0.created + 1 && c.retired == 0 && c.in_use == 1);
   first_staging = present.BroadcastSrcAllocation[0];
   CHECK(first_staging == 0x50000000u && first_staging != alloc_a);
   CHECK(present.AddedGpuWork == TRUE);
   CHECK(present.BackBufferMultiplicity == 1);
   CHECK(contexts.hContext == D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT);
   CHECK(last_copy(&copy_src, &copy_dst));
   CHECK(copy_src == big->texture.image && copy_dst != NULL &&
         copy_dst != copy_src);
   CHECK(barrier_before("draw:copy_image"));
   CHECK(sink_contains("blt staging"));
   CHECK(sink_contains("AddedGpuWork=1"));
   CHECK(sink_contains("Flags=0x1"));
   CHECK(!sink_contains("is not a displayable resource"));

   /* 第二帧同尺寸：复用，不再建，也不再登记；屏障照样录在拷贝之前。 */
   d3d12_fake_backend_clear_steps();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.created == c0.created + 1);
   CHECK(present.BroadcastSrcAllocation[0] == first_staging);
   CHECK(d3d12_fake_backend_present_blt_register_calls() == 3);
   CHECK(barrier_before("draw:copy_image"));

   /* 呈现次序一项（ISS-D12-LAYR-ON12-T525）：Blt 分支一进来就调一次，排在拷贝前
    * 屏障与拷贝之前，交的是这张列表的命令缓冲；源可显示、不经中转的一路也调
    * （子队列 0 要等之前的渲染写完源）。 */
   d3d12_fake_backend_clear_steps();
   calls = d3d12_fake_backend_present_order_calls();
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(d3d12_fake_backend_present_order_calls() == calls + 1);
   CHECK(order_before_barrier("draw:copy_image"));
   d3d12_fake_backend_clear_steps();
   blt_args(&args, disp);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == alloc_a &&
         present.AddedGpuWork == FALSE);
   CHECK(d3d12_fake_backend_present_order_calls() == calls + 2);
   CHECK(last_step("cmd:present_order") >= 0 && last_step("cmd:barrier") < 0 &&
         last_step("draw:copy_image") < 0);

   /* 回到经中转的一路：每次 Blt 呈现都调，没有开关可以跳过（同一张命令缓冲上重复
    * 调由后端只认第一次）。 */
   d3d12_fake_backend_clear_steps();
   blt_args(&args, big);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == first_staging &&
         present.AddedGpuWork == TRUE);
   CHECK(d3d12_fake_backend_present_order_calls() == calls + 3);
   CHECK(order_before_barrier("draw:copy_image"));

   /* 呈现次序一项失败：只写一行原因、不报运行时，这一帧照样交出（拷贝照录）。 */
   d3d12_fake_backend_fail_cmd_present_order(E_FAIL);
   calls = d3d12_fake_rt_cmdlist_count(&rt);
   sink_clear();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == first_staging &&
         present.AddedGpuWork == TRUE);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == calls);
   CHECK(sink_count("to three command streams failed") == 1);
   CHECK(d3d12_cmd_list_state((const struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   d3d12_fake_backend_fail_cmd_present_order(S_OK);

   /* 两条交换链（64×64 与 48×32）在同一条队列上交替：各建一次，之后都复用，
    * 不换下、不释放，建立行只写两次。 */
   sink_clear();
   for (i = 0; i < 4; i++) {
      blt_args(&args, (i & 1) ? big : small);
      poison_outputs(&present, &contexts, &hwqueues);
      call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
      CHECK(present.BroadcastSrcAllocation[0] != 0);
      if (i == 0)
         small_staging = present.BroadcastSrcAllocation[0];
      if (i & 1)
         CHECK(present.BroadcastSrcAllocation[0] == first_staging);
      else
         CHECK(present.BroadcastSrcAllocation[0] == small_staging);
   }
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.created == c0.created + 2 && c.retired == 0 && c.in_use == 2 &&
         c.destroyed == c0.destroyed);
   CHECK(sink_count("created: format") == 1);
   CHECK(!sink_contains("retired"));

   /* 中转资源建不成（图像建立回 E_OUTOFMEMORY）：三个出参保持零值，不报命令列表
    * 错误，写一次原因；表里已有的两份不变，下一帧换回已有尺寸时仍然复用。 */
   d3d12_fake_rt_reset_records(&rt);
   rt.next_allocation = 0x58000000u;
   d3d12_fake_backend_fail_image_create(E_OUTOFMEMORY);
   fill_blt_resource(resource_blt_msaa_mem, (struct d3d12_heap *)heap_mem_a,
                     96, 96, 87, 1);
   blt_args(&args, msaa);
   poison_outputs(&present, &contexts, &hwqueues);
   sink_clear();
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(outputs_zero(&present, &contexts, &hwqueues));
   CHECK(sink_count("no staging for source") == 1);
   CHECK(sink_contains("HRESULT 0x8007000e"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 0);
   CHECK(d3d12_cmd_list_state((const struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   d3d12_fake_backend_fail_image_create(S_OK);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.created == c0.created + 2 && c.in_use == 2);
   blt_args(&args, big);
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == first_staging);

   /* 屏障录制失败：命令缓冲已录坏，报命令列表错误，三个出参保持零值。 */
   d3d12_fake_backend_fail_cmd_barrier(E_OUTOFMEMORY);
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(outputs_zero(&present, &contexts, &hwqueues));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, 0) != NULL &&
         d3d12_fake_rt_cmdlist(&rt, 0)->hr == E_OUTOFMEMORY);
   d3d12_fake_backend_fail_cmd_barrier(S_OK);
   destroy_list();

   /* 交一张列表，队列的最后一个提交点为 point。之后把表填满（再两种尺寸），第五种
    * 尺寸换下最久没用的那份（48×32），换下时记的是 point + 1：被换下那份最后
    * 一次交给内核的呈现排在已交的 point 之后。 */
   blt_args(&args, big);
   hList = recording_list();
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   point = submit_list(hList, hBltQueue);
   CHECK(point != 0);
   destroy_list();
   hList = recording_list();
   for (i = 0; i < 2; i++) {
      fill_blt_resource(resource_blt_msaa_mem, (struct d3d12_heap *)heap_mem_a,
                        16 + 16 * i, 16, 87, 1);
      blt_args(&args, msaa);
      call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
      CHECK(present.BroadcastSrcAllocation[0] != 0);
   }
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.in_use == D3D12_PRESENT_STAGING_SLOTS && c.retired == 0);
   d3d12_fake_backend_set_completed_point(point);
   fill_blt_resource(resource_blt_msaa_mem, (struct d3d12_heap *)heap_mem_a,
                     64, 16, 87, 1);
   sink_clear();
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.in_use == D3D12_PRESENT_STAGING_SLOTS && c.retired == 1 &&
         c.destroyed == c0.destroyed);
   snprintf(expect, sizeof(expect), "released after point %llu",
            (unsigned long long)(point + 1));
   CHECK(sink_contains(expect));
   CHECK(sink_contains("format 87, 48x32 (least recently used of 4)"));

   /* 已完成点为 point（换下记的点之前）：不释放；查了一次。 */
   calls = d3d12_fake_backend_queue_point_done_calls();
   blt_args(&args, big);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == calls + 1);
   CHECK(c.retired == 1 && c.destroyed == c0.destroyed);

   /* 读完成点失败（E_FAIL）：留着，写一次原因。 */
   d3d12_fake_backend_set_queue_point_done_hr(E_FAIL);
   sink_clear();
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.retired == 1 && c.destroyed == c0.destroyed);
   CHECK(sink_count("reading completion point") == 1);

   /* 完成点查询回设备已移除：GPU 不再读，释放。 */
   d3d12_fake_backend_set_queue_point_done_hr(DXGI_ERROR_DEVICE_REMOVED);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.retired == 0 && c.destroyed == c0.destroyed + 1);
   d3d12_fake_backend_set_queue_point_done_hr(S_OK);

   /* 再换下一份，已完成点到 point + 1 之后的下一帧释放。 */
   fill_blt_resource(resource_blt_msaa_mem, (struct d3d12_heap *)heap_mem_a,
                     8, 8, 87, 1);
   blt_args(&args, msaa);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.retired == 1);
   d3d12_fake_backend_set_completed_point(point + 1);
   blt_args(&args, big);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   d3d12_present_staging_counts_for_test(bq, &c);
   CHECK(c.retired == 0 && c.destroyed == c0.destroyed + 2);
   CHECK(c.created == c0.created + 6);

   /* 多重采样的源：按解析拷，屏障在解析之前，写一次原因。 */
   fill_blt_resource(resource_blt_msaa_mem, (struct d3d12_heap *)heap_mem_a,
                     64, 64, 87, 4);
   blt_args(&args, msaa);
   sink_clear();
   d3d12_fake_backend_clear_steps();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.AddedGpuWork == TRUE && present.BroadcastSrcAllocation[0] != 0);
   CHECK(sink_contains("it is resolved into the staging"));
   CHECK(barrier_before("draw:resolve_image"));
   CHECK(order_before_barrier("draw:resolve_image"));

   /* MipLevels 为 0（完整链）：64×64 解析成 7 级，子资源 0 收下。 */
   fill_blt_resource(resource_blt_small_mem, (struct d3d12_heap *)heap_mem_a,
                     64, 64, 87, 1);
   small->desc.MipLevels = 0;
   blt_args(&args, small);
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.AddedGpuWork == TRUE && present.BroadcastSrcAllocation[0] != 0);
   present_surfaces[0].SubResourceIndex = 6;
   d3d12_fake_backend_clear_steps();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.AddedGpuWork == TRUE && present.BroadcastSrcAllocation[0] != 0);

   /* 可显示的源：直接交出所在堆的分配，不录拷贝。 */
   blt_args(&args, disp);
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(present.BroadcastSrcAllocation[0] == alloc_a);
   CHECK(present.AddedGpuWork == FALSE);

   /* 关闭这张列表：关闭时的全屏障在最后（子队列 0 据此等拷贝写完，内核的 Blt 排
    * 在它之后）。 */
   close_list(hList);
   CHECK(last_step("cmd:barrier") > last_step("draw:copy_image"));
   CHECK(last_barrier() != NULL &&
         last_barrier()->src_stages == D3D12_CMD_STAGE_ALL_COMMANDS &&
         (last_barrier()->dst_stages & D3D12_CMD_STAGE_ALL_COMMANDS) != 0);
   destroy_list();

   /* 无类型格式的源：拒绝并写出对象、字段与取值。 */
   fill_blt_resource(resource_blt_small_mem, (struct d3d12_heap *)heap_mem_a,
                     48, 32, 90, 1);
   blt_args(&args, small);
   hList = recording_list();
   poison_outputs(&present, &contexts, &hwqueues);
   sink_reset();
   call_present(hList, hBltQueue, &args, &present, &contexts, &hwqueues);
   CHECK(outputs_zero(&present, &contexts, &hwqueues));
   CHECK(sink_contains("the blt source format cannot be copied"));
   CHECK(sink_contains("Format=90"));
   destroy_list();

   /* 翻页 × 非可显示：原因行不变（Flags=0）。 */
   hList = recording_list();
   present_args(&args, big, NULL);
   sink_reset();
   poison_outputs(&present, &contexts, &hwqueues);
   call_present(hList, hQueue, &args, &present, &contexts, &hwqueues);
   CHECK(outputs_zero(&present, &contexts, &hwqueues));
   CHECK(sink_contains("is not a displayable resource"));
   destroy_list();

   /* 拆队列等最后一个提交点超时：GPU 可能还在读，中转资源留下不放，写一行原因。
    * 本用例是最后一个用 Blt 队列的用例：留下的几份不再回收。 */
   d3d12_present_staging_counts_for_test(bq, &c0);
   CHECK(c0.in_use == D3D12_PRESENT_STAGING_SLOTS);
   d3d12_fake_backend_set_queue_destroy_hr(DXGI_ERROR_WAIT_TIMEOUT);
   sink_clear();
   core_table.pfnDestroyCommandQueue(make_device(), hBltQueue);
   d3d12_fake_backend_set_queue_destroy_hr(S_OK);
   memset(&c, 0, sizeof(c));
   d3d12_present_staging_counts_for_test(NULL, &c);
   CHECK(c.destroyed == c0.destroyed && c.created == c0.created);
   CHECK(sink_contains("they are not released"));
   /* 超时把设备置成了已移除：清掉，main 里随后的拆除按正常设备走。 */
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_backend_reset();
}

int
main(void)
{
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_tables();

   CHECK(d3d12_heap_private_size() <= 64 * sizeof(uint64_t));
   CHECK(d3d12_resource_private_size() <= RESOURCE_MEM_U64 * sizeof(uint64_t));
   CHECK(d3d12_cmd_list_private_size() <= LIST_MEM_U64 * sizeof(uint64_t));

   /* 两只普通堆：分配句柄由假运行时按开发板实测的 0x40000740 起逐只给。 */
   create_plain_heap(heap_mem_a, (void *)(UINT_PTR)0x40000741);
   create_plain_heap(heap_mem_b, (void *)(UINT_PTR)0x40000742);
   fill_resource(resource_src_mem, (struct d3d12_heap *)heap_mem_a, 1, 1);
   fill_resource(resource_dst_mem, (struct d3d12_heap *)heap_mem_b, 1, 1);
   fill_resource(resource_plain_mem, (struct d3d12_heap *)heap_mem_a, 0, 1);
   fill_resource(resource_noalloc_mem, NULL, 1, 1);
   fill_resource(resource_zero_mem, NULL, 0, 0);

   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_queue();

   case_table();
   case_check_table();
   case_outputs();
   case_nullable_outputs();
   case_hardware_queue();
   case_no_dst();
   case_stereo();
   case_rejects();
   case_queue_handles_failure();
   case_null_runtime_context();
   case_list_rejects();
   case_private_data_size();
   case_interval_and_tearing();
   case_dirty_rects();
   case_kernel_flip_caps();
   case_log_rhythm();
   case_verbose_switch();
   case_blt_rules();
   case_blt_present();

   destroy_queue();
   destroy_recorder();
   destroy_pool();
   destroy_heap(mem_handle(heap_mem_b));
   destroy_heap(mem_handle(heap_mem_a));
   destroy_device();

   d3d12_log_set_sink(NULL, NULL);
   if (fails != 0) {
      fprintf(stderr, "d3d12_present_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_present_test: ok\n");
   return 0;
}
