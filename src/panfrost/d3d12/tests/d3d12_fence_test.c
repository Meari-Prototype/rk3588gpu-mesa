/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 栅栏对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_queues 装进设备核心表与命令队列表之后调用，与运行时走
 * 的是同一条路：pfnCalcPrivateFenceSize、pfnCreateFence、pfnDestroyFence、
 * pfnSignalFence 与 pfnWaitForFence。设备用假后端与假运行时建出：PC 上没有本驱动
 * 的适配器，真的 PanVK 设备无法创建（模块文档 rk3588gpu-win/docs/d3d12/queues/fences/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：三个栅栏设备核心表项与命令队列表的两个栅栏项非空；大小返回对象
 *      字节数；描述为空时返回 0 并写一行原因；命令队列表的两个 void* 占位保持空指针。
 *   2. 建拆：FenceCount 取 1，Flags 取 0 与 1，两个 GPU 地址取 0、开发板地址堆
 *      内的偏移、单个为 0 与 0x100000000 一段共五组；两个地址与标志按原样保存；
 *      同步对象计数各加一、拆后减回；建成行写出两个地址的原值，任一为 0 时同一行
 *      写"运行时没有为这个栅栏映射 GPU 地址"；销毁行。
 *   3. 拒绝：FenceCount 取 0、2、0xFFFFFFFF；Fences 为空；Flags 取 2、3、
 *      0xFFFFFFFF；设备、栅栏私有内存与描述指针各为空一次。
 *   4. 信号与等待：Value 取 0、1、UINT64_MAX；PhysicalAdapterMask 不被改；每台
 *      设备第一次调用写一行收到的值，之后不再写；队列与栅栏句柄为空或没有建出时
 *      各拒绝一次。
 *   5. 建拆后三类未释放计数回到基线。
 *   6. 0112、0116 两版的建栅栏入口只收监视栅栏：`FenceType` 0 建成的栅栏与 0110
 *      档同一参数建出的栅栏一致；1、2、3 各拒绝一次，原因行按取值各写一次；私有
 *      大小四种取值都回监视栅栏的大小。0116 的两个入口另测 0 建成与 2 拒绝。
 */
// 文档：D12-QUE-FENCE

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_core_ver.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_fence.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"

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
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;

/* 建出设备之后三类对象的计数。假后端把 kmod 设备记作一个上下文、内部物理设备
 * 记作一个同步对象、内部逻辑设备记作一个分配，因此基线不是 0。 */
static struct d3d12_device_live_counts baseline;

/* 运行时给的栅栏与队列私有内存。对象大小由各自的 private_size 回答，这里给足
 * 512 字节并核对它够用。 */
static uint64_t fence_mem[64];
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
   memset(&queue_table, 0, sizeof(queue_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_queue = &queue_table;
   d3d12_ddi_area_queues(&table_list);
}

static struct d3d12_device_live_counts
live_counts(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts;
}

/* ---- 建拆栅栏与队列的辅助 -------------------------------------------------- */

/* 按给定的 FenceCount、Flags 与两个地址建一个栅栏。desc 由调用方给，便于构造
 * Fences 为空的情形。 */
static HRESULT
create_fence_args(UINT count, D3D12DDI_FENCE *fences,
                  D3D12DDI_FENCE_FLAGS flags, uint64_t value_addr,
                  uint64_t monitored_addr, void *mem)
{
   D3D12DDIARG_CREATE_FENCE args;
   D3D12DDI_HFENCE hFence;
   D3D12DDI_HDEVICE hDevice = make_device();

   if (fences != NULL) {
      memset(fences, 0, 2 * sizeof(*fences));
      fences[0].FenceValue.BaseAddress = value_addr;
      fences[0].FenceMonitoredValue.BaseAddress = monitored_addr;
      fences[0].Flags = flags;
   }

   memset(&args, 0, sizeof(args));
   args.FenceCount = count;
   args.Fences = fences;

   memset(&hFence, 0, sizeof(hFence));
   hFence.pDrvPrivate = mem;

   return core_table.pfnCreateFence(hDevice, hFence, &args);
}

static HRESULT
create_fence(D3D12DDI_FENCE_FLAGS flags, uint64_t value_addr,
             uint64_t monitored_addr, void *mem)
{
   D3D12DDI_FENCE fences[2];

   return create_fence_args(1, fences, flags, value_addr, monitored_addr, mem);
}

static void
destroy_fence(void *mem)
{
   D3D12DDI_HFENCE hFence;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hFence, 0, sizeof(hFence));
   hFence.pDrvPrivate = mem;
   core_table.pfnDestroyFence(hDevice, hFence);
}

