/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令池与命令录制器对象的单测（meson test，套件 d3d12，名称按被测模块的文档
 * 号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_command_lists 装进设备核心表之后调用，与运行时走的
 * 是同一条路：命令池四项（下标 29～32）与命令录制器四项（下标 92～95），以及
 * 命令列表一方用的取用、结束与解除登记入口。设备用假后端与假运行时建出：PC 上
 * 没有本驱动的适配器，真的 PanVK 命令池无法创建（模块文档
 * rk3588gpu-win/docs/d3d12/commands/allocators/）。
 *
 * 用例与模块文档逐条对应：
 *   1. 按区填表：八个设备核心表项非空；私有内存返回对象字节数；描述为空时返回 0
 *      并写一行原因。
 *   2. 建拆：PoolFlags=0 建出（开发板实测运行时在建设备期间建一个池，参数未
 *      记录）；后端收到建池与拆池各一次；建成行与销毁行；两条链表为空；计数
 *      归零。
 *   3. 拒绝：PoolFlags 的"未定"取值 1 与 0x80000000 各拒绝一次（返回 E_INVALIDARG、
 *      没有调后端、原因行）；QueueFlags 的 0、3、8、0x80 与 RecorderFlags 的 1
 *      各拒绝一次。
 *   4. 录制器：建拆与目标池——设目标池、换目标池、清除目标（空句柄）、对没有
 *      建出的池设目标被拒并保持原目标；d3d12_cmd_recorder_target_pool 与
 *      d3d12_cmd_recorder_queue_flags 的取值随之核对。池销毁清掉仍以它为目标
 *      的录制器的目标、通知登记的列表；池的私有内存销毁后被改写时录制器不再
 *      读它；录制器先销毁时池销毁不碰录制器的内存。
 *   5. 取用与两条链表：取用先走空闲链表（后端收到复用句柄）、没有时分配新的
 *      （复用句柄为空）；取用之后"已用"链表一条、登记是本列表；第二张列表从
 *      同一池取用被拒（E_INVALIDARG、链表不变）；结束后命令缓冲留在"已用"
 *      链表、登记清空。
 *   6. 池复位：复位经后端一次（次序：建池、取用、结束、复位），"已用"整体移入
 *      "空闲"；下次取用复用同一句柄；录制中复位被拒，后端没有收到复位。
 *   7. 失败注入：后端建池失败回它的 HRESULT，随后拆池一次，后端建与拆次数
 *      相等；后端取用失败回它的 HRESULT，空闲链表把句柄放回、"已用"不变。
 *   8. 空参数：设备、私有内存、描述指针各为空一次；销毁与复位没有建出的对象
 *      只写一行原因。
 *   9. 取用登记为空：recording_list 传 NULL 被拒（E_INVALIDARG、写一行原因、
 *      同一原因只写第一次），后端没有收到取用，两条链表与登记不变。
 *   10. 两个线程各用自己的池建拆 200 次：400 次建、400 次拆，全部成功。
 *   11. 临时缓冲：对齐与线性分配（同一块里接着上次的末尾）、跨块、比一块大的
 *      请求单独一块、复位之后回到起点并复用已有的块（大于一块的请求也复用）、
 *      对齐与大小的边界（65536）、建块的导入与建缓冲两处失败注入（建拆次数
 *      相等、分配计数回到基线）、参数逐个拒绝（size 为 0、align 的"未定"
 *      取值、输出指针为空、取整溢出、池没有建出）。
 *   12. 遮挡查询池与流输出统计查询池：一组一池 256 个槽，第 257 个槽新建第二个
 *      池并从它的第 0 槽给出；建池参数是这一组的种类、256 个槽、统计位 0，每池
 *      建后整池复位一次；池复位之后各组从自己的第一个池的第 0 槽重新开始；命令池
 *      复位时各池在主机上整池复位（失败时分配位置与槽数都不动并写一行原因）；
 *      建池与整池复位失败各回后端的 HRESULT、写一行原因且下次重试；命令池销毁
 *      逐一拆池；参数逐个拒绝（含种类不是这两组之一）。
 *   13. 两组各自独立：两种种类各取 257 个槽（各建 2 个池），后端记录的建池种类
 *      依次是遮挡与流输出统计；复位之后两种都从各自第一个池的第 0 槽开始；销毁
 *      拆掉 4 个池。
 */
// 文档：D12-CMD-ALLOC

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_pool.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap_rules.h"
#include "d3d12_log.h"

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

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;

static struct d3d12_device_live_counts baseline;

/* 运行时给的池与录制器私有内存。对象大小由 private_size 回答，这里给足并核对
 * 够用。 */
static uint64_t pool_mem[64];
static uint64_t pool_mem2[64];
static uint64_t recorder_mem[64];

/* 登记为"正在录制"的列表：本组只测池一方，不建真的命令列表。两块全零的内存
 * 充当两张没有建出的列表（魔数为 0）：池销毁时经 d3d12_cmd_list_pool_destroyed
 * 通知登记的列表，没有建出的列表只写一行原因、内存不被改写。 */
static uint64_t test_list_a_mem[8];
static uint64_t test_list_b_mem[8];
#define TEST_LIST_A ((struct d3d12_cmd_list *)test_list_a_mem)
#define TEST_LIST_B ((struct d3d12_cmd_list *)test_list_b_mem)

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
   d3d12_ddi_area_command_lists(&table_list);
}

static struct d3d12_device_live_counts
live_counts(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts;
}

/* ---- 建拆池与录制器的辅助 -------------------------------------------------- */

static HRESULT
create_pool_at(uint64_t *mem, D3D12DDI_COMMAND_POOL_FLAGS pool_flags)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.PoolFlags = pool_flags;
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   return core_table.pfnCreateCommandPool(hDevice, &args, hPool);
}

static HRESULT
create_pool(uint64_t *mem)
{
   return create_pool_at(mem, D3D12DDI_COMMAND_POOL_FLAG_NONE);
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

static void
reset_pool(uint64_t *mem)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   core_table.pfnResetCommandPool(hDevice, hPool);
}

static HRESULT
create_recorder_at(uint64_t *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                   D3D12DDI_COMMAND_RECORDER_FLAGS recorder_flags)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.QueueFlags = queue_flags;
   args.RecorderFlags = recorder_flags;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   return core_table.pfnCreateCommandRecorder(hDevice, &args, hRecorder);
}

static HRESULT
create_recorder(uint64_t *mem)
{
   return create_recorder_at(mem, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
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
set_recorder_target(uint64_t *recorder, void *pool)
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

/* 命令列表一方的入口：pool 参数取池对象的地址（查询函数收同一个地址）。 */
static struct d3d12_cmd_pool *
as_pool(uint64_t *mem)
{
   return (struct d3d12_cmd_pool *)mem;
}

static struct d3d12_cmd_recorder *
as_recorder(uint64_t *mem)
{
   return (struct d3d12_cmd_recorder *)mem;
}

/* 后端记录里某个名字的调用条数。 */
static int
backend_calls(const char *name)
{
   int i, count = 0;

   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

/* 内存一节记录里某个名字的调用条数，以及第一条同名记录（没有时为空）。临时
 * 缓冲的块由导入与建缓冲两项建出，拆块由拆缓冲与释放两项，用例按条数核对建拆
 * 配对。 */
static int
memory_calls(const char *name)
{
   int i, count = 0;

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *call =
         d3d12_fake_backend_memory_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_memory_call *
memory_call_named(const char *name, int nth)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *call =
         d3d12_fake_backend_memory_call(i);

      if (call != NULL && strcmp(call->name, name) == 0) {
         if (nth == 0)
            return call;
         nth--;
      }
   }
   return NULL;
}

/* 命令调用记录里第 nth 条（从 0 起）名为 name 的记录，以及它在这批记录里的
 * 序号；没有时记录为空、序号为 -1。遮挡查询池的用例按名字取记录，不受建命令池
 * 与拆命令池两条记录的次序影响。 */
static const struct d3d12_fake_backend_cmd_call *
cmd_call_named(const char *name, int nth, int *out_index)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0) {
         if (nth == 0) {
            if (out_index != NULL)
               *out_index = i;
            return call;
         }
         nth--;
      }
   }
   if (out_index != NULL)
      *out_index = -1;
   return NULL;
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_and_size(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&pool_args, 0, sizeof(pool_args));
   memset(&recorder_args, 0, sizeof(recorder_args));
   recorder_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;

   CHECK(core_table.pfnCalcPrivateCommandPoolSize != NULL);
   CHECK(core_table.pfnCreateCommandPool != NULL);
   CHECK(core_table.pfnDestroyCommandPool != NULL);
   CHECK(core_table.pfnResetCommandPool != NULL);
   CHECK(core_table.pfnCalcPrivateCommandRecorderSize != NULL);
   CHECK(core_table.pfnCreateCommandRecorder != NULL);
   CHECK(core_table.pfnDestroyCommandRecorder != NULL);
   CHECK(core_table.pfnCommandRecorderSetCommandPoolAsTarget != NULL);

   CHECK(d3d12_cmd_pool_private_size() <= sizeof(pool_mem));
   CHECK(d3d12_cmd_recorder_private_size() <= sizeof(recorder_mem));
   CHECK(core_table.pfnCalcPrivateCommandPoolSize(hDevice, &pool_args) ==
         d3d12_cmd_pool_private_size());
   CHECK(core_table.pfnCalcPrivateCommandRecorderSize(hDevice,
                                                      &recorder_args) ==
         d3d12_cmd_recorder_private_size());

   sink_reset();
   CHECK(core_table.pfnCalcPrivateCommandPoolSize(hDevice, NULL) == 0);
   CHECK(core_table.pfnCalcPrivateCommandRecorderSize(hDevice, NULL) == 0);
   CHECK(sink_contains("pfnCalcPrivateCommandPoolSize"));
   CHECK(sink_contains("pArgs is NULL"));
   CHECK(sink_contains("pfnCalcPrivateCommandRecorderSize"));
}

static void
case_pool_create_destroy(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   char want[96];
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   /* 开发板实测：运行时在建设备期间建一个命令池，参数没有记录，按 PoolFlags=0
    * 输入（头文件只有 NONE 一个取值）。 */
   hr = create_pool(pool_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_cmd_pool_is_created(pool));
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_used_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_list(pool) == NULL);

   CHECK(backend_calls("cmd:pool_create") == 1);
   call = d3d12_fake_backend_cmd_call(0);
   CHECK(call != NULL && strcmp(call->name, "cmd:pool_create") == 0);
   CHECK(call != NULL && call->pool != NULL);

   /* 建成行（进程内第一次写关键行）。池不记五类未释放计数。 */
   snprintf(want, sizeof(want), "pfnCreateCommandPool: command pool %p created",
            (void *)pool);
   CHECK(sink_contains(want));
   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);

   destroy_pool(pool_mem);
   CHECK(!d3d12_cmd_pool_is_created(pool));
   CHECK(backend_calls("cmd:pool_create") == 1);
   CHECK(backend_calls("cmd:pool_destroy") == 1);
   call = d3d12_fake_backend_cmd_call(1);
   CHECK(call != NULL && strcmp(call->name, "cmd:pool_destroy") == 0);
   snprintf(want, sizeof(want),
            "pfnDestroyCommandPool: command pool %p destroyed: acquired 0, "
            "resets 0", (void *)pool);
   CHECK(sink_contains(want));

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

