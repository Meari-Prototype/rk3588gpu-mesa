/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令列表对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_command_lists 装进设备核心表与命令列表表之后调用，
 * 与运行时走的是同一条路：pfnCalcPrivateCommandListSize、pfnCreateCommandList
 * 与 pfnDestroyCommandList（核心表 36～38），pfnCloseCommandList、
 * pfnResetCommandList、pfnSetPipelineState、pfnSetMarker 与
 * pfnSetProtectedResourceSession（命令列表表 0、1、29、49、55）、计算根参数九项
 * （命令列表表 30、31、33、35、37、39、41、43、50）
 * 与图形根参数七项（命令列表表 32、34、36、38、40、42、44）；三个动态状态入
 * 口（命令列表表 70～72）在按区填表里核对已装成本模块的实现。
 * 设备用假后端与假运行时建出；适配器用假运行时打开并经
 * pfnFillDDITable 记下 0 号命令列表表的句柄，建列表的选表回调走真适配器查询
 * （模块文档 rk3588gpu-win/docs/d3d12/commands/command-lists/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：三个核心表项与命令列表表二十五项（含派发、图形根参数七项与
 *      三个动态状态入口）非空或指向本模块的实现；大小返回对象字节数；参数为空
 *      时大小返回 0 并写一行原因。
 *   2. 建列表：建成行写类型、队列类型、标志、节点掩码与 id；经真适配器查询
 *      调 pfnSetCommandListDDITableCb（句柄是填表记下的那个）；适配器指针为
 *      空时不调回调并写一行原因。
 *   3. 建立的"未定/未指定"取值：Type 0、1、2、0xFFFFFFFF（前两者收下；Bundle
 *      列表另建分配器与录制器、复位之后核对处于录制态）；QueueFlags 0、1、
 *      2、4、3、8、0x10、0x20、0x40、0x16、0x30；CommandListFlags 0、1、2、3、
 *      4；NodeMask 0、1、2。每次核对返回值与原因行。视频位恰有一个时三类列表都
 *      建成（0x16 按视频类收下），视频位多于一个时拒绝。
 *   4. 生命周期：建、复位（取用命令缓冲、进入录制态）、录（设管线状态存下、
 *      设标记写一行后忽略）、关（先录一条全局屏障再结束命令缓冲、closed 置
 *      真）、再复位（旧命令缓冲留在池的"已用"链表）、销毁（不交还命令缓冲）。
 *   5. 第一次复位之前的录制入口：设管线状态、设标记与关闭都按转换表拒绝。
 *   6. 复位的失败：录制器没有建出、没有目标池、复位 CommandListFlags 有未知
 *      位、pArgs 为空，各写一行原因并经 pfnSetCommandListErrorCb 报
 *      E_INVALIDARG；录制中复位报 E_FAIL；状态不变。录制器与列表的
 *      QueueFlags 不同不再拒绝（case_capability_sets）。
 *   7. 取用失败注入：复位报后端的 HRESULT、状态不变、池的链表不变；池的建
 *      与拆次数相等。
 *   8. 出错态只报一次：录制中后端失败报一次后进入出错态，此后的设管线状态与
 *      设标记不再报；出错态复位被拒并报 E_FAIL；出错态关闭进入已关闭态、
 *      closed 保持假（提交整批拒绝），之后仍然复位并重新录制；后端缺失使关闭
 *      的屏障与结束都失败时只报一次。
 *      清除谓词（pfnSetPredication 的资源句柄为空）不写行、不上报；设谓词的
 *      资源不是建出的缓冲时写一行原因、不上报（设与清的完整路径在
 *      tests/d3d12_cmd_predicate_test.c）。
 *   9. 提交：经 d3d12_queue_execute_command_lists 交出的命令缓冲指针与取用时
 *      后端交回的相同；未关闭与出错的列表被整批拒绝（pfnSetErrorCb 收到
 *      E_INVALIDARG）。
 *  10. 两个线程各用自己的池与列表录 200 次：每次建拆录关全成功，后端调用
 *      次数按每遍 5 次配对。
 *  11. 计算根参数九项：经命令列表表逐项调一次，参数照原样到达对象内嵌的两份
 *      状态（堆指针与代数、根签名、推常量字、表句柄、脏标记）；九项不产生
 *      后端命令调用；ClearRootArguments 清值不清根签名与堆；成功复位后两份
 *      状态归零并已作废；复位失败（录制器没有目标池）时状态保持原样；已建、
 *      已关闭与没有建出的列表被拒。
 *  12. 图形根参数七项：经命令列表表逐项调一次，参数照原样到达图形绑定点的
 *      根参数状态（与计算绑定点的互不相干），入口名进拒绝行首；七项不产生
 *      后端命令调用；ClearRootArguments 清两个绑定点的两份状态；成功复位后
 *      两份归零并已作废；复位失败时两份保持原样。
 *  13. 池先于列表销毁：已关闭的列表销毁时不读池对象，录制器复位写"没有目标
 *      池"；正在录制的列表丢掉命令缓冲、进入出错态且不上报，关闭不调后端。
 *  14. 拒绝行按入口各写第一次：已关闭的列表上七个入口（经四个解析函数）以同一
 *      原因被拒，各写一行；同一入口再被拒只计数；没有建出的列表同样按入口
 *      各写一行。
 *  15. 受保护资源会话：未在录制态按公共入口拒绝；空句柄连调两次不写日志、不改
 *      状态，随后无错关闭；非空句柄写带句柄值的原因、报一次 E_NOTIMPL 并进入
 *      出错态，再调一次不写日志、不再上报。
 *  16. ETW 标记的列表（模块文档 integration/etw-markers/）：0x0 与 0x2 的
 *      CommandListFlags 与改动前相同；0x1 建列表时建查询池（1024 个下标）、
 *      内嵌堆（hResource 为空、私有标志含 0x40 不含 0x01、65536 字节）与缓冲
 *      （偏移 0、8208 字节）并驻留一次；复位写开始时间戳、不重建；三次
 *      pfnSetMarker 写下标 2、3、4；关闭写下标 1、复制 first 0 count 5 offset
 *      16 stride 8 并录一条传输屏障，随后照旧录全局屏障；复位清计数；销毁按
 *      驱逐、拆缓冲、拆堆、拆查询池的次序；0x3 与 0x1 相同；标记数据经
 *      d3d12_cmd_list_marker_view 交出。
 *  17. 建历史缓冲失败（0xC0000001 与 E_OUTOFMEMORY 两种返回码）：已建的查询池
 *      被拆、设备写一次不可用行；1000 ms 内建的第二张列表不再调 pfnAllocateCb，
 *      拨钟之后会调。
 *  18. 判定为关（RK_D3D12_MARKERS=0）：0x1 的列表不建资源、写一行原因，
 *      pfnSetMarker 只写那一行后忽略。
 *  19. 丢弃原因行按列表各写一次：两张 0x1 列表各记 1023 个标记，各写一行"已满"，
 *      第二张再多记一次不再写；两张列表各写一行"高位不同"，同一张重复只计数。
 *  20. 状态层的钩子表（d3d12_cmd_list_state.h）：Bundle 列表的后端失败让命令包
 *      跟着进入出错态（bundle_fail）；直接列表录制中池先销毁，开着的渲染通道与
 *      显式通道都回到关（pass_reset、rpass_reset），列表进入出错态。
 */
// 文档：D12-CMD-LIST

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_dispatch.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_root.h"
#include "d3d12_cmd_rpass.h"
#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_marker.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_root_signature.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_adapter_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdlisttest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 设备、适配器与表 ------------------------------------------------------ */

/* 假运行时、设备对象与三张表。适配器经 d3d12_fake_rt_open 真打开：建列表的
 * 选表回调要经适配器对象取填表时记下的句柄（d3d12_queue_test 等用例把适配器
 * 指针设成哨兵即可，本用例不行——设备会解引用它）。 */
static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_fill_target;
static D3D12DDIARG_OPENADAPTER open_args;

/* pfnSetPipelineState 用例里的管线状态句柄哨兵（本文件只存指针，存下即可）。 */
#define TEST_PSO_HANDLE ((void *)0x5005B0CAu)

/* 填表时交给 pfnFillDDITable 的运行时表句柄哨兵；选表回调收到的应是它。 */
#define TEST_TABLE_HANDLE ((void *)0xA11CE5u)

/* 运行时给的池、录制器、列表与队列私有内存。对象大小由 private_size 回答，
 * 这里给足并核对够用：列表对象内嵌根参数的两份状态（d3d12_cmd_root.h），
 * 列表的私有内存按 320 个 uint64_t 给足。 */
#define LIST_MEM_U64 320
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[LIST_MEM_U64];
static uint64_t list_mem2[LIST_MEM_U64];
static uint64_t queue_mem[64];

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
   hrt_table.handle = TEST_TABLE_HANDLE;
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
   d3d12_ddi_area_command_lists(&table_list);
   d3d12_ddi_area_queues(&table_list);
}

/* ---- 建拆池、录制器与列表的辅助 -------------------------------------------- */

static HRESULT
create_pool_at(uint64_t *mem)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   return core_table.pfnCreateCommandPool(hDevice, &args, hPool);
}

static void
destroy_pool(uint64_t *mem)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   core_table.pfnDestroyCommandPool(hDevice, hPool);
}

static HRESULT
create_recorder_at(uint64_t *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.QueueFlags = queue_flags;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   return core_table.pfnCreateCommandRecorder(hDevice, &args, hRecorder);
}

static void
destroy_recorder(uint64_t *mem)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   core_table.pfnDestroyCommandRecorder(hDevice, hRecorder);
}

static void
set_recorder_target(uint64_t *recorder, uint64_t *pool)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder;
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool;
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(hDevice, hRecorder,
                                                       hPool);
}

/* type 与 queue_flags 是建立参数，list_flags 与 node_mask 覆盖"未定/未指定"
 * 的取值；hrt 借放 rt 自己（回调经它取回记录）。 */
static HRESULT
create_list_at(uint64_t *mem, D3D12DDI_COMMAND_LIST_TYPE type,
               D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
               D3D12DDI_COMMAND_LIST_FLAGS list_flags, UINT node_mask,
               UINT64 id, void *hrt)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.Type = type;
   args.QueueFlags = queue_flags;
   args.CommandListFlags = list_flags;
   args.NodeMask = node_mask;
   args.ID = id;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = hrt;
   return core_table.pfnCreateCommandList(hDevice, &args, hList, hRTList);
}

static HRESULT
create_list(uint64_t *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   return create_list_at(mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT, queue_flags,
                         0, 0, 1, &rt);
}

static void
destroy_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   core_table.pfnDestroyCommandList(hDevice, hList);
}

/* 复位时带上 CommandListFlags（运行时在复位参数里再一次给出，决定这一次录制
 * 记不记标记）。 */
static void
reset_list_flags(uint64_t *mem, uint64_t *recorder,
                 D3D12DDI_COMMAND_LIST_FLAGS flags)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder;
   args.CommandListFlags = flags;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResetCommandList(hList, &args);
}

static void
reset_list(uint64_t *mem, uint64_t *recorder)
{
   reset_list_flags(mem, recorder, (D3D12DDI_COMMAND_LIST_FLAGS)0);
}

static void
close_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnCloseCommandList(hList);
}

static void
set_pipeline_state(uint64_t *mem, void *pso)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HPIPELINESTATE hPSO;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hPSO, 0, sizeof(hPSO));
   hPSO.pDrvPrivate = pso;
   cl_table.pfnSetPipelineState(hList, hPSO);
}

static void
set_marker(uint64_t *mem, UINT64 marker)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetMarker(hList, marker);
}

static HRESULT
create_queue(uint64_t *mem, D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;
   D3D12DDI_HSCHEDULINGGROUP_0050 group;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.QueueFlags = flags;
   memset(&group, 0, sizeof(group));
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = (void *)0x71754555;
   return core_table.pfnCreateCommandQueue(hDevice, &args, hQueue, hRTQueue);
}

static void
destroy_queue(uint64_t *mem)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   core_table.pfnDestroyCommandQueue(hDevice, hQueue);
}

static void
submit_lists(uint64_t *queue, uint64_t *lists, UINT count)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HCOMMANDLIST handle[8];
   UINT i;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue;
   for (i = 0; i < count && i < 8; i++) {
      memset(&handle[i], 0, sizeof(handle[i]));
      handle[i].pDrvPrivate = &lists[i * LIST_MEM_U64];
   }
   queue_table.pfnExecuteCommandLists(hQueue, count, handle);
}

/* 结构与对齐的假设：可提交对象是列表对象的首成员（提交入口按它读）。 */
struct d3d12_queue_submittable *
list_submittable(uint64_t *mem)
{
   return (struct d3d12_queue_submittable *)mem;
}

/* ---- 计算根参数九项的辅助 --------------------------------------------------- */

/* 六参数的交错根签名：0 根 CBV、1 四个根常量、2 根 SRV、3 描述符表、4 根
 * UAV、5 一个根常量。按三段重排的次序（根描述符按参数序在前，根常量随后，
 * 描述符表最后）推常量是：CBV 在 0、SRV 在 2、UAV 在 4、四个根常量在 6、
 * 一个根常量在 10、表在 11，合计 12 个双字；用例里逐项核这个布局。 */
#define ROOT_PARAM_COUNT 6u

static D3D12DDI_DESCRIPTOR_RANGE_0013 root_range[1];
static D3D12DDI_ROOT_PARAMETER_0013 root_params[ROOT_PARAM_COUNT];
static D3D12DDI_ROOT_SIGNATURE_0100 root_rs;
static D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 root_rs_args;
static unsigned char *root_rs_mem;

/* 两块着色器可见堆（SetDescriptorHeaps 用）：CBV/SRV/UAV 与采样器。 */
static unsigned char *root_heap_cbv;
static unsigned char *root_heap_samp;