static HRESULT
create_queue(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = (void *)(uintptr_t)0x1000;

   return core_table.pfnCreateCommandQueue(hDevice, &args, hQueue, hRTQueue);
}

static void
destroy_queue(void)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   core_table.pfnDestroyCommandQueue(hDevice, hQueue);
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_and_size(void)
{
   D3D12DDIARG_CREATE_FENCE args;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.FenceCount = 1;

   CHECK(core_table.pfnCalcPrivateFenceSize != NULL);
   CHECK(core_table.pfnCreateFence != NULL);
   CHECK(core_table.pfnDestroyFence != NULL);
   CHECK(queue_table.pfnSignalFence != NULL);
   CHECK(queue_table.pfnWaitForFence != NULL);

   /* 队列三项与提交项仍由本区写；两个 void* 占位保持空指针。 */
   CHECK(core_table.pfnCalcPrivateCommandQueueSize != NULL);
   CHECK(core_table.pfnCreateCommandQueue != NULL);
   CHECK(core_table.pfnDestroyCommandQueue != NULL);
   CHECK(queue_table.pfnExecuteCommandLists != NULL);
   CHECK(queue_table.pfnUnused == NULL);
   CHECK(queue_table.pfnUnused2 == NULL);

   CHECK(d3d12_fence_private_size() <= sizeof(fence_mem));
   CHECK(core_table.pfnCalcPrivateFenceSize(hDevice, &args) ==
         d3d12_fence_private_size());

   sink_reset();
   CHECK(core_table.pfnCalcPrivateFenceSize(hDevice, NULL) == 0);
   CHECK(sink_contains("pArgs is NULL"));
}

static void
case_create_and_destroy(void)
{
   static const D3D12DDI_FENCE_FLAGS flags[2] = {
      D3D12DDI_FENCE_FLAG_NONE,
      D3D12DDI_FENCE_FLAG_BOTTOM_OF_PIPE,
   };
   /* 地址取值：{0,0} 是开发板实测（建成行 `fence value 0x0, monitored value
    * 0x0, flags 0x1`，D3D11 与 D3D12 之间互开互发互等的栅栏）；0x102000000 一段
    * 取开发板地址堆内的偏移；{0, 非 0} 与 {非 0, 0} 覆盖只有一个地址为 0 的情形；
    * 0x100000000 一段是 64 位地址高位非 0 的代表值。 */
   static const uint64_t addresses[5][2] = {
      { 0, 0 },
      { 0x102000000ull, 0x102000008ull },
      { 0, 0x102000010ull },
      { 0x102000010ull, 0 },
      { 0x100000000ull, 0x100000008ull },
   };
   uint32_t f, a;

   for (f = 0; f < 2; f++) {
      for (a = 0; a < sizeof(addresses) / sizeof(addresses[0]); a++) {
         struct d3d12_device_live_counts before = live_counts();
         struct d3d12_device_live_counts after;
         struct d3d12_fence *fence = (struct d3d12_fence *)fence_mem;
         char want[192];
         HRESULT hr;

         sink_reset();
         memset(fence_mem, 0, sizeof(fence_mem));

         hr = create_fence(flags[f], addresses[a][0], addresses[a][1],
                           fence_mem);
         CHECK(hr == S_OK);

         after = live_counts();
         CHECK(after.sync_objects == before.sync_objects + 1);

         CHECK(d3d12_fence_is_created(fence));
         CHECK(d3d12_fence_value_address(fence) == addresses[a][0]);
         CHECK(d3d12_fence_monitored_address(fence) == addresses[a][1]);
         CHECK(d3d12_fence_flags(fence) == flags[f]);

         snprintf(want, sizeof(want),
                  "created: fence value 0x%llx, monitored value 0x%llx, "
                  "flags 0x%x, FenceValue=0x%llx MonitoredValue=0x%llx%s",
                  (unsigned long long)addresses[a][0],
                  (unsigned long long)addresses[a][1], (unsigned)flags[f],
                  (unsigned long long)addresses[a][0],
                  (unsigned long long)addresses[a][1],
                  addresses[a][0] == 0 || addresses[a][1] == 0
                     ? ": the runtime did not map a GPU address for this fence"
                     : "");
         CHECK(sink_contains(want));
         /* 两个地址都不为 0 时不写"没有映射地址"这一句。 */
         CHECK(sink_count("the runtime did not map a GPU address for this "
                          "fence") ==
               (addresses[a][0] == 0 || addresses[a][1] == 0 ? 1 : 0));

         destroy_fence(fence_mem);
         CHECK(!d3d12_fence_is_created(fence));
         CHECK(d3d12_fence_value_address(fence) == 0);
         CHECK(d3d12_fence_monitored_address(fence) == 0);
         CHECK(d3d12_fence_flags(fence) == 0);

         after = live_counts();
         CHECK(after.sync_objects == before.sync_objects);

         snprintf(want, sizeof(want),
                  "destroyed: fence value 0x%llx, monitored value 0x%llx",
                  (unsigned long long)addresses[a][0],
                  (unsigned long long)addresses[a][1]);
         CHECK(sink_contains(want));
      }
   }
}

