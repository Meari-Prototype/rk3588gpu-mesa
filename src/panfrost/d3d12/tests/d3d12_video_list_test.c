/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频命令列表对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_command_lists 装进设备核心表与命令列表表之后调用，
 * 与运行时走的是同一条路：pfnCalcPrivateCommandListSize、pfnCreateCommandList、
 * pfnDestroyCommandList、pfnCloseCommandList 与 pfnResetCommandList。设备用假
 * 后端与假运行时建出；适配器用假运行时打开并经 pfnFillDDITable 记下 0 号命令列表
 * 表与三张视频命令列表表的句柄，建列表的选表回调走真适配器查询。
 *
 * 用例分两组：用例 1～8 与用例 15是列表对象与分配器内存的（3、4、5 三行合在
 * 一组），用例 9～14是三张列表表的公共项与列表一级的永久桩：
 *   1. 三类视频队列各建一张 DIRECT 列表：都 S_OK；选表回调收到的句柄依次是
 *      解码、编码、处理列表表的句柄；解码与编码是视频列表对象，处理是 3D 对象；
 *      pfnCalcPrivateCommandListSize 对解码与编码列表不小于视频对象、对处理
 *      列表等于 3D 对象。
 *   2. 解码列表的 Type 为 BUNDLE：E_INVALIDARG，一行带 Type。
 *   3. 解码列表复位（录制器 0x10、池 A）后追加 16、100、70000 字节三条记录：
 *      载荷都按 16 字节对齐，70000 字节一条单独一块；关闭后 closed 为真。
 *   4. 池 A 不复位、列表再复位并追加一条：上一次的三条载荷内容不变。
 *   5. 池 A 复位后再复位列表：CPU 内存区回到起点（64 KiB 的块保留、单独的大块
 *      释放），下一次追加的载荷地址与第一次相同。
 *   6. 录制中追加时 CPU 内存分配失败（测试入口注入）：列表进入出错态，运行时
 *      错误回调收到一次 E_OUTOFMEMORY，此后的追加回空、不再报。
 *   7. 伴随段命令缓冲：连调两次同一个命令缓冲，中间追加一条 DECODE_FRAME 之后
 *      是新的一段；关闭时两段都已结束；记录次序为伴随、解码、伴随。
 *   8. 录制器 0x10 而列表 0x40 时复位：与 3D 的规则相同（不比 QueueFlags），
 *      复位成功，回执里写结论；另核录制先导在已建、录制与出错三态的回值。
 *   9. 解码列表录制中调 pfnSetProtectedResourceSession：空句柄不写日志、不改
 *      状态、不报错；非空句柄把列表置入出错态，错误回调一次（E_NOTIMPL），
 *      一行写出句柄值，再调一次不再报。
 *  10. 编码列表的列表一级永久桩：pfnEstimateMotion 与
 *      pfnExecuteVideoExtensionCommand 各置列表错误一次（同一次录制只报第一
 *      次），原因行写出成员名；关闭再复位之后第二次录制仍然报一次。
 *  11. 解码列表的 pfnResourceBarrier：VIDEO_DECODE_WRITE→COMMON 的项收下（不
 *      写原因、不录命令），RENDER_TARGET→COMMON 的项写一行状态位取值的原因并
 *      把列表置入出错态；后端一条屏障也没有收到，列表的记录为 0 条。
 *  12. 处理列表的 pfnResourceBarrier 走 3D 列表表的同名实现：假后端收到一次
 *      cmd:barrier 记录。
 *  13. 处理列表的受保护会话与列表一级的永久桩（同一份实现按对象魔数分派到 3D
 *      列表对象）：扩展命令把列表置入出错态并写成员名；受保护会话的空句柄不写
 *      日志、不改状态，非空句柄置错并写出句柄值。
 *  14. 三张列表表的表项：解码与编码表的公共项不是桩、两张表同名项是同一个函
 *      数指针；处理表的六项与 3D 列表表同名项是同一个函数指针。
 *  15. 池销毁时列表正在录制：取伴随段命令缓冲（池登记这张列表）后销毁池，列表
 *      进入出错态、记录数为 0、第一条记录回空、可提交对象不再可以提交；列表
 *      随后销毁时不碰已销毁的池。
 *  16. 解码与编码列表的增强屏障只核规范集合的同步位（SYNC_NONE、SYNC_ALL、本
 *      类型的视频位、SYNC_SPLIT）：开发板实测的原值（SYNC_ALL→视频位）、NONE
 *      加 NO_ACCESS、拆分对的一半都收下，不置错、不录记录、后端没有屏障；集
 *      合外的位（0x4、0x2）写一行原因并把列表置错，关闭复位之后再拒一次仍然
 *      报；处理列表的增强屏障走 3D 列表表的同名入口，视频位收下、不置错。
 *
 * 假运行时、假后端与日志收集器的写法照 d3d12_cmd_list_test.c。
 * 文档：VID-D12V
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_list.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_list_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12videolisttest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static D3D12DDIARG_OPENADAPTER open_args;