static unsigned char *
create_root_rs(void)
{
   D3D12DDI_HROOTSIGNATURE h;
   SIZE_T bytes;
   unsigned char *mem;

   memset(root_range, 0, sizeof(root_range));
   root_range[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   root_range[0].NumDescriptors = 4;
   root_range[0].BaseShaderRegister = 0;
   root_range[0].RegisterSpace = 0;
   root_range[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;

   memset(root_params, 0, sizeof(root_params));
   root_params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   root_params[0].Descriptor.ShaderRegister = 0;
   root_params[0].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   root_params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   root_params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   root_params[1].Constants.ShaderRegister = 0;
   root_params[1].Constants.Num32BitValues = 4;
   root_params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   root_params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   root_params[2].Descriptor.ShaderRegister = 0;
   root_params[2].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   root_params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   root_params[3].ParameterType =
      D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   root_params[3].DescriptorTable.NumDescriptorRanges = 1;
   root_params[3].DescriptorTable.pDescriptorRanges = root_range;
   root_params[3].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   root_params[4].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   root_params[4].Descriptor.ShaderRegister = 0;
   root_params[4].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   root_params[4].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   root_params[5].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   root_params[5].Constants.ShaderRegister = 1;
   root_params[5].Constants.Num32BitValues = 1;
   root_params[5].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&root_rs, 0, sizeof(root_rs));
   root_rs.NumParameters = ROOT_PARAM_COUNT;
   root_rs.pRootParameters = root_params;
   root_rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&root_rs_args, 0, sizeof(root_rs_args));
   root_rs_args.Version = D3D12_RSIG_VERSION_1_2;
   root_rs_args.pRootSignature_1_2 = &root_rs;
   root_rs_args.NodeMask = 1;

   bytes = d3d12_root_signature_calc_private_size(make_device(), &root_rs_args);
   CHECK(bytes > 0);
   mem = (unsigned char *)calloc(1, bytes == 0 ? 1 : bytes);
   CHECK(mem != NULL);
   if (mem == NULL)
      return NULL;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   CHECK(d3d12_root_signature_create(make_device(), &root_rs_args, h) == S_OK);
   return mem;
}

static void
destroy_root_rs(unsigned char *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   if (mem == NULL)
      return;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_root_signature_destroy(make_device(), h);
   free(mem);
}

/* 一块着色器可见堆。堆的 GPU 内存经假后端映射，建堆期间打开可写映射（交回
 * 按导入字节数清零的可写内存），建成即关。 */
static unsigned char *
create_root_heap(unsigned type, unsigned count)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP h;
   SIZE_T bytes;
   unsigned char *mem;

   memset(&desc, 0, sizeof(desc));
   desc.Type = (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type;
   desc.NumDescriptors = count;
   desc.Flags = D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   desc.NodeMask = 1;

   d3d12_fake_backend_set_writable_mapping(1);
   bytes = d3d12_descriptor_heap_calc_private_size(make_device(), &desc);
   CHECK(bytes > 0);
   mem = (unsigned char *)calloc(1, bytes == 0 ? 1 : bytes);
   CHECK(mem != NULL);
   if (mem == NULL) {
      d3d12_fake_backend_set_writable_mapping(0);
      return NULL;
   }
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   CHECK(d3d12_descriptor_heap_create(make_device(), &desc, h) == S_OK);
   d3d12_fake_backend_set_writable_mapping(0);
   return mem;
}

static void
destroy_root_heap(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP h;

   if (mem == NULL)
      return;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_descriptor_heap_destroy(make_device(), h);
   free(mem);
}

/* 九项经命令列表表的封装：与运行时同一条路。 */
static void
set_heaps(uint64_t *mem, D3D12DDI_HDESCRIPTORHEAP *heaps, UINT count)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetDescriptorHeaps(hList, count, heaps);
}

static void
set_root_signature(uint64_t *mem, void *rsig)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HROOTSIGNATURE h;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rsig;
   cl_table.pfnSetComputeRootSignature(hList, h);
}

static void
set_root_table(uint64_t *mem, UINT index, uint64_t gpu)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE base;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&base, 0, sizeof(base));
   base.ptr = gpu;
   cl_table.pfnSetComputeRootDescriptorTable(hList, index, base);
}

static void
set_root_constant(uint64_t *mem, UINT index, UINT data, UINT offset)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetComputeRoot32BitConstant(hList, index, data, offset);
}

static void
set_root_constants(uint64_t *mem, UINT index, UINT count, const void *src,
                   UINT offset)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetComputeRoot32BitConstants(hList, index, count, src, offset);
}

static void
set_root_cbv(uint64_t *mem, UINT index, uint64_t address)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetComputeRootConstantBufferView(hList, index, address);
}

static void
set_root_srv(uint64_t *mem, UINT index, uint64_t address)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetComputeRootShaderResourceView(hList, index, address);
}

static void
set_root_uav(uint64_t *mem, UINT index, uint64_t address)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetComputeRootUnorderedAccessView(hList, index, address);
}

static void
clear_root_arguments(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnClearRootArguments(hList);
}

/* ---- 图形根参数七项的辅助 --------------------------------------------------- */

static void
set_gfx_root_signature(uint64_t *mem, void *rsig)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HROOTSIGNATURE h;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = rsig;
   cl_table.pfnSetGraphicsRootSignature(hList, h);
}

static void
set_gfx_root_table(uint64_t *mem, UINT index, uint64_t gpu)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE base;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&base, 0, sizeof(base));
   base.ptr = gpu;
   cl_table.pfnSetGraphicsRootDescriptorTable(hList, index, base);
}

static void
set_gfx_root_constant(uint64_t *mem, UINT index, UINT data, UINT offset)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetGraphicsRoot32BitConstant(hList, index, data, offset);
}

static void
set_gfx_root_constants(uint64_t *mem, UINT index, UINT count, const void *src,
                       UINT offset)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetGraphicsRoot32BitConstants(hList, index, count, src, offset);
}

static void
set_gfx_root_cbv(uint64_t *mem, UINT index, uint64_t address)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetGraphicsRootConstantBufferView(hList, index, address);
}

static void
set_gfx_root_srv(uint64_t *mem, UINT index, uint64_t address)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetGraphicsRootShaderResourceView(hList, index, address);
}

static void
set_gfx_root_uav(uint64_t *mem, UINT index, uint64_t address)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetGraphicsRootUnorderedAccessView(hList, index, address);
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_and_size(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;

   CHECK(core_table.pfnCalcPrivateCommandListSize != NULL);
   CHECK(core_table.pfnCreateCommandList != NULL);
   CHECK(core_table.pfnDestroyCommandList != NULL);
   CHECK(cl_table.pfnCloseCommandList != NULL);
   CHECK(cl_table.pfnResetCommandList != NULL);
   CHECK(cl_table.pfnSetPipelineState != NULL);
   CHECK(cl_table.pfnSetMarker != NULL);
   CHECK(cl_table.pfnSetProtectedResourceSession ==
         d3d12_cmd_list_set_protected_resource_session);
   /* 三个动态状态入口（下标 70～72）由动态状态入口写进本区，不是桩。 */
   CHECK(cl_table.pfnOmSetFrontAndBackStencilRef ==
         d3d12_cmd_list_om_set_front_and_back_stencil_ref);
   CHECK(cl_table.pfnRSSetDepthBias == d3d12_cmd_list_rs_set_depth_bias);
   CHECK(cl_table.pfnIASetIndexBufferStripCutValue ==
         d3d12_cmd_list_ia_set_index_buffer_strip_cut_value);
   /* 清除谓词的入口（下标 23）：经区填的表与经 pfnFillDDITable 填的表里都是
    * 实现。 */
   CHECK(cl_table.pfnSetPredication == d3d12_cmd_list_set_predication);
   CHECK(cl_fill_target.pfnSetPredication == d3d12_cmd_list_set_predication);
   /* 缓冲拷贝三项（下标 11、13、51）由缓冲拷贝入口写进本区；未实现的项保持
    * 桩之外的原样（零表上未被区覆盖即为空）。 */
   CHECK(cl_table.pfnResourceCopy != NULL);
   CHECK(cl_table.pfnCopyBufferRegion != NULL);
   CHECK(cl_table.pfnAtomicCopyBufferRegion != NULL);
   /* 计算根参数九项（下标 30、31、33、35、37、39、41、43、50）由计算根参数
    * 入口写进本区。 */
   CHECK(cl_table.pfnSetDescriptorHeaps != NULL);
   CHECK(cl_table.pfnSetComputeRootSignature != NULL);
   CHECK(cl_table.pfnSetComputeRootDescriptorTable != NULL);
   CHECK(cl_table.pfnSetComputeRoot32BitConstant != NULL);
   CHECK(cl_table.pfnSetComputeRoot32BitConstants != NULL);
   CHECK(cl_table.pfnSetComputeRootConstantBufferView != NULL);
   CHECK(cl_table.pfnSetComputeRootShaderResourceView != NULL);
   CHECK(cl_table.pfnSetComputeRootUnorderedAccessView != NULL);
   CHECK(cl_table.pfnClearRootArguments != NULL);
   /* 图形的 SetGraphicsRoot* 七项（32、34、36、38、40、42、44）由图形根参数
    * 入口写进本区；SetDescriptorHeaps 与 ClearRootArguments 两项为两个绑定
    * 点共用，已随计算根参数接上；派发（下标 4）归派发入口，非空。 */
   CHECK(cl_table.pfnSetGraphicsRootSignature != NULL);
   CHECK(cl_table.pfnSetGraphicsRootDescriptorTable != NULL);
   CHECK(cl_table.pfnSetGraphicsRoot32BitConstant != NULL);
   CHECK(cl_table.pfnSetGraphicsRoot32BitConstants != NULL);
   CHECK(cl_table.pfnSetGraphicsRootConstantBufferView != NULL);
   CHECK(cl_table.pfnSetGraphicsRootShaderResourceView != NULL);
   CHECK(cl_table.pfnSetGraphicsRootUnorderedAccessView != NULL);
   CHECK(cl_table.pfnDispatch == d3d12_cmd_list_dispatch);

   CHECK(d3d12_cmd_list_private_size() <= sizeof(list_mem));
   CHECK(core_table.pfnCalcPrivateCommandListSize(hDevice, &args) ==
         d3d12_cmd_list_private_size());

   sink_reset();
   CHECK(core_table.pfnCalcPrivateCommandListSize(hDevice, NULL) == 0);
   CHECK(sink_contains("pArgs is NULL"));
}

static void
case_create_and_table_callback(void)
{
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   char want[160];

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);
   CHECK(d3d12_cmd_list_is_created((struct d3d12_cmd_list *)list_mem));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);

   /* 选表回调：句柄是适配器在填表时记下的 0 号表，运行时命令列表句柄按原值
    * 传回。 */
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 1);
   cb = d3d12_fake_rt_cmdlist(&rt, 0);
   CHECK(cb != NULL && cb->command_list == (void *)&rt);
   CHECK(cb != NULL && cb->table == TEST_TABLE_HANDLE);

   snprintf(want, sizeof(want),
            "pfnCreateCommandList: command list %p created: type 0, queue "
            "flags 0x2, flags 0x0, node mask 0x0, id 1",
            (void *)list_mem);
   CHECK(sink_contains(want));

   /* 可提交对象：首成员的魔数与初始字段。 */
   CHECK(list_submittable(list_mem)->magic == D3D12_QUEUE_SUBMITTABLE_MAGIC);
   CHECK(list_submittable(list_mem)->closed == false);
   CHECK(list_submittable(list_mem)->type == D3D12DDI_COMMAND_LIST_TYPE_DIRECT);
   CHECK(list_submittable(list_mem)->cmdbuf_count == 0);

   destroy_list(list_mem);
   CHECK(!d3d12_cmd_list_is_created((struct d3d12_cmd_list *)list_mem));
   CHECK(sink_contains("pfnDestroyCommandList: command list"));

   /* 适配器指针为空（设备建成后适配器已关的形状）：不调回调，写一行原因。 */
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(list_mem, 0, sizeof(list_mem));
   {
      const void *saved = dev_mem.adapter;

      dev_mem.adapter = NULL;
      CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);
      dev_mem.adapter = saved;
   }
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 0);
   CHECK(sink_contains("has no command list table handle"));
   destroy_list(list_mem);
}