/* PoolFlags 的"未定"取值：头文件只有 NONE=0 一个取值，其余逐个输入都被拒
 * （单测要求：按 SDK 头文件把"未定"的取值各输入一遍）。 */
static void
case_pool_flags_undefined(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   hr = create_pool_at(pool_mem, (D3D12DDI_COMMAND_POOL_FLAGS)1);
   CHECK(hr == E_INVALIDARG);
   CHECK(!d3d12_cmd_pool_is_created(pool));
   CHECK(backend_calls("cmd:pool_create") == 0);
   CHECK(sink_contains("PoolFlags=1"));
   CHECK(sink_contains("is not D3D12DDI_COMMAND_POOL_FLAG_NONE"));

   /* 第二次同一原因只计数，不再写行（另一个"未定"取值，同一原因短语）；两次
    * 在同一个日志窗口里，不先清计数器。 */
   hr = create_pool_at(pool_mem, (D3D12DDI_COMMAND_POOL_FLAGS)0x80000000);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_count("PoolFlags=") == 1);
   CHECK(sink_count("is not D3D12DDI_COMMAND_POOL_FLAG_NONE") == 1);
   CHECK(backend_calls("cmd:pool_create") == 0);

   after = live_counts();
   CHECK(after.allocations == before.allocations);

   /* 销毁没有建出的对象：只写一行原因，没有后端调用。 */
   sink_reset();
   destroy_pool(pool_mem);
   CHECK(sink_contains("pfnDestroyCommandPool: command pool"));
   CHECK(sink_contains("was not created"));
   CHECK(backend_calls("cmd:pool_destroy") == 0);
}

static void
case_recorder_create_destroy(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_cmd_recorder *recorder = as_recorder(recorder_mem);
   char want[128];
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(recorder_mem, 0, sizeof(recorder_mem));

   hr = create_recorder(recorder_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_cmd_recorder_is_created(recorder));
   CHECK(d3d12_cmd_recorder_target_pool(recorder) == NULL);
   CHECK(d3d12_cmd_recorder_queue_flags(recorder) ==
         D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE);
   snprintf(want, sizeof(want),
            "pfnCreateCommandRecorder: command recorder %p created: "
            "queue flags 0x2", (void *)recorder);
   CHECK(sink_contains(want));

   /* 录制器没有后端对象，销毁前后端调用条数不变。 */
   destroy_recorder(recorder_mem);
   CHECK(!d3d12_cmd_recorder_is_created(recorder));
   CHECK(d3d12_cmd_recorder_queue_flags(recorder) ==
         (D3D12DDI_COMMAND_QUEUE_FLAGS)0);
   snprintf(want, sizeof(want),
            "pfnDestroyCommandRecorder: command recorder %p destroyed",
            (void *)recorder);
   CHECK(sink_contains(want));

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

/* QueueFlags 是能力集：三类位的组合都建出，对象记下原值，建成行写原值。0x6 是
 * 开发板实测的计算队列取值，录制器 [推断] 同为 0x6；0x7 与 0x4 是 [推断] 的
 * 直接与复制；0x3、0x5 是其余的组合。视频位恰有一个时同样建出：0x10、0x40 是
 * 解码与编码，0x16 是解码位加计算与复制（附带位），按视频类收下。 */
static void
case_recorder_capability_sets(void)
{
   static const unsigned sets[] = { 0x6, 0x7, 0x4, 0x3, 0x5, 0x10, 0x40, 0x16 };
   struct d3d12_cmd_recorder *recorder = as_recorder(recorder_mem);
   char want[128];
   unsigned i;

   for (i = 0; i < sizeof(sets) / sizeof(sets[0]); i++) {
      d3d12_fake_backend_reset();
      sink_reset();
      memset(recorder_mem, 0, sizeof(recorder_mem));

      CHECK(create_recorder_at(recorder_mem,
                               (D3D12DDI_COMMAND_QUEUE_FLAGS)sets[i],
                               D3D12DDI_COMMAND_RECORDER_FLAG_NONE) == S_OK);
      CHECK(d3d12_cmd_recorder_is_created(recorder));
      CHECK((unsigned)d3d12_cmd_recorder_queue_flags(recorder) == sets[i]);
      snprintf(want, sizeof(want),
               "pfnCreateCommandRecorder: command recorder %p created: "
               "queue flags 0x%x", (void *)recorder, sets[i]);
      CHECK(sink_contains(want));
      CHECK(!sink_contains("rejected"));
      destroy_recorder(recorder_mem);
   }
}

/* 录制器参数的拒绝：QueueFlags 与 RecorderFlags 各取"未定/不合格"的取值。
 * 各原因第一次写行（原因行由命令池与队列的纯函数用例逐值核对，这里
 * 核对对象行为：返回值、没有建出）。 */
static void
case_recorder_rejections(void)
{
   static const D3D12DDI_COMMAND_QUEUE_FLAGS flags[4] = {
      (D3D12DDI_COMMAND_QUEUE_FLAGS)0,          /* 空集：没有队列类型 */
      (D3D12DDI_COMMAND_QUEUE_FLAGS)0x30,       /* 两个视频位：没有唯一类型 */
      (D3D12DDI_COMMAND_QUEUE_FLAGS)0x8,        /* PAGING */
      (D3D12DDI_COMMAND_QUEUE_FLAGS)0x80,       /* 头文件没有的位 */
   };
   struct d3d12_cmd_recorder *recorder = as_recorder(recorder_mem);
   int i;
   HRESULT hr;

   for (i = 0; i < 4; i++) {
      d3d12_fake_backend_reset();
      sink_reset();
      memset(recorder_mem, 0, sizeof(recorder_mem));

      hr = create_recorder_at(recorder_mem, flags[i],
                              D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
      CHECK(hr == E_INVALIDARG);
      CHECK(!d3d12_cmd_recorder_is_created(recorder));
      CHECK(sink_contains("QueueFlags="));
   }

   /* RecorderFlags 取"未定"取值 1。 */
   sink_reset();
   hr = create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                           (D3D12DDI_COMMAND_RECORDER_FLAGS)1);
   CHECK(hr == E_INVALIDARG);
   CHECK(!d3d12_cmd_recorder_is_created(recorder));
   CHECK(sink_contains("RecorderFlags=1"));
   CHECK(sink_contains("is not D3D12DDI_COMMAND_RECORDER_FLAG_NONE"));
}

static void
case_recorder_target(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct d3d12_cmd_pool *pool2 = as_pool(pool_mem2);
   struct d3d12_cmd_recorder *recorder = as_recorder(recorder_mem);

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(pool_mem2, 0, sizeof(pool_mem2));
   memset(recorder_mem, 0, sizeof(recorder_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(create_pool(pool_mem2) == S_OK);
   CHECK(create_recorder(recorder_mem) == S_OK);
   CHECK(d3d12_cmd_recorder_target_pool(recorder) == NULL);

   /* 设目标池：查询返回同一个池。 */
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(d3d12_cmd_recorder_target_pool(recorder) == pool);

   /* 换目标池。 */
   set_recorder_target(recorder_mem, pool_mem2);
   CHECK(d3d12_cmd_recorder_target_pool(recorder) == pool2);

   /* 对没有建出的池设目标：写原因、保持原目标。 */
   sink_reset();
   destroy_pool(pool_mem);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(d3d12_cmd_recorder_target_pool(recorder) == pool2);
   CHECK(sink_contains("pfnCommandRecorderSetCommandPoolAsTarget: command "
                       "pool"));
   CHECK(sink_contains("was not created"));

   /* 空句柄按清除目标处理。 */
   set_recorder_target(recorder_mem, NULL);
   CHECK(d3d12_cmd_recorder_target_pool(recorder) == NULL);

   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem2);
}

/* 池销毁之后录制器与登记的列表都不再持有池指针：
 *   - 两个录制器以同一个池为目标、一个改指别的池：池销毁清掉仍指向它的那个
 *     录制器的目标，改指别处的不动；
 *   - 池的私有内存在销毁之后被改写（运行时释放后复用），录制器查询目标仍返回
 *     NULL、销毁录制器不读那块内存；
 *   - 录制器先于目标池销毁：之后池销毁不碰录制器的私有内存；
 *   - 有列表登记为正在录制时销毁池：池一方通知列表（没有建出的列表只写一行
 *     原因），全零的列表内存保持全零。 */
static void
case_pool_destroy_clears_targets(void)
{
   uint64_t recorder2_mem[64];
   uint64_t poison[64];
   void *cmdbuf = NULL;
   unsigned i;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(pool_mem2, 0, sizeof(pool_mem2));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(recorder2_mem, 0, sizeof(recorder2_mem));
   memset(test_list_a_mem, 0, sizeof(test_list_a_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(create_pool(pool_mem2) == S_OK);
   CHECK(create_recorder(recorder_mem) == S_OK);
   CHECK(create_recorder(recorder2_mem) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   set_recorder_target(recorder2_mem, pool_mem);
   set_recorder_target(recorder2_mem, pool_mem2);
   /* 同一个池设两次：链表里仍只有一项（池销毁只清一次）。 */
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(d3d12_cmd_recorder_target_pool(as_recorder(recorder_mem)) ==
         as_pool(pool_mem));

   CHECK(d3d12_cmd_pool_acquire(as_pool(pool_mem), TEST_LIST_A, &cmdbuf) ==
         S_OK);
   sink_reset();
   destroy_pool(pool_mem);
   CHECK(d3d12_cmd_recorder_target_pool(as_recorder(recorder_mem)) == NULL);
   CHECK(d3d12_cmd_recorder_target_pool(as_recorder(recorder2_mem)) ==
         as_pool(pool_mem2));
   CHECK(sink_contains("which was not created, nothing is cleared"));
   for (i = 0; i < sizeof(test_list_a_mem) / sizeof(test_list_a_mem[0]); i++)
      CHECK(test_list_a_mem[i] == 0);

   /* 运行时释放后复用池的私有内存：录制器不再读它。 */
   memset(pool_mem, 0xCD, sizeof(pool_mem));
   CHECK(d3d12_cmd_recorder_target_pool(as_recorder(recorder_mem)) == NULL);
   destroy_recorder(recorder_mem);
   memset(pool_mem, 0, sizeof(pool_mem));

   /* 录制器先于目标池销毁：池销毁不碰录制器的内存。 */
   destroy_recorder(recorder2_mem);
   memset(recorder2_mem, 0xCD, sizeof(recorder2_mem));
   memcpy(poison, recorder2_mem, sizeof(poison));
   destroy_pool(pool_mem2);
   CHECK(memcmp(poison, recorder2_mem, sizeof(poison)) == 0);
   CHECK(backend_calls("cmd:pool_destroy") == 2);
}

static void
case_acquire_and_lists(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   void *first_cmdbuf = NULL, *second_cmdbuf = NULL;
   struct d3d12_cmd_list *list_a = TEST_LIST_A;
   struct d3d12_cmd_list *list_b = TEST_LIST_B;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);

   /* 第一次取用：空闲链表为空，后端收到复用句柄为空、分配新的。 */
   hr = d3d12_cmd_pool_acquire(pool, list_a, &first_cmdbuf);
   CHECK(hr == S_OK);
   CHECK(first_cmdbuf != NULL);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_list(pool) == list_a);
   CHECK(backend_calls("cmd:cmdbuf_acquire") == 1);
   call = d3d12_fake_backend_cmd_call(1);
   CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0);
   CHECK(call != NULL && call->reuse == NULL);
   CHECK(call != NULL && call->cmdbuf == first_cmdbuf);

   /* 第二张列表从同一池取用：写原因被拒，链表与登记不变。 */
   sink_reset();
   hr = d3d12_cmd_pool_acquire(pool, list_b, &second_cmdbuf);
   CHECK(hr == E_INVALIDARG);
   CHECK(second_cmdbuf == NULL);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_recording_list(pool) == list_a);
   CHECK(backend_calls("cmd:cmdbuf_acquire") == 1);
   CHECK(sink_contains("already recording for command list"));

   /* 结束第一张：后端收到结束一次；命令缓冲留在"已用"链表，登记清空。 */
   hr = d3d12_cmd_pool_recording_end(pool, first_cmdbuf);
   CHECK(hr == S_OK);
   CHECK(backend_calls("cmd:cmdbuf_end") == 1);
   call = d3d12_fake_backend_cmd_call(2);
   CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_end") == 0);
   CHECK(call != NULL && call->cmdbuf == first_cmdbuf);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_recording_list(pool) == NULL);

   /* 第二次取用（列表 B）：空闲链表还没有（没有复位），分配新的。 */
   hr = d3d12_cmd_pool_acquire(pool, list_b, &second_cmdbuf);
   CHECK(hr == S_OK);
   CHECK(second_cmdbuf != NULL);
   CHECK(d3d12_cmd_pool_used_count(pool) == 2);
   CHECK(d3d12_cmd_pool_recording_list(pool) == list_b);
   CHECK(backend_calls("cmd:cmdbuf_acquire") == 2);

   destroy_pool(pool_mem);
}

