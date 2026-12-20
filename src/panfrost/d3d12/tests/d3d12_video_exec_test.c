/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频命令队列执行器的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口是视频队列表的 pfnExecuteCommandLists（经 pfnFillDDITable 装表，
 * 与运行时走同一条路）：解码与编码两张表装 d3d12_video_exec_execute，处理队列
 * 装 3D 的提交入口。队列经 pfnCreateCommandQueue 建出，视频事实经假的 gdi32
 * 注入（节点表取开发板缺省，编码开关开）；列表经设备核心表与命令列表表建出，
 * 记录由分配器的 CPU 内存区录。后端换成假后端，执行器调过的提交、等与信号按
 * 调用次序记成操作串，用例逐条比对。
 *
 * 用例与视频队列的用例表逐条对应：
 *   1. 解码队列执行一张空列表：不提交、不信号，提交次数不变，段号不推进。
 *   2. 一张列表一段伴随段：主上下文信号 P=1、伴随队列等 P>=1、提交一条命令缓冲、
 *      信号 Q=1、主上下文等 Q>=1。
 *   3. 两张列表各有伴随段；同一批与再执行一次：段号 1、2，再 3、4（跨批递增）。
 *   4. 一条测试种类：把执行器表的 DECODE_FRAME 一行换成"在 AUX 上提交再接力"，
 *      操作为主上下文信号 P=1、AUX 等 P>=1、AUX 提交、主上下文等 AUX 的作业值。
 *   5. 一条 BEGIN_QUERY（执行器表里仍未实现的一行；DECODE_FRAME 已由视频区装表时
 *      换成解码一帧，汇集查询数据已由视频辅助命令接上）：不再执行后面的记录，设备
 *      置移除，错误回调一次 D3DDDIERR_DEVICEREMOVED，一行写种类名。
 *   6. 设备已移除时执行：整批丢弃，操作串为空，日志与 3D 队列同一写法。
 *   7. 列表未关闭、列表是 3D 列表、列表是编码列表而队列是解码队列：整批不交，
 *      一行写第几张、字段与取值。
 *   8. 处理队列执行一张处理列表：走 queue_submit（假后端记一次），不调视频子表；
 *      另核三张视频队列表的装表结果。
 *   9. 保留资源的初始化点：设备上有两条记录（队列 0xA0 点 7 未完成、队列 0xB0 点 3
 *      已完成）。只用主角色的段：主上下文收到一次（0xA0，7），排在信号段起点之前；
 *      AUX 段：主上下文一次，排在 AUX 等段起点之前，AUX 不另等；伴随段：主上下文与
 *      伴随队列各一次，都排在段起点之前；同一版记录再执行一批不再等；记录都已完成
 *      时操作串与用例 2 相同；GPU 等待回 E_FAIL 时这一批不提交，设备置移除，错误
 *      回调一次 D3DDDIERR_DEVICEREMOVED，原因行写出角色与点。
 * 文档：VID-D12V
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
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_fence.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_list.h"

/* 队列对象的视频段号取用入口（d3d12_queue.c 实现；声明不进队列头，由使用方给出）。
 * 每调一次取下一个段号，从 1 起。 */
uint32_t
d3d12_queue_next_video_segment(struct d3d12_queue *queue);

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_video_list_test.c 同一
 * 写法）。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12videoexectest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 视频事实的假 gdi32 与适配器 ------------------------------------------- */

/* 解码与编码队列要的视频事实经 d3d12_video_facts.h 的测试钩子注入：一台假适配器
 * 回节点元数据、注册表开关与一次 0xE08 读数。节点名与引擎类型取内核 driver/ddi.c
 * 的 FriendlyName 与引擎类型（开发板缺省：节点 0 Mali、1 VDPU381、2 VDPU981、
 * 3 VEPU580）；0xE08 取开发板实测的读数形状。编码开关 VideoEncodeH264 开，其余按
 * 键里没有这个值（开发板缺省）。 */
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

/* 假 gdi32 的函数表：钩子只存指针，这张表要一直有效，因此是静态的。 */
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

/* 三张视频命令列表表与三张视频队列表的填表缓冲：大小要精确等于表结构的大小。 */
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 video_decode_list;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 video_process_list;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 video_encode_list;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 video_queue_decode;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 video_queue_process;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 video_queue_encode;