/* 三张视频命令列表表的填表缓冲：大小要精确等于表结构的大小，pfnFillDDITable
 * 才收下。表项本身不在本用例里调用（摄制的各项归后续单元），只核对记下的
 * 运行时表句柄。 */
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 video_decode_fill;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 video_process_fill;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 video_encode_fill;

/* 0 号命令列表表与三张视频列表表的运行时句柄哨兵；选表回调收到的应是它们。 */
#define TEST_TABLE_HANDLE ((void *)0xA11CE5u)
#define TEST_DECODE_TABLE ((void *)0xA11CE10u)
#define TEST_PROCESS_TABLE ((void *)0xA11CE20u)
#define TEST_ENCODE_TABLE ((void *)0xA11CE40u)

/* 运行时给的池、录制器与列表私有内存。大小由各自的 private_size 回答，这里给足
 * 并核对够用。 */
static _Alignas(16) unsigned char pool_mem[1024];
static _Alignas(16) unsigned char recorder_mem[256];
static _Alignas(16) unsigned char list_mem[4096];
static _Alignas(16) unsigned char list_mem2[4096];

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

   /* 0 号命令列表表与三张视频命令列表表：表句柄按表类型各记一个，建列表时按
    * 队列类型取。运行时在开发板上对三张视频表报的表号都是 0。 */
   memset(&cl_table, 0, sizeof(cl_table));
   hrt_table.handle = TEST_TABLE_HANDLE;
   if (FAILED(rt.funcs.pfnFillDDITable(
          open_args.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &cl_table,
          sizeof(cl_table), 0, hrt_table))) {
      fprintf(stderr, "FAIL: cannot fill the command list table\n");
      fails++;
   }
   hrt_table.handle = TEST_DECODE_TABLE;
   if (FAILED(rt.funcs.pfnFillDDITable(
          open_args.hAdapter,
          D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE, &video_decode_fill,
          sizeof(video_decode_fill), 0, hrt_table))) {
      fprintf(stderr, "FAIL: cannot fill the video decode list table\n");
      fails++;
   }
   hrt_table.handle = TEST_PROCESS_TABLE;
   if (FAILED(rt.funcs.pfnFillDDITable(
          open_args.hAdapter,
          D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS,
          &video_process_fill, sizeof(video_process_fill), 0, hrt_table))) {
      fprintf(stderr, "FAIL: cannot fill the video process list table\n");
      fails++;
   }
   hrt_table.handle = TEST_ENCODE_TABLE;
   if (FAILED(rt.funcs.pfnFillDDITable(
          open_args.hAdapter,
          D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE, &video_encode_fill,
          sizeof(video_encode_fill), 0, hrt_table))) {
      fprintf(stderr, "FAIL: cannot fill the video encode list table\n");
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
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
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
create_pool_at(void *mem)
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
reset_pool(void *mem)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   core_table.pfnResetCommandPool(hDevice, hPool);
}

static void
destroy_pool(void *mem)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   core_table.pfnDestroyCommandPool(hDevice, hPool);
}

static HRESULT
create_recorder_at(void *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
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
destroy_recorder(void *mem)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   core_table.pfnDestroyCommandRecorder(hDevice, hRecorder);
}

static void
set_recorder_target(void *recorder, void *pool)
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

static HRESULT
create_list_at(void *mem, D3D12DDI_COMMAND_LIST_TYPE type,
               D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
               D3D12DDI_COMMAND_LIST_FLAGS list_flags, UINT node_mask, UINT64 id,
               void *hrt)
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

static void
destroy_list(void *mem)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   core_table.pfnDestroyCommandList(hDevice, hList);
}

static void
reset_list(void *mem, void *recorder)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResetCommandList(hList, &args);
}

static void
close_list(void *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnCloseCommandList(hList);
}

static struct d3d12_video_list *
video_list_of(void *mem)
{
   return (struct d3d12_video_list *)mem;
}

static D3D12DDI_HCOMMANDLIST
list_handle_at(void *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   return hList;
}

/* 一张视频列表从建到录制态的准备：池、录制器（按队列类型）与列表，并复位一次
 * 进入录制态。各用例共用同一组静态内存，调用方先清零。 */
static void
begin_recording(void *list_mem_ptr, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, queue_flags) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list_at(list_mem_ptr, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        queue_flags, 0, 0, 1, &rt) == S_OK);
   reset_list(list_mem_ptr, recorder_mem);
}