/* 复位前后两条链表与后端调用次序：取用、结束、复位、复用同一句柄。 */
static void
case_reset_pool(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   void *first_cmdbuf = NULL, *second_cmdbuf = NULL;
   struct d3d12_cmd_list *list_a = TEST_LIST_A;
   struct d3d12_cmd_list *list_b = TEST_LIST_B;
   int i, create_at = -1, acquire_at = -1, end_at = -1, reset_at = -1;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   hr = d3d12_cmd_pool_acquire(pool, list_a, &first_cmdbuf);
   CHECK(hr == S_OK);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);

   hr = d3d12_cmd_pool_recording_end(pool, first_cmdbuf);
   CHECK(hr == S_OK);

   /* 复位："已用"整体移入"空闲"。 */
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_used_count(pool) == 0);
   CHECK(d3d12_cmd_pool_free_count(pool) == 1);
   CHECK(backend_calls("cmd:pool_reset") == 1);

   /* 再次取用：后端收到复用句柄，交回同一个句柄。 */
   hr = d3d12_cmd_pool_acquire(pool, list_b, &second_cmdbuf);
   CHECK(hr == S_OK);
   CHECK(second_cmdbuf == first_cmdbuf);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_list(pool) == list_b);
   call = NULL;
   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && strcmp(c->name, "cmd:cmdbuf_acquire") == 0 &&
          c->reuse == first_cmdbuf)
         call = c;
   }
   CHECK(call != NULL && call->cmdbuf == second_cmdbuf);

   /* 后端调用次序：建池、取用、结束、复位、复用取用。 */
   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c == NULL)
         continue;
      if (strcmp(c->name, "cmd:pool_create") == 0 && create_at < 0)
         create_at = i;
      if (strcmp(c->name, "cmd:cmdbuf_acquire") == 0 && acquire_at < 0)
         acquire_at = i;
      if (strcmp(c->name, "cmd:cmdbuf_end") == 0 && end_at < 0)
         end_at = i;
      if (strcmp(c->name, "cmd:pool_reset") == 0 && reset_at < 0)
         reset_at = i;
   }
   CHECK(create_at < acquire_at && acquire_at < end_at && end_at < reset_at);

   destroy_pool(pool_mem);
}

/* 池在有列表正在录制时被复位：写一行原因、不复位、链表不变。 */
static void
case_reset_while_recording(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *cmdbuf = NULL;
   struct d3d12_cmd_list *list_a = TEST_LIST_A;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, list_a, &cmdbuf) == S_OK);

   sink_reset();
   reset_pool(pool_mem);
   CHECK(backend_calls("cmd:pool_reset") == 0);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_list(pool) == list_a);
   CHECK(sink_contains("pfnResetCommandPool: command pool"));
   CHECK(sink_contains("is recording for command list"));

   destroy_pool(pool_mem);
}

/* 结束之后只解除登记的入口：登记不是这张列表时链表与登记都不动。 */
static void
case_release_recording(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *cmdbuf = NULL;
   struct d3d12_cmd_list *list_a = TEST_LIST_A;
   struct d3d12_cmd_list *list_b = TEST_LIST_B;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, list_a, &cmdbuf) == S_OK);

   /* 别的列表来解除：登记保持。 */
   d3d12_cmd_pool_release_recording(pool, list_b);
   CHECK(d3d12_cmd_pool_recording_list(pool) == list_a);

   /* 本列表解除：登记清空，链表不变，没有后端调用。 */
   d3d12_cmd_pool_release_recording(pool, list_a);
   CHECK(d3d12_cmd_pool_recording_list(pool) == NULL);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(backend_calls("cmd:cmdbuf_end") == 0);

   destroy_pool(pool_mem);
}

/* 后端建池失败：回它的 HRESULT，随后拆池一次，后端建与拆次数相等；销毁没有
 * 建出的对象只写原因。 */
static void
case_pool_create_backend_failure(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   d3d12_fake_backend_fail_cmd_pool_create(E_OUTOFMEMORY);
   hr = create_pool(pool_mem);
   d3d12_fake_backend_fail_cmd_pool_create(S_OK);
   CHECK(hr == E_OUTOFMEMORY);
   CHECK(!d3d12_cmd_pool_is_created(pool));
   CHECK(backend_calls("cmd:pool_create") == 1);
   CHECK(backend_calls("cmd:pool_destroy") == 1);
   CHECK(sink_contains("backend cmd_pool_create returned HRESULT "
                       "0x8007000e"));

   sink_reset();
   destroy_pool(pool_mem);
   CHECK(sink_contains("was not created"));
   CHECK(backend_calls("cmd:pool_destroy") == 1);

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

/* 后端取用失败：空闲链表把句柄放回，"已用"链表不变，登记不变。 */
static void
case_acquire_backend_failure(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *cmdbuf = NULL, *again = NULL;
   struct d3d12_cmd_list *list_a = TEST_LIST_A;
   struct d3d12_cmd_list *list_b = TEST_LIST_B;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);

   /* 空闲链表为空时失败：没有分配新的，两条链表都空。 */
   d3d12_fake_backend_fail_cmdbuf_acquire(E_OUTOFMEMORY);
   hr = d3d12_cmd_pool_acquire(pool, list_a, &cmdbuf);
   d3d12_fake_backend_fail_cmdbuf_acquire(S_OK);
   CHECK(hr == E_OUTOFMEMORY);
   CHECK(cmdbuf == NULL);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_used_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_list(pool) == NULL);
   CHECK(sink_contains("backend cmdbuf_acquire returned HRESULT "
                       "0x8007000e"));

   /* 空闲链表非空时失败：复用的句柄放回空闲链表。 */
   CHECK(d3d12_cmd_pool_acquire(pool, list_a, &cmdbuf) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, cmdbuf) == S_OK);
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_free_count(pool) == 1);

   d3d12_fake_backend_fail_cmdbuf_acquire(E_FAIL);
   hr = d3d12_cmd_pool_acquire(pool, list_b, &again);
   d3d12_fake_backend_fail_cmdbuf_acquire(S_OK);
   CHECK(hr == E_FAIL);
   CHECK(again == NULL);
   CHECK(d3d12_cmd_pool_free_count(pool) == 1);
   CHECK(d3d12_cmd_pool_used_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_list(pool) == NULL);

   /* 失败之后取用仍然成功，复用同一个句柄。 */
   CHECK(d3d12_cmd_pool_acquire(pool, list_b, &again) == S_OK);
   CHECK(again == cmdbuf);

   destroy_pool(pool_mem);
}

