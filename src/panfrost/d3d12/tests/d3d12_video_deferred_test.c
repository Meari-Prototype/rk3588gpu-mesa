/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频队列延后段的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口是视频队列表的 pfnExecuteCommandLists（经 pfnFillDDITable 装表，与运行
 * 时走同一条路）：编码队列表装 d3d12_video_exec_execute，队列经
 * pfnCreateCommandQueue 建出（视频事实经假的 gdi32 注入，节点表取开发板缺省）。
 * 执行器表里 ENCODE_FRAME 那一行换成测试执行器：一条记录调
 * d3d12_video_exec_defer，任务的形状由记录载荷里的测试种类决定。
 *
 * 假后端按调用次序记操作串（`MAIN signal P=1`、`cpu signal X=1` 等），用例比对
 * 子序列而不是整条串：主线程与工作线程的调用交错，整条串的次序不固定。等操作串
 * 或栅栏出现用短间隔轮询，不用固定 Sleep 时长。
 *
 * 用例与视频队列的用例表逐条对应：
 *   1. 编码队列（QueueFlags 0x40）一条延后段：主上下文信号 P=1、等 X>=1；工作线程
 *      在 SHADOW_MAIN 上等 P>=1、提交、CPU 等作业栅栏，最后 CPU 信号 X=1（在任务
 *      完成之后）。
 *   2. 解码队列（QueueFlags 0x10）连续三段：X 依次信号 1、2、3，次序与入队相同。
 *   3. 第 2 段回失败：X 仍信号 2，一行写段号与返回码，第 3 段仍然执行。
 *   4. 入队三段后拆队列（不移除）：三段都执行完、X=3 之后线程结束，拆除不挂起。
 *   5. 入队三段后置设备移除再拆：排队中的两段不执行，X 直接信号到 3；正在执行的
 *      那一段在 X=3 之后结束，不倒退信号。
 *   6. 载荷在入队后被调用方改写：任务读到的是入队时的副本。
 *   7. 连续 20 段要暂存块的格：第 17 段要格之前 CPU 等 Q>=1（16 格循环），交回的
 *      CPU 指针与 GPU 地址按格递增。
 *   8. 诊断开关取 1、执行十张空列表：每批追加一段空伴随段与一段空延后段，前 8 批
 *      再紧跟一个只有 P 信号的量时段并各写一行 video segment probe，第 9 批起只
 *      计数。前 8 批的空延后段另各写一行 video segment order probe，读回伴随段的
 *      Q 在本段的 P 之前。
 *   8b. 诊断开关取 1、解码队列只执行一批：工作线程等同一批的量时段，不等下一批，
 *      没有等待失败行，读数小于 100 ms 的等待上限。
 *   9. 诊断开关取 yes：按关，一行原因写出原值，不追加探针段。
 *  10. 伴随段 → 延后段：主上下文"等 Q"之后才信号延后段的 P，工作线程等 P 因而排在
 *      伴随段完成之后（执行器的契约）。
 *  11. 编码包一帧的次序：伴随段（等 P）→ 延后段 → 伴随段（等 X），三段的段号与
 *      操作串。
 *  12. 第一次伴随段交 0 条命令缓冲：执行器回 E_INVALIDARG，不再开延后段，设备置
 *      移除、报一次。
 *
 * W 专用队列（节点 0 PanVK 队列）的用例：
 *   1. 一段 begin → submit_wait：命令项次序（建池、取用、关闭屏障、结束）、
 *      WORKER 提交与等待、X 在最后；没有伴随队列与 WORKER_QUEUE 角色的 GPU 操作。
 *   2. 同一任务两次提交、再一批：池只建一次，后两次取用复用同一张命令缓冲，点
 *      依次 1、2、3。
 *   3. 测试主线程调 begin：E_INVALIDARG，没有命令记录。
 *   4. 同一任务连调两次 begin：第二次拒绝，第一张照交。
 *   4b. d3d12_video_worker_submit 只收四个影子角色；其余角色与表外值拒绝、写一次
 *      原因。
 *   5、6. 提交失败：设备移除与内存不足两条路径的回值、设备状态与复用。
 *   7、8. 等待超时（池留着）与正常拆队列（池先于拆组拆掉）。
 *   9. 任务不交就返回：工作线程结束录制、下一段复用。
 *  10. 段起点不到、随后置移除：一个分片之后回设备移除，没有提交。
 *  11、12. 诊断开关打开时前 8 批各一行 video worker queue probe；关闭时既不建池
 *      也不提交。
 * 文档：VID-D12V-QUE
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* d3dkmthk.h 的 D3DKMT 枚举、查询与转义（假的 gdi32 按同一组原型）。 */
#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif
#include <d3dkmthk.h>

/* 0xE08 的信封与出参（rkgpu_esc_hdr、rkgpu_video_state）与请求缓冲的字数。 */
#include "rk3588gpu_wddm.h"
#include "rockchip/vcore/vcore_c.h"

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
#include "d3d12_video_deferred.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_list.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（与执行器的用例同一写法）。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12videodeferredtest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 日志收集器（工作线程也写日志，收集器加锁） ---------------------------- */

static char sink_buf[128 * 1024];
static size_t sink_len;
static SRWLOCK sink_lock = SRWLOCK_INIT;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   AcquireSRWLockExclusive(&sink_lock);
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
   ReleaseSRWLockExclusive(&sink_lock);
}

static void
sink_reset(void)
{
   AcquireSRWLockExclusive(&sink_lock);
   sink_len = 0;
   sink_buf[0] = '\0';
   ReleaseSRWLockExclusive(&sink_lock);
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   int found;

   AcquireSRWLockExclusive(&sink_lock);
   found = strstr(sink_buf, sub) != NULL;
   ReleaseSRWLockExclusive(&sink_lock);
   return found;
}

/* 一段子串在日志里出现的次数。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int count = 0;

   AcquireSRWLockExclusive(&sink_lock);
   while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += strlen(sub);
   }
   ReleaseSRWLockExclusive(&sink_lock);
   return count;
}

/* ---- 视频事实的假 gdi32 与适配器 ------------------------------------------- */

/* 解码与编码队列要的视频事实经 d3d12_video_facts.h 的测试钩子注入：节点名与引擎
 * 类型取开发板缺省（节点 0 Mali、1 VDPU381、2 VDPU981、3 VEPU580），编码开关
 * VideoEncodeH264 开。 */
struct video_node {
   const wchar_t *name;
   unsigned engine;
};

struct video_adapter {
   unsigned luid_low;
   unsigned node_count;
   struct video_node nodes[8];
};

static struct video_adapter video_adapters[1];
static unsigned video_adapter_count;

static NTSTATUS APIENTRY
video_enum_adapters2(CONST D3DKMT_ENUMADAPTERS2 *e)
{
   D3DKMT_ENUMADAPTERS2 *m = (D3DKMT_ENUMADAPTERS2 *)e;
   unsigned i;

   if (m->pAdapters == NULL) {
      m->NumAdapters = (ULONG)video_adapter_count;
      return (NTSTATUS)0xC0000023L;   /* STATUS_BUFFER_TOO_SMALL */
   }
   if (m->NumAdapters < (ULONG)video_adapter_count)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   for (i = 0; i < video_adapter_count; i++) {
      m->pAdapters[i].hAdapter = (D3DKMT_HANDLE)(i + 1);
      m->pAdapters[i].AdapterLuid.HighPart = 0;
      m->pAdapters[i].AdapterLuid.LowPart = (LONG)video_adapters[i].luid_low;
      m->pAdapters[i].NumOfSources = 1;
      m->pAdapters[i].bPrecisePresentRegionsPreferred = FALSE;
   }
   return 0;
}