static int
backend_cmd_name_count(const char *name)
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

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_create_and_tables(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HDEVICE hDevice = make_device();
   const struct d3d12_fake_rt_cmdlist_cb *cb;

   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_reset();
   sink_reset();
   memset(list_mem, 0, sizeof(list_mem));
   memset(list_mem2, 0, sizeof(list_mem2));

   /* 三类视频队列各建一张直接列表：解码 0x10、编码 0x40、处理 0x20（头文件的
    * 三个视频位原值）。 */
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 0, 0, 1,
                        &rt) == S_OK);
   CHECK(create_list_at(list_mem2, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 0, 0, 2,
                        &rt) == S_OK);
   {
      static _Alignas(16) unsigned char process_mem[4096];

      memset(process_mem, 0, sizeof(process_mem));
      CHECK(create_list_at(process_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                           D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, 0, 0,
                           3, &rt) == S_OK);
      /* 处理列表留在 3D 对象一侧，解码与编码是视频列表对象。 */
      CHECK(d3d12_cmd_list_is_created((struct d3d12_cmd_list *)process_mem));
      CHECK(!d3d12_video_list_is_created(video_list_of(process_mem)));
      destroy_list(process_mem);
   }
   CHECK(d3d12_video_list_is_created(video_list_of(list_mem)));
   CHECK(d3d12_video_list_is_created(video_list_of(list_mem2)));
   CHECK(d3d12_video_list_queue_type(video_list_of(list_mem)) ==
         D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE);
   CHECK(d3d12_video_list_queue_type(video_list_of(list_mem2)) ==
         D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_CREATED);
   CHECK(d3d12_video_list_submittable(video_list_of(list_mem))->magic ==
         D3D12_QUEUE_SUBMITTABLE_MAGIC);

   /* 选表回调：三次调用，句柄依次是解码、编码、处理列表表。 */
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 3);
   cb = d3d12_fake_rt_cmdlist(&rt, 0);
   CHECK(cb != NULL && cb->table == TEST_DECODE_TABLE);
   cb = d3d12_fake_rt_cmdlist(&rt, 1);
   CHECK(cb != NULL && cb->table == TEST_ENCODE_TABLE);
   cb = d3d12_fake_rt_cmdlist(&rt, 2);
   CHECK(cb != NULL && cb->table == TEST_PROCESS_TABLE);

   /* 私有内存大小：解码与编码列表不小于视频对象，处理列表与 3D 列表相同。 */
   CHECK(d3d12_video_list_private_size() <= sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE;
   CHECK(core_table.pfnCalcPrivateCommandListSize(hDevice, &args) >=
         d3d12_video_list_private_size());
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
   CHECK(core_table.pfnCalcPrivateCommandListSize(hDevice, &args) >=
         d3d12_video_list_private_size());
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS;
   CHECK(core_table.pfnCalcPrivateCommandListSize(hDevice, &args) ==
         d3d12_cmd_list_private_size());

   destroy_list(list_mem);
   destroy_list(list_mem2);
}

static void
case_create_bundle_rejected(void)
{
   sink_reset();
   memset(list_mem, 0, sizeof(list_mem));

   /* 视频列表没有 Bundle 的重放口：拒绝并写出 Type 的取值。 */
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_BUNDLE,
                        D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 0, 0, 1,
                        &rt) == E_INVALIDARG);
   CHECK(sink_contains("Type=1"));
   CHECK(sink_contains("for a video queue"));
   CHECK(!d3d12_video_list_is_created(video_list_of(list_mem)));
}

/* 3～5：记录的内存、跨块、列表复位与池复位。 */
static void
case_records_and_blocks(void)
{
   void *p1, *p2, *p3, *p4, *p5;
   const struct d3d12_video_cmd_record *record;
   struct d3d12_video_list *list = video_list_of(list_mem);

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 0, 0, 1,
                        &rt) == S_OK);

   /* 复位不取命令缓冲：池的已用链表仍为空。 */
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 0);

   /* 3：三条记录，载荷按 16 字节对齐；70000 字节一条单独一块。 */
   p1 = d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME, 16);
   CHECK(p1 != NULL);
   CHECK(((uintptr_t)p1 % 16u) == 0);
   if (p1 != NULL)
      memset(p1, 0x11, 16);
   p2 = d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME, 100);
   CHECK(p2 != NULL);
   CHECK(((uintptr_t)p2 % 16u) == 0);
   if (p2 != NULL)
      memset(p2, 0x22, 100);
   p3 = d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME, 70000);
   CHECK(p3 != NULL);
   CHECK(((uintptr_t)p3 % 16u) == 0);
   if (p3 != NULL)
      memset(p3, 0x33, 70000);

   CHECK(d3d12_video_list_record_count(list) == 3);
   CHECK(d3d12_cmd_pool_cpu_block_count((struct d3d12_cmd_pool *)pool_mem) == 2);
   /* 交出的字节数含每条记录的 16 字节对齐前缀。 */
   CHECK(d3d12_cmd_pool_cpu_bytes((struct d3d12_cmd_pool *)pool_mem) ==
         3 * (uint64_t)D3D12_VIDEO_CMD_PREFIX_BYTES + (uint64_t)16 + 100 +
            70000);

   record = d3d12_video_list_first_record(list);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_DECODE_FRAME);
   CHECK(record != NULL && record->bytes == 16);
   CHECK(record != NULL && d3d12_video_cmd_payload(record) == p1);
   record = record != NULL ? record->next : NULL;
   CHECK(record != NULL && record->bytes == 100);
   CHECK(record != NULL && d3d12_video_cmd_payload(record) == p2);
   record = record != NULL ? record->next : NULL;
   CHECK(record != NULL && record->bytes == 70000);
   CHECK(record != NULL && d3d12_video_cmd_payload(record) == p3);
   CHECK(record != NULL && record->next == NULL);

   close_list(list_mem);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(d3d12_video_list_submittable(list)->closed == true);
   /* 没有伴随段：关闭不取用、也不结束命令缓冲。 */
   CHECK(backend_cmd_name_count("cmd:cmdbuf_acquire") == 0);
   CHECK(backend_cmd_name_count("cmd:cmdbuf_end") == 0);

   /* 4：池 A 不复位，列表再复位并追加一条：上一次的三条载荷内容不变。 */
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(list) == 0);
   p4 = d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME, 32);
   CHECK(p4 != NULL);
   CHECK(p4 != p1);
   if (p4 != NULL)
      memset(p4, 0x44, 32);
   CHECK(p1 != NULL && ((unsigned char *)p1)[0] == 0x11);
   CHECK(p2 != NULL && ((unsigned char *)p2)[0] == 0x22);
   CHECK(p2 != NULL && ((unsigned char *)p2)[99] == 0x22);
   CHECK(p3 != NULL && ((unsigned char *)p3)[0] == 0x33);
   CHECK(p3 != NULL && ((unsigned char *)p3)[69999] == 0x33);
   close_list(list_mem);

   /* 5：池 A 复位后再复位列表：64 KiB 的块回到起点、单独的大块释放。 */
   reset_pool(pool_mem);
   CHECK(d3d12_cmd_pool_cpu_block_count((struct d3d12_cmd_pool *)pool_mem) == 1);
   CHECK(d3d12_cmd_pool_cpu_bytes((struct d3d12_cmd_pool *)pool_mem) == 0);
   reset_list(list_mem, recorder_mem);
   p5 = d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME, 16);
   CHECK(p5 == p1);
   close_list(list_mem);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