static void
case_create_types(void)
{
   struct {
      D3D12DDI_COMMAND_LIST_TYPE type;
      HRESULT hr;
      const char *reason;
   } types[] = {
      { (D3D12DDI_COMMAND_LIST_TYPE)0, S_OK, NULL },
      { (D3D12DDI_COMMAND_LIST_TYPE)1, S_OK, NULL },
      { (D3D12DDI_COMMAND_LIST_TYPE)2, E_INVALIDARG,
        "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT" },
      { (D3D12DDI_COMMAND_LIST_TYPE)0xFFFFFFFF, E_INVALIDARG,
        "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT" },
   };
   struct {
      D3D12DDI_COMMAND_QUEUE_FLAGS flags;
      HRESULT hr;
      const char *reason;
   } queues[] = {
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x1, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x2, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x4, S_OK, NULL },
      /* 能力集：0x6 是开发板实测的计算队列与计算列表的取值；
       * 0x7 是 [推断] 的直接列表；0x3、0x5 是三类位其余的组合。 */
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x3, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x5, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x0, E_INVALIDARG, "has no queue type" },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x8, E_INVALIDARG,
        "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING" },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x18, E_INVALIDARG,
        "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING" },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x81, E_INVALIDARG, "has unknown bits" },
      /* 视频位恰有一个时收下（与建队列同一规则）：解码、处理与编码三类列表
       * 都建成；0x16 是解码位加计算与复制，按视频类收下。视频位多于一个时
       * 拒绝。处理列表仍在本文件构造 3D 对象。 */
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x10, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x20, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x40, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x16, S_OK, NULL },
      { (D3D12DDI_COMMAND_QUEUE_FLAGS)0x30, E_INVALIDARG,
        "has more than one video type bit" },
   };
   struct {
      D3D12DDI_COMMAND_LIST_FLAGS flags;
      HRESULT hr;
   } list_flags[] = {
      { (D3D12DDI_COMMAND_LIST_FLAGS)0x0, S_OK },
      { (D3D12DDI_COMMAND_LIST_FLAGS)0x1, S_OK },
      { (D3D12DDI_COMMAND_LIST_FLAGS)0x2, S_OK },
      { (D3D12DDI_COMMAND_LIST_FLAGS)0x3, S_OK },
      { (D3D12DDI_COMMAND_LIST_FLAGS)0x4, E_INVALIDARG },
   };
   struct {
      UINT mask;
      HRESULT hr;
   } node_masks[] = {
      { 0, S_OK },
      { 1, S_OK },
      { 2, E_INVALIDARG },
   };
   size_t i;

   d3d12_fake_backend_reset();
   sink_reset();

   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      memset(list_mem, 0, sizeof(list_mem));
      CHECK(create_list_at(list_mem, types[i].type,
                           D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, 0, 0, 1,
                           &rt) == types[i].hr);
      if (types[i].reason != NULL) {
         CHECK(sink_contains("command list desc rejected"));
         CHECK(sink_contains(types[i].reason));
      }
      if (types[i].hr == S_OK &&
          types[i].type == D3D12DDI_COMMAND_LIST_TYPE_BUNDLE) {
         /* Bundle 列表（探针 draw_bundle_create 的次序）：建分配器与录制器、设
          * 为目标池、复位之后处于录制态；复位不取命令缓冲。 */
         memset(pool_mem, 0, sizeof(pool_mem));
         memset(recorder_mem, 0, sizeof(recorder_mem));
         CHECK(create_pool_at(pool_mem) == S_OK);
         CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
               S_OK);
         set_recorder_target(recorder_mem, pool_mem);
         reset_list(list_mem, recorder_mem);
         CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
               D3D12_CMD_LIST_STATE_RECORDING);
         close_list(list_mem);
         destroy_list(list_mem);
         destroy_recorder(recorder_mem);
         destroy_pool(pool_mem);
      } else if (types[i].hr == S_OK) {
         destroy_list(list_mem);
      }
   }
   /* 未知类型与 0xFFFFFFFF 同一原因：只写一次，之后计数。 */
   CHECK(sink_count("is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT") == 1);

   for (i = 0; i < sizeof(queues) / sizeof(queues[0]); i++) {
      memset(list_mem, 0, sizeof(list_mem));
      CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                           queues[i].flags, 0, 0, 1, &rt) == queues[i].hr);
      if (queues[i].reason != NULL)
         CHECK(sink_contains(queues[i].reason));
      if (queues[i].hr == S_OK)
         destroy_list(list_mem);
   }

   for (i = 0; i < sizeof(list_flags) / sizeof(list_flags[0]); i++) {
      memset(list_mem, 0, sizeof(list_mem));
      /* 0x1 与 0x3 建列表时建历史缓冲（内嵌堆建好后把整块映射清零），假后端的
       * 映射要可写；其余取值不建资源。 */
      d3d12_fake_backend_set_writable_mapping(1);
      CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                           D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                           list_flags[i].flags, 0, 1,
                           &rt) == list_flags[i].hr);
      if (list_flags[i].hr != S_OK)
         CHECK(sink_contains("has unknown bits"));
      else
         destroy_list(list_mem);
      d3d12_fake_backend_set_writable_mapping(0);
   }

   for (i = 0; i < sizeof(node_masks) / sizeof(node_masks[0]); i++) {
      memset(list_mem, 0, sizeof(list_mem));
      CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                           D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, 0,
                           node_masks[i].mask, 1, &rt) == node_masks[i].hr);
      if (node_masks[i].hr != S_OK)
         CHECK(sink_contains("is not 0 or 1"));
      else
         destroy_list(list_mem);
   }
}

/* 生命周期：建、复位、录、关、再复位、销毁；旧命令缓冲留在池的"已用"链表。 */
static void
case_lifecycle(void)
{
   const struct d3d12_fake_backend_cmd_call *call;
   void *acquired_cmdbuf;
   int acquire_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);

   /* 第一次复位之前：录制入口与关闭都按转换表拒绝，不调后端。 */
   {
      int at = d3d12_fake_backend_cmd_call_count();

      set_pipeline_state(list_mem, TEST_PSO_HANDLE);
      CHECK(sink_contains("pfnSetPipelineState: command list"));
      CHECK(sink_contains("is created, the call is rejected"));
      set_marker(list_mem, 0x1234);
      CHECK(sink_contains("pfnSetMarker: command list"));
      close_list(list_mem);
      CHECK(sink_contains("the close is rejected"));
      CHECK(d3d12_fake_backend_cmd_call_count() == at);
   }

   /* 复位：取用命令缓冲、进入录制态；可提交对象指向当前命令缓冲。 */
   acquire_at = d3d12_fake_backend_cmd_call_count();
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_fake_backend_cmd_call_count() == acquire_at + 1);
   call = d3d12_fake_backend_cmd_call(acquire_at);
   CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0);
   CHECK(call != NULL && call->reuse == NULL);
   acquired_cmdbuf = call != NULL ? call->cmdbuf : NULL;
   CHECK(acquired_cmdbuf != NULL);
   CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 1);
   CHECK(d3d12_cmd_pool_free_count((struct d3d12_cmd_pool *)pool_mem) == 0);
   CHECK(list_submittable(list_mem)->cmdbuf_count == 1);
   CHECK(list_submittable(list_mem)->cmdbufs != NULL);
   CHECK(list_submittable(list_mem)->cmdbufs[0] == acquired_cmdbuf);
   CHECK(list_submittable(list_mem)->closed == false);
   CHECK(d3d12_cmd_pool_recording_list((struct d3d12_cmd_pool *)pool_mem) ==
         (void *)list_mem);

   /* 录：设管线状态存下（无拒绝行）、设标记写一行后忽略。 */
   sink_reset();
   set_pipeline_state(list_mem, TEST_PSO_HANDLE);
   CHECK(!sink_contains("pfnSetPipelineState"));
   set_marker(list_mem, 0x1234);
   CHECK(sink_contains("pfnSetMarker: command list"));
   CHECK(sink_contains("marker 0x1234 ignored"));

   /* 关：先录一条全局屏障，再结束命令缓冲；closed 置真。 */
   {
      int at = d3d12_fake_backend_cmd_call_count();

      sink_reset();
      close_list(list_mem);
      CHECK(d3d12_fake_backend_cmd_call_count() == at + 2);
      call = d3d12_fake_backend_cmd_call(at);
      CHECK(call != NULL && strcmp(call->name, "cmd:barrier") == 0);
      CHECK(call != NULL && call->cmdbuf == acquired_cmdbuf);
      CHECK(call != NULL &&
            call->src_stages == D3D12_CMD_STAGE_ALL_COMMANDS);
      CHECK(call != NULL &&
            call->src_access == D3D12_CMD_ACCESS_MEMORY_WRITE);
      CHECK(call != NULL &&
            call->dst_stages ==
               (D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST));
      CHECK(call != NULL &&
            call->dst_access ==
               (D3D12_CMD_ACCESS_MEMORY_READ |
                D3D12_CMD_ACCESS_MEMORY_WRITE | D3D12_CMD_ACCESS_HOST_READ));
      call = d3d12_fake_backend_cmd_call(at + 1);
      CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_end") == 0);
      CHECK(call != NULL && call->cmdbuf == acquired_cmdbuf);
      CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
            D3D12_CMD_LIST_STATE_CLOSED);
      CHECK(list_submittable(list_mem)->closed == true);
      CHECK(list_submittable(list_mem)->cmdbuf_count == 1);
      CHECK(list_submittable(list_mem)->cmdbufs[0] == acquired_cmdbuf);
      CHECK(d3d12_cmd_pool_recording_list((struct d3d12_cmd_pool *)pool_mem) ==
            NULL);
   }

   /* 已关闭态再关闭：按转换表拒绝。 */
   sink_reset();
   close_list(list_mem);
   CHECK(sink_contains("is closed, the close is rejected"));

   /* 再复位：取用新的命令缓冲开始录制，旧命令缓冲留在池的"已用"链表。 */
   {
      int at = d3d12_fake_backend_cmd_call_count();

      reset_list(list_mem, recorder_mem);
      CHECK(d3d12_fake_backend_cmd_call_count() == at + 1);
      call = d3d12_fake_backend_cmd_call(at);
      CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0);
      CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      CHECK(list_submittable(list_mem)->closed == false);
      CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 2);
      CHECK(d3d12_cmd_pool_free_count((struct d3d12_cmd_pool *)pool_mem) == 0);
   }
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   /* 录制态不能再次复位（转换表）：单独建一张列表核对。 */
   memset(list_mem2, 0, sizeof(list_mem2));
   CHECK(create_list(list_mem2, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   reset_list(list_mem2, recorder_mem);
   sink_reset();
   d3d12_fake_rt_reset_records(&rt);
   reset_list(list_mem2, recorder_mem);
   CHECK(sink_contains("is recording, the reset is rejected, report HRESULT "
                       "0x80004005"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem2) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   /* 录制中复位经 pfnSetCommandListErrorCb 报 E_FAIL（vkd3d-proton 的 Reset
    * 对录制中的列表返回 E_FAIL）。 */
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, 0)->hr == E_FAIL);
   destroy_list(list_mem2);
   /* 录制到一半销毁：登记解除，命令缓冲留在池里。 */
   CHECK(d3d12_cmd_pool_recording_list((struct d3d12_cmd_pool *)pool_mem) ==
         NULL);
   CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 3);

   /* 销毁不交还命令缓冲；池复位把"已用"整体移入"空闲"。 */
   destroy_list(list_mem);
   CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 3);
   CHECK(d3d12_cmd_pool_free_count((struct d3d12_cmd_pool *)pool_mem) == 0);
   {
      D3D12DDI_HCOMMANDPOOL_0040 hPool;
      D3D12DDI_HDEVICE hDevice = make_device();

      memset(&hPool, 0, sizeof(hPool));
      hPool.pDrvPrivate = pool_mem;
      core_table.pfnResetCommandPool(hDevice, hPool);
   }
   CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 0);
   CHECK(d3d12_cmd_pool_free_count((struct d3d12_cmd_pool *)pool_mem) == 3);

   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 受保护资源会话：空句柄静默接受，非空句柄写原因并把列表置入出错态。 */
static void
case_protected_session(void)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   char want[256];
   size_t log_at;
   int cb_at;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(&hList, 0, sizeof(hList));
   memset(&session, 0, sizeof(session));
   hList.pDrvPrivate = list_mem;

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);

   /* 未在录制态：与只存状态的其余录制入口同一口径，拒绝但不置列表错误。 */
   sink_reset();
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   session.pDrvPrivate = (void *)0x1;
   cl_table.pfnSetProtectedResourceSession(hList, session);
   CHECK(sink_contains("pfnSetProtectedResourceSession: command list"));
   CHECK(sink_contains("is created, the call is rejected"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at);

   /* 空句柄连调两次：不写日志、不改状态、不上报；随后无错关闭。 */
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   sink_reset();
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   memset(&session, 0, sizeof(session));
   cl_table.pfnSetProtectedResourceSession(hList, session);
   cl_table.pfnSetProtectedResourceSession(hList, session);
   CHECK(sink_len == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(list_submittable(list_mem)->closed == true);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at);

   /* 非空句柄：原因行含列表与句柄值，错误回调一次 E_NOTIMPL；出错态再调不写行。 */
   reset_list(list_mem, recorder_mem);
   sink_reset();
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   session.pDrvPrivate = (void *)0x1;
   cl_table.pfnSetProtectedResourceSession(hList, session);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, cb_at);
   CHECK(cb != NULL && cb->hr == E_NOTIMPL);
   snprintf(want, sizeof(want),
            "pfnSetProtectedResourceSession: command list %p: "
            "hProtectedResourceSession=%p is not supported: this driver reports "
            "no content protection", (void *)list_mem, session.pDrvPrivate);
   CHECK(sink_contains(want));
   CHECK(sink_count("pfnSetProtectedResourceSession: command list") == 1);
   log_at = sink_len;
   cl_table.pfnSetProtectedResourceSession(hList, session);
   CHECK(sink_len == log_at);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);

   close_list(list_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 复位的失败：每处写一行原因并经 pfnSetCommandListErrorCb 报
 * E_INVALIDARG，状态不变。 */
static void
case_reset_failures(void)
{
   int cb_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   /* 记录条数上限只有 16：本组用到的记录从 0 重新数（reset_records 只清记录
    * 与计数，不动假表与预设返回值）。 */
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   /* pArgs 为空。 */
   {
      D3D12DDI_HCOMMANDLIST hList;

      memset(&hList, 0, sizeof(hList));
      hList.pDrvPrivate = list_mem;
      cl_table.pfnResetCommandList(hList, NULL);
   }
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_INVALIDARG);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);

   /* 录制器句柄为空（对象没有建出）。 */
   sink_reset();
   reset_list(list_mem, list_mem2);
   CHECK(sink_contains("command recorder"));
   CHECK(sink_contains("was not created, the reset is rejected"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 2);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at + 1)->hr == E_INVALIDARG);

   /* 录制器没有目标池。 */
   sink_reset();
   reset_list(list_mem, recorder_mem);
   CHECK(sink_contains("has no target command pool"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 3);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at + 2)->hr == E_INVALIDARG);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);

   /* 复位 CommandListFlags 有未知位。 */
   set_recorder_target(recorder_mem, pool_mem);
   sink_reset();
   {
      D3D12DDIARG_RESETCOMMANDLIST_0040 args;
      D3D12DDI_HCOMMANDLIST hList;

      memset(&args, 0, sizeof(args));
      args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
      args.CommandListFlags = (D3D12DDI_COMMAND_LIST_FLAGS)0x4;
      memset(&hList, 0, sizeof(hList));
      hList.pDrvPrivate = list_mem;
      cl_table.pfnResetCommandList(hList, &args);
   }
   CHECK(sink_contains("has unknown bits"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 4);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);

   /* 全部失败之后复位仍然成功。 */
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 取用失败注入：复位报后端的 HRESULT，状态与池的链表不变；池的建与拆次数
 * 相等。 */