static D3D12DDIARG_OPENADAPTER open_args;

/* 0 号命令列表表与三张视频列表表的运行时句柄哨兵。 */
#define TEST_TABLE_HANDLE ((void *)0xA11CE5u)
#define TEST_DECODE_TABLE ((void *)0xA11CE10u)
#define TEST_PROCESS_TABLE ((void *)0xA11CE20u)
#define TEST_ENCODE_TABLE ((void *)0xA11CE40u)

/* 运行时给的队列、池、录制器与列表私有内存。大小由各自的 private_size 回答，
 * 这里给足并核对够用。 */
static _Alignas(16) unsigned char queue_mem[512];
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

/* 填一张表：表号 0、表大小精确等于结构大小。 */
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
              &video_decode_list, sizeof(video_decode_list),
              TEST_DECODE_TABLE);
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
              &video_queue_encode, sizeof(video_queue_encode),
              TEST_TABLE_HANDLE);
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
create_list_at(void *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
               UINT64 id)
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
   /* 运行时句柄指向假运行时的状态：回调按此记录调用，不是列表的私有内存。 */
   hRTList.handle = &rt;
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

/* 一张视频列表从建到录制态：池、录制器、列表，并复位一次。 */
static void
begin_list(void *list_mem_ptr, D3D12DDI_COMMAND_QUEUE_FLAGS flags,
                 UINT64 id)
{
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, flags) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list_at(list_mem_ptr, flags, id) == S_OK);
   reset_list(list_mem_ptr, recorder_mem);
}

/* 按一张视频队列表执行一批列表。 */
static void
execute_batch(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 *table, void *queue_mem_ptr,
              UINT count, const D3D12DDI_HCOMMANDLIST *lists)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem_ptr;
   table->pfnExecuteCommandLists(hQueue, count, lists);
}

/* 逐条比对假后端记下的操作串。 */
static void
check_video_ops(const char *const *want, int count)
{
   int i;

   CHECK(d3d12_fake_backend_video_op_count() == count);
   for (i = 0; i < count; i++) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op == NULL || strcmp(op, want[i]) != 0) {
         fprintf(stderr, "FAIL %d: video op %d is \"%s\", want \"%s\"\n",
                 __LINE__, i, op != NULL ? op : "(null)", want[i]);
         fails++;
      }
   }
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
   memset(list_mem2, 0, sizeof(list_mem2));
   d3d12_device_clear_removed_for_test(&dev_mem);
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 1：解码队列执行一张空列表。 */
static void
case_empty_list(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 0);
   close_list(list_mem);

   CHECK(d3d12_queue_submissions((struct d3d12_queue *)queue_mem) == 0);
   execute_batch(&video_queue_decode, queue_mem, 1, &list);

   CHECK(d3d12_fake_backend_video_op_count() == 0);
   CHECK(d3d12_queue_submissions((struct d3d12_queue *)queue_mem) == 0);
   /* 段号也不推进：空批不取段号，下一个段号仍是 1（计数器从 0 起按次加一）。 */
   CHECK(d3d12_queue_next_video_segment((struct d3d12_queue *)queue_mem) == 1);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(!d3d12_device_is_removed(&dev_mem));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 2：一段伴随段。 */
static void
case_one_companion(void)
{
   static const char *const want[] = {
      "MAIN signal P=1",
      "COMPANION wait P>=1",
      "COMPANION submit 1",
      "COMPANION signal Q=1",
      "MAIN wait Q>=1",
   };
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   void *cmdbuf;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   cmdbuf = d3d12_video_list_companion_cmdbuf(video_list_of(list_mem));
   CHECK(cmdbuf != NULL);
   close_list(list_mem);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 1);

   execute_batch(&video_queue_decode, queue_mem, 1, &list);

   check_video_ops(want, (int)(sizeof(want) / sizeof(want[0])));
   CHECK(d3d12_queue_submissions((struct d3d12_queue *)queue_mem) == 1);
   CHECK(d3d12_queue_last_point((struct d3d12_queue *)queue_mem) == 1);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 3：两张列表的伴随段，同一批与再执行一次（段号跨批递增）。 */