static NTSTATUS APIENTRY
video_query_adapter_info(CONST D3DKMT_QUERYADAPTERINFO *q)
{
   const struct video_adapter *ad;
   unsigned i;

   if (q->hAdapter == 0 || (unsigned)q->hAdapter > video_adapter_count)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   ad = &video_adapters[q->hAdapter - 1];

   switch (q->Type) {
   case KMTQAITYPE_ADAPTERTYPE: {
      D3DKMT_ADAPTERTYPE *t = (D3DKMT_ADAPTERTYPE *)q->pPrivateDriverData;

      memset(t, 0, sizeof(*t));
      t->Paravirtualized = 1;
      t->RenderSupported = 1;
      return 0;
   }
   case KMTQAITYPE_UMDRIVERPRIVATE: {
      unsigned char *buf = (unsigned char *)q->pPrivateDriverData;
      RKG_QAI_PRIV_HDR h;

      memset(&h, 0, sizeof(h));
      h.Magic = RKG_QAI_PRIV_MAGIC;
      h.Version = (uint16_t)RKG_QAI_PRIV_VERSION;
      h.Type = (uint16_t)RKG_QAI_VERSION;
      h.PayloadSize = 152;
      memcpy(buf, &h, sizeof(h));
      return 0;
   }
   case KMTQAITYPE_NODEMETADATA: {
      D3DKMT_NODEMETADATA *md = (D3DKMT_NODEMETADATA *)q->pPrivateDriverData;
      unsigned ordinal = md->NodeOrdinalAndAdapterIndex & 0xFFFFu;

      if (ordinal >= ad->node_count)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      md->NodeData.EngineType = (DXGK_ENGINE_TYPE)ad->nodes[ordinal].engine;
      for (i = 0; ad->nodes[ordinal].name[i] != 0 &&
                  i + 1 < DXGK_MAX_METADATA_NAME_LENGTH;
           i++)
         md->NodeData.FriendlyName[i] = (WCHAR)ad->nodes[ordinal].name[i];
      md->NodeData.FriendlyName[i] = 0;
      return 0;
   }
   case KMTQAITYPE_QUERYREGISTRY: {
      D3DDDI_QUERYREGISTRY_INFO *info =
         (D3DDDI_QUERYREGISTRY_INFO *)q->pPrivateDriverData;

      if (info->QueryType != (D3DDDI_QUERYREGISTRY_TYPE)1u ||
          info->ValueType != REG_DWORD)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      /* 只有 VideoEncodeH264 开着：其余三个开关按"键里没有这个值"。 */
      if (wcscmp(info->ValueName, D3D12_VIDEO_ENC_SWITCH_H264) != 0)
         return (NTSTATUS)0xC0000034L;   /* STATUS_OBJECT_NAME_NOT_FOUND */
      info->Status = 0;
      info->OutputValueSize = 4;
      info->OutputDword = 1;
      return 0;
   }
   default:
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   }
}

static NTSTATUS APIENTRY
video_escape(CONST D3DKMT_ESCAPE *esc)
{
   const struct video_adapter *ad;
   rkgpu_esc_hdr *hdr;
   rkgpu_video_state *state;

   if (esc->hAdapter == 0 || (unsigned)esc->hAdapter > video_adapter_count ||
       esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE || esc->hDevice != 0 ||
       esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;

   ad = &video_adapters[esc->hAdapter - 1];
   hdr = (rkgpu_esc_hdr *)esc->pPrivateDriverData;
   state = (rkgpu_video_state *)((unsigned char *)esc->pPrivateDriverData +
                                 RKGPU_ESC_ARGS_OFFSET);
   state->Size = 104;
   state->Version = 2;
   state->Nodes = ad->node_count > 0 ? ad->node_count - 1 : 0;
   state->VideoEnable = 1;
   state->Running = 1;
   hdr->args_size = 104;
   hdr->status = 0;
   return 0;
}

static NTSTATUS APIENTRY
video_close_adapter(CONST D3DKMT_CLOSEADAPTER *c)
{
   (void)c;
   return 0;
}

static struct d3d12_video_facts_kmt video_kmt;

static void
video_facts_setup(void)
{
   struct video_adapter *a = &video_adapters[0];

   memset(video_adapters, 0, sizeof(video_adapters));
   a->luid_low = 0x5100;
   a->nodes[0].name = L"Mali-G610 CSF";
   a->nodes[0].engine = DXGK_ENGINE_TYPE_3D;
   a->nodes[1].name = L"VDPU381";
   a->nodes[1].engine = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   a->nodes[2].name = L"VDPU981";
   a->nodes[2].engine = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   a->nodes[3].name = L"VEPU580";
   a->nodes[3].engine = DXGK_ENGINE_TYPE_VIDEO_ENCODE;
   a->node_count = 4;
   video_adapter_count = 1;

   video_kmt.enum_adapters2 = (void *)video_enum_adapters2;
   video_kmt.query_adapter_info = (void *)video_query_adapter_info;
   video_kmt.escape = (void *)video_escape;
   video_kmt.close_adapter = (void *)video_close_adapter;
   d3d12_video_facts_set_test_kmt(&video_kmt);
   /* 空串按"实验开关未设"处理，这台电脑恰好设了它时单测也能隔离。 */
   d3d12_video_facts_set_test_video_caps_env("");
}

/* ---- 设备、表与建拆辅助 ---------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;

static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 video_decode_list;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 video_process_list;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 video_encode_list;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 video_queue_decode;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 video_queue_process;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 video_queue_encode;

static D3D12DDIARG_OPENADAPTER open_args;

#define TEST_TABLE_HANDLE ((void *)0xA11CE5u)
#define TEST_DECODE_TABLE ((void *)0xA11CE10u)
#define TEST_PROCESS_TABLE ((void *)0xA11CE20u)
#define TEST_ENCODE_TABLE ((void *)0xA11CE40u)

static _Alignas(16) unsigned char queue_mem[512];
static _Alignas(16) unsigned char pool_mem[1024];
static _Alignas(16) unsigned char recorder_mem[256];
static _Alignas(16) unsigned char list_mem[8192];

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

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   video_facts_setup();

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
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
fill_table(D3D12DDI_TABLE_TYPE type, void *table, size_t bytes, void *hrt)
{
   D3D12DDI_HRTTABLE hrt_table;

   memset(&hrt_table, 0, sizeof(hrt_table));
   hrt_table.handle = hrt;
   if (FAILED(rt.funcs.pfnFillDDITable(open_args.hAdapter, type, table,
                                      (SIZE_T)bytes, 0, hrt_table))) {
      fprintf(stderr, "FAIL: cannot fill table type %d\n", (int)type);
      fails++;
   }
}

static void
setup_tables(void)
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

   fill_table(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &cl_table, sizeof(cl_table),
              TEST_TABLE_HANDLE);
   fill_table(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE,
              &video_decode_list, sizeof(video_decode_list), TEST_DECODE_TABLE);
   fill_table(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS,
              &video_process_list, sizeof(video_process_list),
              TEST_PROCESS_TABLE);
   fill_table(D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE,
              &video_encode_list, sizeof(video_encode_list), TEST_ENCODE_TABLE);
   fill_table(D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE,
              &video_queue_decode, sizeof(video_queue_decode), TEST_TABLE_HANDLE);
   fill_table(D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_PROCESS,
              &video_queue_process, sizeof(video_queue_process),
              TEST_TABLE_HANDLE);
   fill_table(D3D12DDI_TABLE_TYPE_0053_COMMAND_QUEUE_VIDEO_ENCODE,
              &video_queue_encode, sizeof(video_queue_encode), TEST_TABLE_HANDLE);
}

static HRESULT
create_queue(D3D12DDI_COMMAND_QUEUE_FLAGS flags, void *mem)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.QueueFlags = flags;
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = mem;
   return core_table.pfnCreateCommandQueue(hDevice, &args, hQueue, hRTQueue);
}

static void
destroy_queue(void *mem)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   core_table.pfnDestroyCommandQueue(hDevice, hQueue);
}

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
create_list_at(void *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags, UINT64 id)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = queue_flags;
   args.ID = id;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = mem;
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

static D3D12DDI_HCOMMANDLIST
list_handle_at(void *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   return hList;
}

static void
reset_list(void *mem, void *recorder)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder;
   cl_table.pfnResetCommandList(list_handle_at(mem), &args);
}

static void
close_list(void *mem)
{
   cl_table.pfnCloseCommandList(list_handle_at(mem));
}

static struct d3d12_video_list *
video_list_of(void *mem)
{
   return (struct d3d12_video_list *)mem;
}

/* 一张编码列表从建到录制态：池、录制器、列表，并复位一次。 */
static void
begin_list(void *list_mem_ptr, D3D12DDI_COMMAND_QUEUE_FLAGS flags, UINT64 id)
{
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, flags) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list_at(list_mem_ptr, flags, id) == S_OK);
   reset_list(list_mem_ptr, recorder_mem);
}

static void
execute_batch(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 *table, void *queue_mem_ptr,
              UINT count, const D3D12DDI_HCOMMANDLIST *lists)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem_ptr;
   table->pfnExecuteCommandLists(hQueue, count, lists);
}

/* ---- 操作串的比对 ---------------------------------------------------------- */

/* 从 from 起第一个与 text 相同的操作串的下标；没有时回 -1。 */
static int
op_index(const char *text, int from)
{
   int i, count = d3d12_fake_backend_video_op_count();

   for (i = from; i < count; i++) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op != NULL && strcmp(op, text) == 0)
         return i;
   }
   return -1;
}

static int
op_count(const char *text)
{
   int i, count = d3d12_fake_backend_video_op_count(), found = 0;

   for (i = 0; i < count; i++) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op != NULL && strcmp(op, text) == 0)
         found++;
   }
   return found;
}

/* 以 prefix 开头的操作串条数（核对某类角色没有出现在操作串里）。 */
static int
op_prefix_count(const char *prefix)
{
   size_t len = strlen(prefix);
   int i, count = d3d12_fake_backend_video_op_count(), found = 0;

   for (i = 0; i < count; i++) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op != NULL && strncmp(op, prefix, len) == 0)
         found++;
   }
   return found;
}