static void
case_alloc_failure(void)
{
   void *p;
   struct d3d12_video_list *list = video_list_of(list_mem);
   int before;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 0, 0, 1,
                        &rt) == S_OK);
   reset_list(list_mem, recorder_mem);

   /* 6：注入一次分配失败：出错态、回调收到一次 E_OUTOFMEMORY，此后的追加回空、
    * 不再报。 */
   before = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_cmd_pool_cpu_alloc_fail_for_test((struct d3d12_cmd_pool *)pool_mem, 1);
   p = d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME, 16);
   CHECK(p == NULL);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   {
      const struct d3d12_fake_rt_cmdlist_cb *cb =
         d3d12_fake_rt_cmdlist(&rt, before);

      CHECK(cb != NULL && cb->table == NULL);
      CHECK(cb != NULL && cb->hr == E_OUTOFMEMORY);
   }
   CHECK(sink_contains("E_OUTOFMEMORY") ||
         sink_contains("0x8007000e"));

   p = d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME, 16);
   CHECK(p == NULL);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);

   close_list(list_mem);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(d3d12_video_list_submittable(list)->closed == false);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

static void
case_companion_segments(void)
{
   void *c1, *c1b, *c2;
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_cmd_companion *companion;
   struct d3d12_video_list *list = video_list_of(list_mem);

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 0, 0, 1,
                        &rt) == S_OK);
   reset_list(list_mem, recorder_mem);

   /* 7：连调两次同一个命令缓冲；中间追加一条 DECODE_FRAME 之后是新的一段。 */
   c1 = d3d12_video_list_companion_cmdbuf(list);
   CHECK(c1 != NULL);
   c1b = d3d12_video_list_companion_cmdbuf(list);
   CHECK(c1b == c1);
   CHECK(backend_cmd_name_count("cmd:cmdbuf_acquire") == 1);
   CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 1);

   CHECK(d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME, 16) != NULL);
   c2 = d3d12_video_list_companion_cmdbuf(list);
   CHECK(c2 != NULL);
   /* 假后端对每次取用交回同一个命令缓冲对象，"新的一段"以记录与取用次数
    * 区分：第二次取用与新的一条伴随段记录。 */
   CHECK(backend_cmd_name_count("cmd:cmdbuf_acquire") == 2);
   /* 开新的一段之前结束了旧的一段。 */
   CHECK(backend_cmd_name_count("cmd:cmdbuf_end") == 1);

   /* 记录次序：伴随、解码、伴随。 */
   CHECK(d3d12_video_list_record_count(list) == 3);
   record = d3d12_video_list_first_record(list);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   companion = record != NULL ? d3d12_video_cmd_payload(record) : NULL;
   CHECK(companion != NULL && companion->count == 1);
   CHECK(companion != NULL && companion->cmdbufs[0] == c1);
   {
      const void *first_companion = companion;

      record = record != NULL ? record->next : NULL;
      CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_DECODE_FRAME);
      record = record != NULL ? record->next : NULL;
      CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
      CHECK(record != NULL && record->next == NULL);
      companion = record != NULL ? d3d12_video_cmd_payload(record) : NULL;
      /* 第三次取用是新的一段：新的一条伴随段记录。 */
      CHECK(companion != NULL && companion != first_companion);
      CHECK(companion != NULL && companion->count == 1);
      CHECK(companion != NULL && companion->cmdbufs[0] == c2);
   }

   close_list(list_mem);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(d3d12_video_list_submittable(list)->closed == true);
   /* 关闭时结束仍开着的那一段：两段都已结束。 */
   CHECK(backend_cmd_name_count("cmd:cmdbuf_end") == 2);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