static void
case_two_lists_segments(void)
{
   static const char *const want[] = {
      "MAIN signal P=1", "COMPANION wait P>=1", "COMPANION submit 1",
      "COMPANION signal Q=1", "MAIN wait Q>=1",
      "MAIN signal P=2", "COMPANION wait P>=2", "COMPANION submit 1",
      "COMPANION signal Q=2", "MAIN wait Q>=2",
      "MAIN signal P=3", "COMPANION wait P>=3", "COMPANION submit 1",
      "COMPANION signal Q=3", "MAIN wait Q>=3",
      "MAIN signal P=4", "COMPANION wait P>=4", "COMPANION submit 1",
      "COMPANION signal Q=4", "MAIN wait Q>=4",
   };
   D3D12DDI_HCOMMANDLIST lists[2] = {
      list_handle_at(list_mem), list_handle_at(list_mem2)};

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem,
                            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);

   /* 两张列表共用一个池：关闭时结束命令缓冲并解除登记，第二张再复位取用。 */
   CHECK(create_list_at(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                        1) == S_OK);
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_video_list_companion_cmdbuf(video_list_of(list_mem)) != NULL);
   close_list(list_mem);
   CHECK(create_list_at(list_mem2, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                        2) == S_OK);
   reset_list(list_mem2, recorder_mem);
   CHECK(d3d12_video_list_companion_cmdbuf(video_list_of(list_mem2)) != NULL);
   close_list(list_mem2);

   execute_batch(&video_queue_decode, queue_mem, 2, lists);
   CHECK(d3d12_fake_backend_video_op_count() == 10);
   execute_batch(&video_queue_decode, queue_mem, 2, lists);

   check_video_ops(want, (int)(sizeof(want) / sizeof(want[0])));
   CHECK(d3d12_queue_submissions((struct d3d12_queue *)queue_mem) == 2);
   CHECK(d3d12_queue_last_point((struct d3d12_queue *)queue_mem) == 4);

   destroy_list(list_mem);
   destroy_list(list_mem2);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 4：一条测试种类——把 DECODE_FRAME 一行换成"在 AUX 上提交再接力"。 */
static HRESULT
test_exec_aux(struct d3d12_video_exec *ex, const void *payload)
{
   uint64_t fence = 0;
   HRESULT hr = d3d12_video_exec_submit(
      ex, D3D12_VIDEO_ROLE_AUX, (const RKG_VID_SUB_PRIV *)payload,
      (uint32_t)sizeof(RKG_VID_SUB_PRIV), 7, "", &fence);

   if (FAILED(hr))
      return hr;
   return d3d12_video_exec_join(ex, D3D12_VIDEO_ROLE_AUX, fence);
}

static void
case_aux_submit_and_join(void)
{
   static const char *const want[] = {
      "MAIN signal P=1",
      "AUX wait P>=1",
      "AUX submit",
      "MAIN wait AUX>=100",
   };
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   struct d3d12_video_exec_ops saved =
      d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME];
   void *payload;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   payload = d3d12_video_list_append(video_list_of(list_mem),
                                     D3D12_VIDEO_CMD_DECODE_FRAME,
                                     sizeof(RKG_VID_SUB_PRIV));
   CHECK(payload != NULL);
   if (payload != NULL)
      memset(payload, 0, sizeof(RKG_VID_SUB_PRIV));
   close_list(list_mem);

   d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute = test_exec_aux;
   execute_batch(&video_queue_decode, queue_mem, 1, &list);
   d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME] = saved;

   check_video_ops(want, (int)(sizeof(want) / sizeof(want[0])));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(!d3d12_device_is_removed(&dev_mem));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 5：未实现的执行器。 */