static void
case_null_arguments(void)
{
   D3D12DDI_HDEVICE null_device;
   D3D12DDI_HDEVICE hDevice = make_device();
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   HRESULT hr;

   memset(&pool_args, 0, sizeof(pool_args));
   memset(&recorder_args, 0, sizeof(recorder_args));
   memset(&null_device, 0, sizeof(null_device));

   /* 设备为空。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   hr = core_table.pfnCreateCommandPool(null_device, &pool_args, hPool);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateCommandPool: invalid argument: hDevice is "
                       "NULL"));
   CHECK(backend_calls("cmd:pool_create") == 0);

   /* 私有内存为空。 */
   sink_reset();
   memset(&hPool, 0, sizeof(hPool));
   hr = core_table.pfnCreateCommandPool(hDevice, &pool_args, hPool);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("hPool.pDrvPrivate is NULL"));

   /* 描述为空。 */
   sink_reset();
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   hr = core_table.pfnCreateCommandPool(hDevice, NULL, hPool);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("args=0 (is NULL)"));

   /* 录制器同三项。 */
   sink_reset();
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   hr = core_table.pfnCreateCommandRecorder(null_device, &recorder_args,
                                            hRecorder);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateCommandRecorder: invalid argument: hDevice "
                       "is NULL"));

   sink_reset();
   memset(&hRecorder, 0, sizeof(hRecorder));
   hr = core_table.pfnCreateCommandRecorder(hDevice, &recorder_args, hRecorder);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("hRecorder.pDrvPrivate is NULL"));

   sink_reset();
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   hr = core_table.pfnCreateCommandRecorder(hDevice, NULL, hRecorder);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("args=0 (is NULL)"));

   /* 复位与销毁的空参数：私有内存为空。 */
   sink_reset();
   memset(&hPool, 0, sizeof(hPool));
   core_table.pfnResetCommandPool(hDevice, hPool);
   core_table.pfnDestroyCommandPool(hDevice, hPool);
   CHECK(sink_contains("pfnResetCommandPool: invalid argument"));
   CHECK(sink_contains("hPool.pDrvPrivate is NULL"));
   CHECK(sink_contains("pfnDestroyCommandPool: invalid argument"));

   /* 取用与结束的空参数：池已建出时输出指针与命令缓冲为空被拒。 */
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(as_pool(pool_mem), TEST_LIST_A,
                                NULL) == E_INVALIDARG);
   CHECK(d3d12_cmd_pool_recording_end(as_pool(pool_mem), NULL) ==
         E_INVALIDARG);
   CHECK(sink_contains("out_cmdbuf is NULL"));
   CHECK(sink_contains("cmdbuf is NULL"));
   CHECK(d3d12_cmd_pool_used_count(as_pool(pool_mem)) == 0);

   /* 录制器一方的入口对没有建出的池返回 E_FAIL。 */
   sink_reset();
   memset(pool_mem2, 0, sizeof(pool_mem2));
   CHECK(d3d12_cmd_pool_acquire(NULL, NULL, NULL) == E_FAIL);
   CHECK(d3d12_cmd_pool_recording_end(NULL, NULL) == E_FAIL);
   CHECK(d3d12_cmd_pool_acquire(as_pool(pool_mem2), NULL, NULL) == E_FAIL);
   CHECK(sink_contains("d3d12_cmd_pool_acquire: command pool"));
   CHECK(sink_contains("d3d12_cmd_pool_recording_end: command pool"));

   destroy_pool(pool_mem);
   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

/* 取用登记为 NULL 被拒：登记为空会让"同一池一张录制中"与"录制中复位被拒"
 * 两道闸静默失效，必须拒绝。 */
static void
case_acquire_null_recording_list(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *cmdbuf = (void *)(uintptr_t)0x1;
   struct d3d12_cmd_list *list_a = TEST_LIST_A;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);

   /* 登记 NULL：返回 E_INVALIDARG，输出指针清空，后端没有收到取用，两条链表
    * 与登记都不变。 */
   hr = d3d12_cmd_pool_acquire(pool, NULL, &cmdbuf);
   CHECK(hr == E_INVALIDARG);
   CHECK(cmdbuf == NULL);
   CHECK(d3d12_cmd_pool_used_count(pool) == 0);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_list(pool) == NULL);
   CHECK(backend_calls("cmd:cmdbuf_acquire") == 0);
   CHECK(sink_contains("recording_list is NULL"));

   /* 同一原因第二次只计数，不再写行。 */
   hr = d3d12_cmd_pool_acquire(pool, NULL, &cmdbuf);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_count("recording_list is NULL") == 1);

   /* 被拒之后取用仍然成功：登记是本列表。 */
   CHECK(d3d12_cmd_pool_acquire(pool, list_a, &cmdbuf) == S_OK);
   CHECK(d3d12_cmd_pool_recording_list(pool) == list_a);

   destroy_pool(pool_mem);
}

/* ---- 临时缓冲 -------------------------------------------------------------- */

/* 临时缓冲的一段：入口的三个输出与返回值。 */
struct scratch_alloc {
   void *buffer;
   uint64_t offset;
   uint64_t gpu_address;
   HRESULT hr;
};

static struct scratch_alloc
alloc_scratch(uint64_t *mem, uint64_t size, uint64_t align)
{
   struct scratch_alloc a;

   memset(&a, 0, sizeof(a));
   a.hr = d3d12_cmd_pool_scratch(as_pool(mem), size, align, &a.buffer,
                                 &a.offset, &a.gpu_address);
   return a;
}

/* 对齐与线性分配：同一块里按请求的对齐接着上次的末尾；段落在块的缓冲里，
 * GPU 地址等于块地址加偏移；建一块只导入一次、建一个缓冲一次。 */
static void
case_scratch_layout(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   const struct d3d12_fake_backend_memory_call *call;
   struct scratch_alloc a0, a1, a2, a3;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   /* 可写映射让每块导入拿到不同地址与不同的内存对象，用例按地址区分块。 */
   d3d12_fake_backend_set_writable_mapping(1);

   /* 请求按原样输入：4、16、1、256 四种对齐（间接执行的参数按 4 字节对齐）。 */
   a0 = alloc_scratch(pool_mem, 64, 4);
   CHECK(a0.hr == S_OK);
   CHECK(a0.buffer != NULL);
   CHECK(a0.offset == 0);
   CHECK(a0.gpu_address != 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 64);

   a1 = alloc_scratch(pool_mem, 32, 16);
   CHECK(a1.hr == S_OK);
   CHECK(a1.buffer == a0.buffer);
   CHECK(a1.offset == 64);
   CHECK(a1.gpu_address == a0.gpu_address + 64);

   a2 = alloc_scratch(pool_mem, 8, 1);
   CHECK(a2.hr == S_OK);
   CHECK(a2.buffer == a0.buffer);
   CHECK(a2.offset == 96);

   a3 = alloc_scratch(pool_mem, 100, 256);
   CHECK(a3.hr == S_OK);
   CHECK(a3.buffer == a0.buffer);
   CHECK(a3.offset == 256);
   CHECK(a3.gpu_address == a0.gpu_address + 256);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 64 + 32 + 8 + 100);

   /* 块上的缓冲覆盖整块：导入与建缓冲各一次，偏移 0，大小 64 KiB。 */
   CHECK(memory_calls("memory:import") == 1);
   CHECK(memory_calls("buffer:create") == 1);
   call = memory_call_named("buffer:create", 0);
   CHECK(call != NULL && call->offset == 0);
   CHECK(call != NULL && call->size == 64 * 1024);
   /* 缓冲建在这一块的堆上：内存对象与导入那一条记录相同。 */
   CHECK(call != NULL &&
         call->memory == memory_call_named("memory:import", 0)->handle);

   /* 堆描述落到后端的取值：整块 64 KiB、按 64 KiB 对齐、CPU 不可见（只要
    * DEVICE_LOCAL）。 */
   call = memory_call_named("memory:import", 0);
   CHECK(call != NULL && call->size == 64 * 1024);
   CHECK(call != NULL && call->alignment == 64 * 1024);
   CHECK(call != NULL &&
         call->vk_memory_properties == D3D12_HEAP_VK_MEMORY_DEVICE_LOCAL);

   destroy_pool(pool_mem);
   CHECK(!d3d12_cmd_pool_is_created(pool));
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 0);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 0);
   /* 拆块：拆缓冲与释放各一次，建拆次数相等。 */
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 1);

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

/* 跨块：当前块放不下时新建一块，段在新的块里从 0 开始，缓冲与地址都不同。 */
static void
case_scratch_cross_block(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct scratch_alloc a0, a1, a2;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   d3d12_fake_backend_set_writable_mapping(1);

   /* 先占满一块只剩 64 字节，再要 128 字节：必须换一块。 */
   a0 = alloc_scratch(pool_mem, 64 * 1024 - 64, 64);
   CHECK(a0.hr == S_OK);
   CHECK(a0.offset == 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 1);

   a1 = alloc_scratch(pool_mem, 128, 64);
   CHECK(a1.hr == S_OK);
   CHECK(a1.offset == 0);
   CHECK(a1.gpu_address != a0.gpu_address);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);

   a2 = alloc_scratch(pool_mem, 64, 64);
   CHECK(a2.hr == S_OK);
   CHECK(a2.buffer == a1.buffer);
   CHECK(a2.offset == 128);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == (64 * 1024 - 64) + 128 + 64);

   CHECK(memory_calls("buffer:create") == 2);
   CHECK(memory_call_named("buffer:create", 1) != NULL);

   destroy_pool(pool_mem);
   CHECK(memory_calls("buffer:destroy") == 2);
   CHECK(memory_calls("memory:free") == 2);
}

/* 对齐与大小的边界：align 恰为 65536 被接受（已用长度非 0 时按它取整放不下就
 * 换块），size 恰为一整块，当前块满而旧块有空位时回到旧块。 */
static void
case_scratch_edges(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct scratch_alloc a0, a1;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   d3d12_fake_backend_set_writable_mapping(1);

   /* size 恰为一整块：段落在新建的 64 KiB 块里，偏移 0，块已占满；再要 1 字节
    * 时换块。 */
   CHECK(create_pool(pool_mem) == S_OK);
   a0 = alloc_scratch(pool_mem, 64 * 1024, 4);
   CHECK(a0.hr == S_OK);
   CHECK(a0.offset == 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 1);
   a1 = alloc_scratch(pool_mem, 1, 4);
   CHECK(a1.hr == S_OK);
   CHECK(a1.offset == 0);
   CHECK(a1.gpu_address != a0.gpu_address);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);
   destroy_pool(pool_mem);

   /* align 恰为 65536：已用长度 64 按它取整就到了块尾，放不下 128 字节，换块
    * 之后偏移 0。 */
   memset(pool_mem, 0, sizeof(pool_mem));
   CHECK(create_pool(pool_mem) == S_OK);
   a0 = alloc_scratch(pool_mem, 64, 4);
   CHECK(a0.hr == S_OK);
   CHECK(a0.offset == 0);
   a1 = alloc_scratch(pool_mem, 128, 64 * 1024);
   CHECK(a1.hr == S_OK);
   CHECK(a1.offset == 0);
   CHECK(a1.gpu_address != a0.gpu_address);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);
   destroy_pool(pool_mem);

   /* 当前块满而旧块有空位：600 字节放不进当前块的剩余 536 字节，回到旧块
    * 1000 之后，不新建块。 */
   memset(pool_mem, 0, sizeof(pool_mem));
   CHECK(create_pool(pool_mem) == S_OK);
   a0 = alloc_scratch(pool_mem, 1000, 4);
   CHECK(a0.hr == S_OK);
   CHECK(a0.offset == 0);
   /* 65000 字节放不进旧块的剩余 64536，建第二块并占满。 */
   a1 = alloc_scratch(pool_mem, 65000, 4);
   CHECK(a1.hr == S_OK);
   CHECK(a1.offset == 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);
   a1 = alloc_scratch(pool_mem, 600, 4);
   CHECK(a1.hr == S_OK);
   CHECK(a1.offset == 1000);
   CHECK(a1.gpu_address == a0.gpu_address + 1000);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);
   destroy_pool(pool_mem);
}