static void
case_reset_queue_flags(void)
{
   struct d3d12_video_list *list = video_list_of(list_mem);
   struct d3d12_video_list *out = NULL;
   D3D12DDI_HCOMMANDLIST hList;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   /* 列表是编码队列，录制器是解码：与 3D 列表同一规则，复位不比 QueueFlags。 */
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                        D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 0, 0, 1,
                        &rt) == S_OK);

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   CHECK(d3d12_video_list_record(hList, "pfnEncodeFrame", &out) == 0);
   CHECK(out == NULL);
   CHECK(sink_contains("is created, the call is rejected"));

   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_queue_type(list) ==
         D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE);
   CHECK(sink_contains("recorder QueueFlags=0x10"));
   CHECK(sink_contains("command list QueueFlags=0x40"));

   out = NULL;
   CHECK(d3d12_video_list_record(hList, "pfnEncodeFrame", &out) == 1);
   CHECK(out == list);

   close_list(list_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 9：受保护会话。 */
static void
case_protected_session(void)
{
   struct d3d12_video_list *list = video_list_of(list_mem);
   D3D12DDI_HCOMMANDLIST hList = list_handle_at(list_mem);
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   char want[96];
   int before;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   begin_recording(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);

   /* 空句柄是规范要求的"写非受保护资源之前"的调用：接受，不写日志、不改状态、
    * 不报错。 */
   sink_reset();
   before = d3d12_fake_rt_cmdlist_count(&rt);
   memset(&session, 0, sizeof(session));
   video_decode_fill.pfnSetProtectedResourceSession(hList, session);
   CHECK(sink_len == 0);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before);

   /* 非空句柄：置列表错误，错误回调一次（E_NOTIMPL），原因行写出句柄值。 */
   session.pDrvPrivate = (void *)0x12345678u;
   video_decode_fill.pfnSetProtectedResourceSession(hList, session);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, before);
   CHECK(cb != NULL && cb->table == NULL);
   CHECK(cb != NULL && cb->hr == E_NOTIMPL);
   snprintf(want, sizeof(want), "hProtectedResourceSession=%p",
            session.pDrvPrivate);
   CHECK(sink_contains(want));
   CHECK(sink_contains("is not supported"));

   /* 同一张列表只报第一次：出错之后不再写原因、不再回调。 */
   session.pDrvPrivate = (void *)0x12345679u;
   video_decode_fill.pfnSetProtectedResourceSession(hList, session);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 10：编码列表的列表一级永久桩。 */
static void
case_encode_permanent_stubs(void)
{
   struct d3d12_video_list *list = video_list_of(list_mem);
   D3D12DDI_HCOMMANDLIST hList = list_handle_at(list_mem);
   D3D12DDI_HVIDEOMOTIONESTIMATOR_0053 estimator;
   D3D12DDI_HVIDEOEXTENSIONCOMMAND_0063 extension;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int before;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(&estimator, 0, sizeof(estimator));
   memset(&extension, 0, sizeof(extension));
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   begin_recording(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);

   sink_reset();
   before = d3d12_fake_rt_cmdlist_count(&rt);
   video_encode_fill.pfnEstimateMotion(hList, estimator, NULL, NULL);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, before);
   CHECK(cb != NULL && cb->table == NULL);
   CHECK(cb != NULL && cb->hr == E_NOTIMPL);
   CHECK(sink_contains("pfnEstimateMotion: not implemented"));

   /* 同一次录制里第二个桩不再报（出错的列表只报第一次）。 */
   video_encode_fill.pfnExecuteVideoExtensionCommand(hList, extension, NULL, 0);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   CHECK(!sink_contains("pfnExecuteVideoExtensionCommand: not implemented"));

   /* 关闭再复位开始新的一次录制：第二个桩报一次并写成员名。 */
   close_list(list_mem);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_CLOSED);
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   video_encode_fill.pfnExecuteVideoExtensionCommand(hList, extension, NULL, 0);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 2);
   CHECK(sink_contains("pfnExecuteVideoExtensionCommand: not implemented"));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 11：解码列表的资源屏障只核状态位。 */
static void
case_resource_barrier_states(void)
{
   struct d3d12_video_list *list = video_list_of(list_mem);
   D3D12DDIARG_RESOURCE_BARRIER_0022 items[2];
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int before;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   begin_recording(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE);

   /* 一项 VIDEO_DECODE_WRITE→COMMON 收下，一项 RENDER_TARGET→COMMON 越界。 */
   memset(items, 0, sizeof(items));
   items[0].Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
   items[0].Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;
   items[0].Transition.StateBefore =
      D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_WRITE;
   items[0].Transition.StateAfter = D3D12DDI_RESOURCE_STATE_COMMON;
   items[1] = items[0];
   items[1].Transition.StateBefore = D3D12DDI_RESOURCE_STATE_RENDER_TARGET;

   sink_reset();
   before = d3d12_fake_rt_cmdlist_count(&rt);
   video_decode_fill.pfnResourceBarrier(list_handle_at(list_mem), 2, items);

   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, before);
   CHECK(cb != NULL && cb->table == NULL);
   CHECK(cb != NULL && cb->hr == E_INVALIDARG);
   CHECK(sink_contains("pBarriers[1] Transition.StateBefore=0x4"));
   CHECK(sink_contains("is not a resource state of this video command list"));
   /* 第一项收下：没有它的原因行；两类列表的"核对通过、不录命令"行各写一次。 */
   CHECK(!sink_contains("pBarriers[0]"));
   CHECK(sink_contains("no command is recorded"));
   /* 一条命令也没有录：记录为 0 条，后端没有收到屏障。 */
   CHECK(d3d12_video_list_record_count(list) == 0);
   CHECK(backend_cmd_name_count("cmd:barrier") == 0);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 12：处理列表的屏障走 3D 实现。 */