static void
case_unimplemented_record(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   void *payload;

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   payload = d3d12_video_list_append(video_list_of(list_mem),
                                     D3D12_VIDEO_CMD_BEGIN_QUERY, 16);
   CHECK(payload != NULL);
   /* 后面再有一条伴随段：失败即停，它不执行。 */
   CHECK(d3d12_video_list_companion_cmdbuf(video_list_of(list_mem)) != NULL);
   close_list(list_mem);

   execute_batch(&video_queue_decode, queue_mem, 1, &list);

   CHECK(d3d12_fake_backend_video_op_count() == 0);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("BEGIN_QUERY"));
   CHECK(sink_contains("is not implemented"));

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 6：设备已移除时执行。 */
static void
case_device_removed(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   CHECK(d3d12_video_list_companion_cmdbuf(video_list_of(list_mem)) != NULL);
   close_list(list_mem);

   CHECK(d3d12_device_mark_removed(&dev_mem, "test: removed before a batch",
                                   D3DDDIERR_DEVICEREMOVED));
   sink_reset();
   execute_batch(&video_queue_decode, queue_mem, 1, &list);

   CHECK(d3d12_fake_backend_video_op_count() == 0);
   CHECK(sink_contains("video_decode queue"));
   CHECK(sink_contains("is removed, 1 command list(s) dropped"));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == D3DDDIERR_DEVICEREMOVED);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 7：三种拒绝。 */
static void
case_rejections(void)
{
   D3D12DDI_HCOMMANDLIST list;
   int before;

   /* 7a：列表未关闭。 */
   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   list = list_handle_at(list_mem);
   before = d3d12_fake_rt_error_count(&rt);
   execute_batch(&video_queue_decode, queue_mem, 1, &list);
   CHECK(d3d12_fake_backend_video_op_count() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == before + 1);
   CHECK(d3d12_fake_rt_error(&rt, before) == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("command list 1 rejected: closed=0"));
   CHECK(d3d12_device_is_removed(&dev_mem));
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);

   /* 7b：列表是 3D 列表。 */
   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D, 1);
   close_list(list_mem);
   list = list_handle_at(list_mem);
   before = d3d12_fake_rt_error_count(&rt);
   execute_batch(&video_queue_decode, queue_mem, 1, &list);
   CHECK(d3d12_fake_backend_video_op_count() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == before + 1);
   CHECK(sink_contains("command list 1 rejected: magic=0"));
   CHECK(sink_contains("is not the magic of a video command list"));
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);

   /* 7c：编码列表交给解码队列。 */
   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1);
   close_list(list_mem);
   list = list_handle_at(list_mem);
   before = d3d12_fake_rt_error_count(&rt);
   execute_batch(&video_queue_decode, queue_mem, 1, &list);
   CHECK(d3d12_fake_backend_video_op_count() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == before + 1);
   CHECK(sink_contains("command list 1 rejected: QueueFlags=64"));
   CHECK(sink_contains("does not match the queue's queue type"));
   CHECK(sink_contains("queue QueueFlags=0x10"));
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 8：处理队列执行一张处理列表，另核三张视频队列表的装表结果。 */
static void
case_process_queue(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 stub;
   int submits;

   /* 三张视频队列表的装表：解码与编码是执行器，处理是 3D 的提交入口；三种都装
    * 栅栏的信号与等待；两个平铺映射项保持桩。 */
   d3d12_ddi_stubs_video_queue(&stub);
   CHECK(video_queue_decode.pfnExecuteCommandLists == d3d12_video_exec_execute);
   CHECK(video_queue_encode.pfnExecuteCommandLists == d3d12_video_exec_execute);
   CHECK(video_queue_process.pfnExecuteCommandLists ==
         d3d12_queue_execute_command_lists);
   CHECK(video_queue_decode.pfnSignalFence == d3d12_fence_signal);
   CHECK(video_queue_process.pfnSignalFence == d3d12_fence_signal);
   CHECK(video_queue_encode.pfnSignalFence == d3d12_fence_signal);
   CHECK(video_queue_decode.pfnWaitForFence == d3d12_fence_wait);
   CHECK(video_queue_process.pfnWaitForFence == d3d12_fence_wait);
   CHECK(video_queue_encode.pfnWaitForFence == d3d12_fence_wait);
   CHECK(video_queue_decode.pfnUpdateTileMappings ==
         stub.pfnUpdateTileMappings);
   CHECK(video_queue_encode.pfnCopyTileMappings == stub.pfnCopyTileMappings);
   CHECK(d3d12_queue_private_size() <= sizeof(queue_mem));

   clear_state();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, 1);
   close_list(list_mem);
   /* 处理列表是 3D 列表对象。 */
   CHECK(d3d12_cmd_list_is_created((struct d3d12_cmd_list *)list_mem));

   submits = d3d12_fake_backend_queue_call_count();
   execute_batch(&video_queue_process, queue_mem, 1, &list);

   CHECK(d3d12_fake_backend_queue_call_count() == submits + 1);
   CHECK(d3d12_fake_backend_queue_call(submits) != NULL &&
         strcmp(d3d12_fake_backend_queue_call(submits)->name, "queue:submit") ==
            0);
   /* 不调视频子表：执行器没有参与这一批。 */
   CHECK(d3d12_fake_backend_video_op_count() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   destroy_queue(queue_mem);
}