/* 一份描述被拒绝：核对返回值、对象没有建出、计数不变与原因行。 */
static void
check_rejected(UINT count, D3D12DDI_FENCE *fences, D3D12DDI_FENCE_FLAGS flags,
               const char *field, const char *reason)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_fence *fence = (struct d3d12_fence *)fence_mem;
   char want[64];
   HRESULT hr;

   sink_reset();
   memset(fence_mem, 0, sizeof(fence_mem));

   hr = create_fence_args(count, fences, flags, 0x102000000ull,
                          0x102000008ull, fence_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(!d3d12_fence_is_created(fence));

   after = live_counts();
   CHECK(after.sync_objects == before.sync_objects);

   snprintf(want, sizeof(want), "%s", field);
   CHECK(sink_contains(want));
   CHECK(sink_contains(reason));
}

static void
case_rejections(void)
{
   D3D12DDI_FENCE fences[2];

   /* FenceCount：0、2、0xFFFFFFFF。 */
   check_rejected(0, NULL, D3D12DDI_FENCE_FLAG_NONE, "FenceCount",
                  "is not 1");
   check_rejected(2, fences, D3D12DDI_FENCE_FLAG_NONE, "FenceCount",
                  "is not 1");
   check_rejected(0xFFFFFFFFu, fences, D3D12DDI_FENCE_FLAG_NONE, "FenceCount",
                  "is not 1");

   /* Fences 为空而 FenceCount 为 1。 */
   check_rejected(1, NULL, D3D12DDI_FENCE_FLAG_NONE, "Fences", "is NULL");

   /* Flags：2、3、0xFFFFFFFF。 */
   check_rejected(1, fences, (D3D12DDI_FENCE_FLAGS)2, "Flags",
                  "has unknown bits");
   check_rejected(1, fences, (D3D12DDI_FENCE_FLAGS)3, "Flags",
                  "has unknown bits");
   check_rejected(1, fences, (D3D12DDI_FENCE_FLAGS)0xFFFFFFFF, "Flags",
                  "has unknown bits");
}

static void
case_null_arguments(void)
{
   D3D12DDIARG_CREATE_FENCE args;
   D3D12DDI_FENCE fences[2];
   D3D12DDI_HFENCE hFence;
   D3D12DDI_HDEVICE hDevice = make_device();
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   HRESULT hr;

   memset(&args, 0, sizeof(args));
   args.FenceCount = 1;
   args.Fences = fences;
   memset(fences, 0, sizeof(fences));
   memset(&hFence, 0, sizeof(hFence));
   hFence.pDrvPrivate = fence_mem;

   /* 设备为空。 */
   sink_reset();
   {
      D3D12DDI_HDEVICE null_device;

      memset(&null_device, 0, sizeof(null_device));
      hr = core_table.pfnCreateFence(null_device, hFence, &args);
   }
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("hDevice is NULL"));

   /* 栅栏私有内存为空。 */
   sink_reset();
   hFence.pDrvPrivate = NULL;
   hr = core_table.pfnCreateFence(hDevice, hFence, &args);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("hFence.pDrvPrivate is NULL"));

   /* 描述指针为空。 */
   sink_reset();
   hFence.pDrvPrivate = fence_mem;
   hr = core_table.pfnCreateFence(hDevice, hFence, NULL);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("pArgs is NULL"));

   after = live_counts();
   CHECK(after.sync_objects == before.sync_objects);
}