static void
case_process_list_barrier(void)
{
   static _Alignas(16) unsigned char process_mem[4096];
   D3D12DDIARG_RESOURCE_BARRIER_0022 item;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(process_mem, 0, sizeof(process_mem));
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));

   begin_recording(process_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS);
   /* 处理列表是 3D 列表对象：复位走命令列表表的 3D 入口（按魔数分派）。 */
   CHECK(d3d12_cmd_list_is_created((struct d3d12_cmd_list *)process_mem));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)process_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 资源可为空的 UAV 屏障：3D 实现把全部屏障项合成一条全局屏障交后端。 */
   memset(&item, 0, sizeof(item));
   item.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
   item.Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;
   video_process_fill.pfnResourceBarrier(list_handle_at(process_mem), 1, &item);
   CHECK(backend_cmd_name_count("cmd:barrier") == 1);

   close_list(process_mem);
   destroy_list(process_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 13：处理列表上的两个共用入口（受保护会话与列表一级的永久桩）。 */
static void
case_process_shared_entries(void)
{
   static _Alignas(16) unsigned char process_mem[4096];
   D3D12DDI_HCOMMANDLIST hList = list_handle_at(process_mem);
   D3D12DDI_HVIDEOEXTENSIONCOMMAND_0063 extension;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   char want[96];
   int before;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(&extension, 0, sizeof(extension));
   memset(&session, 0, sizeof(session));
   memset(process_mem, 0, sizeof(process_mem));
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));

   begin_recording(process_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)process_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 扩展命令：处理列表进入出错态，错误回调一次，原因行写成员名。 */
   sink_reset();
   before = d3d12_fake_rt_cmdlist_count(&rt);
   video_process_fill.pfnExecuteVideoExtensionCommand(hList, extension, NULL, 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)process_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, before);
   CHECK(cb != NULL && cb->table == NULL);
   CHECK(cb != NULL && cb->hr == E_NOTIMPL);
   CHECK(sink_contains("pfnExecuteVideoExtensionCommand: not implemented"));

   /* 关闭再复位：受保护会话的空句柄接受且不写日志，非空句柄置错并写句柄值。 */
   close_list(process_mem);
   reset_list(process_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)process_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   sink_reset();
   before = d3d12_fake_rt_cmdlist_count(&rt);
   video_process_fill.pfnSetProtectedResourceSession(hList, session);
   CHECK(sink_len == 0);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)process_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   session.pDrvPrivate = (void *)0x2468ACE0u;
   video_process_fill.pfnSetProtectedResourceSession(hList, session);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)process_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   snprintf(want, sizeof(want), "hProtectedResourceSession=%p",
            session.pDrvPrivate);
   CHECK(sink_contains(want));

   close_list(process_mem);
   destroy_list(process_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 14：三张列表表的表项。 */
static void
case_video_table_entries(void)
{
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 decode_stub;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 process_stub;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 encode_stub;

   d3d12_ddi_stubs_video_decode_list(&decode_stub);
   d3d12_ddi_stubs_video_process_list(&process_stub);
   d3d12_ddi_stubs_video_encode_list(&encode_stub);

   /* 解码表的公共项不是桩。 */
   CHECK(video_decode_fill.pfnCloseCommandList !=
         decode_stub.pfnCloseCommandList);
   CHECK(video_decode_fill.pfnResetCommandList !=
         decode_stub.pfnResetCommandList);
   CHECK(video_decode_fill.pfnDiscardResource !=
         decode_stub.pfnDiscardResource);
   CHECK(video_decode_fill.pfnSetMarker != decode_stub.pfnSetMarker);
   CHECK(video_decode_fill.pfnResourceBarrier !=
         decode_stub.pfnResourceBarrier);
   CHECK(video_decode_fill.pfnBarrier != decode_stub.pfnBarrier);
   CHECK(video_decode_fill.pfnSetProtectedResourceSession !=
         decode_stub.pfnSetProtectedResourceSession);

   /* 编码表同一组公共项，与解码表共用同一个实现。 */
   CHECK(video_encode_fill.pfnCloseCommandList ==
         video_decode_fill.pfnCloseCommandList);
   CHECK(video_encode_fill.pfnResetCommandList ==
         video_decode_fill.pfnResetCommandList);
   CHECK(video_encode_fill.pfnDiscardResource ==
         video_decode_fill.pfnDiscardResource);
   CHECK(video_encode_fill.pfnSetMarker == video_decode_fill.pfnSetMarker);
   CHECK(video_encode_fill.pfnResourceBarrier ==
         video_decode_fill.pfnResourceBarrier);
   CHECK(video_encode_fill.pfnBarrier == video_decode_fill.pfnBarrier);
   CHECK(video_encode_fill.pfnSetProtectedResourceSession ==
         video_decode_fill.pfnSetProtectedResourceSession);
   CHECK(video_encode_fill.pfnEstimateMotion !=
         encode_stub.pfnEstimateMotion);
   CHECK(video_encode_fill.pfnResolveVideoMotionVectorHeap !=
         encode_stub.pfnResolveVideoMotionVectorHeap);

   /* 处理表的六项与 3D 列表表同名项是同一个函数指针，不另包一层。 */
   CHECK(video_process_fill.pfnCloseCommandList ==
         cl_table.pfnCloseCommandList);
   CHECK(video_process_fill.pfnResetCommandList ==
         cl_table.pfnResetCommandList);
   CHECK(video_process_fill.pfnDiscardResource ==
         cl_table.pfnDiscardResource);
   CHECK(video_process_fill.pfnSetMarker == cl_table.pfnSetMarker);
   CHECK(video_process_fill.pfnResourceBarrier ==
         cl_table.pfnResourceBarrier);
   CHECK(video_process_fill.pfnBarrier == cl_table.pfnBarrier);
   /* 处理表的受保护会话与两个扩展命令是置错实现，不是桩。 */
   CHECK(video_process_fill.pfnSetProtectedResourceSession !=
         process_stub.pfnSetProtectedResourceSession);
   CHECK(video_process_fill.pfnInitializeVideoExtensionCommand !=
         process_stub.pfnInitializeVideoExtensionCommand);
   CHECK(video_process_fill.pfnExecuteVideoExtensionCommand !=
         process_stub.pfnExecuteVideoExtensionCommand);
}

/* 15：池销毁时列表正在录制。 */
static void
case_pool_destroyed_while_recording(void)
{
   struct d3d12_video_list *list = video_list_of(list_mem);
   void *cmdbuf;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   begin_recording(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);

   /* 取伴随段的命令缓冲：池随之登记这张列表正在录制，池销毁时会通知它。 */
   cmdbuf = d3d12_video_list_companion_cmdbuf(list);
   CHECK(cmdbuf != NULL);
   CHECK(d3d12_video_list_record_count(list) == 1);

   sink_reset();
   destroy_pool(pool_mem);
   CHECK(sink_contains("was destroyed while video command list"));

   /* 记录与参数块在池的 CPU 内存区里，随池释放：列表丢掉池与记录链的指针，
    * 录制态进入出错态，可提交对象不再可以提交。 */
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_video_list_record_count(list) == 0);
   CHECK(d3d12_video_list_first_record(list) == NULL);
   CHECK(d3d12_video_list_submittable(list)->closed == false);
   /* 出错态的录制入口按"忽略"接受：不再取命令缓冲，也不报错。 */
   CHECK(d3d12_video_list_companion_cmdbuf(list) == NULL);

   /* 池指针已清：销毁列表不再碰已销毁的池。留着指针时会调池的解除登记入口，
    * 它按魔数认出池已销毁并写一行"没有建出"。 */
   sink_reset();
   destroy_list(list_mem);
   CHECK(!sink_contains("was not created (magic 0x00000000)"));

   destroy_recorder(recorder_mem);
}