/* 超大请求：比一块大的请求单独给一块，大小按 64 KiB 取整，段在偏移 0；之后的
 * 小请求仍走 64 KiB 的块。 */
static void
case_scratch_large(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   const struct d3d12_fake_backend_memory_call *call;
   struct scratch_alloc a0, a1;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   d3d12_fake_backend_set_writable_mapping(1);

   a0 = alloc_scratch(pool_mem, 64 * 1024 + 1, 4);
   CHECK(a0.hr == S_OK);
   CHECK(a0.offset == 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 1);
   CHECK(memory_calls("buffer:create") == 1);
   call = memory_call_named("buffer:create", 0);
   CHECK(call != NULL && call->size == 128 * 1024);
   CHECK(call != NULL && call->offset == 0);

   a1 = alloc_scratch(pool_mem, 64, 4);
   CHECK(a1.hr == S_OK);
   CHECK(a1.offset == 0);
   CHECK(a1.gpu_address != a0.gpu_address);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 64 * 1024 + 1 + 64);

   destroy_pool(pool_mem);
   CHECK(memory_calls("buffer:destroy") == 2);
   CHECK(memory_calls("memory:free") == 2);
}

/* 复位复用：池复位之后每块回到起点，同一个分配序列落在已有的块上，不再建块、
 * 不再调后端；字节计数归零。 */
static void
case_scratch_reset_reuse(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct scratch_alloc a0, a1, b0, b1;
   int creates;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   d3d12_fake_backend_set_writable_mapping(1);

   a0 = alloc_scratch(pool_mem, 1000, 16);
   CHECK(a0.hr == S_OK);
   CHECK(a0.offset == 0);
   a1 = alloc_scratch(pool_mem, 60000, 4);
   CHECK(a1.hr == S_OK);
   /* 再要 5000 字节超过剩余：换第二块。 */
   CHECK(alloc_scratch(pool_mem, 5000, 4).offset == 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);
   creates = memory_calls("buffer:create");
   CHECK(creates == 2);

   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);

   /* 复位之后重新从 0 开始：用的还是已有的块，没有新的导入与建缓冲。 */
   b0 = alloc_scratch(pool_mem, 1000, 16);
   CHECK(b0.hr == S_OK);
   CHECK(b0.offset == 0);
   b1 = alloc_scratch(pool_mem, 60000, 4);
   CHECK(b1.hr == S_OK);
   CHECK(b1.buffer == b0.buffer);
   CHECK(b1.offset == 1000);
   CHECK(memory_calls("buffer:create") == creates);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 2);

   destroy_pool(pool_mem);
   CHECK(memory_calls("buffer:destroy") == 2);
   CHECK(memory_calls("memory:free") == 2);
}

/* 超大请求的复位复用：池复位之后同一个请求再用已有的那一块，不再建块，也不再
 * 调后端。逐帧复位分配器、每帧都要一段大于 64 KiB 的参数时，堆与缓冲因此不随
 * 帧数增长。 */
static void
case_scratch_large_reset_reuse(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct scratch_alloc a0, b0;
   int creates;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   d3d12_fake_backend_set_writable_mapping(1);

   /* 比一块大的请求：按 64 KiB 取整后单独一块，偏移 0。 */
   a0 = alloc_scratch(pool_mem, 128 * 1024 - 32, 4);
   CHECK(a0.hr == S_OK);
   CHECK(a0.offset == 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 1);
   creates = memory_calls("buffer:create");
   CHECK(creates == 1);

   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 0);

   /* 复位之后再来同一个请求：还是那一块，偏移与缓冲不变，没有新建块。 */
   b0 = alloc_scratch(pool_mem, 128 * 1024 - 32, 4);
   CHECK(b0.hr == S_OK);
   CHECK(b0.offset == 0);
   CHECK(b0.buffer == a0.buffer);
   CHECK(b0.gpu_address == a0.gpu_address);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 1);
   CHECK(memory_calls("buffer:create") == creates);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 128 * 1024 - 32);

   destroy_pool(pool_mem);
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 1);
}

/* 建块的失败注入：导入失败时 heap_create 收回核心层分配，块与缓冲都没有建出；
 * 建缓冲失败时拆掉刚建的堆；两处之后后端建与拆的次数相等，分配计数回到基线。 */
static void
case_scratch_create_failure(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct scratch_alloc a;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);

   /* 导入失败：回它的 HRESULT，没有建缓冲，块计数为 0。 */
   d3d12_fake_backend_fail_memory_import(E_OUTOFMEMORY);
   a = alloc_scratch(pool_mem, 128, 4);
   CHECK(a.hr == E_OUTOFMEMORY);
   CHECK(a.buffer == NULL && a.offset == 0 && a.gpu_address == 0);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 0);
   CHECK(memory_calls("memory:import") == 1);
   CHECK(memory_calls("memory:free") == 0);
   CHECK(memory_calls("buffer:create") == 0);
   after = live_counts();
   CHECK(after.allocations == before.allocations);

   /* 建缓冲失败：回它的 HRESULT，堆与分配收尾，块计数为 0。 */
   d3d12_fake_backend_reset();
   sink_reset();
   d3d12_fake_backend_fail_buffer_create(E_FAIL);
   d3d12_fake_backend_set_writable_mapping(1);
   a = alloc_scratch(pool_mem, 128, 4);
   CHECK(a.hr == E_FAIL);
   CHECK(a.buffer == NULL);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 0);
   CHECK(memory_calls("memory:import") == 1);
   CHECK(memory_calls("buffer:create") == 1);
   CHECK(memory_calls("buffer:destroy") == 0);
   CHECK(memory_calls("memory:free") == 1);
   after = live_counts();
   CHECK(after.allocations == before.allocations);

   /* 失败之后仍然能建块。 */
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   a = alloc_scratch(pool_mem, 128, 4);
   CHECK(a.hr == S_OK);
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 1);

   destroy_pool(pool_mem);
   after = live_counts();
   CHECK(after.allocations == before.allocations);
}

/* 参数拒绝：大小、对齐与输出指针逐个输入不合格取值，各自写一行原因；池没有
 * 建出时返回 E_FAIL。被拒时没有建块，也不调后端。 */
static void
case_scratch_rejections(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct d3d12_cmd_pool *missing = as_pool(pool_mem2);
   void *buffer = (void *)(uintptr_t)0x1;
   uint64_t offset = 1, address = 1;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(pool_mem2, 0, sizeof(pool_mem2));

   CHECK(create_pool(pool_mem) == S_OK);

   /* size 为 0。 */
   hr = d3d12_cmd_pool_scratch(pool, 0, 4, &buffer, &offset, &address);
   CHECK(hr == E_INVALIDARG);
   CHECK(buffer == NULL && offset == 0 && address == 0);
   CHECK(sink_contains("scratch desc rejected: size=0"));

   /* align 的"未定"取值：0、非 2 的幂、超过块大小。同一原因只写第一次。 */
   sink_reset();
   hr = d3d12_cmd_pool_scratch(pool, 16, 0, &buffer, &offset, &address);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_cmd_pool_scratch(pool, 16, 3, &buffer, &offset, &address);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_cmd_pool_scratch(pool, 16, 65537, &buffer, &offset, &address);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_cmd_pool_scratch(pool, 16, 1u << 20, &buffer, &offset, &address);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_count("scratch desc rejected: align=") == 1);

   /* 输出指针为空。 */
   sink_reset();
   hr = d3d12_cmd_pool_scratch(pool, 16, 4, NULL, &offset, &address);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_cmd_pool_scratch(pool, 16, 4, &buffer, NULL, &address);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_cmd_pool_scratch(pool, 16, 4, &buffer, &offset, NULL);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_count("invalid argument: buffer=") == 1);

   /* 取整溢出的请求。 */
   sink_reset();
   hr = d3d12_cmd_pool_scratch(pool, UINT64_MAX, 4, &buffer, &offset, &address);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("rounding to 64 KiB overflows"));

   /* 没有建出的池与空指针。 */
   sink_reset();
   hr = d3d12_cmd_pool_scratch(missing, 16, 4, &buffer, &offset, &address);
   CHECK(hr == E_FAIL);
   hr = d3d12_cmd_pool_scratch(NULL, 16, 4, &buffer, &offset, &address);
   CHECK(hr == E_FAIL);
   CHECK(sink_contains("d3d12_cmd_pool_scratch: command pool"));

   /* 全部被拒：没有建块，后端没有收到导入或建缓冲。 */
   CHECK(d3d12_cmd_pool_scratch_block_count(pool) == 0);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 0);
   CHECK(memory_calls("memory:import") == 0);
   CHECK(memory_calls("buffer:create") == 0);

   destroy_pool(pool_mem);
}

/* ---- 遮挡查询池 ------------------------------------------------------------ */

/* 取一个查询槽：入口的三个参数与返回值。kind 是查询种类（遮挡、流输出统计）。 */
struct query_slot {
   void *backend_pool;
   uint32_t index;
   HRESULT hr;
};

static struct query_slot
take_query_slot(uint64_t *mem, uint32_t kind)
{
   struct query_slot s;

   memset(&s, 0, sizeof(s));
   s.hr = d3d12_cmd_pool_query_slot(as_pool(mem), kind, &s.backend_pool,
                                    &s.index);
   return s;
}

/* 跨池：一池 256 个槽给完之后新建一池，第 257 个槽是第二个池的第 0 槽；建池
 * 参数是遮挡类型、256 个槽、统计位 0，每个池建后整池复位一次；销毁时逐一拆池，
 * 拆池条数与建池相同。 */