/* 命令项记录里，[from, to) 之间名为 name 的条数。 */
static int
cmd_named_count(const char *name, int from, int to)
{
   int i, count = 0;

   for (i = from; i < to; i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

/* 一串操作按给出的次序出现（不要求相邻）。 */
static int
ops_in_order(const char *const *want, int count)
{
   int i, from = 0;

   for (i = 0; i < count; i++) {
      int at = op_index(want[i], from);

      if (at < 0) {
         fprintf(stderr, "FAIL %d: video op \"%s\" does not appear in order\n",
                 __LINE__, want[i]);
         return 0;
      }
      from = at + 1;
   }
   return 1;
}

/* 等到一条操作串出现或超时（毫秒）。多线程用例靠它等，不用固定 Sleep 时长。 */
static int
wait_for_op(const char *text, int timeout_ms)
{
   DWORD start = GetTickCount();

   for (;;) {
      /* 先取假后端的变化计数再查，再等计数变化：操作串一出现即醒，不按毫秒轮询。 */
      unsigned seen = d3d12_fake_backend_video_changes();
      int waited;

      if (op_index(text, 0) >= 0)
         return 1;
      waited = (int)(GetTickCount() - start);
      if (waited >= timeout_ms)
         return 0;
      d3d12_fake_backend_video_wait_change(seen, (unsigned)(timeout_ms - waited));
   }
}

/* ---- 测试执行器与任务 ------------------------------------------------------ */

/* 任务的行为。测试的种类都在这里；工作线程按段号执行。 */
enum test_mode {
   TEST_MODE_SUBMIT = 0,   /* 1：在影子上下文提交、CPU 等作业栅栏 */
   TEST_MODE_WAIT_RELEASE = 1, /* 6：等外部放行后读载荷副本 */
   TEST_MODE_FAIL = 2,     /* 3：回固定的失败码 */
   TEST_MODE_BLOCK_ON_X = 3, /* 5：等拆队列排空时信号的 X=3 */
   TEST_MODE_SCRATCH = 4,  /* 7：要暂存块的一格 */
   TEST_MODE_NOOP = 5,     /* 其余：只记号 */
   TEST_MODE_WORKER_SUBMIT = 6,   /* W 专用队列：begin → submit_wait */
   TEST_MODE_WORKER_TWICE = 7,    /* 同一任务两次 begin：第二张拒绝，第一张照交 */
   TEST_MODE_WORKER_LEAVE_OPEN = 8, /* begin 之后不交就返回 */
   TEST_MODE_WORKER_STUCK_P = 9,  /* 把 P 退回 0 再等，测试线程随后置设备移除 */
   TEST_MODE_ROLE_PROBE = 10,     /* 14：九个角色值各调一次 worker_submit */
};

/* 入队时被拷贝的载荷。 */
struct test_payload {
   int mode;
   int index;
   uint32_t value;
   HRESULT result;
};

/* 一条记录交给测试执行器的载荷：源载荷的地址与字节数。 */
struct test_record {
   struct test_payload *source;
   size_t source_bytes;
   const char *name;
};

static struct {
   HANDLE release;
   HANDLE started;
   uint32_t seen_value;
   int ran[32];
   int run_count;
   uintptr_t scratch_cpu[32];
   uint64_t scratch_gpu[32];
   HRESULT scratch_hr[32];
   /* W 专用队列的用例：每段自己的 begin 交出的命令缓冲、第一次与第二次调用的回值。 */
   HRESULT worker_hr[32];
   HRESULT worker_second_hr[32];
   uintptr_t worker_cmdbuf[32];
   /* 角色接受的用例：九个角色值各一次 worker_submit 的回值，次序见
    * case_worker_submit_roles。 */
   HRESULT role_hr[9];
} job_state;

static HRESULT
test_job_run(struct d3d12_video_worker *w, void *payload)
{
   const struct test_payload *p = payload;
   HRESULT hr = S_OK;

   if (p->index >= 0 && p->index < 32) {
      job_state.ran[p->index] = 1;
      job_state.run_count++;
   }

   switch (p->mode) {
   case TEST_MODE_SUBMIT: {
      static RKG_VID_SUB_PRIV table;
      uint64_t fence = 0;

      hr = d3d12_video_worker_submit(
         w, D3D12_VIDEO_ROLE_SHADOW_MAIN, &table,
         (uint32_t)sizeof(RKG_VID_SUB_PRIV), 1, "deferred test", &fence);
      if (SUCCEEDED(hr))
         hr = d3d12_video_worker_cpu_wait(
            w, D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN, fence, 10000);
      break;
   }
   case TEST_MODE_WAIT_RELEASE:
      if (job_state.release != NULL)
         WaitForSingleObject(job_state.release, 10000);
      job_state.seen_value = p->value;
      break;
   case TEST_MODE_FAIL:
      hr = p->result;
      break;
   case TEST_MODE_BLOCK_ON_X:
      if (job_state.started != NULL)
         SetEvent(job_state.started);
      hr = d3d12_video_worker_cpu_wait(
         w, D3D12_VIDEO_FENCE_DEFERRED_DONE, 3, 10000);
      break;
   case TEST_MODE_SCRATCH: {
      void *cpu = NULL;
      uint64_t gpu = 0;

      hr = d3d12_video_worker_scratch(w, &cpu, &gpu);
      if (p->index >= 0 && p->index < 32) {
         job_state.scratch_cpu[p->index] = (uintptr_t)cpu;
         job_state.scratch_gpu[p->index] = gpu;
         job_state.scratch_hr[p->index] = hr;
      }
      /* 要格失败不拦住后面的段：本段仍算完成。 */
      hr = S_OK;
      break;
   }
   case TEST_MODE_WORKER_SUBMIT: {
      void *cmdbuf = NULL;

      hr = d3d12_video_worker_cmdbuf_begin(w, &cmdbuf);
      if (p->index >= 0 && p->index < 32)
         job_state.worker_cmdbuf[p->index] = (uintptr_t)cmdbuf;
      if (SUCCEEDED(hr))
         hr = d3d12_video_worker_cmdbuf_submit_wait(w, cmdbuf);
      if (p->index >= 0 && p->index < 32)
         job_state.worker_hr[p->index] = hr;
      break;
   }
   case TEST_MODE_WORKER_TWICE: {
      void *first = NULL, *second = NULL;

      hr = d3d12_video_worker_cmdbuf_begin(w, &first);
      if (SUCCEEDED(hr)) {
         job_state.worker_second_hr[p->index] =
            d3d12_video_worker_cmdbuf_begin(w, &second);
         hr = d3d12_video_worker_cmdbuf_submit_wait(w, first);
      }
      if (p->index >= 0 && p->index < 32)
         job_state.worker_hr[p->index] = hr;
      break;
   }
   case TEST_MODE_WORKER_LEAVE_OPEN: {
      void *cmdbuf = NULL;

      hr = d3d12_video_worker_cmdbuf_begin(w, &cmdbuf);
      if (p->index >= 0 && p->index < 32) {
         job_state.worker_cmdbuf[p->index] = (uintptr_t)cmdbuf;
         job_state.worker_hr[p->index] = hr;
      }
      break;
   }
   case TEST_MODE_WORKER_STUCK_P: {
      void *cmdbuf = NULL;

      /* 模拟段起点一直不到：把假后端的 P 退回 0，再取命令缓冲并提交。测试线程
       * 在看到第一次分片等待之后置设备移除。 */
      d3d12_fake_backend_set_video_group_fence(
         D3D12_VIDEO_FENCE_SEG_START, 0);
      hr = d3d12_video_worker_cmdbuf_begin(w, &cmdbuf);
      if (SUCCEEDED(hr))
         hr = d3d12_video_worker_cmdbuf_submit_wait(w, cmdbuf);
      if (p->index >= 0 && p->index < 32)
         job_state.worker_hr[p->index] = hr;
      break;
   }
   case TEST_MODE_ROLE_PROBE: {
      static const enum d3d12_video_role roles[9] = {
         D3D12_VIDEO_ROLE_SHADOW_MAIN, D3D12_VIDEO_ROLE_SHADOW_AUX,
         D3D12_VIDEO_ROLE_SHADOW_LEG,  D3D12_VIDEO_ROLE_SHADOW_JPG,
         D3D12_VIDEO_ROLE_MAIN,        D3D12_VIDEO_ROLE_AUX,
         D3D12_VIDEO_ROLE_COMPANION,   D3D12_VIDEO_ROLE_WORKER_QUEUE,
         (enum d3d12_video_role)99,
      };
      static RKG_VID_SUB_PRIV table;
      int i;

      /* 表的内容不参与判定：假后端只看表指针与字节数。四个影子角色应当被收下
       * （各在自己的上下文上等段起点并提交），其余角色与表外值按参数无效拒绝。 */
      for (i = 0; i < 9; i++) {
         uint64_t fence = 0;

         job_state.role_hr[i] = d3d12_video_worker_submit(
            w, roles[i], &table, (uint32_t)sizeof(table), 1, "role probe",
            &fence);
      }
      break;
   }
   default:
      break;
   }
   return hr;
}

/* 测试执行器：一条记录一段延后段。 */
static HRESULT
test_defer_exec(struct d3d12_video_exec *ex, const void *payload)
{
   const struct test_record *rec = payload;
   struct d3d12_video_job job;

   memset(&job, 0, sizeof(job));
   job.name = rec->name;
   job.run = test_job_run;
   job.payload = rec->source;
   job.payload_bytes = rec->source_bytes;
   return d3d12_video_exec_defer(ex, &job);
}

static struct d3d12_video_exec_ops saved_row;
static enum d3d12_video_cmd_kind saved_kind;
static int executor_installed;

static void
install_test_executor_row(enum d3d12_video_cmd_kind kind,
                          HRESULT (*execute)(struct d3d12_video_exec *,
                                             const void *))
{
   saved_kind = kind;
   saved_row = d3d12_video_exec_table[kind];
   d3d12_video_exec_table[kind].execute = execute;
   executor_installed = 1;
}

static void
install_test_executor(enum d3d12_video_cmd_kind kind)
{
   install_test_executor_row(kind, test_defer_exec);
}

static void
restore_executor(void)
{
   if (!executor_installed)
      return;
   d3d12_video_exec_table[saved_kind] = saved_row;
   executor_installed = 0;
}

/* 编码包一帧的次序：先在伴随段上等 P（输入拷贝），回成功后开延后段，再在伴随段上
 * 等本批的 X。伴随段返回失败时不开延后段，把它的 HRESULT 交回执行器。 */
static HRESULT
test_frame_companion_defer_companion(struct d3d12_video_exec *ex,
                                     const void *payload)
{
   static int sentinel; /* 假后端只记条数，不解引用命令缓冲 */
   void *cmdbuf = &sentinel;
   const struct test_record *rec = payload;
   struct d3d12_video_job job;
   HRESULT hr;

   hr = d3d12_video_exec_companion(ex, &cmdbuf, 1, D3D12_VIDEO_WAIT_SEG_START);
   if (FAILED(hr))
      return hr;
   memset(&job, 0, sizeof(job));
   job.name = rec->name;
   job.run = test_job_run;
   job.payload = rec->source;
   job.payload_bytes = rec->source_bytes;
   hr = d3d12_video_exec_defer(ex, &job);
   if (FAILED(hr))
      return hr;
   return d3d12_video_exec_companion(ex, &cmdbuf, 1,
                                     D3D12_VIDEO_WAIT_DEFERRED_DONE);
}

/* 第一次伴随段交 0 条命令缓冲：执行器回 E_INVALIDARG，按规则不再开延后段。 */
static HRESULT
test_frame_empty_companion(struct d3d12_video_exec *ex, const void *payload)
{
   static int sentinel;
   void *cmdbuf = &sentinel;

   (void)payload;
   return d3d12_video_exec_companion(ex, &cmdbuf, 0,
                                     D3D12_VIDEO_WAIT_SEG_START);
}

/* 建一张视频列表，按 count 条该队列类型的记录各交一段延后段。flags 是队列与
 * 列表的 QueueFlags（编码 0x40 或解码 0x10），记录种类随之取 ENCODE_FRAME 或
 * DECODE_FRAME。 */
static void
build_job_list(D3D12DDI_COMMAND_QUEUE_FLAGS flags, int count,
               struct test_payload *payloads, const char **names)
{
   enum d3d12_video_cmd_kind kind =
      flags == D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE
         ? D3D12_VIDEO_CMD_DECODE_FRAME
         : D3D12_VIDEO_CMD_ENCODE_FRAME;
   int i;
   struct d3d12_video_list *list = video_list_of(list_mem);

   begin_list(list_mem, flags, 1);
   for (i = 0; i < count; i++) {
      struct test_record *rec =
         d3d12_video_list_append(list, kind, sizeof(*rec));

      CHECK(rec != NULL);
      if (rec == NULL)
         break;
      rec->source = &payloads[i];
      rec->source_bytes = sizeof(payloads[i]);
      rec->name = names[i];
   }
   close_list(list_mem);
}

/* 建一张空编码列表。 */
static void
build_empty_list(void)
{
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1);
   close_list(list_mem);
}

static void
clear_state(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   if (job_state.release != NULL) {
      CloseHandle(job_state.release);
      job_state.release = NULL;
   }
   if (job_state.started != NULL) {
      CloseHandle(job_state.started);
      job_state.started = NULL;
   }
   memset(&job_state, 0, sizeof(job_state));
   d3d12_device_clear_removed_for_test(&dev_mem);
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 1：一条延后段：主线程信号 P 并等 X，工作线程在 SHADOW_MAIN 上等 P、提交、
 * CPU 等作业栅栏，最后信号 X。 */
static void
case_one_deferred(void)
{
   static const char *const main_ops[] = {
      "MAIN signal P=1",
      "MAIN wait X>=1",
   };
   static const char *const worker_ops[] = {
      "SHADOW_MAIN wait P>=1",
      "SHADOW_MAIN submit",
      "cpu wait SHADOW_MAIN>=100",
      "cpu signal X=1",
   };
   struct test_payload payloads[1] = {{ TEST_MODE_SUBMIT, 0, 0, S_OK }};
   const char *names[1] = {"submit and wait"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads, names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=1", 10000));
   CHECK(ops_in_order(main_ops, 2));
   CHECK(ops_in_order(worker_ops, 4));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(!d3d12_device_is_removed(&dev_mem));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 2：连续三段，X 依次信号 1、2、3。 */
static void
case_three_deferred(void)
{
   struct test_payload payloads[3] = {
      { TEST_MODE_NOOP, 0, 0, S_OK },
      { TEST_MODE_NOOP, 1, 0, S_OK },
      { TEST_MODE_NOOP, 2, 0, S_OK },
   };
   const char *names[3] = {"first", "second", "third"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   int at1, at2, at3;

   clear_state();
   /* 解码队列（QueueFlags 0x10）：上下文组有 AUX 与两个影子上下文，延后段仍只
    * 走主上下文与 SHADOW_MAIN 的次序。 */
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 3, payloads,
                  names);
   install_test_executor(D3D12_VIDEO_CMD_DECODE_FRAME);
   execute_batch(&video_queue_decode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=3", 10000));
   at1 = op_index("cpu signal X=1", 0);
   at2 = op_index("cpu signal X=2", at1 + 1);
   at3 = op_index("cpu signal X=3", at2 + 1);
   CHECK(at1 >= 0 && at2 > at1 && at3 > at2);
   CHECK(d3d12_fake_backend_video_group_fence(
            D3D12_VIDEO_FENCE_DEFERRED_DONE) == 3);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 3：第 2 段回失败，X 仍信号 2，一行写段号与返回码，第 3 段仍然执行。 */
static void
case_failed_segment(void)
{
   struct test_payload payloads[3] = {
      { TEST_MODE_NOOP, 0, 0, S_OK },
      { TEST_MODE_FAIL, 1, 0, E_FAIL },
      { TEST_MODE_NOOP, 2, 0, S_OK },
   };
   const char *names[3] = {"first", "failing", "third"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 3, payloads, names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=3", 10000));
   CHECK(op_index("cpu signal X=2", 0) >= 0);
   CHECK(sink_contains("segment 2 (job failing) failed"));
   CHECK(sink_contains("0x80004005"));
   CHECK(job_state.ran[2] == 1);
   CHECK(job_state.ran[1] == 1);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 4：入队三段后拆队列（不移除）：三段都执行完、X=3 之后线程结束。 */
static void
case_drain_on_destroy(void)
{
   struct test_payload payloads[3] = {
      { TEST_MODE_NOOP, 0, 0, S_OK },
      { TEST_MODE_NOOP, 1, 0, S_OK },
      { TEST_MODE_NOOP, 2, 0, S_OK },
   };
   const char *names[3] = {"first", "second", "third"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 3, payloads, names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   /* 拆队列等线程走完队列才返回：返回之后三段都在记录里。 */
   destroy_queue(queue_mem);

   CHECK(job_state.run_count == 3);
   CHECK(d3d12_fake_backend_video_group_fence(
            D3D12_VIDEO_FENCE_DEFERRED_DONE) == 3);
   CHECK(op_count("cpu signal X=1") == 1);
   CHECK(op_count("cpu signal X=2") == 1);
   CHECK(op_count("cpu signal X=3") == 1);
   CHECK(sink_contains("video deferred worker: queue"));
   CHECK(sink_contains("device_removed=0"));
}

/* 5：入队三段后置设备移除再拆：排队中的两段不执行，X 直接信号到 3。 */
static void
case_device_removed(void)
{
   struct test_payload payloads[3] = {
      { TEST_MODE_BLOCK_ON_X, 0, 0, S_OK },
      { TEST_MODE_NOOP, 1, 0, S_OK },
      { TEST_MODE_NOOP, 2, 0, S_OK },
   };
   const char *names[3] = {"in flight", "queued a", "queued b"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   job_state.started = CreateEventA(NULL, TRUE, FALSE, NULL);
   CHECK(job_state.started != NULL);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 3, payloads, names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   /* 第一段已经在工作线程里运行起来（它等拆队列排空时信号的 X=3）。 */
   CHECK(WaitForSingleObject(job_state.started, 10000) == WAIT_OBJECT_0);
   CHECK(d3d12_device_mark_removed(&dev_mem, "test: removed before destroy",
                                   D3DDDIERR_DEVICEREMOVED));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);

   /* 排队中的两段没有执行，X 由排空直接信号到 3；正在执行的那一段不倒退信号。 */
   CHECK(job_state.ran[1] == 0);
   CHECK(job_state.ran[2] == 0);
   CHECK(d3d12_fake_backend_video_group_fence(
            D3D12_VIDEO_FENCE_DEFERRED_DONE) == 3);
   CHECK(op_count("cpu signal X=1") == 0);
   CHECK(op_count("cpu signal X=2") == 1);
   CHECK(op_count("cpu signal X=3") == 1);
   CHECK(sink_contains("device_removed=1"));
}

/* 6：载荷在入队后被调用方改写，任务读到入队时的副本。 */
static void
case_payload_copy(void)
{
   struct test_payload payload = { TEST_MODE_WAIT_RELEASE, 0, 0x11223344u, S_OK };
   const char *names[1] = {"payload copy"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   struct test_record *record;
   struct d3d12_video_list *vlist = video_list_of(list_mem);

   clear_state();
   job_state.release = CreateEventA(NULL, TRUE, FALSE, NULL);
   CHECK(job_state.release != NULL);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, &payload, names);
   record = (struct test_record *)d3d12_video_cmd_payload(
      d3d12_video_list_first_record(vlist));
   CHECK(record != NULL);

   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   /* 执行已经返回，工作线程还在等放行：改写调用方的载荷，任务读到的必须是副本。 */
   CHECK(record != NULL && record->source == &payload);
   payload.value = 0xDEADBEEFu;
   SetEvent(job_state.release);

   CHECK(wait_for_op("cpu signal X=1", 10000));
   CHECK(job_state.seen_value == 0x11223344u);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 7：连续 20 段要暂存块的格：第 17 段要格之前 CPU 等 Q >= 1。 */
static void
case_scratch_slots(void)
{
   static struct test_payload payloads[20];
   static const char *names[20];
   static char name_text[20][16];
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   uintptr_t slot_cpu[D3D12_VIDEO_SCRATCH_SLOTS];
   uint64_t slot_gpu[D3D12_VIDEO_SCRATCH_SLOTS];
   int slot_used[D3D12_VIDEO_SCRATCH_SLOTS];
   int i, wait_at, x16_at, x17_at;

   clear_state();
   memset(slot_cpu, 0, sizeof(slot_cpu));
   memset(slot_gpu, 0, sizeof(slot_gpu));
   memset(slot_used, 0, sizeof(slot_used));
   for (i = 0; i < 20; i++) {
      snprintf(name_text[i], sizeof(name_text[i]), "scratch %d", i + 1);
      payloads[i] = (struct test_payload){ TEST_MODE_SCRATCH, i, 0, S_OK };
      names[i] = name_text[i];
   }
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   /* 模拟伴随队列已经拷完前 4 段：第 17～20 段要格时等的 Q 值都在它之下。 */
   d3d12_fake_backend_set_video_group_fence(
      D3D12_VIDEO_FENCE_COMPANION_DONE, 4);

   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 20, payloads, names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=20", 10000));
   for (i = 0; i < 20; i++) {
      uint32_t slot = (uint32_t)(i + 1) % D3D12_VIDEO_SCRATCH_SLOTS;

      CHECK(job_state.scratch_hr[i] == S_OK);
      /* 同一个格在两段上要交出同一个 CPU 指针与 GPU 地址（16 格循环）。 */
      if (slot_used[slot]) {
         CHECK(job_state.scratch_cpu[i] == slot_cpu[slot]);
         CHECK(job_state.scratch_gpu[i] == slot_gpu[slot]);
      } else {
         slot_used[slot] = 1;
         slot_cpu[slot] = job_state.scratch_cpu[i];
         slot_gpu[slot] = job_state.scratch_gpu[i];
      }
   }
   /* 第 1 段与第 17 段都是格 1：16 格循环之后回到同一格。 */
   CHECK(job_state.scratch_cpu[0] == job_state.scratch_cpu[16]);
   CHECK(job_state.scratch_gpu[0] == job_state.scratch_gpu[16]);
   CHECK(job_state.scratch_gpu[0] + D3D12_VIDEO_SCRATCH_SLOT_BYTES ==
         job_state.scratch_gpu[1]);
   /* 前 16 段不要格，17～20 各等一次 Q >= 1..4。 */
   CHECK(op_count("cpu wait Q>=1") == 1);
   CHECK(op_count("cpu wait Q>=2") == 1);
   CHECK(op_count("cpu wait Q>=3") == 1);
   CHECK(op_count("cpu wait Q>=4") == 1);
   wait_at = op_index("cpu wait Q>=1", 0);
   x16_at = op_index("cpu signal X=16", 0);
   x17_at = op_index("cpu signal X=17", 0);
   CHECK(wait_at > x16_at && x17_at > wait_at);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 8：诊断开关取 1、执行十张空列表：每批追加一段空伴随段与一段空延后段，前 8 批
 * 再紧跟一个只有 P 信号的量时段并各写一行 video segment probe，第 9 批起只计数、
 * 不追加量时段。段号：第 n 批（n <= 8）用 3n-2、3n-1、3n，第 9、10 批用 25～28。 */
static void
case_probe_on(void)
{
   static const char *const first_batch_main_ops[] = {
      "MAIN signal P=1",
      "COMPANION wait P>=1",
      "COMPANION signal Q=1",
      "MAIN wait Q>=1",
      "MAIN signal P=2",
      "MAIN wait X>=2",
      "MAIN signal P=3",
   };
   static const char *const first_batch_worker_ops[] = {
      "MAIN wait X>=2",
      "cpu signal X=2",
      "cpu wait P>=3",
   };
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   char text[48];
   int i;

   clear_state();
   d3d12_video_segment_probe_set_test_value("1");
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_empty_list();

   for (i = 0; i < 10; i++)
      execute_batch(&video_queue_encode, queue_mem, 1, &list);

   /* 拆队列等线程走完队列，之后日志的行数就是最终值。 */
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);

   CHECK(ops_in_order(first_batch_main_ops, 7));
   CHECK(ops_in_order(first_batch_worker_ops, 3));
   for (i = 1; i <= 8; i++) {
      snprintf(text, sizeof(text), "MAIN signal P=%d", 3 * i);
      CHECK(op_count(text) == 1);
      snprintf(text, sizeof(text), "cpu wait P>=%d", 3 * i);
      CHECK(op_count(text) == 1);
   }
   /* 第 9、10 批没有量时段：段号 25～28 只用作伴随段与延后段，工作线程不等 P。 */
   CHECK(op_count("MAIN wait X>=26") == 1);
   CHECK(op_count("MAIN wait X>=28") == 1);
   CHECK(op_count("MAIN signal P=29") == 0);
   CHECK(op_count("cpu wait P>=27") == 0);
   CHECK(op_count("cpu wait P>=29") == 0);
   CHECK(sink_count("video segment probe queue=video_encode k=") == 8);
   CHECK(sink_count("video segment probe queue=video_encode k=2 ") == 1);
   CHECK(sink_count("video segment probe queue=video_encode k=23 ") == 1);
   CHECK(sink_count("companion_us=") == 8);
   CHECK(sink_count("deferred_signal_to_gpu_us=") == 8);
   CHECK(sink_count("CPU waiting the seg_start fence") == 0);
   /* 空延后段读回的次序：前 8 对各一行，伴随段的 Q 都在本段的 P 之前。 */
   CHECK(sink_count("video segment order probe queue=video_encode ") == 8);
   CHECK(sink_count("video segment order probe queue=video_encode companion_k=1 "
                    "deferred_k=2 p_wait=ok order=ok") == 1);
   CHECK(sink_count("video segment order probe queue=video_encode companion_k=22 "
                    "deferred_k=23 p_wait=ok order=ok") == 1);
   CHECK(sink_count("order=violated") == 0);
   CHECK(sink_count("order=unknown") == 0);
   /* 读回等的是 P >= 3n-1 与 Q >= 3n-2，与量时段的 cpu wait P >= 3n 不相撞。 */
   CHECK(op_count("cpu wait P>=2") == 1);
   CHECK(op_count("cpu wait Q>=1") == 1);
   CHECK(op_count("cpu wait P>=26") == 0);
   CHECK(op_count("cpu wait P>=28") == 0);
   d3d12_video_segment_probe_set_test_value(NULL);
}

/* 8b：诊断开关取 1、只执行一批（开发板 d3d12probe -vaux 的形状：解码、编码队列各
 * 执行一批后拆队列）。量时段在同一批里，工作线程不等下一批：没有等待失败行，
 * deferred_signal_to_gpu_us 小于 100 ms 的等待上限。 */
static void
case_probe_single_batch(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   const char *field;
   unsigned long long us = ~0ull;

   clear_state();
   d3d12_video_segment_probe_set_test_value("1");
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   close_list(list_mem);

   execute_batch(&video_queue_decode, queue_mem, 1, &list);
   CHECK(wait_for_op("cpu wait P>=3", 10000));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);

   CHECK(op_count("MAIN signal P=3") == 1);
   CHECK(sink_count("video segment probe queue=video_decode k=2 ") == 1);
   CHECK(sink_count("CPU waiting the seg_start fence") == 0);
   CHECK(sink_count("video segment order probe queue=video_decode companion_k=1 "
                    "deferred_k=2 p_wait=ok order=ok") == 1);
   CHECK(sink_count("video segment order probe") == 1);
   AcquireSRWLockExclusive(&sink_lock);
   field = strstr(sink_buf, "deferred_signal_to_gpu_us=");
   if (field != NULL)
      us = strtoull(field + strlen("deferred_signal_to_gpu_us="), NULL, 10);
   ReleaseSRWLockExclusive(&sink_lock);
   CHECK(field != NULL);
   CHECK(us < 100000ull);
   d3d12_video_segment_probe_set_test_value(NULL);
}

/* 9：诊断开关取 yes：按关，一行原因写出原值，不追加探针段。 */
static void
case_probe_bad_value(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   int ops;

   clear_state();
   d3d12_video_segment_probe_set_test_value("yes");
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_empty_list();

   ops = d3d12_fake_backend_video_op_count();
   execute_batch(&video_queue_encode, queue_mem, 1, &list);

   CHECK(d3d12_fake_backend_video_op_count() == ops);
   CHECK(sink_contains("RK_D3D12_VIDEO_SEGMENT_PROBE=yes"));
   CHECK(sink_contains("is not 0 or 1, the probe stays off"));
   CHECK(sink_count("video segment probe queue=") == 0);
   CHECK(sink_count("video segment order probe") == 0);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
   d3d12_video_segment_probe_set_test_value(NULL);
}

/* 10：伴随段 → 延后段。主上下文先信号伴随段的 P、等它的 Q，之后才信号延后段的 P：
 * 工作线程等 P ≥ 2 因而排在伴随段完成之后（执行器的契约）。 */
static void
case_companion_then_deferred(void)
{
   static const char *const main_ops[] = {
      "MAIN signal P=1",
      "COMPANION wait P>=1",
      "COMPANION submit 1",
      "COMPANION signal Q=1",
      "MAIN wait Q>=1",
      "MAIN signal P=2",
      "MAIN wait X>=2",
   };
   static const char *const worker_ops[] = {
      "SHADOW_MAIN wait P>=2",
      "SHADOW_MAIN submit",
      "cpu wait SHADOW_MAIN>=100",
      "cpu signal X=2",
   };
   struct test_payload payloads[1] = {{ TEST_MODE_SUBMIT, 0, 0, S_OK }};
   const char *names[1] = {"after companion"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   struct d3d12_video_list *vlist = video_list_of(list_mem);
   struct test_record *rec;
   int q_at, p_at, shadow_at;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1);
   /* 录制时取一段伴随段：COMPANION 记录先落进列表，编码帧的记录排在它之后。 */
   CHECK(d3d12_video_list_companion_cmdbuf(vlist) != NULL);
   rec = d3d12_video_list_append(vlist, D3D12_VIDEO_CMD_ENCODE_FRAME,
                                 sizeof(struct test_record));
   CHECK(rec != NULL);
   if (rec != NULL) {
      rec->source = &payloads[0];
      rec->source_bytes = sizeof(payloads[0]);
      rec->name = names[0];
   }
   close_list(list_mem);
   CHECK(d3d12_video_list_record_count(vlist) == 2);

   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=2", 10000));
   CHECK(ops_in_order(main_ops, 7));
   CHECK(ops_in_order(worker_ops, 4));
   /* "等 Q"只排一次，且早于延后段的 P 与工作线程的 P：这一条就是契约本身。 */
   CHECK(op_count("MAIN wait Q>=1") == 1);
   q_at = op_index("MAIN wait Q>=1", 0);
   p_at = op_index("MAIN signal P=2", 0);
   shadow_at = op_index("SHADOW_MAIN wait P>=2", 0);
   CHECK(q_at >= 0 && p_at > q_at && shadow_at > q_at);
   CHECK(d3d12_queue_submissions((struct d3d12_queue *)queue_mem) == 1);
   CHECK(d3d12_queue_last_point((struct d3d12_queue *)queue_mem) == 2);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(!d3d12_device_is_removed(&dev_mem));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 11：编码包一帧的三段：伴随段（等 P）→ 延后段 → 伴随段（等本批的 X）。段号依次为
 * 1、2、3；工作线程的一侧与第 10 例相同。 */
static void
case_frame_segments(void)
{
   static const char *const main_ops[] = {
      "MAIN signal P=1",
      "COMPANION wait P>=1",
      "COMPANION submit 1",
      "COMPANION signal Q=1",
      "MAIN wait Q>=1",
      "MAIN signal P=2",
      "MAIN wait X>=2",
      "MAIN signal P=3",
      "COMPANION wait X>=2",
      "COMPANION submit 1",
      "COMPANION signal Q=3",
      "MAIN wait Q>=3",
   };
   static const char *const worker_ops[] = {
      "SHADOW_MAIN wait P>=2",
      "SHADOW_MAIN submit",
      "cpu wait SHADOW_MAIN>=100",
      "cpu signal X=2",
   };
   struct test_payload payloads[1] = {{ TEST_MODE_SUBMIT, 0, 0, S_OK }};
   const char *names[1] = {"one frame"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   int at_x, at_wait_x;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   install_test_executor_row(D3D12_VIDEO_CMD_ENCODE_FRAME,
                             test_frame_companion_defer_companion);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=2", 10000));
   CHECK(ops_in_order(main_ops, 12));
   CHECK(ops_in_order(worker_ops, 4));
   /* 第三段等的 X 是本批最近一段延后段的段号，且排在主上下文的"等 X"之后。 */
   at_x = op_index("MAIN wait X>=2", 0);
   at_wait_x = op_index("COMPANION wait X>=2", 0);
   CHECK(at_x >= 0 && at_wait_x > at_x);
   CHECK(d3d12_queue_submissions((struct d3d12_queue *)queue_mem) == 1);
   CHECK(d3d12_queue_last_point((struct d3d12_queue *)queue_mem) == 3);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(!d3d12_device_is_removed(&dev_mem));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 12：第一次伴随段交 0 条命令缓冲：执行器回 E_INVALIDARG，按规则不再开延后段，
 * 记录失败即停，设备置移除并报一次；没有排任何段。 */
static void
case_frame_empty_companion(void)
{
   struct test_payload payloads[1] = {{ TEST_MODE_NOOP, 0, 0, S_OK }};
   const char *names[1] = {"no companion"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   install_test_executor_row(D3D12_VIDEO_CMD_ENCODE_FRAME,
                             test_frame_empty_companion);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   /* 伴随段在取段号之前就拒绝：没有任何主上下文、伴随队列、影子上下文或 CPU 的操作。 */
   CHECK(d3d12_fake_backend_video_op_count() == 0);
   CHECK(job_state.run_count == 0);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* ---- W 专用队列的用例（第 1～10、12 例） ----------------------------------- */

/* 本队列的工作线程对象；没有时回 NULL。 */
static struct d3d12_video_worker *
worker_of_current_queue(void)
{
   return d3d12_video_worker_lookup_for_test((struct d3d12_queue *)queue_mem);
}

/* 一条 W 专用队列的命令缓冲完整走一遍：取、录关闭屏障、结束、提交、等到完成。 */
static void
case_worker_queue_basic(void)
{
   static const char *const worker_ops[] = {
      "WORKER submit 1",
      "WORKER wait point>=1",
      "cpu signal X=1",
   };
   struct test_payload payloads[1] = {
      { TEST_MODE_WORKER_SUBMIT, 0, 0, S_OK }
   };
   const char *names[1] = {"worker queue"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   int at;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   at = d3d12_fake_backend_cmd_call_count();
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=1", 10000));
   CHECK(job_state.worker_hr[0] == S_OK);
   CHECK(ops_in_order(worker_ops, 3));
   /* 命令项按次序：建池、取用（第一次没有可复用的）、关闭前的全局屏障、结束。 */
   CHECK(d3d12_fake_backend_cmd_call_count() == at + 4);
   call = d3d12_fake_backend_cmd_call(at);
   CHECK(call != NULL && strcmp(call->name, "cmd:pool_create") == 0);
   call = d3d12_fake_backend_cmd_call(at + 1);
   CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0 &&
         call->reuse == NULL);
   call = d3d12_fake_backend_cmd_call(at + 2);
   CHECK(call != NULL && strcmp(call->name, "cmd:barrier") == 0 &&
         call->src_stages == D3D12_CMD_STAGE_ALL_COMMANDS &&
         call->src_access == D3D12_CMD_ACCESS_MEMORY_WRITE &&
         call->dst_stages == (D3D12_CMD_STAGE_ALL_COMMANDS |
                              D3D12_CMD_STAGE_HOST) &&
         call->dst_access == (D3D12_CMD_ACCESS_MEMORY_READ |
                              D3D12_CMD_ACCESS_MEMORY_WRITE |
                              D3D12_CMD_ACCESS_HOST_READ));
   call = d3d12_fake_backend_cmd_call(at + 3);
   CHECK(call != NULL && strcmp(call->name, "cmd:cmdbuf_end") == 0);
   /* 工作线程不往伴随队列提交，也不按 WORKER_QUEUE 角色发 GPU 等与信号。 */
   CHECK(op_prefix_count("COMPANION") == 0);
   CHECK(op_prefix_count("WORKER_QUEUE") == 0);
   CHECK(!d3d12_device_is_removed(&dev_mem));
   CHECK(sink_contains("first command buffer completed at point 1"));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 2 例：同一任务里两次 begin/submit_wait，再执行第二批（段 3）；池只建一次，
 * 第二、三次取用的 reuse 是第一次交出的那一张，点依次 1、2、3。 */
static void
case_worker_queue_reuse(void)
{
   struct test_payload first[2] = {
      { TEST_MODE_WORKER_SUBMIT, 0, 0, S_OK },
      { TEST_MODE_WORKER_SUBMIT, 1, 0, S_OK },
   };
   const char *first_names[2] = {"worker 1", "worker 2"};
   struct test_payload second[1] = {
      { TEST_MODE_WORKER_SUBMIT, 2, 0, S_OK }
   };
   const char *second_names[1] = {"worker 3"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   int at, mid, late, i, acquires = 0;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 2, first,
                  first_names);
   at = d3d12_fake_backend_cmd_call_count();
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();
   CHECK(wait_for_op("cpu signal X=2", 10000));
   mid = d3d12_fake_backend_cmd_call_count();

   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, second,
                  second_names);
   late = d3d12_fake_backend_cmd_call_count();
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();
   CHECK(wait_for_op("cpu signal X=3", 10000));

   CHECK(job_state.worker_hr[0] == S_OK && job_state.worker_hr[1] == S_OK &&
         job_state.worker_hr[2] == S_OK);
   CHECK(job_state.worker_cmdbuf[1] == job_state.worker_cmdbuf[0] &&
         job_state.worker_cmdbuf[2] == job_state.worker_cmdbuf[0]);
   CHECK(op_count("WORKER wait point>=1") == 1);
   CHECK(op_count("WORKER wait point>=2") == 1);
   CHECK(op_count("WORKER wait point>=3") == 1);

   /* 池只建一次：第一批建一次，第二批不再建；三次取用的 reuse 依次为空、第一次
    * 句柄、第一次句柄。 */
   CHECK(cmd_named_count("cmd:pool_create", at, mid) == 1);
   CHECK(cmd_named_count("cmd:pool_create", late,
                         d3d12_fake_backend_cmd_call_count()) == 0);
   for (i = at; i < d3d12_fake_backend_cmd_call_count(); i++) {
      call = d3d12_fake_backend_cmd_call(i);
      if (call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0) {
         if (acquires == 0)
            CHECK(call->reuse == NULL);
         else
            CHECK((uintptr_t)call->reuse == job_state.worker_cmdbuf[0]);
         acquires++;
      }
   }
   CHECK(acquires == 3);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 3 例：测试主线程（不是工作线程）调 begin：回 E_INVALIDARG，一行写调用线程与
 * 原因，没有命令记录。 */
static void
case_worker_queue_wrong_thread(void)
{
   struct test_payload payloads[1] = {{ TEST_MODE_NOOP, 0, 0, S_OK }};
   const char *names[1] = {"noop"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   struct d3d12_video_worker *w;
   void *cmdbuf = NULL;
   int at;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();
   CHECK(wait_for_op("cpu signal X=1", 10000));

   w = worker_of_current_queue();
   CHECK(w != NULL);
   at = d3d12_fake_backend_cmd_call_count();
   CHECK(d3d12_video_worker_cmdbuf_begin(w, &cmdbuf) == E_INVALIDARG);
   CHECK(cmdbuf == NULL);
   CHECK(d3d12_fake_backend_cmd_call_count() == at);
   CHECK(sink_contains("run inside job->run on the worker thread only"));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 13 例：d3d12_video_worker_submit 只收四个影子角色（SHADOW_MAIN、SHADOW_AUX、
 * SHADOW_LEG、SHADOW_JPG）；MAIN、AUX、COMPANION、WORKER_QUEUE 与表外值 99 按参数
 * 无效拒绝并写一行原因（同一原因只写第一次）。 */
static void
case_worker_submit_roles(void)
{
   struct test_payload payloads[1] = {
      { TEST_MODE_ROLE_PROBE, 0, 0, S_OK }
   };
   const char *names[1] = {"role probe"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=1", 10000));
   CHECK(job_state.role_hr[0] == S_OK && job_state.role_hr[1] == S_OK &&
            job_state.role_hr[2] == S_OK && job_state.role_hr[3] == S_OK);
   CHECK(job_state.role_hr[4] == E_INVALIDARG &&
            job_state.role_hr[5] == E_INVALIDARG &&
            job_state.role_hr[6] == E_INVALIDARG &&
            job_state.role_hr[7] == E_INVALIDARG &&
            job_state.role_hr[8] == E_INVALIDARG);
   /* 收下的两个新角色各自在自己的影子上等段起点并提交。 */
   CHECK(op_count("SHADOW_LEG wait P>=1") == 1);
   CHECK(op_count("SHADOW_LEG submit") == 1);
   CHECK(op_count("SHADOW_JPG wait P>=1") == 1);
   CHECK(op_count("SHADOW_JPG submit") == 1);
   CHECK(sink_contains("cannot submit on the MAIN context"));
   CHECK(sink_contains("a deferred segment submits on SHADOW_MAIN, SHADOW_AUX, "
                       "SHADOW_LEG or SHADOW_JPG only"));
   /* 同一原因只写第一次：其余四个被拒的角色没有各写一行。 */
   CHECK(!sink_contains("cannot submit on the AUX context"));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 4 例：任务里连调两次 begin：第二次回 E_INVALIDARG，第一张仍然可交。 */
static void
case_worker_queue_double_begin(void)
{
   struct test_payload payloads[1] = {
      { TEST_MODE_WORKER_TWICE, 0, 0, S_OK }
   };
   const char *names[1] = {"double begin"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   int at, acquires = 0, i;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   at = d3d12_fake_backend_cmd_call_count();
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=1", 10000));
   CHECK(job_state.worker_second_hr[0] == E_INVALIDARG);
   CHECK(job_state.worker_hr[0] == S_OK);
   for (i = at; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0)
         acquires++;
   }
   CHECK(acquires == 1);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 5 例：worker_queue_submit 回 DXGI_ERROR_DEVICE_REMOVED：本段回设备移除，
 * 设备置移除，X 仍然信号到最后段号，同批其后的延后段不执行、没有 WORKER 等待。 */
static void
case_worker_queue_submit_removed(void)
{
   struct test_payload payloads[3] = {
      { TEST_MODE_WORKER_SUBMIT, 0, 0, S_OK },
      { TEST_MODE_WORKER_SUBMIT, 1, 0, S_OK },
      { TEST_MODE_WORKER_SUBMIT, 2, 0, S_OK },
   };
   const char *names[3] = {"removed a", "removed b", "removed c"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 3, payloads,
                  names);
   d3d12_fake_backend_fail_video_worker_submit(1, DXGI_ERROR_DEVICE_REMOVED);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=3", 10000));
   d3d12_fake_backend_fail_video_worker_submit(0, S_OK);
   CHECK(job_state.worker_hr[0] == DXGI_ERROR_DEVICE_REMOVED);
   CHECK(job_state.ran[1] == 0 && job_state.ran[2] == 0);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(op_count("WORKER wait point>=1") == 0);
   CHECK(d3d12_fake_backend_video_group_fence(
            D3D12_VIDEO_FENCE_DEFERRED_DONE) == 3);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 6 例：worker_queue_submit 回 E_OUTOFMEMORY：回同一个码、设备不置移除；下一段
 * begin 成功且 reuse 是同一张命令缓冲。 */
static void
case_worker_queue_submit_oom(void)
{
   struct test_payload first[1] = {
      { TEST_MODE_WORKER_SUBMIT, 0, 0, S_OK }
   };
   const char *first_names[1] = {"oom"};
   struct test_payload second[1] = {
      { TEST_MODE_WORKER_SUBMIT, 1, 0, S_OK }
   };
   const char *second_names[1] = {"after oom"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   int i, at, acquires = 0;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, first,
                  first_names);
   at = d3d12_fake_backend_cmd_call_count();
   d3d12_fake_backend_fail_video_worker_submit(1, E_OUTOFMEMORY);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();
   CHECK(wait_for_op("cpu signal X=1", 10000));
   d3d12_fake_backend_fail_video_worker_submit(0, S_OK);
   CHECK(job_state.worker_hr[0] == E_OUTOFMEMORY);
   CHECK(!d3d12_device_is_removed(&dev_mem));

   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, second,
                  second_names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();
   CHECK(wait_for_op("cpu signal X=2", 10000));
   CHECK(job_state.worker_hr[1] == S_OK);
   CHECK(job_state.worker_cmdbuf[1] == job_state.worker_cmdbuf[0]);

   for (i = at; i < d3d12_fake_backend_cmd_call_count(); i++) {
      call = d3d12_fake_backend_cmd_call(i);
      if (call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0) {
         if (acquires == 1)
            CHECK((uintptr_t)call->reuse == job_state.worker_cmdbuf[0]);
         acquires++;
      }
   }
   CHECK(acquires == 2);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 7 例：worker_queue_wait 回 DXGI_ERROR_WAIT_TIMEOUT：回设备移除、设备置移除；
 * 拆队列不挂起，没有 cmd:pool_destroy，有一行"命令池留着"。 */
static void
case_worker_queue_wait_timeout(void)
{
   struct test_payload payloads[1] = {
      { TEST_MODE_WORKER_SUBMIT, 0, 0, S_OK }
   };
   const char *names[1] = {"wait timeout"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   int at;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   d3d12_fake_backend_fail_video_worker_wait(1, DXGI_ERROR_WAIT_TIMEOUT);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=1", 10000));
   d3d12_fake_backend_fail_video_worker_wait(0, S_OK);
   CHECK(job_state.worker_hr[0] == DXGI_ERROR_DEVICE_REMOVED);
   CHECK(d3d12_device_is_removed(&dev_mem));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   at = d3d12_fake_backend_cmd_call_count();
   destroy_queue(queue_mem);

   CHECK(cmd_named_count("cmd:pool_destroy", at,
                         d3d12_fake_backend_cmd_call_count()) == 0);
   CHECK(sink_contains("the command pool"));
   CHECK(sink_contains("is left: a command buffer may still run at point 1"));
}

/* 第 8 例：正常拆队列：命令池在拆队列里拆掉，拆组在同一次拆队列的最后（前端先
 * d3d12_video_exec_shutdown、后 group_destroy）。 */
static void
case_worker_queue_pool_destroy(void)
{
   struct test_payload payloads[1] = {
      { TEST_MODE_WORKER_SUBMIT, 0, 0, S_OK }
   };
   const char *names[1] = {"pool order"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   const struct d3d12_fake_backend_group_call *call;
   int at, groups;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();
   CHECK(wait_for_op("cpu signal X=1", 10000));
   CHECK(op_count("WORKER wait point>=1") == 1);

   /* 列表、录制器与池先拆掉：此后命令项记录里只剩工作线程的池。 */
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   at = d3d12_fake_backend_cmd_call_count();
   groups = d3d12_fake_backend_group_call_count();
   destroy_queue(queue_mem);

   CHECK(cmd_named_count("cmd:pool_destroy", at,
                         d3d12_fake_backend_cmd_call_count()) == 1);
   CHECK(d3d12_fake_backend_group_call_count() == groups + 1);
   call = d3d12_fake_backend_group_call(groups);
   CHECK(call != NULL && strcmp(call->name, "video:group_destroy") == 0);
}

/* 第 9 例：任务 begin 之后不交就返回：工作线程替它结束录制并写一行原因；下一段
 * begin 成功并复用同一张命令缓冲。 */
static void
case_worker_queue_left_open(void)
{
   struct test_payload payloads[2] = {
      { TEST_MODE_WORKER_LEAVE_OPEN, 0, 0, S_OK },
      { TEST_MODE_WORKER_SUBMIT, 1, 0, S_OK },
   };
   const char *names[2] = {"left open", "after open"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 2, payloads,
                  names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   CHECK(wait_for_op("cpu signal X=2", 10000));
   CHECK(job_state.worker_hr[0] == S_OK);
   CHECK(job_state.worker_hr[1] == S_OK);
   CHECK(job_state.worker_cmdbuf[1] == job_state.worker_cmdbuf[0]);
   CHECK(sink_contains("returned with its worker command buffer unsubmitted"));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 10 例：P 一直不到（任务里把假后端的 P 退回 0），测试线程在一个分片之后置
 * 设备移除：submit_wait 回设备移除、没有 WORKER 提交，拆队列不挂起。 */
static void
case_worker_queue_stuck_segment(void)
{
   struct test_payload payloads[1] = {
      { TEST_MODE_WORKER_STUCK_P, 0, 0, S_OK }
   };
   const char *names[1] = {"stuck p"};
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_job_list(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, payloads,
                  names);
   install_test_executor(D3D12_VIDEO_CMD_ENCODE_FRAME);
   execute_batch(&video_queue_encode, queue_mem, 1, &list);
   restore_executor();

   /* 第一次分片等待出现之后再置移除：等待本身按分片超时返回，循环顶看到移除。 */
   CHECK(wait_for_op("cpu wait P>=1", 10000));
   CHECK(d3d12_device_mark_removed(&dev_mem, "test: stuck segment",
                                   D3DDDIERR_DEVICEREMOVED));

   CHECK(wait_for_op("cpu signal X=1", 10000));
   CHECK(job_state.worker_hr[0] == DXGI_ERROR_DEVICE_REMOVED);
   CHECK(op_count("WORKER submit 1") == 0);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 第 11 例：诊断开关打开、十批空列表：前 8 批各一行 video worker queue probe
 * （段号 2、5、…、23），第 9、10 批没有；video segment probe 仍是 8 行。case_probe_on
 * 已在同一个场景里执行，这里补上 W 专用队列的读数。 */
static void
case_worker_queue_probe(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   char text[64];
   int i;

   clear_state();
   d3d12_video_segment_probe_set_test_value("1");
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_empty_list();

   for (i = 0; i < 10; i++)
      execute_batch(&video_queue_encode, queue_mem, 1, &list);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);

   CHECK(sink_count("video worker queue probe queue=video_encode k=") == 8);
   CHECK(sink_count("video worker queue probe queue=video_encode k=2 ") == 1);
   CHECK(sink_count("video worker queue probe queue=video_encode k=23 ") == 1);
   CHECK(sink_count("video worker queue probe queue=video_encode k=26 ") == 0);
   for (i = 1; i <= 8; i++) {
      snprintf(text, sizeof(text), "k=%d submit_wait_us=", 3 * i - 1);
      CHECK(sink_count(text) == 1);
   }
   CHECK(sink_count("video worker queue probe") == 8);
   CHECK(sink_count("hr=0x00000000") == 8);
   CHECK(sink_count("video segment probe queue=video_encode k=") == 8);
   d3d12_video_segment_probe_set_test_value(NULL);
}

/* 第 12 例：诊断开关关闭、执行一批空列表：没有建命令池，也没有 WORKER 操作。 */
static void
case_worker_queue_no_probe(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   int ops, at;

   clear_state();
   d3d12_video_segment_probe_set_test_value("0");
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      queue_mem) == S_OK);
   build_empty_list();

   ops = d3d12_fake_backend_video_op_count();
   at = d3d12_fake_backend_cmd_call_count();
   execute_batch(&video_queue_encode, queue_mem, 1, &list);

   CHECK(d3d12_fake_backend_video_op_count() == ops);
   CHECK(d3d12_fake_backend_cmd_call_count() == at);
   CHECK(op_prefix_count("WORKER") == 0);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
   d3d12_video_segment_probe_set_test_value(NULL);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   /* 探针缺省关，前 7 个用例不受它影响。 */
   d3d12_video_segment_probe_set_test_value("0");
   create_device();
   setup_tables();

   case_one_deferred();
   case_three_deferred();
   case_failed_segment();
   case_drain_on_destroy();
   case_device_removed();
   case_payload_copy();
   case_scratch_slots();
   case_probe_on();
   case_probe_single_batch();
   case_probe_bad_value();
   case_companion_then_deferred();
   case_frame_segments();
   case_frame_empty_companion();
   case_worker_queue_basic();
   case_worker_queue_reuse();
   case_worker_queue_wrong_thread();
   case_worker_submit_roles();
   case_worker_queue_double_begin();
   case_worker_queue_submit_removed();
   case_worker_queue_submit_oom();
   case_worker_queue_wait_timeout();
   case_worker_queue_pool_destroy();
   case_worker_queue_left_open();
   case_worker_queue_stuck_segment();
   case_worker_queue_probe();
   case_worker_queue_no_probe();

   destroy_device();

   if (fails != 0) {
      fprintf(stderr, "d3d12_video_deferred_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_video_deferred_test: PASS (0 checks failed)\n");
   return 0;
}