/* 9：保留资源的初始化点。 */

/* 设备上放一条初始化点记录（与 d3d12_reserved.c 写记录同一做法：序号取设备计数
 * 加一，每条记录在 reserved_init_busy 里计一），以及摘掉全部记录。 */
static void
init_record_put(void *queue, uint64_t point)
{
   struct d3d12_reserved_init_record *grown =
      realloc(dev_mem.reserved_init_records,
              (size_t)(dev_mem.reserved_init_count + 1u) * sizeof(*grown));

   CHECK(grown != NULL);
   if (grown == NULL)
      return;
   dev_mem.reserved_init_records = grown;
   dev_mem.reserved_init_capacity = dev_mem.reserved_init_count + 1u;
   grown[dev_mem.reserved_init_count].queue = queue;
   grown[dev_mem.reserved_init_count].point = point;
   grown[dev_mem.reserved_init_count].serial = ++dev_mem.reserved_init_serial;
   dev_mem.reserved_init_count++;
   InterlockedIncrement(&dev_mem.reserved_init_busy);
}

static void
init_record_clear(void)
{
   while (dev_mem.reserved_init_count != 0u) {
      dev_mem.reserved_init_count--;
      InterlockedDecrement(&dev_mem.reserved_init_busy);
   }
}

/* 一条测试种类：只在主上下文上提交一张写表。 */
static HRESULT
test_exec_main(struct d3d12_video_exec *ex, const void *payload)
{
   uint64_t fence = 0;

   return d3d12_video_exec_submit(
      ex, D3D12_VIDEO_ROLE_MAIN, (const RKG_VID_SUB_PRIV *)payload,
      (uint32_t)sizeof(RKG_VID_SUB_PRIV), 9, "", &fence);
}

/* 一张解码列表，带一条 DECODE_FRAME 记录（载荷全 0），执行器表那一行换成 run，
 * 执行 batches 批后恢复执行器表并拆掉列表、录制器与池。 */
static void
run_decode_record(HRESULT (*run)(struct d3d12_video_exec *, const void *),
                  int batches)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);
   struct d3d12_video_exec_ops saved =
      d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME];
   void *payload;
   int b;

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   payload = d3d12_video_list_append(video_list_of(list_mem),
                                     D3D12_VIDEO_CMD_DECODE_FRAME,
                                     sizeof(RKG_VID_SUB_PRIV));
   CHECK(payload != NULL);
   if (payload != NULL)
      memset(payload, 0, sizeof(RKG_VID_SUB_PRIV));
   close_list(list_mem);

   d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute = run;
   for (b = 0; b < batches; b++)
      execute_batch(&video_queue_decode, queue_mem, 1, &list);
   d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME] = saved;

   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 一张解码列表只有一段伴随段，执行一批后拆掉列表、录制器与池。 */
static void
run_companion_list(void)
{
   D3D12DDI_HCOMMANDLIST list = list_handle_at(list_mem);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1);
   CHECK(d3d12_video_list_companion_cmdbuf(video_list_of(list_mem)) != NULL);
   close_list(list_mem);
   execute_batch(&video_queue_decode, queue_mem, 1, &list);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