static void
case_query_slots_cross_pool(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct query_slot s;
   uint32_t i;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);
   CHECK(backend_calls("cmd:query_pool_create") == 0);

   /* 一池 256 个槽：第 i 个取到的下标就是 i。 */
   for (i = 0; i < D3D12_CMD_QUERY_POOL_SLOTS; i++) {
      s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
      CHECK(s.hr == S_OK);
      CHECK(s.index == i);
      CHECK(s.backend_pool != NULL);
   }
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 1);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == D3D12_CMD_QUERY_POOL_SLOTS);
   CHECK(backend_calls("cmd:query_pool_create") == 1);
   CHECK(backend_calls("cmd:query_pool_reset") == 1);

   /* 第 257 个槽：新建第二个池，从它的第 0 槽给出。 */
   s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
   CHECK(s.hr == S_OK);
   CHECK(s.index == 0);
   CHECK(s.backend_pool != NULL);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 2);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == D3D12_CMD_QUERY_POOL_SLOTS + 1);
   CHECK(backend_calls("cmd:query_pool_create") == 2);
   CHECK(backend_calls("cmd:query_pool_reset") == 2);

   /* 后端记录的次序是"建池、整池复位"各两次：建池参数与复位区间逐项核对，复位
    * 紧跟在它那个池的建池之后。 */
   {
      const struct d3d12_fake_backend_cmd_call *create, *reset;
      int create_at = -1, reset_at = -1;

      CHECK(backend_calls("cmd:pool_create") == 1);
      for (i = 0; i < 2; i++) {
         create = cmd_call_named("cmd:query_pool_create", (int)i, &create_at);
         reset = cmd_call_named("cmd:query_pool_reset", (int)i, &reset_at);
         CHECK(create != NULL &&
               create->query_kind == D3D12_QUERY_KIND_OCCLUSION);
         CHECK(create != NULL && create->size == D3D12_CMD_QUERY_POOL_SLOTS);
         CHECK(create != NULL && create->statistics == 0);
         CHECK(reset != NULL && reset->first == 0);
         CHECK(reset != NULL && reset->count == D3D12_CMD_QUERY_POOL_SLOTS);
         CHECK(reset != NULL && create != NULL &&
               reset->query_pool == create->pool);
         CHECK(reset_at > create_at);
      }
      /* 第一个池的复位在第二个池的建池之前：每个池建后立刻整池复位。 */
      {
         int second_create_at = -1;

         (void)cmd_call_named("cmd:query_pool_create", 1, &second_create_at);
         (void)cmd_call_named("cmd:query_pool_reset", 0, &reset_at);
         CHECK(second_create_at > reset_at);
      }
   }

   destroy_pool(pool_mem);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);
   CHECK(backend_calls("cmd:query_pool_destroy") == 2);
}

/* 复位复用：池复位之后各个查询池在主机上整池复位，下次取槽从第一个池的第 0
 * 槽开始（再取满一池不新建池），槽数归零；复位记录每个池多一条。 */
static void
case_query_slots_reset(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct query_slot s;
   uint32_t i;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);

   /* 取 257 个槽：建出 2 个池。 */
   for (i = 0; i < D3D12_CMD_QUERY_POOL_SLOTS + 1; i++) {
      s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
      CHECK(s.hr == S_OK);
   }
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 2);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == D3D12_CMD_QUERY_POOL_SLOTS + 1);
   CHECK(backend_calls("cmd:query_pool_create") == 2);
   CHECK(backend_calls("cmd:query_pool_reset") == 2);

   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 2);
   /* 每个池建后一次、复位时再一次。 */
   CHECK(backend_calls("cmd:query_pool_reset") == 4);

   /* 复位之后再取一个：第一个池的第 0 槽，没有新建池。 */
   s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
   CHECK(s.hr == S_OK);
   CHECK(s.index == 0);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == 1);
   CHECK(backend_calls("cmd:query_pool_create") == 2);

   /* 再取满第一个池的其余 255 个槽：下标 1～255，仍没有新建池（分配从第一个池
    * 开始）。第 257 个才新建第三池。 */
   for (i = 1; i < D3D12_CMD_QUERY_POOL_SLOTS; i++) {
      s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
      CHECK(s.hr == S_OK);
      CHECK(s.index == i);
   }
   CHECK(backend_calls("cmd:query_pool_create") == 2);
   s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
   CHECK(s.hr == S_OK);
   CHECK(s.index == 0);
   CHECK(backend_calls("cmd:query_pool_create") == 3);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 3);

   destroy_pool(pool_mem);
   CHECK(backend_calls("cmd:query_pool_destroy") == 3);
}

/* 失败注入：建池失败回后端的 HRESULT、池不进链表、写一行原因，再取时重试；
 * 整池复位失败拆掉刚建的池（建拆配对）并回它的 HRESULT；池复位时某个查询池
 * 复位失败时槽数与分配位置都不动，下次池复位重试。 */
static void
case_query_slot_failures(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct query_slot s;
   uint32_t i;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);

   /* 建池失败：回后端的 HRESULT，两个输出为 0，池计数与槽数不变。 */
   d3d12_fake_backend_fail_query_pool_create(E_OUTOFMEMORY);
   s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
   d3d12_fake_backend_fail_query_pool_create(S_OK);
   CHECK(s.hr == E_OUTOFMEMORY);
   CHECK(s.backend_pool == NULL && s.index == 0);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);
   CHECK(sink_contains("backend query_pool_create returned HRESULT "
                       "0x8007000e"));
   CHECK(backend_calls("cmd:query_pool_destroy") == 0);

   /* 再取：重试建池成功，给出第 0 槽。 */
   s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
   CHECK(s.hr == S_OK);
   CHECK(s.index == 0);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 1);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == 1);

   /* 取满第一个池的其余 255 个槽。 */
   for (i = 1; i < D3D12_CMD_QUERY_POOL_SLOTS; i++) {
      s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
      CHECK(s.hr == S_OK);
      CHECK(s.index == i);
   }
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == D3D12_CMD_QUERY_POOL_SLOTS);

   /* 整池复位失败：新建的池建成后复位失败，拆掉它，回它的 HRESULT。 */
   sink_reset();
   d3d12_fake_backend_fail_query_pool_reset(E_FAIL);
   s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
   d3d12_fake_backend_fail_query_pool_reset(S_OK);
   CHECK(s.hr == E_FAIL);
   CHECK(s.backend_pool == NULL && s.index == 0);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 1);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == D3D12_CMD_QUERY_POOL_SLOTS);
   CHECK(backend_calls("cmd:query_pool_create") == 3);
   CHECK(backend_calls("cmd:query_pool_destroy") == 1);
   CHECK(sink_contains("was not reset on the host (kind 0, first=0, "
                       "count=256)"));
   CHECK(sink_contains("the pool is destroyed"));

   /* 再取：重试建池成功，从新池的第 0 槽开始。 */
   s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
   CHECK(s.hr == S_OK);
   CHECK(s.index == 0);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 2);
   CHECK(backend_calls("cmd:query_pool_create") == 4);

   /* 池复位时查询池复位失败：槽数与分配位置都不动，写一行原因。 */
   sink_reset();
   d3d12_fake_backend_fail_query_pool_reset(E_FAIL);
   reset_pool(pool_mem);
   d3d12_fake_backend_fail_query_pool_reset(S_OK);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == D3D12_CMD_QUERY_POOL_SLOTS + 1);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 2);
   CHECK(sink_contains("pfnResetCommandPool: command pool"));
   CHECK(sink_contains("the query slots are kept"));

   /* 下一次池复位成功：槽数归零，从第一个池的第 0 槽开始。 */
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);
   s = take_query_slot(pool_mem, D3D12_QUERY_KIND_OCCLUSION);
   CHECK(s.hr == S_OK);
   CHECK(s.index == 0);

   destroy_pool(pool_mem);
   CHECK(backend_calls("cmd:query_pool_destroy") == 3);
}

/* 两组各自独立：两种种类各取 257 个槽（各建 2 个池），后端记录的建池种类依次是
 * 遮挡与流输出统计；复位之后两种都从各自第一个池的第 0 槽开始；销毁拆掉 4 个池。 */
static void
case_query_slots_two_kinds(void)
{
   static const uint32_t kinds[2] = {
      D3D12_QUERY_KIND_OCCLUSION,
      D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM,
   };
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct query_slot s;
   uint32_t i, k;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);

   for (k = 0; k < 2; k++) {
      for (i = 0; i < D3D12_CMD_QUERY_POOL_SLOTS + 1; i++) {
         s = take_query_slot(pool_mem, kinds[k]);
         CHECK(s.hr == S_OK);
         CHECK(s.index == (i < D3D12_CMD_QUERY_POOL_SLOTS ? i : 0));
         CHECK(s.backend_pool != NULL);
      }
      CHECK(d3d12_cmd_pool_query_pool_count(pool, kinds[k]) == 2);
      CHECK(d3d12_cmd_pool_query_slots(pool, kinds[k]) ==
            D3D12_CMD_QUERY_POOL_SLOTS + 1);
      /* 另一组不受影响：先取的一组还没有池，后取的一组保留自己的两个池。 */
      CHECK(d3d12_cmd_pool_query_pool_count(pool, kinds[1 - k]) ==
            (k == 0 ? 0u : 2u));
   }

   /* 后端记录的四个建池：前两个是遮挡，后两个是流输出统计，每次都是 256 个槽、
    * 统计位 0。 */
   CHECK(backend_calls("cmd:query_pool_create") == 4);
   CHECK(backend_calls("cmd:query_pool_reset") == 4);
   for (i = 0; i < 4; i++) {
      const struct d3d12_fake_backend_cmd_call *create =
         cmd_call_named("cmd:query_pool_create", (int)i, NULL);

      CHECK(create != NULL && create->query_kind == (i < 2 ? kinds[0] : kinds[1]));
      CHECK(create != NULL && create->size == D3D12_CMD_QUERY_POOL_SLOTS);
      CHECK(create != NULL && create->statistics == 0);
   }

   /* 复位之后两组都从各自第一个池的第 0 槽开始，池数不变。 */
   reset_pool(pool_mem);
   CHECK(backend_calls("cmd:query_pool_reset") == 8);
   for (k = 0; k < 2; k++) {
      CHECK(d3d12_cmd_pool_query_slots(pool, kinds[k]) == 0);
      CHECK(d3d12_cmd_pool_query_pool_count(pool, kinds[k]) == 2);
      s = take_query_slot(pool_mem, kinds[k]);
      CHECK(s.hr == S_OK);
      CHECK(s.index == 0);
      CHECK(d3d12_cmd_pool_query_slots(pool, kinds[k]) == 1);
   }

   destroy_pool(pool_mem);
   CHECK(backend_calls("cmd:query_pool_destroy") == 4);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, kinds[0]) == 0);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, kinds[1]) == 0);
}

/* 参数拒绝：输出指针为空与池没有建出各被拒一次，写一行原因，没有建池。 */
static void
case_query_slot_rejections(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   struct d3d12_cmd_pool *missing = as_pool(pool_mem2);
   void *backend_pool = (void *)(uintptr_t)0x1;
   uint32_t index = 1;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(pool_mem2, 0, sizeof(pool_mem2));

   CHECK(create_pool(pool_mem) == S_OK);

   /* 两个输出指针分别为空：返回 E_INVALIDARG，输出清空，同一原因只写第一次。 */
   hr = d3d12_cmd_pool_query_slot(pool, D3D12_QUERY_KIND_OCCLUSION, NULL,
                                  &index);
   CHECK(hr == E_INVALIDARG);
   CHECK(index == 0);
   hr = d3d12_cmd_pool_query_slot(pool, D3D12_QUERY_KIND_OCCLUSION,
                                  &backend_pool, NULL);
   CHECK(hr == E_INVALIDARG);
   CHECK(backend_pool == NULL);
   CHECK(sink_count("invalid argument: pool=") == 1);
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(d3d12_cmd_pool_query_pool_count(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);

   /* 种类不是遮挡与流输出统计之一：返回 E_INVALIDARG，写出种类与两种合法取值，
    * 没有建池。 */
   sink_reset();
   hr = d3d12_cmd_pool_query_slot(pool, D3D12_QUERY_KIND_TIMESTAMP,
                                  &backend_pool, &index);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("kind=2"));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));
   CHECK(backend_calls("cmd:query_pool_create") == 0);

   /* 池没有建出（含空指针）：返回 E_FAIL，写一行原因，没有建池。 */
   sink_reset();
   hr = d3d12_cmd_pool_query_slot(missing, D3D12_QUERY_KIND_OCCLUSION,
                                  &backend_pool, &index);
   CHECK(hr == E_FAIL);
   hr = d3d12_cmd_pool_query_slot(NULL, D3D12_QUERY_KIND_OCCLUSION,
                                  &backend_pool, &index);
   CHECK(hr == E_FAIL);
   CHECK(sink_contains("d3d12_cmd_pool_query_slot: command pool"));
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(d3d12_cmd_pool_query_slots(pool, D3D12_QUERY_KIND_OCCLUSION) == 0);

   destroy_pool(pool_mem);
}