static void
case_destroy_not_created(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   D3D12DDI_HFENCE hFence;
   D3D12DDI_HDEVICE hDevice = make_device();

   sink_reset();
   memset(fence_mem, 0, sizeof(fence_mem));
   destroy_fence(fence_mem);
   CHECK(sink_contains("was not created"));

   sink_reset();
   memset(&hFence, 0, sizeof(hFence));
   core_table.pfnDestroyFence(hDevice, hFence);
   CHECK(sink_contains("hFence.pDrvPrivate is NULL"));

   after = live_counts();
   CHECK(after.sync_objects == before.sync_objects);
}

/* 信号与等待：值取 0、1、UINT64_MAX；PhysicalAdapterMask 不被改；每台设备第一次
 * 调用写一行收到的值，之后不再写；句柄不合格时各拒绝一次。 */
static void
case_signal_and_wait(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   D3D12DDIARG_FENCE_OPERATION op;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HFENCE hFence;
   D3D12DDI_HCOMMANDQUEUE bad_queue;
   D3D12DDI_HFENCE bad_fence;
   struct d3d12_fence *fence = (struct d3d12_fence *)fence_mem;
   const uint32_t mask = 0x5A5A5A5Au;

   d3d12_fence_reset_log_for_test();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   memset(fence_mem, 0, sizeof(fence_mem));
   CHECK(create_queue() == S_OK);
   CHECK(create_fence(D3D12DDI_FENCE_FLAG_NONE, 0x102000000ull,
                      0x102000008ull, fence_mem) == S_OK);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   memset(&hFence, 0, sizeof(hFence));
   hFence.pDrvPrivate = fence_mem;

   /* 信号：Value 0，PhysicalAdapterMask 保持原值。 */
   memset(&op, 0, sizeof(op));
   op.Fence = hFence;
   op.Value = 0;
   op.PhysicalAdapterMask = mask;
   queue_table.pfnSignalFence(hQueue, &op);
   CHECK(op.PhysicalAdapterMask == mask);
   CHECK(op.Value == 0);
   CHECK(sink_count("pfnSignalFence: queue") == 1);
   CHECK(sink_contains("value 0, physical adapter mask 0x5a5a5a5a"));

   /* 同一台设备第二次信号：不再写那一行。 */
   op.Value = 1;
   queue_table.pfnSignalFence(hQueue, &op);
   CHECK(op.PhysicalAdapterMask == mask);
   CHECK(sink_count("pfnSignalFence: queue") == 1);

   /* 等待：Value 取 UINT64_MAX，第一次写一行。 */
   op.Value = UINT64_MAX;
   queue_table.pfnWaitForFence(hQueue, &op);
   CHECK(op.PhysicalAdapterMask == mask);
   CHECK(op.Value == UINT64_MAX);
   CHECK(sink_count("pfnWaitForFence: queue") == 1);
   CHECK(sink_contains("value 18446744073709551615"));

   /* 同一台设备第二次等待：不再写那一行。 */
   op.Value = 0;
   queue_table.pfnWaitForFence(hQueue, &op);
   CHECK(sink_count("pfnWaitForFence: queue") == 1);

   /* 队列句柄为空。 */
   sink_reset();
   memset(&bad_queue, 0, sizeof(bad_queue));
   queue_table.pfnSignalFence(bad_queue, &op);
   CHECK(sink_contains("hQueue.pDrvPrivate is NULL"));

   /* 队列没有建出。 */
   sink_reset();
   memset(&bad_queue, 0, sizeof(bad_queue));
   bad_queue.pDrvPrivate = fence_mem;
   queue_table.pfnWaitForFence(bad_queue, &op);
   CHECK(sink_contains("was not created"));

   /* 操作结构为空。 */
   sink_reset();
   queue_table.pfnSignalFence(hQueue, NULL);
   CHECK(sink_contains("pOperation is NULL"));

   /* 栅栏句柄为空。 */
   sink_reset();
   memset(&bad_fence, 0, sizeof(bad_fence));
   op.Fence = bad_fence;
   queue_table.pfnWaitForFence(hQueue, &op);
   CHECK(sink_contains("Fence.pDrvPrivate is NULL"));

   /* 拆掉栅栏，再用它的内存做"没有建出"的用例。 */
   destroy_fence(fence_mem);
   CHECK(!d3d12_fence_is_created(fence));

   /* 栅栏没有建出。 */
   sink_reset();
   op.Fence = hFence;
   queue_table.pfnSignalFence(hQueue, &op);
   CHECK(sink_contains("was not created"));

   destroy_queue();

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* ---- 0112、0116 两版的建栅栏入口 -------------------------------------------- */

/* 两版入参在 FenceType 之后用联合体给出监视栅栏描述；本驱动只支持监视栅栏。
 * 0110 档的入口建一个作对照，0112 档的入口以同一参数建出的对象与它一致；原生
 * 栅栏与表外取值按取值各拒绝一次并各写一行原因；私有大小四种取值都回监视栅栏
 * 的大小。0116 的两个入口测 0 建成与 2 拒绝。 */
static void
case_core_0112_fence_entries(void)
{
   D3D12DDIARG_CREATE_FENCE_0112 args;
   D3D12DDIARG_CREATE_FENCE_0116 args_0116;
   D3D12DDI_FENCE desc;
   D3D12DDI_HFENCE hFence;
   D3D12DDI_HRTFENCE hRTFence;
   D3D12DDI_HDEVICE hDevice = make_device();
   struct d3d12_fence *fence = (struct d3d12_fence *)fence_mem;
   const uint64_t value_addr = 0x102000000ull;
   const uint64_t monitored_addr = 0x102000008ull;
   char prefix[32];
   char want[224];
   unsigned type;

   memset(&hFence, 0, sizeof(hFence));
   hFence.pDrvPrivate = fence_mem;
   memset(&hRTFence, 0, sizeof(hRTFence));
   hRTFence.handle = (void *)(uintptr_t)0x2000;
   memset(&desc, 0, sizeof(desc));
   desc.FenceValue.BaseAddress = value_addr;
   desc.FenceMonitoredValue.BaseAddress = monitored_addr;
   desc.Flags = D3D12DDI_FENCE_FLAG_NONE;

   /* 0110 档的入口建一个作对照。 */
   memset(fence_mem, 0, sizeof(fence_mem));
   CHECK(create_fence(D3D12DDI_FENCE_FLAG_NONE, value_addr, monitored_addr,
                      fence_mem) == S_OK);
   CHECK(d3d12_fence_is_created(fence));
   CHECK(d3d12_fence_value_address(fence) == value_addr);
   CHECK(d3d12_fence_monitored_address(fence) == monitored_addr);
   destroy_fence(fence_mem);

   /* 0112 档、监视栅栏：同一参数建出的对象与 0110 档相同。 */
   memset(&args, 0, sizeof(args));
   memset(fence_mem, 0, sizeof(fence_mem));
   sink_reset();
   args.FenceType = D3D12DDI_FENCE_TYPE_MONITORED;
   args.MonitoredFenceArgs = desc;
   CHECK(d3d12_ddi_0112_pfnCreateFence(hDevice, hFence, hRTFence, &args) ==
         S_OK);
   CHECK(d3d12_fence_is_created(fence));
   CHECK(d3d12_fence_value_address(fence) == value_addr);
   CHECK(d3d12_fence_monitored_address(fence) == monitored_addr);
   CHECK(d3d12_fence_flags(fence) == D3D12DDI_FENCE_FLAG_NONE);
   CHECK(sink_count("FenceType=") == 0);
   destroy_fence(fence_mem);

   /* FenceType 取 1、2、3：各拒绝一次，原因行按取值各写一次；同一取值再次调用
    * 不再写行（登记表的键按取值分）。 */
   for (type = 1; type <= 3; type++) {
      memset(&args, 0, sizeof(args));
      args.FenceType = (D3D12DDI_FENCE_TYPE_0112)type;
      memset(fence_mem, 0xa5, sizeof(fence_mem));
      sink_reset();
      CHECK(d3d12_ddi_0112_pfnCreateFence(hDevice, hFence, hRTFence, &args) ==
            E_INVALIDARG);
      CHECK(!d3d12_fence_is_created(fence));
      snprintf(want, sizeof(want),
               "pfnCreateFence: FenceType=%u (%s) is not supported "
               "(NativeGpuFenceSupported is FALSE), return E_INVALIDARG "
               "(0x80070057)",
               type,
               type == 1 ? "NATIVE"
                         : type == 2 ? "OPENED_NATIVE" : "unknown");
      CHECK(sink_contains(want));
      CHECK(d3d12_ddi_0112_pfnCreateFence(hDevice, hFence, hRTFence, &args) ==
            E_INVALIDARG);
      snprintf(prefix, sizeof(prefix), "FenceType=%u (", type);
      CHECK(sink_count(prefix) == 1);
   }

   /* 私有大小：四种取值都回监视栅栏的大小；1、2、3 的原因行按取值各写一次。 */
   for (type = 0; type <= 3; type++) {
      memset(&args, 0, sizeof(args));
      args.FenceType = (D3D12DDI_FENCE_TYPE_0112)type;
      if (type == 0)
         args.MonitoredFenceArgs = desc;
      sink_reset();
      CHECK(d3d12_ddi_0112_pfnCalcPrivateFenceSize(hDevice, &args) ==
            d3d12_fence_private_size());
      snprintf(prefix, sizeof(prefix), "FenceType=%u (", type);
      if (type == 0) {
         CHECK(sink_count(prefix) == 0);
      } else {
         snprintf(want, sizeof(want),
                  "pfnCalcPrivateFenceSize: FenceType=%u (%s) is not supported "
                  "(NativeGpuFenceSupported is FALSE), the private size of a "
                  "monitored fence is answered",
                  type,
                  type == 1 ? "NATIVE"
                            : type == 2 ? "OPENED_NATIVE" : "unknown");
         CHECK(sink_contains(want));
         CHECK(sink_count(prefix) == 1);
         /* 同一取值再次调用不再写行。 */
         (void)d3d12_ddi_0112_pfnCalcPrivateFenceSize(hDevice, &args);
         CHECK(sink_count(prefix) == 1);
      }
   }

   /* 描述为空：交给现有入口按空描述的口径拒绝并写原因。 */
   sink_reset();
   CHECK(d3d12_ddi_0112_pfnCalcPrivateFenceSize(hDevice, NULL) == 0);
   CHECK(sink_contains("pArgs is NULL"));
   sink_reset();
   CHECK(d3d12_ddi_0112_pfnCreateFence(hDevice, hFence, hRTFence, NULL) ==
         E_INVALIDARG);
   CHECK(sink_contains("pArgs is NULL"));

   /* 0116 的两个入口：监视栅栏建成，OPENED_NATIVE 按原因拒绝。 */
   memset(&args_0116, 0, sizeof(args_0116));
   memset(fence_mem, 0, sizeof(fence_mem));
   sink_reset();
   args_0116.FenceType = D3D12DDI_FENCE_TYPE_MONITORED;
   args_0116.MonitoredFenceArgs = desc;
   CHECK(d3d12_ddi_0116_pfnCreateFence(hDevice, hFence, hRTFence, &args_0116) ==
         S_OK);
   CHECK(d3d12_fence_is_created(fence));
   CHECK(d3d12_fence_value_address(fence) == value_addr);
   destroy_fence(fence_mem);

   memset(&args_0116, 0, sizeof(args_0116));
   args_0116.FenceType = D3D12DDI_FENCE_TYPE_OPENED_NATIVE;
   memset(fence_mem, 0xa5, sizeof(fence_mem));
   sink_reset();
   CHECK(d3d12_ddi_0116_pfnCreateFence(hDevice, hFence, hRTFence, &args_0116) ==
         E_INVALIDARG);
   CHECK(!d3d12_fence_is_created(fence));
   CHECK(sink_contains("FenceType=2 (OPENED_NATIVE) is not supported"));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));
   CHECK(d3d12_ddi_0116_pfnCalcPrivateFenceSize(hDevice, &args_0116) ==
         d3d12_fence_private_size());
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   baseline = live_counts();
   setup_table();

   case_table_and_size();
   case_create_and_destroy();
   case_rejections();
   case_null_arguments();
   case_destroy_not_created();
   case_signal_and_wait();
   case_core_0112_fence_entries();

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

   printf("d3d12_fence_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