static void
case_reserved_init_wait(void)
{
   static const char *const want_main[] = {
      "MAIN wait queue 0xa0>=7",
      "MAIN signal P=1",
      "MAIN submit",
      /* 第二批：同一版记录已等过。 */
      "MAIN signal P=2",
      "MAIN submit",
   };
   static const char *const want_aux[] = {
      "MAIN wait queue 0xa0>=7",
      "MAIN signal P=1",
      "AUX wait P>=1",
      "AUX submit",
      "MAIN wait AUX>=100",
   };
   static const char *const want_companion[] = {
      "MAIN wait queue 0xa0>=7",
      "COMPANION wait queue 0xa0>=7",
      "MAIN signal P=1",
      "COMPANION wait P>=1",
      "COMPANION submit 1",
      "COMPANION signal Q=1",
      "MAIN wait Q>=1",
   };
   static const char *const want_none[] = {
      "MAIN signal P=1",
      "COMPANION wait P>=1",
      "COMPANION submit 1",
      "COMPANION signal Q=1",
      "MAIN wait Q>=1",
   };
   static const char *const want_fail[] = {
      "MAIN wait queue 0xa0>=7",
   };
   void *const queue_a = (void *)(uintptr_t)0xA0u;
   void *const queue_b = (void *)(uintptr_t)0xB0u;

   /* 9a：只用主角色的段，执行两批。 */
   clear_state();
   init_record_put(queue_a, 7u);
   init_record_put(queue_b, 3u);
   d3d12_fake_backend_set_completed_point(3u);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   run_decode_record(test_exec_main, 2);
   check_video_ops(want_main, (int)(sizeof(want_main) / sizeof(want_main[0])));
   /* 已完成的（0xB0，3）摘掉，（0xA0，7）留给别的队列。 */
   CHECK(dev_mem.reserved_init_count == 1u &&
         dev_mem.reserved_init_records[0].queue == queue_a);
   CHECK(sink_contains("waits on the GPU on the MAIN context for the zero-page "
                       "binding point 7 of queue"));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   destroy_queue(queue_mem);
   init_record_clear();

   /* 9b：AUX 段：只在主上下文上等，AUX 经段起点排在它之后。 */
   clear_state();
   init_record_put(queue_a, 7u);
   d3d12_fake_backend_set_completed_point(3u);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   run_decode_record(test_exec_aux, 1);
   check_video_ops(want_aux, (int)(sizeof(want_aux) / sizeof(want_aux[0])));
   destroy_queue(queue_mem);
   init_record_clear();

   /* 9c：伴随段：主上下文与伴随队列各等一次，都在信号段起点之前。 */
   clear_state();
   init_record_put(queue_a, 7u);
   d3d12_fake_backend_set_completed_point(3u);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   run_companion_list();
   check_video_ops(want_companion,
                   (int)(sizeof(want_companion) / sizeof(want_companion[0])));
   destroy_queue(queue_mem);
   init_record_clear();

   /* 9d：记录都已完成：不等，操作串与用例 2 相同，记录摘掉。 */
   clear_state();
   init_record_put(queue_a, 7u);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   run_companion_list();
   check_video_ops(want_none, (int)(sizeof(want_none) / sizeof(want_none[0])));
   CHECK(dev_mem.reserved_init_count == 0u);
   destroy_queue(queue_mem);
   init_record_clear();

   /* 9e：GPU 等待回 E_FAIL：不信号段起点、不提交，设备置移除并报一次。 */
   clear_state();
   init_record_put(queue_a, 7u);
   d3d12_fake_backend_set_completed_point(3u);
   d3d12_fake_backend_fail_video_gpu_wait_queue(E_FAIL);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   run_decode_record(test_exec_main, 1);
   check_video_ops(want_fail, (int)(sizeof(want_fail) / sizeof(want_fail[0])));
   CHECK(d3d12_queue_submissions((struct d3d12_queue *)queue_mem) == 0);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("the GPU wait on the MAIN context"));
   CHECK(sink_contains("for the zero-page binding point 7 of queue"));
   d3d12_fake_backend_fail_video_gpu_wait_queue(S_OK);
   destroy_queue(queue_mem);
   init_record_clear();
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_tables();

   case_empty_list();
   case_one_companion();
   case_two_lists_segments();
   case_aux_submit_and_join();
   case_unimplemented_record();
   case_device_removed();
   case_rejections();
   case_process_queue();
   case_reserved_init_wait();

   destroy_device();

   if (fails != 0) {
      fprintf(stderr, "d3d12_video_exec_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_video_exec_test: PASS (0 checks failed)\n");
   return 0;
}