/* ---- 提交完成点闸（ISS-UMC-KMOD-T564） ------------------------------------ */

/* 假的后端队列指针：fake 的 queue_point_done 按它核对最后查的队列与点。 */
#define TEST_POINT_QUEUE ((void *)(uintptr_t)0x5A5Au)

/* 点未完成时池复位被闸住：不调后端复位、不把已用移入空闲、写 E 级原因（含池、
 * 点、队列），记下待补做的复位。 */
static void
case_reset_point_gate(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *cmdbuf = NULL, *last_queue = NULL;
   uint64_t last_point = 0;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &cmdbuf) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, cmdbuf) == S_OK);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 7);
   CHECK(d3d12_cmd_pool_point_count(pool) == 1);
   d3d12_fake_backend_set_completed_point(6);

   sink_reset();
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_reset_pending(pool));
   CHECK(backend_calls("cmd:pool_reset") == 0);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_list(pool) == NULL);
   CHECK(sink_contains(" E pfnResetCommandPool: command pool"));
   CHECK(sink_contains("last submission point 7 of queue"));
   CHECK(sink_contains("is not complete"));
   CHECK(sink_contains("reset is pending"));
   CHECK(sink_contains("pfnResetCommandPool: command pool"));
   d3d12_fake_backend_last_point_done(&last_queue, &last_point);
   CHECK(last_queue == TEST_POINT_QUEUE && last_point == 7);

   /* 另一个点（同一原因的不同键）再写一行：模拟同一池在点完成后未补做、又提交
    * 新点再次触发闸。这里先不补做：再记一个更高点仍由同一队列保留最大点，键
    * 不同时原因行各写第一次。 */
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 11);
   sink_reset();
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_reset_pending(pool));
   CHECK(backend_calls("cmd:pool_reset") == 0);
   CHECK(sink_contains("last submission point 11 of queue"));

   d3d12_fake_backend_set_completed_point(11);
   destroy_pool(pool_mem);
   CHECK(backend_calls("cmd:pool_destroy") == 1);
}

/* 点未完成时取用：不从待回收的已用回收（空闲链表为空走 reuse=NULL 新建）；
 * 空闲链表本来有旧句柄时仍从空闲链表取。 */
static void
case_acquire_while_reset_pending(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *a = NULL, *b = NULL, *c = NULL, *d = NULL;
   const struct d3d12_fake_backend_cmd_call *call;
   int n;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &a) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 5);
   d3d12_fake_backend_set_completed_point(4);
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_reset_pending(pool));

   /* 空闲为空：新建（reuse=NULL，假后端的两种新命令缓冲是同一哨兵指针），
    * 已用计数含待回收的旧一条与新建一条。 */
   n = backend_calls("cmd:cmdbuf_acquire");
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_B, &b) == S_OK);
   CHECK(b != NULL);
   call = cmd_call_named("cmd:cmdbuf_acquire", n, NULL);
   CHECK(call != NULL && call->reuse == NULL);
   CHECK(d3d12_cmd_pool_used_count(pool) == 2);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_reset_pending(pool));
   CHECK(backend_calls("cmd:pool_reset") == 0);
   CHECK(d3d12_cmd_pool_recording_end(pool, b) == S_OK);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   destroy_pool(pool_mem);

   /* 第二个池：先有两张已用并正常复位（两张进空闲），再取一张记点在飞，闸住
    * 之后空闲链表还有一张：取用从空闲链表复用，不碰待回收的已用。 */
   memset(pool_mem, 0, sizeof(pool_mem));
   d3d12_fake_backend_reset();
   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &a) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_B, &c) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, c) == S_OK);
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_free_count(pool) == 2);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &a) == S_OK);
   CHECK(d3d12_cmd_pool_free_count(pool) == 1);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 3);
   d3d12_fake_backend_set_completed_point(2);
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_reset_pending(pool));
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_free_count(pool) == 1);
   n = backend_calls("cmd:cmdbuf_acquire");
   {
      int resets_before = backend_calls("cmd:pool_reset");

      CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_B, &d) == S_OK);
      call = cmd_call_named("cmd:cmdbuf_acquire", n, NULL);
      CHECK(call != NULL && call->reuse != NULL);
      CHECK(d == a || d == c);
      CHECK(d3d12_cmd_pool_used_count(pool) == 2);
      CHECK(d3d12_cmd_pool_free_count(pool) == 0);
      CHECK(d3d12_cmd_pool_reset_pending(pool));
      CHECK(backend_calls("cmd:pool_reset") == resets_before);
   }

   CHECK(d3d12_cmd_pool_recording_end(pool, d) == S_OK);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   destroy_pool(pool_mem);
}

/* 点完成后取用补做被推迟的复位：后端复位一次、待回收链表进空闲、同一次取用
 * 复用原句柄；临时缓冲的字节数在闸住期间不变、补做后归零。 */
static void
case_pending_reset_completes_on_acquire(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *a = NULL, *b = NULL;
   const struct d3d12_fake_backend_cmd_call *call;
   struct scratch_alloc scratch;
   int n;

   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &a) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   scratch = alloc_scratch(pool_mem, 64, 4);
   CHECK(scratch.hr == S_OK);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 64);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 5);
   d3d12_fake_backend_set_completed_point(4);
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_reset_pending(pool));
   CHECK(backend_calls("cmd:pool_reset") == 0);
   /* 闸住期间临时缓冲没被复位：GPU 可能还在读块里的参数。 */
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 64);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);

   d3d12_fake_backend_set_completed_point(5);
   n = backend_calls("cmd:cmdbuf_acquire");
   sink_reset();
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_B, &b) == S_OK);
   CHECK(backend_calls("cmd:pool_reset") == 1);
   CHECK(!d3d12_cmd_pool_reset_pending(pool));
   CHECK(d3d12_cmd_pool_point_count(pool) == 0);
   CHECK(b == a);
   call = cmd_call_named("cmd:cmdbuf_acquire", n, NULL);
   CHECK(call != NULL && call->reuse == a);
   CHECK(d3d12_cmd_pool_free_count(pool) == 0);
   CHECK(d3d12_cmd_pool_used_count(pool) == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(pool) == 0);

   CHECK(d3d12_cmd_pool_recording_end(pool, b) == S_OK);
   destroy_pool(pool_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 拆池先等最后提交点：查点第一次回未完成（假后端注入一次 S_FALSE），下一次
 * 完成，拆池照常拆后端池。 */
static void
case_destroy_waits_point(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *a = NULL, *last_queue = NULL;
   uint64_t last_point = 0;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &a) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 9);
   d3d12_fake_backend_set_completed_point(9);
   d3d12_fake_backend_set_point_pending_queries(1);

   sink_reset();
   destroy_pool(pool_mem);
   CHECK(!sink_contains("not dismantled"));
   CHECK(backend_calls("cmd:pool_destroy") == 1);
   CHECK(d3d12_fake_backend_queue_point_done_calls() >= 2);
   CHECK(!d3d12_cmd_pool_is_created(pool));
   d3d12_fake_backend_last_point_done(&last_queue, &last_point);
   CHECK(last_queue == TEST_POINT_QUEUE && last_point == 9);
   d3d12_fake_backend_set_point_pending_queries(0);
}

/* 设备已移除时拆池跳过等待直接拆。 */
static void
case_destroy_skip_wait_when_removed(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *a = NULL;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &a) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 9);
   d3d12_fake_backend_set_completed_point(0);
   CHECK(d3d12_device_mark_removed(&dev_mem, "test",
                                   DXGI_ERROR_DEVICE_REMOVED));

   destroy_pool(pool_mem);
   CHECK(backend_calls("cmd:pool_destroy") == 1);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == 0);
   CHECK(!d3d12_cmd_pool_is_created(pool));
   d3d12_device_clear_removed_for_test(&dev_mem);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
}

/* 多队列：同一个池在不同后端队列上的提交点分别记录；其中一个完成、另一个
 * 未完成时池复位仍被闸住，并报出未完成队列的点；都完成后闸打开。 */
static void
case_multi_queue_points(void)
{
   static const uintptr_t q2 = 0x5C5Cu;
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *a = NULL;
   void *last_queue = NULL;
   uint64_t last_point = 0;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &a) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 5);
   d3d12_cmd_pool_note_submit(pool, (void *)q2, 9);
   CHECK(d3d12_cmd_pool_point_count(pool) == 2);

   /* 已完成点 5：第一队列的项摘掉，第二队列的点 9 仍未完成，复位被闸住。 */
   d3d12_fake_backend_set_completed_point(5);
   sink_reset();
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_reset_pending(pool));
   CHECK(backend_calls("cmd:pool_reset") == 0);
   CHECK(sink_contains("last submission point 9 of queue"));
   d3d12_fake_backend_last_point_done(&last_queue, &last_point);
   CHECK(last_queue == (void *)q2 && last_point == 9);
   CHECK(d3d12_cmd_pool_point_count(pool) == 1);

   /* 第二队列也完成：取用时补做复位，旧命令缓冲进空闲并在同一次取用复用。 */
   d3d12_fake_backend_set_completed_point(9);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_B, &a) == S_OK);
   CHECK(backend_calls("cmd:pool_reset") == 1);
   CHECK(!d3d12_cmd_pool_reset_pending(pool));
   CHECK(d3d12_cmd_pool_point_count(pool) == 0);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   destroy_pool(pool_mem);
}

/* 拆队列清掉各池指向该队列的提交点：清掉之后该队列的池复位不再被闸住；跳过
 * 等待（设备已移除）时也清。 */