static void
case_acquire_fail(void)
{
   int calls_at, cb_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   /* 后端调用的审计窗口从建池之前开始：窗口内是建池、两次取用与拆池。 */
   calls_at = d3d12_fake_backend_cmd_call_count();
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);

   /* 记录条数上限只有 16：本组的记录从 0 重新数。 */
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   d3d12_fake_backend_fail_cmdbuf_acquire(E_OUTOFMEMORY);
   reset_list(list_mem, recorder_mem);
   d3d12_fake_backend_fail_cmdbuf_acquire(S_OK);
   /* 窗口内两次后端调用：建池一次、失败的取用一次。 */
   CHECK(d3d12_fake_backend_cmd_call_count() == calls_at + 2);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_OUTOFMEMORY);
   CHECK(sink_contains("did not serve a command buffer"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);
   CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 0);
   CHECK(d3d12_cmd_pool_free_count((struct d3d12_cmd_pool *)pool_mem) == 0);
   CHECK(d3d12_cmd_pool_recording_list((struct d3d12_cmd_pool *)pool_mem) ==
         NULL);

   /* 注入解除后复位仍然成功；销毁后后端建与拆各一次。 */
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   {
      int end = d3d12_fake_backend_cmd_call_count();
      int created = 0, destroyed = 0, i;

      for (i = calls_at; i < end; i++) {
         const char *name = d3d12_fake_backend_cmd_call(i)->name;

         if (strcmp(name, "cmd:pool_create") == 0)
            created++;
         else if (strcmp(name, "cmd:pool_destroy") == 0)
            destroyed++;
      }
      CHECK(created == 1);
      CHECK(destroyed == 1);
   }
}

/* 池先于列表销毁（应用先释放命令分配器、后释放命令列表，常见的退出次序）：
 *   1. 列表已关闭：池销毁之后私有内存被改写（运行时释放后复用），销毁列表不读
 *      池对象（没有 d3d12_cmd_pool_release_recording 的任何一行）。录制器的
 *      目标随池销毁清空：再复位写"没有目标池"并报 E_INVALIDARG，不读池对象。
 *   2. 列表正在录制：池销毁通知列表，列表丢掉命令缓冲（可提交对象 0 条）、进入
 *      出错态、不经回调上报；此后的设管线状态被忽略、关闭不调后端结束命令
 *      缓冲；换一个池作目标后复位从新池取用。 */
static void
case_pool_destroyed_first(void)
{
   uint64_t pool2_mem[64];
   int cb_at, calls_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(pool2_mem, 0, sizeof(pool2_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   /* 1. 已关闭的列表。 */
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   reset_list(list_mem, recorder_mem);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(d3d12_cmd_list_pool((struct d3d12_cmd_list *)list_mem) == NULL);
   destroy_pool(pool_mem);
   memset(pool_mem, 0xCD, sizeof(pool_mem));

   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   sink_reset();
   reset_list(list_mem, recorder_mem);
   CHECK(sink_contains("has no target command pool"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_INVALIDARG);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   destroy_list(list_mem);
   CHECK(!sink_contains("d3d12_cmd_pool_release_recording"));
   CHECK(!sink_contains("was not created"));

   /* 2. 正在录制的列表。 */
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(list_mem, 0, sizeof(list_mem));
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_pool_at(pool2_mem) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   sink_reset();
   destroy_pool(pool_mem);
   memset(pool_mem, 0xCD, sizeof(pool_mem));
   CHECK(sink_contains("was destroyed while command list"));
   CHECK(sink_contains("drops its command buffer and is error"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_cmd_list_pool((struct d3d12_cmd_list *)list_mem) == NULL);
   CHECK(list_submittable(list_mem)->cmdbuf_count == 0);
   CHECK(list_submittable(list_mem)->closed == false);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at);

   /* 出错态：录制入口忽略、关闭不调后端结束（命令缓冲已随池收回）。 */
   calls_at = d3d12_fake_backend_cmd_call_count();
   set_pipeline_state(list_mem, TEST_PSO_HANDLE);
   close_list(list_mem);
   CHECK(d3d12_fake_backend_cmd_call_count() == calls_at);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at);
   CHECK(list_submittable(list_mem)->closed == false);

   /* 换一个池作目标后复位：从新池取用一条命令缓冲、进入录制态，closed 先为假；
    * 无错关闭之后为真。复位清掉出错标记：之后再出错（后端缺失使关闭失败）仍然
    * 经回调报一次。 */
   set_recorder_target(recorder_mem, pool2_mem);
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_cmd_list_pool((struct d3d12_cmd_list *)list_mem) ==
         (struct d3d12_cmd_pool *)pool2_mem);
   CHECK(list_submittable(list_mem)->cmdbuf_count == 1);
   CHECK(list_submittable(list_mem)->closed == false);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(list_submittable(list_mem)->closed == true);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at);
   reset_list(list_mem, recorder_mem);
   {
      const struct d3d12_device_backend *saved = dev_mem.backend;

      dev_mem.backend = NULL;
      close_list(list_mem);
      dev_mem.backend = saved;
   }
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_FAIL);
   CHECK(list_submittable(list_mem)->closed == false);

   destroy_list(list_mem);
   CHECK(!sink_contains("d3d12_cmd_pool_release_recording"));
   destroy_recorder(recorder_mem);
   destroy_pool(pool2_mem);
}

/* 状态层经钩子表调到录制模块（d3d12_cmd_list_state.h 的 struct
 * d3d12_cmd_list_hooks，建列表时由 d3d12_cmd_list.c 装上）：
 *   1. Bundle 列表录制中的后端失败经 d3d12_cmd_list_backend_failed 进入出错态，
 *      命令包经 bundle_fail 一项跟着进入出错态；
 *   2. 直接列表录制中池先销毁（d3d12_cmd_list_pool_destroyed）：开着的渲染通道
 *      与显式通道经 pass_reset、rpass_reset 两项回到关，列表进入出错态。 */
static void
case_state_hooks(void)
{
   struct d3d12_cmd_list *list = (struct d3d12_cmd_list *)list_mem;
   D3D12DDI_HCOMMANDLIST hList;
   struct d3d12_cmd_pass *pass;
   struct d3d12_cmd_rpass_state *rpass;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;

   /* 1. Bundle（case_create_types 的次序：建列表，建分配器与录制器、设为目标池、
    * 复位进入录制）。 */
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_BUNDLE,
                        D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, 0, 0, 1, &rt) == S_OK);
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_is_bundle(list));
   CHECK(d3d12_cmd_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_cmd_bundle_state(d3d12_cmd_list_bundle_rw(list)) ==
         D3D12_CMD_BUNDLE_STATE_RECORDING);
   d3d12_cmd_list_backend_failed(hList, E_FAIL);
   CHECK(d3d12_cmd_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_cmd_bundle_state(d3d12_cmd_list_bundle_rw(list)) ==
         D3D12_CMD_BUNDLE_STATE_ERROR);
   close_list(list_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);

   /* 2. 直接列表：复位进入录制后把通道与显式通道置为开着，再销毁它所在的池。 */
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   pass = d3d12_cmd_list_pass_rw(list);
   rpass = d3d12_cmd_list_rpass_rw(list);
   CHECK(pass != NULL);
   CHECK(rpass != NULL);
   if (pass != NULL && rpass != NULL) {
      pass->open = true;
      rpass->active = true;
      destroy_pool(pool_mem);
      memset(pool_mem, 0xCD, sizeof(pool_mem));
      CHECK(!pass->open);
      CHECK(!rpass->active);
      CHECK(d3d12_cmd_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   } else {
      destroy_pool(pool_mem);
   }
   close_list(list_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
}

/* 录制入口的状态解析只有一份，拒绝行按入口名各写第一次：已关闭的列表上，
 * 设管线状态、设标记、计算与图形根签名、经录制解析的屏障与经派发解析的派发
 * 先后以同一原因（is closed）被拒，各写出一行；同一入口再被拒只计数。没有建出
 * 的列表同样按入口各写一行。 */
static void
case_reject_lines_per_entry(void)
{
   D3D12DDI_HCOMMANDLIST hList;
   struct d3d12_device *dev = NULL;
   void *cmdbuf = NULL;
   char want[160];
   static uint64_t not_created[LIST_MEM_U64];

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   reset_list(list_mem, recorder_mem);
   close_list(list_mem);

   sink_reset();
   set_pipeline_state(list_mem, TEST_PSO_HANDLE);
   set_marker(list_mem, 0x10);
   set_root_signature(list_mem, NULL);
   set_gfx_root_signature(list_mem, NULL);
   CHECK(!d3d12_cmd_list_recording_target(hList, "pfnResourceBarrier", &dev,
                                          &cmdbuf));
   CHECK(d3d12_cmd_list_dispatch_target(hList, "pfnDispatch", &dev,
                                        &cmdbuf) == NULL);
   CHECK(d3d12_cmd_list_draw_target(hList, "pfnDrawInstanced", &dev,
                                    &cmdbuf) == NULL);
   /* 同一入口以同一原因再被拒：只计数。 */
   set_pipeline_state(list_mem, TEST_PSO_HANDLE);
   set_root_signature(list_mem, NULL);
   {
      static const char *const entries[] = {
         "pfnSetPipelineState", "pfnSetMarker", "pfnSetComputeRootSignature",
         "pfnSetGraphicsRootSignature", "pfnResourceBarrier", "pfnDispatch",
         "pfnDrawInstanced",
      };
      unsigned i;

      for (i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
         snprintf(want, sizeof(want),
                  "%s: command list %p is closed, the call is rejected",
                  entries[i], (void *)list_mem);
         CHECK(sink_count(want) == 1);
      }
   }
   CHECK(dev == NULL && cmdbuf == NULL);

   /* 没有建出的列表（全零内存）：两个入口各写一行。 */
   memset(not_created, 0, sizeof(not_created));
   sink_reset();
   set_pipeline_state(not_created, TEST_PSO_HANDLE);
   set_marker(not_created, 0x10);
   CHECK(sink_count("was not created (magic 0x00000000), the call is "
                    "rejected") == 2);
   CHECK(sink_contains("pfnSetPipelineState: command list"));
   CHECK(sink_contains("pfnSetMarker: command list"));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* pfnSetPredication：清除谓词不写行、不报错；设谓词的资源不是建出的缓冲时写一行
 * 原因、原谓词不变（本用例的资源是一段原始内存）。开发板实测：运行时每次复位计
 * 算列表之后调用一次（次数与复位次数相同），复制列表不调用；参数 [推断] 是
 * hResource 为空、偏移 0、Operation 0（微软示例驱动对 EQUAL_ZERO 断言这两项）。
 * Operation 的两个取值各输入一遍。设与清的完整路径（临时缓冲、内部着色器、屏障
 * 与区间）在 tests/d3d12_cmd_predicate_test.c。 */
static void
case_set_predication(void)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRESOURCE hNull, hBuffer;
   static uint64_t buffer_mem[4];
   int list_cb_at, cb_at, backend_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   /* 开发板实测的取值：录制器 0x7，计算列表 0x6。 */
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6) == S_OK);
   reset_list(list_mem, recorder_mem);

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   memset(&hNull, 0, sizeof(hNull));
   memset(&hBuffer, 0, sizeof(hBuffer));
   hBuffer.pDrvPrivate = buffer_mem;

   /* 清除谓词：没有任何行，不经两个错误回调上报，不调后端，列表仍在录制。 */
   sink_reset();
   list_cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   cb_at = d3d12_fake_rt_error_count(&rt);
   backend_at = d3d12_fake_backend_cmd_call_count();
   cl_table.pfnSetPredication(hList, hNull, 0,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   cl_table.pfnSetPredication(hList, hNull, 0,
                              D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
   CHECK(sink_len == 0);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == list_cb_at);
   CHECK(d3d12_fake_rt_error_count(&rt) == cb_at);
   CHECK(d3d12_fake_backend_cmd_call_count() == backend_at);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(!d3d12_cmd_predicate_active((struct d3d12_cmd_list *)list_mem));

   /* 设谓词：资源不是建出的缓冲，写一行原因，不上报、不调后端；两次调用同一
    * 原因只写第一次。 */
   cl_table.pfnSetPredication(hList, hBuffer, 64,
                              D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
   CHECK(sink_count("is not a created resource") == 1);
   CHECK(sink_contains("hResource="));
   CHECK(sink_contains("Operation=1"));
   cl_table.pfnSetPredication(hList, hBuffer, 0,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_count("is not a created resource") == 1);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == list_cb_at);
   CHECK(d3d12_fake_rt_error_count(&rt) == cb_at);
   CHECK(d3d12_fake_backend_cmd_call_count() == backend_at);
   CHECK(!d3d12_cmd_predicate_active((struct d3d12_cmd_list *)list_mem));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 出错态与复位（规则照 vkd3d-proton：出错之后关闭、再复位是合法的重新录制）：
 *   1. 录制中后端失败：进入出错态，报一次；重复的失败不再报；此后的设管线
 *      状态与设标记按"忽略"接受、不报。
 *   2. 出错态（仍在录制中）复位：被拒，报 E_FAIL。
 *   3. 出错态关闭：不录屏障、只结束命令缓冲，进入已关闭态，closed 保持假
 *      （提交整批拒绝，见 case_submit），不再报；再关闭按已关闭态拒绝。
 *   4. 关闭之后复位：进入录制态、错误标记清零，此后无错关闭置 closed。
 *   5. 后端缺失使关闭的屏障与结束都失败：只报一次，进入已关闭态，closed 保持
 *      假。 */
static void
case_error_reported_once(void)
{
   const struct d3d12_device_backend *saved_backend = dev_mem.backend;
   D3D12DDI_HCOMMANDLIST hList;
   int cb_at, calls_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   /* 记录条数上限只有 16：本组的记录从 0 重新数。 */
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   /* 1. 录制中后端失败。 */
   d3d12_cmd_list_backend_failed(hList, E_OUTOFMEMORY);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_OUTOFMEMORY);
   d3d12_cmd_list_backend_failed(hList, E_FAIL);
   set_pipeline_state(list_mem, TEST_PSO_HANDLE);
   set_marker(list_mem, 0x4321);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);

   /* 2. 出错态复位被拒，报 E_FAIL。 */
   sink_reset();
   reset_list(list_mem, recorder_mem);
   CHECK(sink_contains("is error, the reset is rejected"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 2);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at + 1)->hr == E_FAIL);

   /* 3. 出错态关闭：只结束命令缓冲，进入已关闭态，closed 保持假。 */
   calls_at = d3d12_fake_backend_cmd_call_count();
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(list_submittable(list_mem)->closed == false);
   CHECK(d3d12_fake_backend_cmd_call_count() == calls_at + 1);
   CHECK(d3d12_fake_backend_cmd_call(calls_at) != NULL &&
         strcmp(d3d12_fake_backend_cmd_call(calls_at)->name,
                "cmd:cmdbuf_end") == 0);
   CHECK(d3d12_cmd_pool_recording_list((struct d3d12_cmd_pool *)pool_mem) ==
         NULL);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 2);
   sink_reset();
   close_list(list_mem);
   CHECK(sink_contains("is closed, the close is rejected"));

   /* 4. 关闭之后复位：重新录制，错误标记清零。 */
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(list_submittable(list_mem)->closed == false);
   CHECK(list_submittable(list_mem)->cmdbuf_count == 1);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(list_submittable(list_mem)->closed == true);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 2);

   /* 5. 后端缺失：屏障失败进入出错态，结束命令缓冲也失败，只报一次。 */
   reset_list(list_mem, recorder_mem);
   dev_mem.backend = NULL;
   sink_reset();
   close_list(list_mem);
   dev_mem.backend = saved_backend;
   CHECK(sink_contains("no command backend"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(list_submittable(list_mem)->closed == false);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 3);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at + 2)->hr == E_FAIL);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 计算根参数九项：参数照原样到达对象内嵌的两份状态；复位重置与取用作废；
 * 复位失败与状态拒绝不动状态。 */