/* 16：解码与编码列表的增强屏障只核规范集合的同步位，处理列表的增强屏障走 3D
 * 入口。同步位的取值按 WDK 头 d3d12umddi.h 的 D3D12DDI_BARRIER_SYNC（与 SDK 头
 * d3d12.h 的 D3D12_BARRIER_SYNC 同值）：NONE=0x0、ALL=0x1、VIDEO_DECODE=0x100000、
 * VIDEO_PROCESS=0x200000、VIDEO_ENCODE=0x400000、SPLIT=0x80000000。 */
static void
case_barrier_sync_bits(void)
{
   struct d3d12_video_list *list = video_list_of(list_mem);
   static _Alignas(16) unsigned char process_mem[4096];
   D3D12DDIARG_BARRIER_0094 item;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int before;

   /* ---- 解码列表 ---- */
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   begin_recording(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE);

   /* 开发板实测的原值（d3d12probe -vdec 的屏障行）：SyncBefore=0x1（SYNC_ALL，
    * 运行时把旧式屏障的 COMMON 翻成的位）、SyncAfter=0x100000 收下：不置错、
    * 不报错误回调、不录记录，后端一条屏障也没有收到。 */
   memset(&item, 0, sizeof(item));
   item.Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
   item.GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_ALL;
   item.GlobalBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_VIDEO_DECODE;
   sink_reset();
   before = d3d12_fake_rt_cmdlist_count(&rt);
   video_decode_fill.pfnBarrier(list_handle_at(list_mem), 1, &item);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before);
   CHECK(!sink_contains("has sync bits outside"));
   CHECK(d3d12_video_list_record_count(list) == 0);
   CHECK(backend_cmd_name_count("cmd:barrier") == 0);

   /* SYNC_NONE（0）与 NO_ACCESS 配对收下。 */
   memset(&item, 0, sizeof(item));
   item.Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
   item.GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_NONE;
   item.GlobalBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_VIDEO_DECODE;
   item.GlobalBarrier.AccessBefore = D3D12DDI_BARRIER_ACCESS_NO_ACCESS;
   item.GlobalBarrier.AccessAfter = D3D12DDI_BARRIER_ACCESS_NO_ACCESS;
   sink_reset();
   video_decode_fill.pfnBarrier(list_handle_at(list_mem), 1, &item);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(!sink_contains("has sync bits outside"));

   /* 拆分对的后半（SyncBefore=SPLIT）收下：按规范 "Split barriers" 一节处理，
    * 与 3D 入口同一份拆分判定，只有两侧都是 SPLIT 才拒；视频列表不录命令，
    * 两个半都不产生记录。 */
   memset(&item, 0, sizeof(item));
   item.Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
   item.GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_SPLIT;
   item.GlobalBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_VIDEO_DECODE;
   sink_reset();
   video_decode_fill.pfnBarrier(list_handle_at(list_mem), 1, &item);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(!sink_contains("has sync bits outside"));

   /* 集合外的位写一行原因（字段与取值）并把列表置错。0x4 与 0x2 都试：用例表
    * 第 6 行写 0x4（DRAW），头文件里 0x4 是 INDEX_INPUT、0x2 才是 DRAW，两位都
    * 不在集合内。 */
   memset(&item, 0, sizeof(item));
   item.Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
   item.GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_INDEX_INPUT;
   item.GlobalBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_VIDEO_DECODE;
   sink_reset();
   before = d3d12_fake_rt_cmdlist_count(&rt);
   video_decode_fill.pfnBarrier(list_handle_at(list_mem), 1, &item);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, before);
   CHECK(cb != NULL && cb->table == NULL);
   CHECK(cb != NULL && cb->hr == E_INVALIDARG);
   CHECK(sink_contains("has sync bits outside this video command list"));
   CHECK(sink_contains("pBarriers[0] SyncBefore=0x4"));
   CHECK(sink_contains("SyncAfter=0x100000"));
   CHECK(d3d12_video_list_record_count(list) == 0);

   /* 出错态关闭再复位开始新的一次录制：换 DRAW（0x2）再拒一次。 */
   close_list(list_mem);
   reset_list(list_mem, recorder_mem);
   item.GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_DRAW;
   sink_reset();
   video_decode_fill.pfnBarrier(list_handle_at(list_mem), 1, &item);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(sink_contains("pBarriers[0] SyncBefore=0x2"));

   /* ---- 编码列表：开发板实测的原值（SyncBefore=0x1 SyncAfter=0x400000）收
    * 下，解码的视频位在编码列表上拒 ---- */
   close_list(list_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   memset(list_mem, 0, sizeof(list_mem));
   begin_recording(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE);

   memset(&item, 0, sizeof(item));
   item.Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
   item.GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_ALL;
   item.GlobalBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_VIDEO_ENCODE;
   sink_reset();
   video_encode_fill.pfnBarrier(list_handle_at(list_mem), 1, &item);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(!sink_contains("has sync bits outside"));

   item.GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_VIDEO_DECODE;
   item.GlobalBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_VIDEO_ENCODE;
   sink_reset();
   before = d3d12_fake_rt_cmdlist_count(&rt);
   video_encode_fill.pfnBarrier(list_handle_at(list_mem), 1, &item);
   CHECK(d3d12_video_list_state(list) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == before + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, before);
   CHECK(cb != NULL && cb->hr == E_INVALIDARG);
   CHECK(sink_contains("pBarriers[0] SyncBefore=0x100000"));
   CHECK(sink_contains("SyncAfter=0x400000"));
   CHECK(sink_contains("video 0x400000"));

   /* ---- 处理列表：增强屏障装的是 3D 列表表的同名入口，视频位换成阶段（不
    * 加阶段）并收下，不写集合外的原因行、不置错 ---- */
   close_list(list_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   memset(process_mem, 0, sizeof(process_mem));
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   begin_recording(process_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS);

   memset(&item, 0, sizeof(item));
   item.Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
   item.GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_VIDEO_PROCESS;
   item.GlobalBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_ALL;
   sink_reset();
   video_process_fill.pfnBarrier(list_handle_at(process_mem), 1, &item);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)process_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(backend_cmd_name_count("cmd:barrier") == 1);
   CHECK(!sink_contains("has sync bits outside"));

   close_list(process_mem);
   destroy_list(process_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();

   case_create_and_tables();
   case_create_bundle_rejected();
   case_records_and_blocks();
   case_alloc_failure();
   case_companion_segments();
   case_reset_queue_flags();
   case_protected_session();
   case_encode_permanent_stubs();
   case_resource_barrier_states();
   case_process_list_barrier();
   case_process_shared_entries();
   case_video_table_entries();
   case_pool_destroyed_while_recording();
   case_barrier_sync_bits();

   destroy_device();

   if (fails != 0) {
      fprintf(stderr, "d3d12_video_list_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_video_list_test: PASS (0 checks failed)\n");
   return 0;
}