static void
case_forget_queue_clears_points(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 12);
   d3d12_cmd_pool_note_submit(pool, TEST_POINT_QUEUE, 13);
   CHECK(d3d12_cmd_pool_point_count(pool) == 1);
   d3d12_fake_backend_set_completed_point(13);
   d3d12_cmd_pool_forget_queue(&dev_mem, TEST_POINT_QUEUE, false,
                               "pfnDestroyCommandQueue");
   CHECK(d3d12_cmd_pool_point_count(pool) == 0);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == 1);

   /* 清掉之后池复位按正常路径走（没有点要等）。 */
   reset_pool(pool_mem);
   CHECK(backend_calls("cmd:pool_reset") == 1);
   CHECK(!d3d12_cmd_pool_reset_pending(pool));

   /* 别的队列的点不受影响；skip_wait 清掉它且不查点。 */
   d3d12_cmd_pool_note_submit(pool, (void *)(uintptr_t)0x5B5Bu, 21);
   CHECK(d3d12_cmd_pool_point_count(pool) == 1);
   d3d12_cmd_pool_forget_queue(&dev_mem, (void *)(uintptr_t)0x5B5Bu, true,
                               "pfnDestroyCommandQueue");
   CHECK(d3d12_cmd_pool_point_count(pool) == 0);
   destroy_pool(pool_mem);
}

/* 提交点表满且摘不出已完成项（ISS-UMC-KMOD-T564 的 B5）：16 个不同后端队列
 * 各有一个未完成的点，表正好满且未溢出；第 17、18 个队列的点落不到空位 → 池
 * 置 overflow（不丢安全：从此按有未完成提交处理），溢出日志只写第一次。之后
 * Reset 被闸（pending、不调后端复位、E 级原因带第一个未完成的队列与点）；销毁
 * 时点一直未完成，等到注入的 1 ms 时限超时 → 留下不拆（不调后端拆池、摘注册表、
 * 写 E 级原因）。 */
static void
case_point_table_overflow(void)
{
   struct d3d12_cmd_pool *pool = as_pool(pool_mem);
   void *a = NULL;
   unsigned i;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));

   CHECK(create_pool(pool_mem) == S_OK);
   CHECK(d3d12_cmd_pool_acquire(pool, TEST_LIST_A, &a) == S_OK);
   CHECK(d3d12_cmd_pool_recording_end(pool, a) == S_OK);
   d3d12_fake_backend_set_completed_point(0);

   for (i = 0; i < 16u; i++)
      d3d12_cmd_pool_note_submit(pool, (void *)(uintptr_t)(0x6000u + i),
                                 (uint64_t)(i + 1u));
   CHECK(d3d12_cmd_pool_point_count(pool) == 16u);
   CHECK(!sink_contains("no free submission point slot"));

   sink_reset();
   d3d12_cmd_pool_note_submit(pool, (void *)(uintptr_t)0x6F01u, 100);
   d3d12_cmd_pool_note_submit(pool, (void *)(uintptr_t)0x6F02u, 101);
   CHECK(d3d12_cmd_pool_point_count(pool) == 16u);
   CHECK(sink_count("no free submission point slot") == 1);
   CHECK(sink_contains("is not recorded; the pool is now treated as having an "
                       "unproven submission"));

   /* 点全部未完成：复位被闸到 pending，不调后端复位。 */
   sink_reset();
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_reset_pending(pool));
   CHECK(backend_calls("cmd:pool_reset") == 0);
   CHECK(sink_contains(" E pfnResetCommandPool: command pool"));
   CHECK(sink_contains("last submission point 1 of queue"));
   CHECK(sink_contains("is not complete"));
   CHECK(sink_contains("reset is pending"));

   /* 销毁：点一直未完成，1 ms 时限到点 → 留下不拆。 */
   d3d12_cmd_pool_set_wait_ms_for_test(1);
   sink_reset();
   destroy_pool(pool_mem);
   CHECK(backend_calls("cmd:pool_destroy") == 0);
   CHECK(!d3d12_cmd_pool_is_created(pool));
   CHECK(d3d12_cmd_pool_point_count(pool) == 0);
   CHECK(sink_contains(" E pfnDestroyCommandPool: command pool"));
   CHECK(sink_contains("is not complete after 1 ms"));
   CHECK(sink_contains("the pool is not dismantled"));
   d3d12_cmd_pool_set_wait_ms_for_test(0);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
}

/* 两个线程各用自己的池建拆 200 次：池自身的状态不加锁，不同池之间没有共享
 * 状态（录制器链表除外，见下一个用例）。
 * 假后端的命令记录表不加锁（它假定前端单线程调同一池），用例在这一层把每次
 * 建拆配对串行化，只让两个线程的池对象与私有内存保持并发。 */
static SRWLOCK pool_conc_lock = SRWLOCK_INIT;

struct pool_conc_arg {
   int fails;
};

static DWORD WINAPI
pool_conc_thread(void *param)
{
   struct pool_conc_arg *arg = param;
   uint64_t mem[64];
   int i;

   for (i = 0; i < 200; i++) {
      HRESULT hr;

      memset(mem, 0, sizeof(mem));
      AcquireSRWLockExclusive(&pool_conc_lock);
      hr = create_pool(mem);
      if (SUCCEEDED(hr))
         destroy_pool(mem);
      ReleaseSRWLockExclusive(&pool_conc_lock);
      if (FAILED(hr))
         arg->fails++;
   }
   return 0;
}

static void
case_concurrent(void)
{
   struct pool_conc_arg a1 = { 0 }, a2 = { 0 };
   HANDLE t1, t2;

   d3d12_fake_backend_reset();
   sink_reset();

   t1 = CreateThread(NULL, 0, pool_conc_thread, &a1, 0, NULL);
   t2 = CreateThread(NULL, 0, pool_conc_thread, &a2, 0, NULL);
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
   /* 每线程 200 次建拆：后端共收到 2 × 200 × 2 = 800 次调用（记录上限之外的
    * 调用也计数）；全部成功即建与拆一一配对。 */
   {
      int calls = d3d12_fake_backend_cmd_call_count();

      if (calls != 800)
         fprintf(stderr, "backend cmd calls: %d\n", calls);
      CHECK(calls == 800);
   }
}

/* 两个线程同时改同一个池的录制器链表：线程 1 的录制器在池 A 与池 B 之间来回
 * 改挂，线程 2 的录制器在池 A 与"没有目标"之间来回改挂，两边都改池 A 的链表头
 * （对应两张列表在两个线程上各自复位）。最后两个录制器都挂在池 A 上；池 A 销毁
 * 之后两个录制器的目标都是空——链表丢过结点时，丢掉的录制器仍指向已销毁的池。
 * 设目标池不调后端，两个线程之间不需要别的同步。 */
#define RETARGET_ROUNDS 20000

static uint64_t retarget_pool_a[64];
static uint64_t retarget_pool_b[64];
static uint64_t retarget_recorder1[64];
static uint64_t retarget_recorder2[64];

static DWORD WINAPI
retarget_thread1(void *param)
{
   int i;

   (void)param;
   for (i = 0; i < RETARGET_ROUNDS; i++) {
      set_recorder_target(retarget_recorder1, retarget_pool_b);
      set_recorder_target(retarget_recorder1, retarget_pool_a);
   }
   return 0;
}

static DWORD WINAPI
retarget_thread2(void *param)
{
   int i;

   (void)param;
   for (i = 0; i < RETARGET_ROUNDS; i++) {
      set_recorder_target(retarget_recorder2, NULL);
      set_recorder_target(retarget_recorder2, retarget_pool_a);
   }
   return 0;
}

static void
case_concurrent_retarget(void)
{
   HANDLE t1, t2;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(retarget_pool_a, 0, sizeof(retarget_pool_a));
   memset(retarget_pool_b, 0, sizeof(retarget_pool_b));
   memset(retarget_recorder1, 0, sizeof(retarget_recorder1));
   memset(retarget_recorder2, 0, sizeof(retarget_recorder2));
   CHECK(create_pool(retarget_pool_a) == S_OK);
   CHECK(create_pool(retarget_pool_b) == S_OK);
   CHECK(create_recorder(retarget_recorder1) == S_OK);
   CHECK(create_recorder(retarget_recorder2) == S_OK);

   t1 = CreateThread(NULL, 0, retarget_thread1, NULL, 0, NULL);
   t2 = CreateThread(NULL, 0, retarget_thread2, NULL, 0, NULL);
   CHECK(t1 != NULL && t2 != NULL);
   if (t1 != NULL)
      WaitForSingleObject(t1, INFINITE);
   if (t2 != NULL)
      WaitForSingleObject(t2, INFINITE);
   if (t1 != NULL)
      CloseHandle(t1);
   if (t2 != NULL)
      CloseHandle(t2);

   CHECK(d3d12_cmd_recorder_target_pool(as_recorder(retarget_recorder1)) ==
         as_pool(retarget_pool_a));
   CHECK(d3d12_cmd_recorder_target_pool(as_recorder(retarget_recorder2)) ==
         as_pool(retarget_pool_a));
   destroy_pool(retarget_pool_a);
   CHECK(d3d12_cmd_recorder_target_pool(as_recorder(retarget_recorder1)) ==
         NULL);
   CHECK(d3d12_cmd_recorder_target_pool(as_recorder(retarget_recorder2)) ==
         NULL);

   destroy_recorder(retarget_recorder1);
   destroy_recorder(retarget_recorder2);
   destroy_pool(retarget_pool_b);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   baseline = live_counts();
   setup_table();

   case_table_and_size();
   case_pool_create_destroy();
   case_pool_flags_undefined();
   case_recorder_create_destroy();
   case_recorder_capability_sets();
   case_recorder_rejections();
   case_recorder_target();
   case_pool_destroy_clears_targets();
   case_acquire_and_lists();
   case_reset_pool();
   case_reset_while_recording();
   case_release_recording();
   case_pool_create_backend_failure();
   case_acquire_backend_failure();
   case_null_arguments();
   case_acquire_null_recording_list();
   case_scratch_layout();
   case_scratch_cross_block();
   case_scratch_edges();
   case_scratch_large();
   case_scratch_reset_reuse();
   case_scratch_large_reset_reuse();
   case_scratch_create_failure();
   case_scratch_rejections();
   case_query_slots_cross_pool();
   case_query_slots_reset();
   case_query_slot_failures();
   case_query_slots_two_kinds();
   case_query_slot_rejections();
   case_reset_point_gate();
   case_acquire_while_reset_pending();
   case_pending_reset_completes_on_acquire();
   case_destroy_waits_point();
   case_destroy_skip_wait_when_removed();
   case_multi_queue_points();
   case_forget_queue_clears_points();
   case_point_table_overflow();
   case_concurrent();
   case_concurrent_retarget();

   {
      struct d3d12_device_live_counts live = live_counts();

      CHECK(live.allocations == baseline.allocations);
      CHECK(live.contexts == baseline.contexts);
      CHECK(live.sync_objects == baseline.sync_objects);
   }

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_cmd_pool_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