static void
case_root_arguments(void)
{
   const struct d3d12_root_heaps *heaps;
   const struct d3d12_root_state *state;
   const struct d3d12_rsig_parameter *param;
   static uint64_t recorder2_mem[64];
   D3D12DDI_HDESCRIPTORHEAP heap_handles[2];
   const uint32_t four[4] = {0x11111111u, 0x22222222u, 0x33333333u,
                             0x44444444u};
   const uint64_t gpu_table = 0x0000AAAA00001234ull;
   const uint64_t gpu_cbv = 0x123456789ABCDEF0ull;
   const uint64_t gpu_srv = 0xFEDCBA9876543210ull;
   const uint64_t gpu_uav = 0x0123456789ABCDEFull;
   UINT cbv_at, const4_at, srv_at, uav_at, const1_at, table_at;
   int cmd_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   root_rs_mem = create_root_rs();
   CHECK(root_rs_mem != NULL);
   root_heap_cbv =
      create_root_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64);
   CHECK(root_heap_cbv != NULL);
   root_heap_samp = create_root_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 16);
   CHECK(root_heap_samp != NULL);

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);

   heaps = d3d12_cmd_list_root_heaps((struct d3d12_cmd_list *)list_mem);
   state = d3d12_cmd_list_root_state((struct d3d12_cmd_list *)list_mem);
   CHECK(heaps != NULL && state != NULL);
   /* 已建（还没有复位过）：两份状态是全零的初始状态（d3d12_cmd_root.h）。 */
   CHECK(heaps->cbv_srv_uav == NULL && heaps->sampler == NULL);
   CHECK(heaps->generation == 0);
   CHECK(state->signature == NULL && state->dirty == 0);
   CHECK(state->uploaded_generation == 0);

   /* 推常量布局：根描述符按参数序在前，根常量随后，描述符表最后。 */
   param = d3d12_root_signature_parameter(
      (const struct d3d12_root_signature *)root_rs_mem, 0);
   CHECK(param != NULL && param->type == D3D12DDI_ROOT_PARAMETER_TYPE_CBV);
   cbv_at = param != NULL ? param->push_constant_offset : 0;
   CHECK(cbv_at == 0);
   param = d3d12_root_signature_parameter(
      (const struct d3d12_root_signature *)root_rs_mem, 2);
   CHECK(param != NULL && param->type == D3D12DDI_ROOT_PARAMETER_TYPE_SRV);
   srv_at = param != NULL ? param->push_constant_offset : 0;
   CHECK(srv_at == 2);
   param = d3d12_root_signature_parameter(
      (const struct d3d12_root_signature *)root_rs_mem, 4);
   CHECK(param != NULL && param->type == D3D12DDI_ROOT_PARAMETER_TYPE_UAV);
   uav_at = param != NULL ? param->push_constant_offset : 0;
   CHECK(uav_at == 4);
   param = d3d12_root_signature_parameter(
      (const struct d3d12_root_signature *)root_rs_mem, 1);
   CHECK(param != NULL &&
         param->type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS);
   const4_at = param != NULL ? param->push_constant_offset : 0;
   CHECK(const4_at == 6);
   param = d3d12_root_signature_parameter(
      (const struct d3d12_root_signature *)root_rs_mem, 5);
   CHECK(param != NULL &&
         param->type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS);
   const1_at = param != NULL ? param->push_constant_offset : 0;
   CHECK(const1_at == 10);
   param = d3d12_root_signature_parameter(
      (const struct d3d12_root_signature *)root_rs_mem, 3);
   CHECK(param != NULL &&
         param->type == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE);
   table_at = param != NULL ? param->push_constant_offset : 0;
   CHECK(table_at == 11);

   /* 已建态的录制入口按转换表拒绝：两份状态不动。 */
   sink_reset();
   set_heaps(list_mem, NULL, 0);
   CHECK(sink_contains("pfnSetDescriptorHeaps: command list"));
   CHECK(sink_contains("is created, the call is rejected"));
   sink_reset();
   clear_root_arguments(list_mem);
   CHECK(sink_contains("pfnClearRootArguments: command list"));
   CHECK(sink_contains("is created, the call is rejected"));

   /* 复位进入录制态；作废已生效：两处脏标记置上、已上传的堆代数作废。 */
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(state->dirty ==
         (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(state->uploaded_generation == D3D12_ROOT_GENERATION_INVALID);
   CHECK(state->signature == NULL && heaps->cbv_srv_uav == NULL);

   /* 九项各一次：参数照原样到达两份状态；九项都不产生后端命令调用。 */
   heap_handles[0].pDrvPrivate = root_heap_cbv;
   heap_handles[1].pDrvPrivate = root_heap_samp;
   cmd_at = d3d12_fake_backend_cmd_call_count();

   set_heaps(list_mem, heap_handles, 2);
   CHECK(heaps->cbv_srv_uav == (struct d3d12_descriptor_heap *)root_heap_cbv);
   CHECK(heaps->sampler == (struct d3d12_descriptor_heap *)root_heap_samp);
   CHECK(heaps->generation == 1);

   set_root_signature(list_mem, root_rs_mem);
   CHECK(state->signature ==
         (const struct d3d12_root_signature *)root_rs_mem);
   CHECK(state->dirty ==
         (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));

   set_root_constants(list_mem, 1, 4, four, 0);
   CHECK(state->push[const4_at + 0] == 0x11111111u);
   CHECK(state->push[const4_at + 1] == 0x22222222u);
   CHECK(state->push[const4_at + 2] == 0x33333333u);
   CHECK(state->push[const4_at + 3] == 0x44444444u);

   set_root_constant(list_mem, 5, 0x55555555u, 0);
   CHECK(state->push[const1_at] == 0x55555555u);

   set_root_table(list_mem, 3, gpu_table);
   CHECK(state->table_handle[3] == gpu_table);
   CHECK((state->dirty & D3D12_ROOT_DIRTY_TABLES) != 0);

   set_root_cbv(list_mem, 0, gpu_cbv);
   CHECK(state->push[cbv_at] == (uint32_t)gpu_cbv);
   CHECK(state->push[cbv_at + 1] == (uint32_t)(gpu_cbv >> 32));

   set_root_srv(list_mem, 2, gpu_srv);
   CHECK(state->push[srv_at] == (uint32_t)gpu_srv);
   CHECK(state->push[srv_at + 1] == (uint32_t)(gpu_srv >> 32));

   set_root_uav(list_mem, 4, gpu_uav);
   CHECK(state->push[uav_at] == (uint32_t)gpu_uav);
   CHECK(state->push[uav_at + 1] == (uint32_t)(gpu_uav >> 32));

   CHECK(d3d12_fake_backend_cmd_call_count() == cmd_at);

   /* ClearRootArguments：清推常量与表句柄并标脏，根签名与两块堆不动。 */
   clear_root_arguments(list_mem);
   CHECK(state->push[const4_at] == 0 && state->push[const1_at] == 0);
   CHECK(state->push[cbv_at] == 0 && state->push[srv_at] == 0 &&
         state->push[uav_at] == 0);
   CHECK(state->table_handle[3] == 0);
   CHECK(state->signature ==
         (const struct d3d12_root_signature *)root_rs_mem);
   CHECK(heaps->cbv_srv_uav ==
         (struct d3d12_descriptor_heap *)root_heap_cbv);
   CHECK(heaps->generation == 1);
   CHECK(state->dirty ==
         (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));

   /* 状态重新设上，供复位归零的核对。 */
   set_root_constants(list_mem, 1, 4, four, 0);
   set_root_table(list_mem, 3, gpu_table);
   set_root_cbv(list_mem, 0, gpu_cbv);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   /* 已关闭态的录制入口按转换表拒绝。 */
   sink_reset();
   set_root_signature(list_mem, root_rs_mem);
   CHECK(sink_contains("pfnSetComputeRootSignature: command list"));
   CHECK(sink_contains("is closed, the call is rejected"));

   /* 复位失败（录制器没有目标池）：写原因、报 E_INVALIDARG，两份状态与状态
    * 里已设的值都保持原样。 */
   memset(recorder2_mem, 0, sizeof(recorder2_mem));
   CHECK(create_recorder_at(recorder2_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);
   sink_reset();
   reset_list(list_mem, recorder2_mem);
   CHECK(sink_contains("pfnResetCommandList: command list"));
   CHECK(sink_contains("has no target command pool"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(state->signature ==
         (const struct d3d12_root_signature *)root_rs_mem);
   CHECK(state->push[const4_at] == 0x11111111u);
   CHECK(state->push[cbv_at] == (uint32_t)gpu_cbv);
   CHECK(state->table_handle[3] == gpu_table);
   CHECK(heaps->cbv_srv_uav ==
         (struct d3d12_descriptor_heap *)root_heap_cbv);

   /* 成功的复位：两份状态归零（重置），作废也已生效（脏标记、已上传代数）。 */
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(heaps->cbv_srv_uav == NULL && heaps->sampler == NULL);
   CHECK(heaps->generation == 0);
   CHECK(state->signature == NULL);
   CHECK(state->push[const4_at] == 0 && state->push[cbv_at] == 0);
   CHECK(state->table_handle[3] == 0);
   CHECK(state->dirty ==
         (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(state->uploaded_generation == D3D12_ROOT_GENERATION_INVALID);

   /* 没有建出的列表：写一行原因后拒绝。 */
   sink_reset();
   set_heaps(list_mem2, NULL, 0);
   CHECK(sink_contains("pfnSetDescriptorHeaps: command list"));
   CHECK(sink_contains("was not created"));

   destroy_list(list_mem);
   destroy_recorder(recorder2_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_root_heap(root_heap_samp);
   destroy_root_heap(root_heap_cbv);
   destroy_root_rs(root_rs_mem);
   root_rs_mem = NULL;
   root_heap_cbv = NULL;
   root_heap_samp = NULL;
}

/* 图形根参数七项：参数照原样到达图形绑定点的根参数状态，与计算绑定点的互不
 * 相干；入口名进拒绝行首；七项不产生后端命令调用；ClearRootArguments 清两
 * 份；复位把两份归零并已作废，复位失败时两份保持原样。 */
static void
case_graphics_root_arguments(void)
{
   const struct d3d12_root_heaps *heaps;
   const struct d3d12_root_state *state;
   const struct d3d12_root_state *gfx;
   static uint64_t recorder2_mem[64];
   D3D12DDI_HDESCRIPTORHEAP heap_handles[2];
   const uint32_t four[4] = {0x55555555u, 0x66666666u, 0x77777777u,
                             0x88888888u};
   const uint64_t gpu_table = 0x0000BBBB00005678ull;
   const uint64_t gpu_cbv = 0x0F1E2D3C4B5A6978ull;
   const UINT const4_at = 6;
   const UINT const1_at = 10;
   const UINT cbv_at = 0;
   UINT cmd_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   root_rs_mem = create_root_rs();
   CHECK(root_rs_mem != NULL);
   root_heap_cbv =
      create_root_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64);
   CHECK(root_heap_cbv != NULL);
   root_heap_samp = create_root_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 16);
   CHECK(root_heap_samp != NULL);

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);

   heaps = d3d12_cmd_list_root_heaps((struct d3d12_cmd_list *)list_mem);
   state = d3d12_cmd_list_root_state((struct d3d12_cmd_list *)list_mem);
   gfx = d3d12_cmd_list_gfx_root_state((struct d3d12_cmd_list *)list_mem);
   CHECK(heaps != NULL && state != NULL && gfx != NULL);
   /* 已建（还没有复位过）：图形绑定点的状态也是全零的初始状态。 */
   CHECK(gfx->signature == NULL && gfx->dirty == 0);
   CHECK(gfx->uploaded_generation == 0);

   /* 已建态的图形入口按转换表拒绝。 */
   sink_reset();
   set_gfx_root_signature(list_mem, root_rs_mem);
   CHECK(sink_contains("pfnSetGraphicsRootSignature: command list"));
   CHECK(sink_contains("is created, the call is rejected"));

   /* 复位进入录制态：两个绑定点的状态都作废。 */
   reset_list(list_mem, recorder_mem);
   CHECK(gfx->dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(gfx->uploaded_generation == D3D12_ROOT_GENERATION_INVALID);
   CHECK(state->dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(state->uploaded_generation == D3D12_ROOT_GENERATION_INVALID);

   /* 七项各一次：参数照原样到达图形绑定点的状态；七项与九项一样不产生后端
    * 命令调用。堆状态是两个绑定点的共用项，SetDescriptorHeaps 仍然生效。 */
   heap_handles[0].pDrvPrivate = root_heap_cbv;
   heap_handles[1].pDrvPrivate = root_heap_samp;
   cmd_at = d3d12_fake_backend_cmd_call_count();

   set_heaps(list_mem, heap_handles, 2);
   CHECK(heaps->cbv_srv_uav == (struct d3d12_descriptor_heap *)root_heap_cbv);
   CHECK(heaps->generation == 1);

   set_gfx_root_signature(list_mem, root_rs_mem);
   CHECK(gfx->signature == (const struct d3d12_root_signature *)root_rs_mem);
   CHECK(gfx->dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));

   set_gfx_root_constants(list_mem, 1, 4, four, 0);
   CHECK(gfx->push[const4_at + 0] == 0x55555555u);
   CHECK(gfx->push[const4_at + 1] == 0x66666666u);
   CHECK(gfx->push[const4_at + 2] == 0x77777777u);
   CHECK(gfx->push[const4_at + 3] == 0x88888888u);

   set_gfx_root_constant(list_mem, 5, 0x99u, 0);
   CHECK(gfx->push[const1_at] == 0x99u);

   set_gfx_root_table(list_mem, 3, gpu_table);
   CHECK(gfx->table_handle[3] == gpu_table);

   set_gfx_root_cbv(list_mem, 0, gpu_cbv);
   CHECK(gfx->push[cbv_at] == (uint32_t)gpu_cbv);
   CHECK(gfx->push[cbv_at + 1] == (uint32_t)(gpu_cbv >> 32));

   set_gfx_root_srv(list_mem, 2, 0x1234ull);
   CHECK(gfx->push[2] == 0x1234u && gfx->push[3] == 0);

   set_gfx_root_uav(list_mem, 4, 0x5678ull);
   CHECK(gfx->push[4] == 0x5678u && gfx->push[5] == 0);

   /* 计算绑定点的状态不受图形入口影响；再设计算入口，两边互不相干。 */
   CHECK(state->signature == NULL);
   set_root_signature(list_mem, root_rs_mem);
   set_root_constant(list_mem, 5, 0xAAu, 0);
   CHECK(state->push[const1_at] == 0xAAu);
   CHECK(gfx->push[const1_at] == 0x99u);

   CHECK(d3d12_fake_backend_cmd_call_count() == cmd_at);

   /* ClearRootArguments：两个绑定点的推常量与表句柄都清并标脏，根签名与两块
    * 堆不动。 */
   clear_root_arguments(list_mem);
   CHECK(gfx->push[const4_at] == 0 && gfx->push[const1_at] == 0);
   CHECK(gfx->push[cbv_at] == 0);
   CHECK(gfx->table_handle[3] == 0);
   CHECK(gfx->signature == (const struct d3d12_root_signature *)root_rs_mem);
   CHECK(gfx->dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(state->push[const1_at] == 0);
   CHECK(state->dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));

   /* 状态重新设上，供复位归零的核对。 */
   set_gfx_root_constants(list_mem, 1, 4, four, 0);
   set_gfx_root_table(list_mem, 3, gpu_table);
   set_root_constant(list_mem, 5, 0xAAu, 0);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   /* 已关闭态的图形入口按转换表拒绝，入口名在行首。 */
   sink_reset();
   set_gfx_root_signature(list_mem, root_rs_mem);
   CHECK(sink_contains("pfnSetGraphicsRootSignature: command list"));
   CHECK(sink_contains("is closed, the call is rejected"));

   /* 复位失败（录制器没有目标池）：两个绑定点的状态与已设的值都保持原样。 */
   memset(recorder2_mem, 0, sizeof(recorder2_mem));
   CHECK(create_recorder_at(recorder2_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);
   sink_reset();
   reset_list(list_mem, recorder2_mem);
   CHECK(sink_contains("has no target command pool"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(gfx->push[const4_at] == 0x55555555u);
   CHECK(gfx->table_handle[3] == gpu_table);
   CHECK(state->push[const1_at] == 0xAAu);

   /* 成功的复位：两个绑定点都归零（重置），作废也已生效（脏标记、已上传代
    * 数）；堆状态回到初始，推常量归属写成无。 */
   reset_list(list_mem, recorder_mem);
   CHECK(gfx->signature == NULL);
   CHECK(gfx->push[const4_at] == 0 && gfx->table_handle[3] == 0);
   CHECK(gfx->dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(gfx->uploaded_generation == D3D12_ROOT_GENERATION_INVALID);
   CHECK(state->signature == NULL);
   CHECK(state->push[const1_at] == 0);
   CHECK(state->dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(heaps->cbv_srv_uav == NULL && heaps->generation == 0);
   CHECK(heaps->push_owner == D3D12_ROOT_PUSH_OWNER_NONE);

   destroy_list(list_mem);
   destroy_recorder(recorder2_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_root_heap(root_heap_samp);
   destroy_root_heap(root_heap_cbv);
   destroy_root_rs(root_rs_mem);
   root_rs_mem = NULL;
   root_heap_cbv = NULL;
   root_heap_samp = NULL;
}

/* 提交：交出的命令缓冲指针与取用时后端交回的相同；未关闭与出错的列表被整批
 * 拒绝。 */
static void
case_submit(void)
{
   const struct d3d12_fake_backend_cmd_call *acquire;
   const struct d3d12_fake_backend_queue_call *submit;
   void *acquired_cmdbuf;
   uint64_t lists[2 * LIST_MEM_U64];
   int acquire_at, submit_at, cb_at;

   d3d12_fake_backend_reset();
   /* 记录条数上限只有 16：本组的回调与错误记录从 0 重新数。 */
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(queue_mem, 0, sizeof(queue_mem));
   memset(lists, 0, sizeof(lists));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_queue(queue_mem, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);
   CHECK(create_list(lists, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);
   CHECK(create_list(lists + LIST_MEM_U64, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == S_OK);

   /* 未关闭：整批拒绝，pfnSetErrorCb 收到 D3DDDIERR_DEVICEREMOVED（提交入口经
    * 这个回调只报 E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED 两种）。 */
   reset_list(lists, recorder_mem);
   submit_at = d3d12_fake_backend_queue_call_count();
   cb_at = d3d12_fake_rt_error_count(&rt);
   submit_lists(queue_mem, lists, 1);
   CHECK(d3d12_fake_backend_queue_call_count() == submit_at);
   CHECK(d3d12_fake_rt_error_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_error(&rt, cb_at) == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("is false"));

   /* 关闭后提交：交出的命令缓冲指针与取用时后端交回的相同。 */
   close_list(lists);
   acquire_at = 0;
   while (d3d12_fake_backend_cmd_call(acquire_at) != NULL &&
          strcmp(d3d12_fake_backend_cmd_call(acquire_at)->name,
                 "cmd:cmdbuf_acquire") != 0)
      acquire_at++;
   acquire = d3d12_fake_backend_cmd_call(acquire_at);
   CHECK(acquire != NULL);
   acquired_cmdbuf = acquire->cmdbuf;

   /* 上面那次拒绝把设备标成已移除；下一批要仍然提交，先清移除状态（只隔状态，
    * 断言不变）。 */
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_backend_reset();
   submit_lists(queue_mem, lists, 1);
   CHECK(d3d12_fake_backend_queue_call_count() == 1);
   submit = d3d12_fake_backend_queue_call(0);
   CHECK(submit != NULL && strcmp(submit->name, "queue:submit") == 0);
   CHECK(submit != NULL && submit->count == 1);
   CHECK(submit != NULL && submit->cmdbuf_values_count == 1);
   CHECK(submit != NULL && submit->cmdbuf_values[0] == acquired_cmdbuf);

   /* 出错的列表（closed 为假）与未关闭的列表混在一批：整批不交。 */
   d3d12_fake_backend_reset();
   reset_list(lists + LIST_MEM_U64, recorder_mem); /* 第二张录制后不关闭 */
   submit_at = d3d12_fake_backend_queue_call_count();
   cb_at = d3d12_fake_rt_error_count(&rt);
   submit_lists(queue_mem, lists, 2);
   CHECK(d3d12_fake_backend_queue_call_count() == submit_at);
   CHECK(d3d12_fake_rt_error_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_error(&rt, cb_at) == D3DDDIERR_DEVICEREMOVED);

   /* 列表的 QueueFlags 与队列不同：整批拒绝。 */
   destroy_list(lists + LIST_MEM_U64);
   memset(lists + LIST_MEM_U64, 0, LIST_MEM_U64 * sizeof(uint64_t));
   CHECK(create_list(lists + LIST_MEM_U64, D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   /* 新列表的状态还是 created，直接关闭会被拒绝（撞上 closed）；先复位到 recording
    * 再关闭，这一批才会真正因 QueueFlags 不符被拒。 */
   reset_list(lists + LIST_MEM_U64, recorder_mem);
   close_list(lists + LIST_MEM_U64);
   /* 上面那批混合非法把设备标成已移除；这一批要重新走校验拒绝（只隔状态，断言
    * 不变）。 */
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_backend_reset();
   submit_at = d3d12_fake_backend_queue_call_count();
   submit_lists(queue_mem, lists, 2);
   CHECK(d3d12_fake_backend_queue_call_count() == submit_at);

   /* 0 张：什么都不做。 */
   d3d12_fake_backend_reset();
   submit_lists(queue_mem, lists, 0);
   CHECK(d3d12_fake_backend_queue_call_count() == 0);

   destroy_list(lists);
   destroy_list(lists + LIST_MEM_U64);
   destroy_queue(queue_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* QueueFlags 是能力集。开发板实测：计算队列与计算列表是 0x6，计算列表的
 * 录制器是 0x7。走一遍建、复位、关闭、提交：
 *   - 录制器 0x7、列表 0x6、队列 0x6：复位与提交都成功，复位成功行写出两边
 *     的原值；
 *   - 录制器 0x7、列表 0x2：复位成功，列表与队列原值不同、类型相同，提交成功；
 *   - 录制器 0x4（复制）、列表 0x6：复位成功（复位不比对两边的 QueueFlags），
 *     复位成功行写出两边的原值；
 *   - 列表 0x4（复制，已录好关闭）交给队列 0x6：整批拒绝，行里有队列的原值。 */
static void
case_capability_sets(void)
{
   uint64_t lists[2 * LIST_MEM_U64];
   uint64_t copy_recorder[64];
   uint64_t *list_c6 = lists, *list_c2 = lists + LIST_MEM_U64;
   int submit_at, cb_at;
   char want[160];

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(copy_recorder, 0, sizeof(copy_recorder));
   memset(queue_mem, 0, sizeof(queue_mem));
   memset(lists, 0, sizeof(lists));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_queue(queue_mem, (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6) == S_OK);
   CHECK(create_list(list_c6, (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6) == S_OK);
   CHECK(create_list(list_c2, (D3D12DDI_COMMAND_QUEUE_FLAGS)0x2) == S_OK);

   /* 建成行：队列写类型名与原值，录制器与列表写原值。 */
   CHECK(sink_contains("created: type COMPUTE, queue flags 0x6, node mask"));
   snprintf(want, sizeof(want),
            "pfnCreateCommandRecorder: command recorder %p created: queue "
            "flags 0x7", (void *)recorder_mem);
   CHECK(sink_contains(want));
   snprintf(want, sizeof(want),
            "pfnCreateCommandList: command list %p created: type 0, queue "
            "flags 0x6,", (void *)list_c6);
   CHECK(sink_contains(want));
   CHECK(!sink_contains("rejected"));

   /* 两张列表依次录制、关闭（一个池同一时间只给一张列表录制），一批提交。 */
   reset_list(list_c6, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_c6) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   /* 复位成功行是关键行（这一类列表的第一次），末尾是两边的原值。 */
   snprintf(want, sizeof(want), "pfnResetCommandList: command list %p: ",
            (void *)list_c6);
   CHECK(sink_contains(want));
   CHECK(sink_contains(", recording, recorder QueueFlags=0x7, command list "
                       "QueueFlags=0x6"));
   close_list(list_c6);
   reset_list(list_c2, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_c2) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   close_list(list_c2);
   CHECK(!sink_contains("rejected"));

   /* 上一个用例（提交被拒）把设备标成已移除；本段核对成功提交，先清移除状态
    * （只隔状态，断言不变）。 */
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_backend_reset();
   cb_at = d3d12_fake_rt_error_count(&rt);
   submit_lists(queue_mem, lists, 2);
   CHECK(d3d12_fake_backend_queue_call_count() == 1);
   CHECK(d3d12_fake_backend_queue_call(0) != NULL &&
         d3d12_fake_backend_queue_call(0)->count == 2);
   CHECK(d3d12_fake_rt_error_count(&rt) == cb_at);
   CHECK(!sink_contains("rejected"));

   /* 复制录制器（0x4）给计算列表（0x6）复位：复位只从录制器取目标池，不比对
    * 两边的 QueueFlags（微软示例驱动的 Reset 同样不读录制器的 QueueFlags），
    * 复位成功、不报错，成功行写出两边的原值。 */
   CHECK(create_recorder_at(copy_recorder, D3D12DDI_COMMAND_QUEUE_FLAG_COPY) ==
         S_OK);
   set_recorder_target(copy_recorder, pool_mem);
   sink_reset();
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   reset_list(list_c6, copy_recorder);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_c6) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at);
   CHECK(sink_contains(", recording, recorder QueueFlags=0x4, command list "
                       "QueueFlags=0x6"));
   CHECK(!sink_contains("rejected"));
   close_list(list_c6);

   /* 复制列表（0x4）由复制录制器录好、关闭，再交给计算队列（0x6）：整批
    * 不交。 */
   destroy_list(list_c2);
   memset(list_c2, 0, LIST_MEM_U64 * sizeof(uint64_t));
   CHECK(create_list(list_c2, D3D12DDI_COMMAND_QUEUE_FLAG_COPY) == S_OK);
   reset_list(list_c2, copy_recorder);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_c2) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   close_list(list_c2);
   destroy_recorder(copy_recorder);
   d3d12_fake_backend_reset();
   sink_reset();
   submit_at = d3d12_fake_backend_queue_call_count();
   cb_at = d3d12_fake_rt_error_count(&rt);
   submit_lists(queue_mem, lists, 2);
   CHECK(d3d12_fake_backend_queue_call_count() == submit_at);
   CHECK(d3d12_fake_rt_error_count(&rt) == cb_at + 1);
   CHECK(sink_contains("command list 1 rejected: queue_flags=4 (does not "
                       "match the queue's QueueFlags), queue QueueFlags=0x6, "
                       "the batch is not submitted"));

   destroy_list(list_c6);
   destroy_list(list_c2);
   destroy_queue(queue_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 两个线程各用自己的池与列表录 200 次：不同池与列表之间没有共享状态，本模块
 * 不加锁。假后端的命令记录与假运行时的回调记录不加锁（它们假定前端单线程），
 * 用例在这一层把每次建拆配对串行化，只让两个线程的对象与私有内存保持并发。 */
static SRWLOCK list_conc_lock = SRWLOCK_INIT;

struct list_conc_arg {
   int fails;
};

static DWORD WINAPI
list_conc_thread(void *param)
{
   struct list_conc_arg *arg = param;
   uint64_t pool[64], recorder[64], list[LIST_MEM_U64];
   int i;

   for (i = 0; i < 200; i++) {
      HRESULT hr = S_OK;

      memset(pool, 0, sizeof(pool));
      memset(recorder, 0, sizeof(recorder));
      memset(list, 0, sizeof(list));

      AcquireSRWLockExclusive(&list_conc_lock);
      if (FAILED(create_pool_at(pool)))
         hr = E_FAIL;
      if (SUCCEEDED(hr) &&
          FAILED(create_recorder_at(recorder, D3D12DDI_COMMAND_QUEUE_FLAG_3D)))
         hr = E_FAIL;
      if (SUCCEEDED(hr))
         set_recorder_target(recorder, pool);
      if (SUCCEEDED(hr) && FAILED(create_list(list, D3D12DDI_COMMAND_QUEUE_FLAG_3D)))
         hr = E_FAIL;
      if (SUCCEEDED(hr))
         reset_list(list, recorder);
      if (SUCCEEDED(hr) &&
          d3d12_cmd_list_state((struct d3d12_cmd_list *)list) !=
             D3D12_CMD_LIST_STATE_RECORDING)
         hr = E_FAIL;
      if (SUCCEEDED(hr))
         close_list(list);
      if (SUCCEEDED(hr) &&
          d3d12_cmd_list_state((struct d3d12_cmd_list *)list) !=
             D3D12_CMD_LIST_STATE_CLOSED)
         hr = E_FAIL;
      destroy_list(list);
      destroy_recorder(recorder);
      destroy_pool(pool);
      ReleaseSRWLockExclusive(&list_conc_lock);

      if (FAILED(hr))
         arg->fails++;
   }
   return 0;
}

static void
case_concurrent(void)
{
   struct list_conc_arg a1 = { 0 }, a2 = { 0 };
   HANDLE t1, t2;
   int calls;

   d3d12_fake_backend_reset();
   sink_reset();

   t1 = CreateThread(NULL, 0, list_conc_thread, &a1, 0, NULL);
   t2 = CreateThread(NULL, 0, list_conc_thread, &a2, 0, NULL);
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
   /* 每线程 200 遍，每遍建池、取用、屏障、结束与拆池各一次：共
    * 2 × 200 × 5 = 2000 次后端调用；全部成功即建与拆一一配对。 */
   calls = d3d12_fake_backend_cmd_call_count();
   if (calls != 2000)
      fprintf(stderr, "backend cmd calls: %d\n", calls);
   CHECK(calls == 2000);
}

/* ---- ETW 标记（模块文档 rk3588gpu-win/docs/d3d12/integration/etw-markers/） --------------- */

/* 单测的时钟：固定值，用例自己拨（验 1000 ms 的重试间隔）。 */
static UINT64 marker_test_clock;

static UINT64
marker_test_now(void)
{
   return marker_test_clock;
}

/* 从 from 起第一条名字是 name 的命令调用下标；没有时返回 -1。 */
static int
next_cmd_call(int from, const char *name)
{
   int i;

   for (i = from; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         return i;
   }
   return -1;
}

/* 从 from 起第一条名字是 name 的内存调用下标；没有时返回 -1。 */
static int
next_memory_call(int from, const char *name)
{
   int i;

   for (i = from; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *call =
         d3d12_fake_backend_memory_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         return i;
   }
   return -1;
}

/* CommandListFlags 0x0、0x1、0x2、0x3 四种的建资源与标记路径：0x0 与 0x2 与
 * 改动前相同；0x1 建查询池、内嵌堆、缓冲并驻留一次，复位写开始时间戳，标记写
 * 下标 2 起的时间戳，关闭写下标 1 并复制，销毁按相反次序拆除；0x3 与 0x1 相同。 */
static void
case_marker_lists(void)
{
   const struct d3d12_fake_backend_cmd_call *call;
   const struct d3d12_fake_backend_memory_call *mem;
   const struct d3d12_fake_rt_allocation *alloc;
   const struct d3d12_fake_rt_residency *res;
   const struct d3d12_fake_rt_kt_call *kt;
   struct d3d12_cmd_list_marker_view view;
   UINT64 markers[3] = {0x0000000100000001ull, 0x0000000100000002ull,
                        0x0000000100000003ull};
   D3D12DDI_COMMAND_LIST_FLAGS plain_flags[2] = {
      (D3D12DDI_COMMAND_LIST_FLAGS)0x0,
      (D3D12DDI_COMMAND_LIST_FLAGS)0x2,
   };
   int alloc_before, kt_before, mem_before, res_before;
   int at, i, create_at, pool_at, buf_at;
   unsigned k;
   void *acquired = NULL;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);

   /* 0x0 与 0x2：不建任何资源，后端调用只有取用、关闭的屏障与结束。 */
   for (k = 0; k < 2; k++) {
      int alloc_at = d3d12_fake_rt_allocation_count(&rt);
      int call_at = d3d12_fake_backend_cmd_call_count();
      int close_at;
      int barrier_at;

      sink_reset();
      memset(list_mem, 0, sizeof(list_mem));
      CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                           D3D12DDI_COMMAND_QUEUE_FLAG_3D, plain_flags[k], 0, 1,
                           &rt) == S_OK);
      CHECK(d3d12_fake_rt_allocation_count(&rt) == alloc_at);
      CHECK(d3d12_fake_backend_cmd_call_count() == call_at);

      reset_list(list_mem, recorder_mem);
      CHECK(d3d12_fake_backend_cmd_call_count() == call_at + 1);
      call = d3d12_fake_backend_cmd_call(call_at);
      CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0);

      /* pfnSetMarker 只写那一行（sink_reset 已把"只写第一次"的登记清掉）。 */
      set_marker(list_mem, 0x1234ull);
      CHECK(sink_contains("pfnSetMarker: command list"));
      CHECK(sink_contains("marker 0x1234 ignored"));

      close_at = d3d12_fake_backend_cmd_call_count();
      close_list(list_mem);
      CHECK(d3d12_fake_backend_cmd_call_count() == close_at + 2);
      barrier_at = next_cmd_call(close_at, "cmd:barrier");
      CHECK(barrier_at >= 0);
      call = d3d12_fake_backend_cmd_call(barrier_at);
      CHECK(call != NULL &&
            call->src_stages == D3D12_CMD_STAGE_ALL_COMMANDS &&
            call->src_access == D3D12_CMD_ACCESS_MEMORY_WRITE);
      call = d3d12_fake_backend_cmd_call(close_at + 1);
      CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_end") == 0);
      destroy_list(list_mem);
   }

   /* 0x1：建成即建资源。 */
   alloc_before = d3d12_fake_rt_allocation_count(&rt);
   kt_before = d3d12_fake_rt_kt_call_count(&rt);
   mem_before = d3d12_fake_backend_memory_call_count();
   sink_reset();
   memset(list_mem, 0, sizeof(list_mem));
   create_at = d3d12_fake_backend_cmd_call_count();
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                        (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1,
                        &rt) == S_OK);
   CHECK(sink_contains("history buffer created: allocation 0x40000740, 1024 "
                       "timestamp slots"));

   /* 查询池：时间戳类、1024 个下标。 */
   pool_at = next_cmd_call(create_at, "cmd:query_pool_create");
   CHECK(pool_at >= 0);
   call = pool_at >= 0 ? d3d12_fake_backend_cmd_call(pool_at) : NULL;
   CHECK(call != NULL && call->size == D3D12_MARKER_TIMESTAMP_SLOTS);
   CHECK(call != NULL && call->query_kind == D3D12_QUERY_KIND_TIMESTAMP);

   /* 核心层分配：hResource 为空（驱动自建的内嵌堆），私有标志含历史缓冲位、
    * 不含 NO_CPU_VISIBLE，大小按 64 KiB 取整为 65536。 */
   CHECK(d3d12_fake_rt_allocation_count(&rt) == alloc_before + 1);
   alloc = d3d12_fake_rt_allocation(&rt, alloc_before);
   CHECK(alloc != NULL && strcmp(alloc->name, "pfnAllocateCb") == 0);
   CHECK(alloc != NULL && alloc->resource == NULL);
   CHECK(alloc != NULL && alloc->num_allocations == 1u);
   CHECK(alloc != NULL && (alloc->info_priv_flags & 0x40u) == 0x40u);
   CHECK(alloc != NULL && (alloc->info_priv_flags & 0x01u) == 0u);
   CHECK(alloc != NULL && alloc->info_size == 65536u);
   CHECK(alloc != NULL && alloc->allocation == 0x40000740u);

   /* 缓冲建在内嵌堆内存的偏移 0、大小 8208 上。 */
   buf_at = next_memory_call(mem_before, "buffer:create");
   CHECK(buf_at >= 0);
   mem = buf_at >= 0 ? d3d12_fake_backend_memory_call(buf_at) : NULL;
   CHECK(mem != NULL && mem->offset == 0u);
   CHECK(mem != NULL && mem->size == D3D12_MARKER_BUFFER_BYTES);
   CHECK(mem != NULL && mem->memory != NULL);

   /* 驻留一次：驱动自有分页队列（建一次）加一次 MakeResident（MustSucceed）。 */
   CHECK(d3d12_fake_rt_kt_call_count(&rt) == kt_before + 2);
   kt = d3d12_fake_rt_kt_call(&rt, kt_before);
   CHECK(kt != NULL && strcmp(kt->name, "pfnCreatePagingQueueCb") == 0);
   kt = d3d12_fake_rt_kt_call(&rt, kt_before + 1);
   CHECK(kt != NULL && strcmp(kt->name, "pfnMakeResidentCb") == 0);
   CHECK(kt != NULL && kt->num_allocations == 1u);
   CHECK(kt != NULL && kt->allocations[0] == 0x40000740u);
   CHECK(kt != NULL && kt->paging_queue == D3D12_FAKE_RT_PAGING_QUEUE);
   CHECK(kt != NULL && (kt->flags & 0x2u) == 0x2u);

   /* 标记数据经访问器交出（提交一侧用）：运行时命令列表句柄取建列表时的值（假运行时
    * 经这个句柄找回自己的记录，因此这句柄是假运行时对象自己的地址）。 */
   CHECK(d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list_mem,
                                    &view));
   CHECK(view.h_rt_command_list.handle == (void *)&rt);
   CHECK(view.count == 0u);
   CHECK(view.history);
   CHECK(view.map != NULL);
   CHECK(view.allocation == 0x40000740u);

   /* 复位（复位参数再一次带 ENABLE_MARKERS）：不再调 pfnAllocateCb，取下一条
    * 命令缓冲并写开始时间戳（下标 0）。 */
   at = d3d12_fake_backend_cmd_call_count();
   reset_list_flags(list_mem, recorder_mem,
                    (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == alloc_before + 1);
   i = next_cmd_call(at, "cmd:cmdbuf_acquire");
   CHECK(i >= 0);
   call = i >= 0 ? d3d12_fake_backend_cmd_call(i) : NULL;
   acquired = call != NULL ? call->cmdbuf : NULL;
   CHECK(acquired != NULL);
   i = next_cmd_call(at, "cmd:write_timestamp");
   CHECK(i >= 0);
   call = i >= 0 ? d3d12_fake_backend_cmd_call(i) : NULL;
   CHECK(call != NULL && call->index == D3D12_MARKER_START_INDEX);
   CHECK(call != NULL && call->cmdbuf == acquired);

   /* 三个标记：下标 2、3、4，不写"ignored"行。 */
   for (i = 0; i < 3; i++) {
      int at_marker = d3d12_fake_backend_cmd_call_count();

      set_marker(list_mem, markers[i]);
      CHECK(d3d12_fake_backend_cmd_call_count() == at_marker + 1);
      call = d3d12_fake_backend_cmd_call(at_marker);
      CHECK(call != NULL && strcmp(call->name, "cmd:write_timestamp") == 0);
      CHECK(call != NULL &&
            call->index == D3D12_MARKER_FIRST_MARKER_INDEX + (unsigned)i);
      CHECK(call != NULL && call->cmdbuf == acquired);
   }
   CHECK(!sink_contains("ignored"));
   CHECK(d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list_mem,
                                    &view));
   CHECK(view.count == 3u);
   CHECK(view.high == 1u);
   CHECK(view.lows[0] == 1u && view.lows[1] == 2u && view.lows[2] == 3u);

   /* 关闭：结束时间戳、一次复制（first 0、count 5、offset 16、stride 8）、复制
    * 之后的传输屏障、全局屏障、结束命令缓冲。 */
   at = d3d12_fake_backend_cmd_call_count();
   close_list(list_mem);
   CHECK(d3d12_fake_backend_cmd_call_count() == at + 5);
   i = next_cmd_call(at, "cmd:write_timestamp");
   CHECK(i >= 0);
   call = i >= 0 ? d3d12_fake_backend_cmd_call(i) : NULL;
   CHECK(call != NULL && call->index == D3D12_MARKER_END_INDEX);
   CHECK(call != NULL && call->cmdbuf == acquired);
   i = next_cmd_call(at, "cmd:copy_query_results");
   CHECK(i >= 0);
   call = i >= 0 ? d3d12_fake_backend_cmd_call(i) : NULL;
   CHECK(call != NULL && call->first == D3D12_MARKER_START_INDEX);
   CHECK(call != NULL && call->count == 5u);
   CHECK(call != NULL && call->offset == D3D12_MARKER_HEADER_BYTES);
   CHECK(call != NULL && call->stride == D3D12_MARKER_TIMESTAMP_BYTES);
   CHECK(call != NULL && call->dst_buffer != NULL);
   i = next_cmd_call(i + 1, "cmd:barrier");
   CHECK(i >= 0);
   call = i >= 0 ? d3d12_fake_backend_cmd_call(i) : NULL;
   CHECK(call != NULL && call->src_stages == D3D12_CMD_STAGE_ALL_TRANSFER);
   CHECK(call != NULL && call->src_access == D3D12_CMD_ACCESS_TRANSFER_WRITE);
   CHECK(call != NULL && call->dst_stages == D3D12_CMD_STAGE_ALL_TRANSFER);
   CHECK(call != NULL &&
         call->dst_access == (D3D12_CMD_ACCESS_TRANSFER_READ |
                              D3D12_CMD_ACCESS_TRANSFER_WRITE));
   i = next_cmd_call(i + 1, "cmd:barrier");
   CHECK(i >= 0);
   call = i >= 0 ? d3d12_fake_backend_cmd_call(i) : NULL;
   CHECK(call != NULL && call->src_stages == D3D12_CMD_STAGE_ALL_COMMANDS);
   i = next_cmd_call(i + 1, "cmd:cmdbuf_end");
   CHECK(i >= 0);

   /* 再复位：下标 0 重写、个数从 0 起，不再建资源。 */
   at = d3d12_fake_backend_cmd_call_count();
   reset_list_flags(list_mem, recorder_mem,
                    (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == alloc_before + 1);
   i = next_cmd_call(at, "cmd:write_timestamp");
   CHECK(i >= 0);
   call = i >= 0 ? d3d12_fake_backend_cmd_call(i) : NULL;
   CHECK(call != NULL && call->index == D3D12_MARKER_START_INDEX);
   CHECK(d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list_mem,
                                    &view));
   CHECK(view.count == 0u);

   /* 销毁：驱逐一次、拆缓冲、拆内嵌堆（解除映射与释放）、拆查询池。 */
   res_before = d3d12_fake_rt_residency_count(&rt);
   mem_before = d3d12_fake_backend_memory_call_count();
   at = d3d12_fake_backend_cmd_call_count();
   destroy_list(list_mem);
   CHECK(d3d12_fake_rt_residency_count(&rt) == res_before + 1);
   res = d3d12_fake_rt_residency(&rt, res_before);
   CHECK(res != NULL && strcmp(res->name, "pfnEvictCb") == 0);
   CHECK(res != NULL && res->num_allocations == 1u);
   CHECK(res != NULL && res->allocations[0] == 0x40000740u);
   mem = d3d12_fake_backend_memory_call(mem_before);
   CHECK(mem != NULL && strcmp(mem->name, "buffer:destroy") == 0);
   mem = d3d12_fake_backend_memory_call(mem_before + 1);
   CHECK(mem != NULL && strcmp(mem->name, "memory:unmap") == 0);
   mem = d3d12_fake_backend_memory_call(mem_before + 2);
   CHECK(mem != NULL && strcmp(mem->name, "memory:free") == 0);
   i = next_cmd_call(at, "cmd:query_pool_destroy");
   CHECK(i >= 0);

   /* 0x3 与 0x1 相同：建资源。 */
   d3d12_fake_rt_reset_records(&rt);
   memset(list_mem2, 0, sizeof(list_mem2));
   alloc_before = d3d12_fake_rt_allocation_count(&rt);
   CHECK(create_list_at(list_mem2, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                        (D3D12DDI_COMMAND_LIST_FLAGS)0x3, 0, 1,
                        &rt) == S_OK);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == alloc_before + 1);
   CHECK(next_cmd_call(0, "cmd:query_pool_create") >= 0);
   destroy_list(list_mem2);

   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 丢弃原因行的频次：每张列表第一次各写一行，同一张列表再出现只计数。两张
 * ENABLE_MARKERS 列表都记到溢出（各 1023 个标记），第二张再多记一次，核对
 * "已满"行恰好两行、不因进程级去重吞掉第二张列表的第一次；高位变化同样按列表
 * 各写一行。 */
static void
case_marker_drop_per_list(void)
{
   uint64_t list_a[LIST_MEM_U64];
   uint64_t list_b[LIST_MEM_U64];
   uint64_t list_c[LIST_MEM_U64];
   uint64_t list_d[LIST_MEM_U64];
   unsigned i;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);

   /* 已满：第一张列表记满之后再记一个。 */
   memset(list_a, 0, sizeof(list_a));
   CHECK(create_list_at(list_a, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                        (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1,
                        &rt) == S_OK);
   reset_list_flags(list_a, recorder_mem, (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   for (i = 0; i <= D3D12_MARKER_CAPACITY; i++)
      set_marker(list_a, (UINT64)(i + 1));
   CHECK(sink_count("markers already recorded") == 1);
   close_list(list_a);
   destroy_list(list_a);

   /* 第二张列表的第一次照样写；同一张再记一次只计数、不再写。 */
   memset(list_b, 0, sizeof(list_b));
   CHECK(create_list_at(list_b, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                        (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1,
                        &rt) == S_OK);
   reset_list_flags(list_b, recorder_mem, (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   for (i = 0; i <= D3D12_MARKER_CAPACITY; i++)
      set_marker(list_b, (UINT64)(i + 1));
   CHECK(sink_count("markers already recorded") == 2);
   set_marker(list_b, (UINT64)(D3D12_MARKER_CAPACITY + 2));
   CHECK(sink_count("markers already recorded") == 2);
   close_list(list_b);
   destroy_list(list_b);

   /* 高位变化：两张列表各写一行，同一张列表重复出现只计数。 */
   memset(list_c, 0, sizeof(list_c));
   CHECK(create_list_at(list_c, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                        (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1,
                        &rt) == S_OK);
   reset_list_flags(list_c, recorder_mem, (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   set_marker(list_c, 0x0000000100000001ull);
   set_marker(list_c, 0x0000000200000002ull);
   CHECK(sink_count("differs from") == 1);
   close_list(list_c);
   destroy_list(list_c);

   memset(list_d, 0, sizeof(list_d));
   CHECK(create_list_at(list_d, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                        (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1,
                        &rt) == S_OK);
   reset_list_flags(list_d, recorder_mem, (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   set_marker(list_d, 0x0000000100000001ull);
   set_marker(list_d, 0x0000000200000002ull);
   CHECK(sink_count("differs from") == 2);
   set_marker(list_d, 0x0000000200000003ull);
   CHECK(sink_count("differs from") == 2);
   close_list(list_d);
   destroy_list(list_d);

   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 建历史缓冲失败的两种返回码：查询池建了又拆，设备进入不可用；1000 ms 内建的
 * 第二张列表不再调 pfnAllocateCb，拨钟之后会调。0xC0000001 是开发板实测的
 * "没有 ETW 会话时系统回滚建分配"的返回码（11-26 kmtprobe histbuf）。 */
static void
case_marker_unavailable(void)
{
   HRESULT codes[2] = {0xC0000001l, E_OUTOFMEMORY};
   const char *texts[2] = {"failed 0xc0000001", "failed 0x8007000e"};
   uint64_t list2[LIST_MEM_U64];
   uint64_t list3[LIST_MEM_U64];
   unsigned k;
   int alloc_at;
   int i;
   HRESULT hr;

   d3d12_marker_set_clock_for_test(marker_test_now);
   marker_test_clock = 100000ull;

   for (k = 0; k < 2; k++) {
      /* 上一轮的失败把重试截止定在"那次尝试 + 1000 ms"；每一轮先把钟拨过它，
       * 第一张列表才会再尝试建（与真实时间里过了重试间隔相同）。 */
      marker_test_clock += D3D12_MARKER_RETRY_MS;
      d3d12_fake_backend_reset();
      d3d12_fake_rt_reset_records(&rt);
      d3d12_fake_backend_set_writable_mapping(1);
      d3d12_fake_rt_set_core_alloc_hr(&rt, codes[k]);
      sink_reset();

      memset(pool_mem, 0, sizeof(pool_mem));
      memset(recorder_mem, 0, sizeof(recorder_mem));
      memset(list_mem, 0, sizeof(list_mem));
      CHECK(create_pool_at(pool_mem) == S_OK);
      CHECK(create_recorder_at(recorder_mem,
                               D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
      set_recorder_target(recorder_mem, pool_mem);

      /* 第一次建：查询池建出、内嵌堆的分配失败，查询池按相反次序拆掉。 */
      alloc_at = d3d12_fake_rt_allocation_count(&rt);
      hr = create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                          D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                          (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1, &rt);
      CHECK(hr == S_OK);
      CHECK(d3d12_fake_rt_allocation_count(&rt) == alloc_at + 1);
      CHECK(sink_contains("history buffer unavailable"));
      CHECK(sink_contains("the embedded heap create"));
      CHECK(sink_contains(texts[k]));
      CHECK(next_cmd_call(0, "cmd:query_pool_create") >= 0);
      CHECK(next_cmd_call(0, "cmd:query_pool_destroy") >= 0);
      CHECK(next_memory_call(0, "buffer:create") < 0);
      CHECK(d3d12_fake_rt_kt_call_count(&rt) == 0);

      /* 同一"不可用"期间（1000 ms 内）建的第二张列表：不调 pfnAllocateCb，
       * 也不建查询池。 */
      memset(list2, 0, sizeof(list2));
      alloc_at = d3d12_fake_rt_allocation_count(&rt);
      i = d3d12_fake_backend_cmd_call_count();
      CHECK(create_list_at(list2, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                           D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                           (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1,
                           &rt) == S_OK);
      CHECK(d3d12_fake_rt_allocation_count(&rt) == alloc_at);
      CHECK(d3d12_fake_backend_cmd_call_count() == i);

      /* 拨钟到 1000 ms：第三张又尝试建（失败，只计数，不再写原因行）。 */
      marker_test_clock += D3D12_MARKER_RETRY_MS;
      memset(list3, 0, sizeof(list3));
      alloc_at = d3d12_fake_rt_allocation_count(&rt);
      CHECK(create_list_at(list3, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                           D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                           (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1,
                           &rt) == S_OK);
      CHECK(d3d12_fake_rt_allocation_count(&rt) == alloc_at + 1);
      CHECK(sink_count("history buffer unavailable") == 1);

      destroy_list(list_mem);
      destroy_list(list2);
      destroy_list(list3);
      destroy_recorder(recorder_mem);
      destroy_pool(pool_mem);
   }

   /* 恢复：返回码回到成功、钟回真实时间。 */
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   marker_test_clock += D3D12_MARKER_RETRY_MS;
   d3d12_marker_set_clock_for_test(NULL);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 判定为关（RK_D3D12_MARKERS=0，经单测的能力开关钩子）：0x1 的列表不建资源，
 * 写一行原因，pfnSetMarker 只写那一行。为让适配器按关的判定打开，本用例重建
 * 一次适配器与设备（适配器的能力快照只在 OpenAdapter12 时读）。 */
static const struct d3d12_caps_switches caps_markers_off = {
   NULL, NULL, NULL, NULL, NULL, NULL, NULL, "0",
};

static void
case_marker_off(void)
{
   const struct d3d12_fake_backend_cmd_call *call;
   int at;

   d3d12_caps_set_test_switches(&caps_markers_off);
   destroy_device();
   create_device();
   setup_table();

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);

   at = d3d12_fake_backend_cmd_call_count();
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                        (D3D12DDI_COMMAND_LIST_FLAGS)0x1, 0, 1,
                        &rt) == S_OK);
   CHECK(sink_contains("no timestamp pool or history buffer is created"));
   CHECK(d3d12_fake_backend_cmd_call_count() == at);
   CHECK(d3d12_fake_rt_allocation_count(&rt) == 0);
   CHECK(d3d12_fake_rt_kt_call_count(&rt) == 0);

   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_fake_backend_cmd_call_count() == at + 1);
   call = d3d12_fake_backend_cmd_call(at);
   CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0);
   CHECK(next_cmd_call(at, "cmd:write_timestamp") < 0);

   set_marker(list_mem, 0x1234ull);
   CHECK(sink_contains("marker 0x1234 ignored"));

   at = d3d12_fake_backend_cmd_call_count();
   close_list(list_mem);
   CHECK(d3d12_fake_backend_cmd_call_count() == at + 2);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);

   d3d12_caps_set_test_switches(&caps_defaults);
   d3d12_fake_backend_set_writable_mapping(0);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();

   /* 标记的完整生命周期放在最前：设备上第一个带标记的列表在这里建出驱动自有的
    * 分页队列（之后建的标记列表不会再建一次）。 */
   case_marker_lists();
   case_marker_drop_per_list();
   case_table_and_size();
   case_create_and_table_callback();
   case_create_types();
   case_lifecycle();
   case_protected_session();
   case_reset_failures();
   case_acquire_fail();
   case_pool_destroyed_first();
   case_state_hooks();
   case_reject_lines_per_entry();
   case_error_reported_once();
   case_set_predication();
   case_root_arguments();
   case_graphics_root_arguments();
   case_submit();
   case_capability_sets();
   case_concurrent();
   case_marker_unavailable();
   case_marker_off();

   destroy_device();

   if (fails != 0) {
      fprintf(stderr, "d3d12_cmd_list_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_cmd_list_test: ok\n");
   return 0;
}
