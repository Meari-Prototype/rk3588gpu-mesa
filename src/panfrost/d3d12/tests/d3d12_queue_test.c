/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令队列对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_queues 装进设备核心表之后调用，与运行时走的是同一条
 * 路：pfnCalcPrivateCommandQueueSize、pfnCreateCommandQueue 与
 * pfnDestroyCommandQueue。设备用假后端与假运行时建出：PC 上没有本驱动的适配器，
 * 真的 PanVK 队列无法创建（模块文档 docs/d3d12/queues/command-queues/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：三个设备核心表项与命令队列表的 pfnExecuteCommandLists 非空，
 *      大小回对象字节数；命令队列表的两个 void* 占位保持空指针；参数为空时大小
 *      回 0 并写一行原因。
 *   2. 三类队列建拆：3D、COMPUTE、COPY 各建一次拆一次；后端收到运行时句柄与
 *      MEDIUM 优先级；上下文与同步对象两类计数各加一、拆后减回；建成行与销毁行
 *      的内容，建成行的时间戳两项来自假后端。
 *   3. 接受的边界：NodeMask 取 1、QueueCreationFlags 取 GLOBAL_REALTIME_PRIORITY
 *      时仍然建出（优先级仍按 MEDIUM 交给后端，建成行写 priority MEDIUM）。
 *   4. 拒绝：每个枚举与边界经 DDI 输入一遍（QueueFlags、NodeMask、
 *      QueueCreationFlags、SchedulingGroup），每次核对返回值、没有调后端、计数
 *      不变与原因行。
 *   5. 同一字段、不同原因：QueueFlags 的 PAGING 与两个视频位各写一行，重复的原因
 *      只计数。
 *   6. 空参数：设备、队列私有内存、描述指针各为空一次。
 *   7. 后端失败注入：E_OUTOFMEMORY 与 E_FAIL 各一次，回后端的 HRESULT、计数
 *      不变、对象没有建出。
 *   8. 拆没有建出的对象：不调后端、不改计数、写一行原因。
 *   9. 两个线程各建拆 20 个：40 次建、40 次拆，计数回到基线。
 *  10. 时间戳取不到：队列仍然建成，建成行两项写 0，写一行原因，原因行写出
 *      后端项是否为 NULL 或返回假。
 *  10a. 视频队列：视频事实经假的 gdi32 注入（开发板缺省的节点表）。解码队列按
 *      第 1 行建四个视频上下文与伴随队列（上下文计数加 5），编码队列按第 2 行
 *      建两个（加 3），处理队列走 queue_create（加 1）；节点全 0 与两个视频位各
 *      拒绝一次并写原因；建组第 3 步失败时回假后端的码且建拆配对；拆队列按相反
 *      次序，设备已移除时 skip_wait 为真。
 *  10b. 辅助队列的组合：同一台设备上一份复制队列（QueueFlags 0x4）与一份视频解码队列（0x10，
 *      取开发板实测的两个值）各建拆一次，复制队列不建组、解码队列建组，计数与拆除各自配平。
 *  11. 提交：一张、三张、0 张命令列表；命令缓冲按列表次序拼接；空句柄、魔数错、
 *      未关闭、BUNDLE、类型与队列不符、命令缓冲数组为空而条数非 0、列表数组为空
 *      而条数非 0 各拒绝一次，整批不交且 pfnSetErrorCb 收到
 *      D3DDDIERR_DEVICEREMOVED；没有队列后端时同样报 D3DDDIERR_DEVICEREMOVED；
 *      后端内存不足与其它失败分别报 E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED；
 *      同一队列两个线程各提交 50 次，点严格递增。
 *  12. 优先级的退回行：创建标志 0 不写退回行；连续建两个全局实时队列，退回行只
 *      写一次，两个队列都按 MEDIUM 交给后端、建成行都写 priority MEDIUM。
 *  13. 设备移除后的提交与拆队列：已移除时整批丢弃、不再校验列表、每台设备第一次
 *      丢弃写一行、pfnSetErrorCb 每台设备只收到一次移除码（并发时也只一次）；
 *      拒绝、没有后端与后端失败三处都置位；后端内存不足不置位；拆队列把已移除
 *      交给后端作 skip_wait，后端交回移除码或等待超时时置位、且不调 pfnSetErrorCb。
 *  14. 带标记的提交（模块文档 integration/etw-markers/）：带历史缓冲的列表按列表
 *      次序组批量标记数据、写历史缓冲头、调 queue_submit_markers；没有时走同一个 queue_submit；同一张列表只一项；设备不可用时退回普通提交；
 *      RenderCBSequence 从 1 起、回绕跳过 0；后端表缺项时退回并写一行原因。
 * 文档：D12-QUE-QUEUE
 */

#include "d3d12_adapter.h"

#include <stdio.h>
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

#include "d3d12_ddi_areas.h"
#include "d3d12_caps.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_queue_rules.h"
#include "d3d12_reserved.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_queue_rules.h"

#include "../../lib/kmod/pan_wddm_markers.h"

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

/* 模拟的运行时、设备对象与两张表。设备经 d3d12_device_create 建出，后端换成假
 * 后端：建队列与拆队列只记调用与交回哨兵，不碰 PanVK。 */
static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;

/* 建出设备之后三类对象的计数。假后端把 kmod 设备记作一个上下文、内部物理设备
 * 记作一个同步对象、内部逻辑设备记作一个分配，因此基线不是 0。 */
static struct d3d12_device_live_counts baseline;

/* 运行时给的队列私有内存。对象大小由 d3d12_queue_private_size 回答，这里给足
 * 512 字节并核对它够用。 */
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
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&queue_table, 0, sizeof(queue_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   table_list.command_queue = &queue_table;
   d3d12_ddi_area_command_lists(&table_list);
   d3d12_ddi_area_queues(&table_list);
}

static struct d3d12_device_live_counts
live_counts(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts;
}

/* ---- 建拆队列的辅助 -------------------------------------------------------- */

static HRESULT
create_queue_ex(D3D12DDI_COMMAND_QUEUE_FLAGS flags, UINT node_mask,
                D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS creation_flags,
                D3D12DDI_HSCHEDULINGGROUP_0050 group, void *hrt, void *mem)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.QueueFlags = flags;
   args.NodeMask = node_mask;
   args.QueueCreationFlags = creation_flags;
   args.SchedulingGroup = group;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = hrt;

   return core_table.pfnCreateCommandQueue(hDevice, &args, hQueue, hRTQueue);
}

static HRESULT
create_queue(D3D12DDI_COMMAND_QUEUE_FLAGS flags, void *hrt, void *mem)
{
   D3D12DDI_HSCHEDULINGGROUP_0050 group;

   memset(&group, 0, sizeof(group));
   return create_queue_ex(flags, 0, D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE,
                          group, hrt, mem);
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

/* ---- 视频队列的假 gdi32 与适配器 ------------------------------------------- */

/* 解码与编码队列要的视频事实经 d3d12_video_facts.h 的测试钩子注入：一台假适配器
 * 回节点元数据、注册表开关与一次 0xE08 读数。节点名与引擎类型取内核 driver/ddi.c
 * 的 FriendlyName 与引擎类型（开发板缺省：节点 0 Mali、1 VDPU381、2 VDPU981、
 * 3 VEPU580）；0xE08 取开发板实测的读数形状（size 104、版本 2、回填 104、视频开、
 * 在运行）。编码开关 VideoEncodeH264 开，解码两个开关与 VideoEncodeHevc 按"键里没有
 * 这个值"配置（开发板缺省）。 */
struct queue_video_node {
   const wchar_t *name;
   unsigned engine;
};

struct queue_video_adapter {
   unsigned luid_low;
   unsigned node_count;
   struct queue_video_node nodes[8];
   int enc_h264_on;
};

static struct queue_video_adapter queue_video_adapters[1];
static unsigned queue_video_adapter_count;

static NTSTATUS APIENTRY
queue_video_enum_adapters2(CONST D3DKMT_ENUMADAPTERS2 *e)
{
   D3DKMT_ENUMADAPTERS2 *m = (D3DKMT_ENUMADAPTERS2 *)e;
   unsigned i;

   if (m->pAdapters == NULL) {
      m->NumAdapters = (ULONG)queue_video_adapter_count;
      return (NTSTATUS)0xC0000023L;   /* STATUS_BUFFER_TOO_SMALL */
   }
   if (m->NumAdapters < (ULONG)queue_video_adapter_count)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   for (i = 0; i < queue_video_adapter_count; i++) {
      m->pAdapters[i].hAdapter = (D3DKMT_HANDLE)(i + 1);
      m->pAdapters[i].AdapterLuid.HighPart = 0;
      m->pAdapters[i].AdapterLuid.LowPart =
         (LONG)queue_video_adapters[i].luid_low;
      m->pAdapters[i].NumOfSources = 1;
      m->pAdapters[i].bPrecisePresentRegionsPreferred = FALSE;
   }
   return 0;
}

static NTSTATUS APIENTRY
queue_video_query_adapter_info(CONST D3DKMT_QUERYADAPTERINFO *q)
{
   const struct queue_video_adapter *ad;
   unsigned i;

   if (q->hAdapter == 0 || (unsigned)q->hAdapter > queue_video_adapter_count)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   ad = &queue_video_adapters[q->hAdapter - 1];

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
      if (wcscmp(info->ValueName, D3D12_VIDEO_ENC_SWITCH_H264) != 0 ||
          !ad->enc_h264_on)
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
queue_video_escape(CONST D3DKMT_ESCAPE *esc)
{
   const struct queue_video_adapter *ad;
   rkgpu_esc_hdr *hdr;
   rkgpu_video_state *state;

   if (esc->hAdapter == 0 || (unsigned)esc->hAdapter > queue_video_adapter_count ||
       esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE || esc->hDevice != 0 ||
       esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;

   ad = &queue_video_adapters[esc->hAdapter - 1];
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
queue_video_close_adapter(CONST D3DKMT_CLOSEADAPTER *c)
{
   (void)c;
   return 0;
}

/* 假 gdi32 的函数表：钩子只存指针，这张表要一直有效，因此是静态的。 */
static struct d3d12_video_facts_kmt queue_video_kmt;

static void
queue_video_facts_setup(void)
{
   struct queue_video_adapter *a = &queue_video_adapters[0];

   memset(queue_video_adapters, 0, sizeof(queue_video_adapters));
   a->luid_low = 0x5100;
   a->enc_h264_on = 1;
   a->nodes[0].name = L"Mali-G610 CSF";
   a->nodes[0].engine = DXGK_ENGINE_TYPE_3D;
   a->nodes[1].name = L"VDPU381";
   a->nodes[1].engine = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   a->nodes[2].name = L"VDPU981";
   a->nodes[2].engine = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   a->nodes[3].name = L"VEPU580";
   a->nodes[3].engine = DXGK_ENGINE_TYPE_VIDEO_ENCODE;
   a->node_count = 4;
   queue_video_adapter_count = 1;

   queue_video_kmt.enum_adapters2 = (void *)queue_video_enum_adapters2;
   queue_video_kmt.query_adapter_info = (void *)queue_video_query_adapter_info;
   queue_video_kmt.escape = (void *)queue_video_escape;
   queue_video_kmt.close_adapter = (void *)queue_video_close_adapter;
   d3d12_video_facts_set_test_kmt(&queue_video_kmt);
   /* 空串按"实验开关未设"处理，这台电脑恰好设了它时单测也能隔离。 */
   d3d12_video_facts_set_test_video_caps_env("");
}

/* 按一张节点表开一台适配器并把设备对象指过去。nodes[0] 是节点 0（Mali），其后
 * 按节点序排列，node_count 是表长。只改节点表：适配器编号、编码开关与 0xE08
 * 读数不变。每次打开新对象，视频事实随对象读一次，因此换节点表要重新开对象。 */
static void
queue_video_open_adapter_table(const struct queue_video_node *nodes,
                               unsigned node_count)
{
   D3D12DDIARG_OPENADAPTER open_args;
   struct queue_video_adapter *a = &queue_video_adapters[0];

   memset(a->nodes, 0, sizeof(a->nodes));
   memcpy(a->nodes, nodes, sizeof(a->nodes[0]) * node_count);
   a->node_count = node_count;

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the video test adapter\n");
      fails++;
      return;
   }
   dev_mem.adapter = open_args.hAdapter.pDrvPrivate;
}

/* 开发板缺省的节点表（节点 0 Mali、1 VDPU381、2 VDPU981、3 VEPU580）。
 * all_zero 为真时只有节点 0（Mali），视频单元的节点查询失败，节点映射全 0。 */
static void
queue_video_open_adapter(int all_zero)
{
   static const struct queue_video_node board[] = {
      { L"Mali-G610 CSF", DXGK_ENGINE_TYPE_3D },
      { L"VDPU381", DXGK_ENGINE_TYPE_VIDEO_DECODE },
      { L"VDPU981", DXGK_ENGINE_TYPE_VIDEO_DECODE },
      { L"VEPU580", DXGK_ENGINE_TYPE_VIDEO_ENCODE },
   };
   static const struct queue_video_node mali_only[] = {
      { L"Mali-G610 CSF", DXGK_ENGINE_TYPE_3D },
   };

   if (all_zero)
      queue_video_open_adapter_table(mali_only, 1);
   else
      queue_video_open_adapter_table(board, 4);
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_and_size(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;

   CHECK(core_table.pfnCalcPrivateCommandQueueSize != NULL);
   CHECK(core_table.pfnCreateCommandQueue != NULL);
   CHECK(core_table.pfnDestroyCommandQueue != NULL);
   CHECK(d3d12_queue_private_size() <= sizeof(queue_mem));
   CHECK(core_table.pfnCalcPrivateCommandQueueSize(hDevice, &args) ==
         d3d12_queue_private_size());

   /* 命令队列表的 pfnExecuteCommandLists 由本区写；两个 void* 占位保持桩的
    * 空指针。 */
   CHECK(queue_table.pfnExecuteCommandLists != NULL);
   CHECK(queue_table.pfnUnused == NULL);
   CHECK(queue_table.pfnUnused2 == NULL);

   sink_reset();
   CHECK(core_table.pfnCalcPrivateCommandQueueSize(hDevice, NULL) == 0);
   CHECK(sink_contains("pArgs is NULL"));
}

static void
case_create_and_destroy(void)
{
   /* 前三项是只有一位的取值。0x6 是开发板实测的计算队列（COMPUTE 加 COPY）；
    * 0x7 是 [推断] 的直接队列（0x4 的复制队列已在前三项里）；0x3、0x5 是
    * 三类位其余的组合。类型名取最高的类型位。 */
   static const D3D12DDI_COMMAND_QUEUE_FLAGS flags[] = {
      D3D12DDI_COMMAND_QUEUE_FLAG_3D,
      D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
      D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
      (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6,
      (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7,
      (D3D12DDI_COMMAND_QUEUE_FLAGS)0x3,
      (D3D12DDI_COMMAND_QUEUE_FLAGS)0x5,
   };
   static const char *const names[] = { "3D", "COMPUTE", "COPY", "COMPUTE",
                                        "3D", "3D",      "3D" };
   uint32_t i;

   for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
      struct d3d12_device_live_counts before = live_counts();
      struct d3d12_device_live_counts after;
      const struct d3d12_fake_backend_queue_call *call;
      struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
      void *hrt = (void *)(uintptr_t)(0x1000 + i);
      void *backend_queue;
      char want[160];
      HRESULT hr;

      d3d12_fake_backend_reset();
      sink_reset();
      memset(queue_mem, 0, sizeof(queue_mem));

      hr = create_queue(flags[i], hrt, queue_mem);
      CHECK(hr == S_OK);

      after = live_counts();
      CHECK(after.contexts == before.contexts + 1);
      CHECK(after.sync_objects == before.sync_objects + 1);

      CHECK(d3d12_queue_is_created(queue));
      CHECK(d3d12_queue_flags(queue) == flags[i]);
      CHECK(d3d12_queue_rt_handle(queue) == hrt);
      CHECK(d3d12_queue_submissions(queue) == 0);
      CHECK(d3d12_queue_last_point(queue) == 0);
      backend_queue = d3d12_queue_backend_queue(queue);
      CHECK(backend_queue != NULL);

      CHECK(d3d12_fake_backend_queue_call_count() == 1);
      call = d3d12_fake_backend_queue_call(0);
      CHECK(call != NULL && strcmp(call->name, "queue:create") == 0);
      CHECK(call != NULL && call->h_rt_command_queue == hrt);
      CHECK(call != NULL &&
            call->priority == D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
      CHECK(call != NULL && call->queue == backend_queue);
      CHECK(d3d12_fake_backend_timestamp_call_count() == 1);

      snprintf(want, sizeof(want),
               "created: type %s, queue flags 0x%x, node mask 0x0, creation "
               "flags 0x0, priority MEDIUM, timestamp frequency %llu, counter "
               "%llu",
               names[i], (unsigned)flags[i],
               (unsigned long long)D3D12_FAKE_BACKEND_TIMESTAMP_FREQUENCY,
               (unsigned long long)D3D12_FAKE_BACKEND_TIMESTAMP_COUNTER);
      CHECK(sink_contains(want));
      CHECK(!sink_contains("global realtime priority requested"));

      destroy_queue(queue_mem);
      CHECK(!d3d12_queue_is_created(queue));

      after = live_counts();
      CHECK(after.contexts == before.contexts);
      CHECK(after.sync_objects == before.sync_objects);

      CHECK(d3d12_fake_backend_queue_call_count() == 2);
      call = d3d12_fake_backend_queue_call(1);
      CHECK(call != NULL && strcmp(call->name, "queue:destroy") == 0);
      CHECK(call != NULL && call->queue == backend_queue);
      CHECK(sink_contains("destroyed: submissions 0, last point 0"));
   }
}

/* ---- 视频队列（解码、编码与处理） ----------------------------------------- */

struct queue_video_plan_entry {
   enum d3d12_video_role role;
   uint32_t node;
   uint32_t unit;
};

/* 开发板缺省节点表（VDPU381=1、VDPU981=2、VEPU580=3）下的两份计划，与队列用例
 * 第 1、2 行相同：解码四项，编码两项，都要伴随队列。 */
static const struct queue_video_plan_entry video_decode_plan[] = {
   { D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381 },
   { D3D12_VIDEO_ROLE_AUX, 2, D3D12_VIDEO_UNIT_VDPU981 },
   { D3D12_VIDEO_ROLE_SHADOW_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381 },
   { D3D12_VIDEO_ROLE_SHADOW_AUX, 2, D3D12_VIDEO_UNIT_VDPU981 },
};
static const struct queue_video_plan_entry video_encode_plan[] = {
   { D3D12_VIDEO_ROLE_MAIN, 3, D3D12_VIDEO_UNIT_VEPU580 },
   { D3D12_VIDEO_ROLE_SHADOW_MAIN, 3, D3D12_VIDEO_UNIT_VEPU580 },
};

/* AV1 关、编码开的节点表（节点 0 Mali、1 VDPU381、2 VEPU580）下的两份计划，与
 * 队列用例第 4 行相同：解码两项（没有 AUX 与影子 AUX），编码两项（MAIN 落在节点
 * 2，单元号仍是 3）。 */
static const struct queue_video_node video_av1_off_nodes[] = {
   { L"Mali-G610 CSF", DXGK_ENGINE_TYPE_3D },
   { L"VDPU381", DXGK_ENGINE_TYPE_VIDEO_DECODE },
   { L"VEPU580", DXGK_ENGINE_TYPE_VIDEO_ENCODE },
};
static const struct queue_video_plan_entry video_av1_off_decode_plan[] = {
   { D3D12_VIDEO_ROLE_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381 },
   { D3D12_VIDEO_ROLE_SHADOW_MAIN, 1, D3D12_VIDEO_UNIT_VDPU381 },
};
static const struct queue_video_plan_entry video_av1_off_encode_plan[] = {
   { D3D12_VIDEO_ROLE_MAIN, 2, D3D12_VIDEO_UNIT_VEPU580 },
   { D3D12_VIDEO_ROLE_SHADOW_MAIN, 2, D3D12_VIDEO_UNIT_VEPU580 },
};

/* 核对假后端收到的计划与期望逐项相同。 */
static void
check_video_group_plan(const struct d3d12_video_group_plan *plan,
                       const struct queue_video_plan_entry *want,
                       uint32_t count)
{
   uint32_t i;

   CHECK(plan->count == count);
   CHECK(plan->companion == 1);
   for (i = 0; i < count; i++) {
      CHECK(plan->entry[i].role == want[i].role);
      CHECK(plan->entry[i].node == want[i].node);
      CHECK(plan->entry[i].unit == want[i].unit);
   }
}

/* 建组与拆组的次数配平：上下文、栅栏、伴随队列与 W 专用队列各自的建与拆相等。 */
static void
check_video_group_balanced(void)
{
   const struct d3d12_fake_backend_group_stats *stats =
      d3d12_fake_backend_group_stats();

   CHECK(stats->context_creates == stats->context_destroys);
   CHECK(stats->fence_creates == stats->fence_destroys);
   CHECK(stats->companion_creates == stats->companion_destroys);
   CHECK(stats->worker_queue_creates == stats->worker_queue_destroys);
}

/* 第 1 行：解码队列一次建齐四个视频上下文与伴随队列。 */
static void
case_video_decode_queue(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   const struct d3d12_fake_backend_group_call *call;
   void *group;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   queue_video_open_adapter(0);

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      (void *)(uintptr_t)0x4100, queue_mem) == S_OK);
   CHECK(d3d12_queue_is_created(queue));
   group = d3d12_queue_video_group(queue);
   CHECK(group != NULL);
   CHECK(d3d12_queue_backend_queue(queue) != NULL);
   CHECK(d3d12_queue_backend_queue(queue) ==
         d3d12_fake_backend_group_companion(group));

   /* 上下文与同步对象的计数按实际建出的个数：四个视频上下文、一条伴随 PanVK
    * 队列与一条 W 专用 PanVK 队列是 6 个上下文；四个监视栅栏、三条组栅栏与两条
    * PanVK 队列的完成时间线是 9 个同步对象。 */
   after = live_counts();
   CHECK(after.contexts == before.contexts + 6);
   CHECK(after.sync_objects == before.sync_objects + 9);

   /* 只调建组，没有走 3D 队列的 queue_create；计划与第 1 行相同。 */
   CHECK(d3d12_fake_backend_queue_call_count() == 0);
   CHECK(d3d12_fake_backend_group_call_count() == 1);
   call = d3d12_fake_backend_group_call(0);
   CHECK(call != NULL && strcmp(call->name, "video:group_create") == 0);
   CHECK(call != NULL && call->returned);
   CHECK(call != NULL && call->group == group);
   CHECK(call != NULL && call->priority == D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   if (call != NULL)
      check_video_group_plan(&call->plan, video_decode_plan,
                             (uint32_t)(sizeof(video_decode_plan) /
                                        sizeof(video_decode_plan[0])));

   /* 建成行：类型与每个角色一段，另写三条栅栏的当前值。 */
   CHECK(sink_contains("created: type video_decode"));
   CHECK(sink_contains("role MAIN: node 1, unit 1"));
   CHECK(sink_contains("role AUX: node 2, unit 2"));
   CHECK(sink_contains("role SHADOW_MAIN: node 1, unit 1"));
   CHECK(sink_contains("role SHADOW_AUX: node 2, unit 2"));
   CHECK(sink_contains("role COMPANION: node 0, unit 0"));
   CHECK(sink_contains(
      "fences: seg_start 0, deferred_done 0, companion_done 0"));

   destroy_queue(queue_mem);
   CHECK(d3d12_fake_backend_group_call_count() == 2);
   call = d3d12_fake_backend_group_call(1);
   CHECK(call != NULL && strcmp(call->name, "video:group_destroy") == 0);
   CHECK(call != NULL && !call->skip_wait);
   check_video_group_balanced();

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 第 2 行：编码队列两个视频上下文与伴随队列。 */
static void
case_video_encode_queue(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   const struct d3d12_fake_backend_group_call *call;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   queue_video_open_adapter(0);

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      (void *)(uintptr_t)0x4200, queue_mem) == S_OK);
   CHECK(d3d12_queue_is_created(queue));
   CHECK(d3d12_queue_video_group(queue) != NULL);

   /* 两个视频上下文与两条 PanVK 队列（伴随队列、W 专用队列）是 4 个上下文；两个
    * 监视栅栏、三条组栅栏与两条队列的完成时间线是 7 个同步对象。 */
   after = live_counts();
   CHECK(after.contexts == before.contexts + 4);
   CHECK(after.sync_objects == before.sync_objects + 7);

   CHECK(d3d12_fake_backend_queue_call_count() == 0);
   CHECK(d3d12_fake_backend_group_call_count() == 1);
   call = d3d12_fake_backend_group_call(0);
   CHECK(call != NULL && call->returned);
   if (call != NULL)
      check_video_group_plan(&call->plan, video_encode_plan,
                             (uint32_t)(sizeof(video_encode_plan) /
                                        sizeof(video_encode_plan[0])));

   CHECK(sink_contains("created: type video_encode"));
   CHECK(sink_contains("role MAIN: node 3, unit 3"));
   CHECK(sink_contains("role SHADOW_MAIN: node 3, unit 3"));
   CHECK(sink_contains("role COMPANION: node 0, unit 0"));
   CHECK(!sink_contains("role AUX:"));

   destroy_queue(queue_mem);
   check_video_group_balanced();
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 第 4 行：AV1 关、编码开的节点表（1、0、2）下建解码队列（0x10）：没有 AUX 与
 * 影子 AUX，两个视频上下文加伴随队列是 3 个上下文。 */
static void
case_video_decode_queue_av1_off(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   const struct d3d12_fake_backend_group_call *call;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   queue_video_open_adapter_table(video_av1_off_nodes,
                                  (unsigned)(sizeof(video_av1_off_nodes) /
                                             sizeof(video_av1_off_nodes[0])));

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      (void *)(uintptr_t)0x4800, queue_mem) == S_OK);
   CHECK(d3d12_queue_is_created(queue));
   CHECK(d3d12_queue_video_group(queue) != NULL);

   /* 两个视频上下文与两条 PanVK 队列是 4 个上下文；两个监视栅栏、三条组栅栏与
    * 两条队列的完成时间线是 7 个同步对象。 */
   after = live_counts();
   CHECK(after.contexts == before.contexts + 4);
   CHECK(after.sync_objects == before.sync_objects + 7);

   CHECK(d3d12_fake_backend_queue_call_count() == 0);
   CHECK(d3d12_fake_backend_group_call_count() == 1);
   call = d3d12_fake_backend_group_call(0);
   CHECK(call != NULL && call->returned);
   if (call != NULL)
      check_video_group_plan(&call->plan, video_av1_off_decode_plan,
                             (uint32_t)(sizeof(video_av1_off_decode_plan) /
                                        sizeof(video_av1_off_decode_plan[0])));

   CHECK(sink_contains("created: type video_decode"));
   CHECK(sink_contains("role MAIN: node 1, unit 1"));
   CHECK(sink_contains("role SHADOW_MAIN: node 1, unit 1"));
   CHECK(sink_contains("role COMPANION: node 0, unit 0"));
   CHECK(!sink_contains("role AUX:"));
   CHECK(!sink_contains("role SHADOW_AUX:"));

   destroy_queue(queue_mem);
   check_video_group_balanced();
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 第 4 行的另一半：同一节点表（1、0、2）下建编码队列（0x40）：MAIN 与
 * SHADOW_MAIN 落在节点 2，单元号仍是 3。 */
static void
case_video_encode_queue_av1_off(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   const struct d3d12_fake_backend_group_call *call;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   queue_video_open_adapter_table(video_av1_off_nodes,
                                  (unsigned)(sizeof(video_av1_off_nodes) /
                                             sizeof(video_av1_off_nodes[0])));

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      (void *)(uintptr_t)0x4900, queue_mem) == S_OK);
   CHECK(d3d12_queue_is_created(queue));
   CHECK(d3d12_queue_video_group(queue) != NULL);

   after = live_counts();
   CHECK(after.contexts == before.contexts + 4);
   CHECK(after.sync_objects == before.sync_objects + 7);

   CHECK(d3d12_fake_backend_queue_call_count() == 0);
   CHECK(d3d12_fake_backend_group_call_count() == 1);
   call = d3d12_fake_backend_group_call(0);
   CHECK(call != NULL && call->returned);
   if (call != NULL)
      check_video_group_plan(&call->plan, video_av1_off_encode_plan,
                             (uint32_t)(sizeof(video_av1_off_encode_plan) /
                                        sizeof(video_av1_off_encode_plan[0])));

   CHECK(sink_contains("created: type video_encode"));
   CHECK(sink_contains("role MAIN: node 2, unit 3"));
   CHECK(sink_contains("role SHADOW_MAIN: node 2, unit 3"));
   CHECK(sink_contains("role COMPANION: node 0, unit 0"));
   CHECK(!sink_contains("role AUX:"));

   destroy_queue(queue_mem);
   check_video_group_balanced();
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 第 3 行：处理队列与计算队列同一做法，不建上下文组。 */
static void
case_video_process_queue(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   const struct d3d12_fake_backend_queue_call *call;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   queue_video_open_adapter(0);

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS,
                      (void *)(uintptr_t)0x4300, queue_mem) == S_OK);
   CHECK(d3d12_queue_is_created(queue));
   CHECK(d3d12_queue_video_group(queue) == NULL);
   CHECK(d3d12_fake_backend_group_call_count() == 0);
   CHECK(d3d12_fake_backend_queue_call_count() == 1);
   call = d3d12_fake_backend_queue_call(0);
   CHECK(call != NULL && strcmp(call->name, "queue:create") == 0);
   CHECK(call != NULL && call->priority == D3D12_QUEUE_RULES_PRIORITY_MEDIUM);

   after = live_counts();
   CHECK(after.contexts == before.contexts + 1);
   CHECK(after.sync_objects == before.sync_objects + 1);

   destroy_queue(queue_mem);
   CHECK(d3d12_fake_backend_queue_call_count() == 2);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 第 4 行：节点全 0 时解码与编码各拒绝一次，计数不变。 */
static void
case_video_nodes_absent(void)
{
   /* 解码的计划取 VDPU381、VDPU121、RKJPEGD 中第一个有节点的单元作 MAIN，
    * 三个都没有节点时的原因短语是 no decode unit has a node。 */
   static const struct {
      D3D12DDI_COMMAND_QUEUE_FLAGS flags;
      const char *reason;
   } cases[] = {
      { D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
        "no decode unit has a node" },
      { D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, "VEPU580 has no node" },
   };
   uint32_t i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct d3d12_device_live_counts before = live_counts();
      struct d3d12_device_live_counts after;
      struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;

      d3d12_fake_backend_reset();
      sink_reset();
      memset(queue_mem, 0, sizeof(queue_mem));
      queue_video_open_adapter(1);

      CHECK(create_queue(cases[i].flags, (void *)(uintptr_t)0x4400,
                         queue_mem) == E_INVALIDARG);
      CHECK(!d3d12_queue_is_created(queue));
      CHECK(sink_contains(cases[i].reason));
      CHECK(sink_contains("the video context group is not built"));
      CHECK(d3d12_fake_backend_group_call_count() == 0);
      CHECK(d3d12_fake_backend_queue_call_count() == 0);

      after = live_counts();
      CHECK(after.contexts == before.contexts);
      CHECK(after.sync_objects == before.sync_objects);
   }
}

/* 第 5 行：建组第 3 步失败，回假后端的码，已建的步骤按相反次序拆掉。 */
static void
case_video_group_step_failure(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   const struct d3d12_fake_backend_group_stats *stats;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   queue_video_open_adapter(0);
   d3d12_fake_backend_fail_group_create(3, E_FAIL);

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      (void *)(uintptr_t)0x4500, queue_mem) == E_FAIL);
   CHECK(!d3d12_queue_is_created(queue));
   CHECK(d3d12_fake_backend_group_call_count() == 1);
   CHECK(d3d12_fake_backend_group_call(0) != NULL &&
         !d3d12_fake_backend_group_call(0)->returned);
   CHECK(sink_contains("backend group_create returned HRESULT 0x80004005"));
   CHECK(!sink_contains("role MAIN:"));

   /* 前两步（MAIN 与 AUX 的上下文）建出后按相反次序拆掉，没有残留。 */
   stats = d3d12_fake_backend_group_stats();
   CHECK(stats->context_creates == 2);
   CHECK(stats->context_destroys == 2);
   CHECK(stats->fence_creates == 0);
   CHECK(stats->companion_creates == 0);
   check_video_group_balanced();

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 第 6 行：拆第 1、2 行建的队列；设备已移除时 skip_wait 为真。 */
static void
case_video_group_destroy(void)
{
   static uint64_t queue_mem_b[64];
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   const struct d3d12_fake_backend_group_call *call;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   memset(queue_mem_b, 0, sizeof(queue_mem_b));
   queue_video_open_adapter(0);

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      (void *)(uintptr_t)0x4600, queue_mem) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE,
                      (void *)(uintptr_t)0x4601, queue_mem_b) == S_OK);
   CHECK(d3d12_fake_backend_group_call_count() == 2);

   /* 设备没有移除：拆第一条不等。 */
   destroy_queue(queue_mem);
   CHECK(d3d12_fake_backend_group_call_count() == 3);
   call = d3d12_fake_backend_group_call(2);
   CHECK(call != NULL && strcmp(call->name, "video:group_destroy") == 0);
   CHECK(call != NULL && !call->skip_wait);

   /* 设备已移除：拆第二条带 skip_wait，且仍然拆完。 */
   d3d12_device_mark_removed(&dev_mem, "video group destroy test",
                             D3DDDIERR_DEVICEREMOVED);
   destroy_queue(queue_mem_b);
   d3d12_device_clear_removed_for_test(&dev_mem);
   CHECK(d3d12_fake_backend_group_call_count() == 4);
   call = d3d12_fake_backend_group_call(3);
   CHECK(call != NULL && strcmp(call->name, "video:group_destroy") == 0);
   CHECK(call != NULL && call->skip_wait);
   check_video_group_balanced();

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 辅助队列一项在核心级设备上的队列组合：同一台设备上一份复制队列与一份视频解码队列
 * （QueueFlags 0x4 与 0x10，取自开发板实测的建成行）。核心级设备只有计算与复制队列，
 * 直接队列在建队列处被运行时拒绝、请求不到驱动，所以视频辅助的拷贝放在复制队列上；
 * 两条队列的计数与拆除各自配平。 */
static void
case_video_aux_copy_pair(void)
{
   static uint64_t queue_mem_b[64];
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *copy_queue = (struct d3d12_queue *)queue_mem;
   struct d3d12_queue *decode_queue = (struct d3d12_queue *)queue_mem_b;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   memset(queue_mem_b, 0, sizeof(queue_mem_b));
   queue_video_open_adapter(0);

   /* 复制队列：一条 PanVK 队列，一个上下文与一个同步对象，不建视频组。 */
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                      (void *)(uintptr_t)0x4800, queue_mem) == S_OK);
   CHECK(d3d12_queue_is_created(copy_queue));
   CHECK(d3d12_queue_video_group(copy_queue) == NULL);
   CHECK(d3d12_fake_backend_queue_call_count() == 1);
   CHECK(d3d12_fake_backend_group_call_count() == 0);
   CHECK(sink_contains("created: type COPY"));
   after = live_counts();
   CHECK(after.contexts == before.contexts + 1);
   CHECK(after.sync_objects == before.sync_objects + 1);

   /* 视频解码队列：另建四个视频上下文、伴随队列与 W 专用队列，计数按 10a 的同一条。 */
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      (void *)(uintptr_t)0x4801, queue_mem_b) == S_OK);
   CHECK(d3d12_queue_is_created(decode_queue));
   CHECK(d3d12_queue_video_group(decode_queue) != NULL);
   CHECK(d3d12_fake_backend_group_call_count() == 1);
   after = live_counts();
   CHECK(after.contexts == before.contexts + 1 + 6);
   CHECK(after.sync_objects == before.sync_objects + 1 + 9);

   destroy_queue(queue_mem);
   destroy_queue(queue_mem_b);
   check_video_group_balanced();
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 第 6a 行：两个视频位没有唯一的类型。 */
static void
case_video_multiple_type_bits(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   queue_video_open_adapter(0);

   CHECK(create_queue((D3D12DDI_COMMAND_QUEUE_FLAGS)0x30,
                      (void *)(uintptr_t)0x4700, queue_mem) == E_INVALIDARG);
   CHECK(!d3d12_queue_is_created(queue));
   CHECK(sink_contains("QueueFlags=48 (has more than one video type bit)"));
   CHECK(d3d12_fake_backend_group_call_count() == 0);
   CHECK(d3d12_fake_backend_queue_call_count() == 0);

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

static void
case_accepted_boundaries(void)
{
   D3D12DDI_HSCHEDULINGGROUP_0050 group;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   HRESULT hr;

   memset(&group, 0, sizeof(group));
   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));

   /* NodeMask 取 1、创建标志取全局实时：收下，优先级仍按 MEDIUM 建。 */
   hr = create_queue_ex(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, 1,
                        D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY,
                        group, (void *)(uintptr_t)0x2000, queue_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_fake_backend_queue_call_count() == 1);
   CHECK(d3d12_fake_backend_queue_call(0)->priority ==
         D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   CHECK(sink_contains("node mask 0x1, creation flags 0x1"));
   CHECK(sink_contains("creation flags 0x1, priority MEDIUM, timestamp "
                       "frequency 24000000, counter 4242"));
   CHECK(sink_count("global realtime priority requested, not supported (caps "
                    "1062 reports 0), created at normal priority") == 1);

   destroy_queue(queue_mem);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 全局实时优先级的退回行只写一次：两个队列都按 MEDIUM 建，第二张不再写行。 */
static void
case_realtime_fallback_once(void)
{
   D3D12DDI_HSCHEDULINGGROUP_0050 group;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   uint64_t mem_a[64], mem_b[64];
   HRESULT hr;

   memset(&group, 0, sizeof(group));
   d3d12_fake_backend_reset();
   sink_reset();
   memset(mem_a, 0, sizeof(mem_a));
   memset(mem_b, 0, sizeof(mem_b));

   hr = create_queue_ex(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                        D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY,
                        group, (void *)(uintptr_t)0x2100, mem_a);
   CHECK(hr == S_OK);
   hr = create_queue_ex(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, 0,
                        D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY,
                        group, (void *)(uintptr_t)0x2101, mem_b);
   CHECK(hr == S_OK);

   /* 两个队列都按 MEDIUM 交给后端，建成行都写 priority MEDIUM。 */
   CHECK(d3d12_fake_backend_queue_call_count() == 2);
   CHECK(d3d12_fake_backend_queue_call(0)->priority ==
         D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   CHECK(d3d12_fake_backend_queue_call(1)->priority ==
         D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   CHECK(sink_count("priority MEDIUM") == 2);

   /* 退回行只写第一次；第二个队列只计数，不再写行。 */
   CHECK(sink_count("global realtime priority requested, not supported (caps "
                    "1062 reports 0), created at normal priority") == 1);

   destroy_queue(mem_a);
   destroy_queue(mem_b);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 一份描述被拒绝：核对返回值、没有调后端、计数不变与原因行。 */
static void
check_rejected(D3D12DDI_COMMAND_QUEUE_FLAGS flags, UINT node_mask,
               D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS creation_flags,
               D3D12DDI_HSCHEDULINGGROUP_0050 group, const char *field,
               const char *reason)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   char want[96];
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));

   hr = create_queue_ex(flags, node_mask, creation_flags, group,
                        (void *)(uintptr_t)0x3000, queue_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(!d3d12_queue_is_created(queue));
   CHECK(d3d12_fake_backend_queue_call_count() == 0);

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);

   snprintf(want, sizeof(want), "%s=", field);
   CHECK(sink_contains(want));
   CHECK(sink_contains(reason));
}

static void
case_rejections(void)
{
   D3D12DDI_HSCHEDULINGGROUP_0050 empty, nonempty;

   memset(&empty, 0, sizeof(empty));
   memset(&nonempty, 0, sizeof(nonempty));
   nonempty.pDrvPrivate = (void *)(uintptr_t)0x1;

   /* QueueFlags：0、PAGING、两个视频位、未知位、空集与多位。 */
   check_rejected((D3D12DDI_COMMAND_QUEUE_FLAGS)0, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "has no queue type");
   check_rejected(D3D12DDI_COMMAND_QUEUE_FLAG_PAGING, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING");
   /* 恰有一个视频位是收下的类型（解码、编码与处理队列各建一次），两个及以上
    * 没有唯一的类型，由建队列拒绝。 */
   check_rejected((D3D12DDI_COMMAND_QUEUE_FLAGS)0x30, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "has more than one video type bit");
   check_rejected((D3D12DDI_COMMAND_QUEUE_FLAGS)0x80, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "has unknown bits");
   check_rejected((D3D12DDI_COMMAND_QUEUE_FLAGS)0x81, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "has unknown bits");
   check_rejected((D3D12DDI_COMMAND_QUEUE_FLAGS)0xFFFFFFFF, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "has unknown bits");
   check_rejected((D3D12DDI_COMMAND_QUEUE_FLAGS)0x18, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING");
   /* 类型位齐全也不抵消 PAGING。0x16（计算位加解码位）是收下的解码队列，由
    * 视频队列的用例建一次。 */
   check_rejected((D3D12DDI_COMMAND_QUEUE_FLAGS)0xE, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING");
   check_rejected((D3D12DDI_COMMAND_QUEUE_FLAGS)0x30, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "QueueFlags", "has more than one video type bit");

   /* NodeMask：2、3、0xFFFFFFFF。 */
   check_rejected(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 2,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "NodeMask", "is not 0 or 1");
   check_rejected(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 3,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "NodeMask", "is not 0 or 1");
   check_rejected(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0xFFFFFFFF,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                  "NodeMask", "is not 0 or 1");

   /* QueueCreationFlags：2、3、0xFFFFFFFF。 */
   check_rejected(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                  (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)2, empty,
                  "QueueCreationFlags", "has unknown bits");
   check_rejected(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                  (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)3, empty,
                  "QueueCreationFlags", "has unknown bits");
   check_rejected(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                  (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)0xFFFFFFFF, empty,
                  "QueueCreationFlags", "has unknown bits");

   /* SchedulingGroup：非空。 */
   check_rejected(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                  D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, nonempty,
                  "SchedulingGroup", "1067 reports no scheduling groups");
}

/* 同一字段、不同原因各写一行：日志的键是原因短语，不是字段名。 */
static void
case_reject_same_field_different_reasons(void)
{
   D3D12DDI_HSCHEDULINGGROUP_0050 empty;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   HRESULT hr;

   memset(&empty, 0, sizeof(empty));
   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));

   /* 第一次：QueueFlags 的 PAGING。 */
   hr = create_queue_ex(D3D12DDI_COMMAND_QUEUE_FLAG_PAGING, 0,
                        D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                        (void *)(uintptr_t)0x3100, queue_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("QueueFlags=8 (is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING)"));

   /* 第二次：同一字段 QueueFlags，另一种原因，仍要写一行。 */
   hr = create_queue_ex((D3D12DDI_COMMAND_QUEUE_FLAGS)0x30, 0,
                        D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                        (void *)(uintptr_t)0x3101, queue_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains(
      "QueueFlags=48 (has more than one video type bit)"));

   /* 第三次：重复第一种原因，只计数，不再写行。 */
   hr = create_queue_ex(D3D12DDI_COMMAND_QUEUE_FLAG_PAGING, 0,
                        D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, empty,
                        (void *)(uintptr_t)0x3102, queue_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_count("queue desc rejected") == 2);
   CHECK(sink_count("is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING") == 1);

   CHECK(!d3d12_queue_is_created(queue));
   CHECK(d3d12_fake_backend_queue_call_count() == 0);

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

static void
case_null_arguments(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;
   D3D12DDI_HDEVICE hDevice = make_device();
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   HRESULT hr;

   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = (void *)(uintptr_t)0x5000;

   /* 描述指针为空。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   hr = core_table.pfnCreateCommandQueue(hDevice, NULL, hQueue, hRTQueue);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("args=0 (is NULL)"));
   CHECK(d3d12_fake_backend_queue_call_count() == 0);

   /* 队列私有内存为空。 */
   d3d12_fake_backend_reset();
   sink_reset();
   hQueue.pDrvPrivate = NULL;
   hr = core_table.pfnCreateCommandQueue(hDevice, &args, hQueue, hRTQueue);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("hQueue.pDrvPrivate is NULL"));
   CHECK(d3d12_fake_backend_queue_call_count() == 0);

   /* 设备为空。 */
   d3d12_fake_backend_reset();
   sink_reset();
   {
      D3D12DDI_HDEVICE null_device;

      memset(&null_device, 0, sizeof(null_device));
      hr = core_table.pfnCreateCommandQueue(null_device, &args, hQueue,
                                            hRTQueue);
   }
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("hDevice is NULL"));
   CHECK(d3d12_fake_backend_queue_call_count() == 0);

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

static void
case_backend_failure(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   HRESULT hr;

   /* 内存不足：回后端的 HRESULT，计数不变，对象没有建出。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   d3d12_fake_backend_fail_queue_create(E_OUTOFMEMORY);
   hr = create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                     (void *)(uintptr_t)0x6000, queue_mem);
   d3d12_fake_backend_fail_queue_create(S_OK);
   CHECK(hr == E_OUTOFMEMORY);
   CHECK(!d3d12_queue_is_created(queue));
   CHECK(sink_contains("backend queue_create returned HRESULT 0x8007000e"));
   CHECK(d3d12_fake_backend_queue_call_count() == 1);

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);

   /* 其它失败：原样回 E_FAIL。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   d3d12_fake_backend_fail_queue_create(E_FAIL);
   hr = create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                     (void *)(uintptr_t)0x6001, queue_mem);
   d3d12_fake_backend_fail_queue_create(S_OK);
   CHECK(hr == E_FAIL);
   CHECK(!d3d12_queue_is_created(queue));
   CHECK(sink_contains("backend queue_create returned HRESULT 0x80004005"));

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

static void
case_destroy_not_created(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   destroy_queue(queue_mem);
   CHECK(sink_contains("was not created"));
   CHECK(d3d12_fake_backend_queue_call_count() == 0);

   /* 私有内存为空。 */
   sink_reset();
   memset(&hQueue, 0, sizeof(hQueue));
   core_table.pfnDestroyCommandQueue(hDevice, hQueue);
   CHECK(sink_contains("hQueue.pDrvPrivate is NULL"));

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 两个线程各建拆 20 个队列：每个线程用自己的私有内存，互不共享对象。 */
struct conc_arg {
   int fails;
};

static DWORD WINAPI
conc_thread(void *param)
{
   struct conc_arg *arg = param;
   uint32_t i;

   for (i = 0; i < 20; i++) {
      uint64_t mem[64];
      HRESULT hr;

      memset(mem, 0, sizeof(mem));
      hr = create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                        (void *)(uintptr_t)(0x7000 + i), mem);
      if (hr != S_OK) {
         arg->fails++;
         continue;
      }
      destroy_queue(mem);
   }
   return 0;
}

static void
case_concurrent(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct conc_arg a1 = { 0 }, a2 = { 0 };
   HANDLE t1, t2;
   int creates = 0, destroys = 0, i;

   d3d12_fake_backend_reset();
   sink_reset();

   t1 = CreateThread(NULL, 0, conc_thread, &a1, 0, NULL);
   t2 = CreateThread(NULL, 0, conc_thread, &a2, 0, NULL);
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

   for (i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      const struct d3d12_fake_backend_queue_call *call =
         d3d12_fake_backend_queue_call(i);

      if (strcmp(call->name, "queue:create") == 0)
         creates++;
      else if (strcmp(call->name, "queue:destroy") == 0)
         destroys++;
   }
   CHECK(creates == 40);
   CHECK(destroys == 40);

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 时间戳取不到：队列仍然建成，建成行两项写 0，并写一行原因。 */
static void
case_timestamp_unavailable(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));

   d3d12_fake_backend_fail_timestamp_info(true);
   hr = create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                     (void *)(uintptr_t)0x3000, queue_mem);
   d3d12_fake_backend_fail_timestamp_info(false);

   CHECK(hr == S_OK);
   CHECK(d3d12_queue_is_created(queue));
   CHECK(d3d12_fake_backend_timestamp_call_count() == 1);
   CHECK(sink_contains("timestamp frequency 0, counter 0"));
   CHECK(sink_contains("timestamp frequency and counter are unavailable"));
   CHECK(sink_contains("backend timestamp_info is present but returned false"));

   destroy_queue(queue_mem);
   CHECK(!d3d12_queue_is_created(queue));

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* ---- 提交（ExecuteCommandLists）的用例 ------------------------------------ */

/* 一张命令列表对象：可提交对象是首成员，其余字段不参与前端校验。
 *
 * 提交入口的标记收集经 d3d12_cmd_list_marker_view 读列表对象，用例的假对象要让
 * 那一次读落在自己的内存里：魔数取 d3d12_cmd_list_state.h 的 D3D12_CMD_LIST_MAGIC
 * （0x54534C43），其后留足一个真实列表对象的字节数（320 个 uint64_t，与
 * d3d12_cmd_list_test 的 LIST_MEM_U64 同量；那里的私有大小断言覆盖它）。marked
 * 为零时视图回"没有历史缓冲"，与真实的不带标记的列表同一结论。 */
#define TEST_CMD_LIST_MAGIC 0x54534C43u
struct test_cmdlist {
   struct d3d12_queue_submittable submittable;
   uint32_t cmd_list_magic;
   unsigned char rest[2560];
};

static void
init_cmdlist(struct test_cmdlist *list, D3D12DDI_COMMAND_QUEUE_FLAGS flags,
             D3D12DDI_COMMAND_LIST_TYPE type, bool closed,
             void *const *cmdbufs, uint32_t count)
{
   memset(list, 0, sizeof(*list));
   list->submittable.magic = D3D12_QUEUE_SUBMITTABLE_MAGIC;
   list->submittable.closed = closed;
   list->submittable.type = type;
   list->submittable.queue_flags = flags;
   list->submittable.cmdbuf_count = count;
   list->submittable.cmdbufs = cmdbufs;
   list->cmd_list_magic = TEST_CMD_LIST_MAGIC;
}

/* 把若干张命令列表交给队列：句柄的私有内存指向用例自己的对象。 */
static void
execute_handles(void *mem, const D3D12DDI_HCOMMANDLIST *handles, UINT count)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   queue_table.pfnExecuteCommandLists(hQueue, count, handles);
}

/* 按用例自己的对象构造句柄，再交给队列。 */
static void
execute_lists(void *mem, const struct test_cmdlist *lists, UINT count)
{
   D3D12DDI_HCOMMANDLIST handles[4];
   UINT i;

   memset(handles, 0, sizeof(handles));
   for (i = 0; i < count && i < 4; i++)
      handles[i].pDrvPrivate = (void *)&lists[i];
   execute_handles(mem, handles, count);
}

/* 后端的提交调用条数与最后一条；建拆队列的记录不算。 */
static int
submit_call_count(void)
{
   int i, count = 0;

   for (i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      if (strcmp(d3d12_fake_backend_queue_call(i)->name, "queue:submit") == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_queue_call *
last_submit_call(void)
{
   int i;

   for (i = d3d12_fake_backend_queue_call_count() - 1; i >= 0; i--) {
      if (strcmp(d3d12_fake_backend_queue_call(i)->name, "queue:submit") == 0)
         return d3d12_fake_backend_queue_call(i);
   }
   return NULL;
}

/* 带标记的提交（"queue:submit_markers"）的条数与最后一条。 */
static int
submit_marker_call_count(void)
{
   int i, count = 0;

   for (i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      if (strcmp(d3d12_fake_backend_queue_call(i)->name,
                 "queue:submit_markers") == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_queue_call *
last_submit_marker_call(void)
{
   int i;

   for (i = d3d12_fake_backend_queue_call_count() - 1; i >= 0; i--) {
      if (strcmp(d3d12_fake_backend_queue_call(i)->name,
                 "queue:submit_markers") == 0)
         return d3d12_fake_backend_queue_call(i);
   }
   return NULL;
}

/* 运行时收到的 pfnSetErrorCb 次数与最后一次的 HRESULT。 */
static int
set_error_count(void)
{
   int i, count = 0;

   for (i = 0; i < d3d12_fake_rt_record_count(&rt); i++) {
      if (strcmp(d3d12_fake_rt_record(&rt, i)->name, "pfnSetErrorCb") == 0)
         count++;
   }
   return count;
}

static HRESULT
last_set_error(void)
{
   int i;

   for (i = d3d12_fake_rt_record_count(&rt) - 1; i >= 0; i--) {
      if (strcmp(d3d12_fake_rt_record(&rt, i)->name, "pfnSetErrorCb") == 0)
         return d3d12_fake_rt_record(&rt, i)->hr;
   }
   return S_OK;
}

/* ---- 提交一侧的标记路径（模块文档 integration/etw-markers/） ---------------- */

/* 真命令列表要用的池与录制器；开发板实测的分配句柄与 0x1 列表的历史缓冲由假
 * 运行时与假后端给出（0x40000740，与 d3d12_cmd_list_test 同一套对象）。 */
static uint64_t marker_pool_mem[64];
static uint64_t marker_recorder_mem[64];

/* 打开一个真适配器并把设备指过去：建命令列表要经适配器取命令列表表句柄，标记
 * 判定也读适配器的快照（假运行时的 VERSION 载荷带历史缓冲能力位 0x20）。 */
static void
marker_case_open_adapter(void)
{
   D3D12DDIARG_OPENADAPTER args;

   memset(&args, 0, sizeof(args));
   if (FAILED(d3d12_fake_rt_open(&rt, &args)) || args.hAdapter.pDrvPrivate == NULL) {
      fprintf(stderr, "FAIL: cannot open the marker test adapter\n");
      fails++;
      return;
   }
   dev_mem.adapter = args.hAdapter.pDrvPrivate;
}

static HRESULT
cmd_pool_create(uint64_t *mem)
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
cmd_pool_destroy(uint64_t *mem)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   core_table.pfnDestroyCommandPool(hDevice, hPool);
}

static HRESULT
cmd_recorder_create(uint64_t *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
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
cmd_recorder_destroy(uint64_t *mem)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   core_table.pfnDestroyCommandRecorder(hDevice, hRecorder);
}

static void
cmd_recorder_set_target(uint64_t *recorder, uint64_t *pool)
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
cmd_list_create_real(uint64_t *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                     D3D12DDI_COMMAND_LIST_FLAGS list_flags, void *hrt)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = queue_flags;
   args.CommandListFlags = list_flags;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = hrt;
   return core_table.pfnCreateCommandList(hDevice, &args, hList, hRTList);
}

static void
cmd_list_reset_real(uint64_t *mem, uint64_t *recorder,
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
cmd_list_marker_real(uint64_t *mem, UINT64 marker)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnSetMarker(hList, marker);
}

static void
cmd_list_close_real(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnCloseCommandList(hList);
}

static void
cmd_list_destroy_real(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   core_table.pfnDestroyCommandList(hDevice, hList);
}

/* 提交一侧的标记路径（模块文档 integration/etw-markers/）：两张 0x0 的列表走不带标记
 * 的 queue_submit；A（0x1，3 个标记）与 B（0x0）走 queue_submit_markers 一次、
 * 一项，头 16 字节按 RenderCBSequence 与 NumTimestamps 写出；A 与 C（0x1，1 个
 * 标记）两项按列表次序；同一张列表出现两次只一项；设备不可用时 0x1 的列表没有
 * 历史缓冲，走不带标记的 queue_submit；RenderCBSequence 从 1 起、回绕跳过 0；后端表
 * 没有带标记的入口时走不带标记的 queue_submit 并写一行原因。 */
static void
case_marker_submit(void)
{
   static uint64_t list_a[320], list_b[320], list_c[320], list_d[320];
   static const unsigned char want_header[16] = {
      0x01, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   const struct d3d12_fake_backend_queue_call *call;
   struct d3d12_cmd_list_marker_view view, view_c, view_d;
   struct d3d12_device_backend table_copy;
   const struct d3d12_device_backend *saved_table;
   D3D12DDI_HCOMMANDLIST handles[4];
   int marker_calls;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_writable_mapping(1);
   sink_reset();
   marker_case_open_adapter();

   CHECK(d3d12_cmd_list_private_size() <= sizeof(list_a));

   memset(marker_pool_mem, 0, sizeof(marker_pool_mem));
   memset(marker_recorder_mem, 0, sizeof(marker_recorder_mem));
   CHECK(cmd_pool_create(marker_pool_mem) == S_OK);
   CHECK(cmd_recorder_create(marker_recorder_mem,
                             D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   cmd_recorder_set_target(marker_recorder_mem, marker_pool_mem);

   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                      (void *)(uintptr_t)0x6001, queue_mem) == S_OK);

   /* A：0x1，3 个标记；B：0x0。 */
   memset(list_a, 0, sizeof(list_a));
   CHECK(cmd_list_create_real(list_a, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                              (D3D12DDI_COMMAND_LIST_FLAGS)0x1, &rt) == S_OK);
   CHECK(sink_contains("history buffer created"));
   cmd_list_reset_real(list_a, marker_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   cmd_list_marker_real(list_a, 0x0000000100000001ull);
   cmd_list_marker_real(list_a, 0x0000000100000002ull);
   cmd_list_marker_real(list_a, 0x0000000100000003ull);
   cmd_list_close_real(list_a);

   memset(list_b, 0, sizeof(list_b));
   CHECK(cmd_list_create_real(list_b, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                              (D3D12DDI_COMMAND_LIST_FLAGS)0x0, &rt) == S_OK);
   cmd_list_reset_real(list_b, marker_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x0);
   cmd_list_close_real(list_b);

   memset(handles, 0, sizeof(handles));
   handles[0].pDrvPrivate = list_a;
   handles[1].pDrvPrivate = list_b;
   execute_handles(queue_mem, handles, 2);

   CHECK(submit_call_count() == 0);
   CHECK(submit_marker_call_count() == 1);
   call = last_submit_marker_call();
   CHECK(call != NULL);
   CHECK(call != NULL && call->has_markers);
   CHECK(call != NULL && call->markers.log_type == PAN_WDDM_MARKER_LOG_BATCHED);
   CHECK(call != NULL && call->markers.render_cb_sequence == 1);
   CHECK(call != NULL && call->markers.batch_count == 1);
   CHECK(call != NULL && call->markers.history_buffer_count == 1);
   CHECK(call != NULL && call->markers.batches_recorded == 1);
   CHECK(call != NULL &&
         call->markers.batches[0].rt_command_list == (void *)&rt);
   CHECK(call != NULL && call->markers.batches[0].apiseq_high == 1);
   CHECK(call != NULL && call->markers.batches[0].apiseq_low_count == 3);
   CHECK(call != NULL && call->markers.batches[0].apiseq_low[0] == 1);
   CHECK(call != NULL && call->markers.batches[0].apiseq_low[1] == 2);
   CHECK(call != NULL && call->markers.batches[0].apiseq_low[2] == 3);
   CHECK(call != NULL && call->markers.history_buffers_recorded == 1);
   CHECK(call != NULL && call->markers.history_buffers[0] == 0x40000740u);
   CHECK(sink_contains("markers: queue"));
   CHECK(sink_contains("submit RenderCBSequence 1: 1 command list(s), "
                       "1 history buffer(s), 3 marker(s)"));

   CHECK(d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list_a,
                                    &view));
   CHECK(view.map != NULL);
   CHECK(memcmp(view.map, want_header, sizeof(want_header)) == 0);

   /* C：0x1，1 个标记；A 与 C 两项按次序，下一次 RenderCBSequence 为 2。 */
   memset(list_c, 0, sizeof(list_c));
   CHECK(cmd_list_create_real(list_c, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                              (D3D12DDI_COMMAND_LIST_FLAGS)0x1, &rt) == S_OK);
   cmd_list_reset_real(list_c, marker_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   cmd_list_marker_real(list_c, 0x0000000100000001ull);
   cmd_list_close_real(list_c);
   CHECK(d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list_c,
                                    &view_c));

   marker_calls = submit_marker_call_count();
   handles[0].pDrvPrivate = list_a;
   handles[1].pDrvPrivate = list_c;
   execute_handles(queue_mem, handles, 2);
   CHECK(submit_marker_call_count() == marker_calls + 1);
   call = last_submit_marker_call();
   CHECK(call != NULL && call->markers.render_cb_sequence == 2);
   CHECK(call != NULL && call->markers.batch_count == 2);
   CHECK(call != NULL && call->markers.history_buffer_count == 2);
   CHECK(call != NULL && call->markers.batches_recorded == 2);
   CHECK(call != NULL && call->markers.batches[0].apiseq_low_count == 3);
   CHECK(call != NULL && call->markers.batches[1].apiseq_low_count == 1);
   CHECK(call != NULL &&
         call->markers.batches[1].rt_command_list == (void *)&rt);
   CHECK(call != NULL && call->markers.history_buffers_recorded == 2);
   CHECK(call != NULL &&
         call->markers.history_buffers[0] == 0x40000740u);
   CHECK(call != NULL &&
         call->markers.history_buffers[1] == view_c.allocation);

   /* 同一张列表在一次调用里出现两次：只一项。 */
   marker_calls = submit_marker_call_count();
   handles[0].pDrvPrivate = list_a;
   handles[1].pDrvPrivate = list_a;
   execute_handles(queue_mem, handles, 2);
   CHECK(submit_marker_call_count() == marker_calls + 1);
   call = last_submit_marker_call();
   CHECK(call != NULL && call->markers.render_cb_sequence == 3);
   CHECK(call != NULL && call->markers.batch_count == 1);
   CHECK(call != NULL && call->markers.history_buffer_count == 1);

   /* 设备不可用且未到重试时刻：0x1 的列表只计数，没有历史缓冲 → 不带标记的提交。 */
   dev_mem.markers.retry_at_ms = d3d12_marker_now_ms() + 1000u;
   InterlockedExchange(&dev_mem.markers.unavailable, 1);
   memset(list_d, 0, sizeof(list_d));
   CHECK(cmd_list_create_real(list_d, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                              (D3D12DDI_COMMAND_LIST_FLAGS)0x1, &rt) == S_OK);
   cmd_list_reset_real(list_d, marker_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x1);
   cmd_list_marker_real(list_d, 0x0000000100000001ull);
   cmd_list_close_real(list_d);
   InterlockedExchange(&dev_mem.markers.unavailable, 0);
   CHECK(d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list_d,
                                    &view_d));
   CHECK(!view_d.history);

   marker_calls = submit_marker_call_count();
   handles[0].pDrvPrivate = list_d;
   execute_handles(queue_mem, handles, 1);
   CHECK(submit_marker_call_count() == marker_calls);
   CHECK(submit_call_count() == 1);

   /* RenderCBSequence：预置 0xFFFFFFFF，本次取它，下一次 1。 */
   dev_mem.markers.render_cb_sequence = (LONG)0xFFFFFFFFu;
   marker_calls = submit_marker_call_count();
   handles[0].pDrvPrivate = list_a;
   execute_handles(queue_mem, handles, 1);
   CHECK(submit_marker_call_count() == marker_calls + 1);
   call = last_submit_marker_call();
   CHECK(call != NULL && call->markers.render_cb_sequence == 0xFFFFFFFFu);

   marker_calls = submit_marker_call_count();
   execute_handles(queue_mem, handles, 1);
   CHECK(submit_marker_call_count() == marker_calls + 1);
   call = last_submit_marker_call();
   CHECK(call != NULL && call->markers.render_cb_sequence == 1);

   /* 后端表没有带标记的入口：走不带标记的 queue_submit，写一行原因。 */
   saved_table = dev_mem.backend;
   table_copy = *saved_table;
   table_copy.queue_submit_markers = NULL;
   dev_mem.backend = &table_copy;
   marker_calls = submit_marker_call_count();
   handles[0].pDrvPrivate = list_a;
   execute_handles(queue_mem, handles, 1);
   dev_mem.backend = saved_table;
   CHECK(submit_marker_call_count() == marker_calls);
   CHECK(submit_call_count() == 2);
   CHECK(sink_contains("has no queue_submit_markers entry"));

   cmd_list_destroy_real(list_a);
   cmd_list_destroy_real(list_b);
   cmd_list_destroy_real(list_c);
   cmd_list_destroy_real(list_d);
   cmd_recorder_destroy(marker_recorder_mem);
   cmd_pool_destroy(marker_pool_mem);
   destroy_queue(queue_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 一张命令列表：三张命令缓冲，按次序交给计算队列。 */
static void
case_execute_one_list(void)
{
   static void *cmdbufs[3] = { (void *)(uintptr_t)0xA0,
                               (void *)(uintptr_t)0xA1,
                               (void *)(uintptr_t)0xA2 };
   struct test_cmdlist list;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   const struct d3d12_fake_backend_queue_call *call;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0x8000, queue_mem) == S_OK);

   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 3);
   execute_lists(queue_mem, &list, 1);

   CHECK(submit_call_count() == 1);
   call = last_submit_call();
   CHECK(call != NULL && call->count == 3);
   CHECK(call != NULL && call->cmdbuf_values_count == 3);
   CHECK(call != NULL && call->cmdbuf_values[0] == cmdbufs[0]);
   CHECK(call != NULL && call->cmdbuf_values[1] == cmdbufs[1]);
   CHECK(call != NULL && call->cmdbuf_values[2] == cmdbufs[2]);
   CHECK(call != NULL && call->point == 1);
   CHECK(d3d12_queue_submissions(queue) == 1);
   CHECK(d3d12_queue_last_point(queue) == 1);
   CHECK(set_error_count() == 0);

   destroy_queue(queue_mem);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 配对按类型比：队列与列表的 QueueFlags 原值不同、类型相同时仍然提交。
 * 计算队列取开发板实测的 0x6，列表取 0x6 与只有 COMPUTE 位的 0x2；直接队列
 * 取 [推断] 的 0x7，列表取 0x7 与只有 3D 位的 0x1。 */
static void
case_execute_same_type_different_flags(void)
{
   static const struct {
      unsigned queue_flags;
      unsigned list_flags;
   } pairs[] = {
      { 0x6, 0x6 }, { 0x6, 0x2 }, { 0x2, 0x6 },
      { 0x7, 0x7 }, { 0x7, 0x1 }, { 0x4, 0x4 },
   };
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xD0 };
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct test_cmdlist list;
   unsigned i;

   for (i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
      d3d12_fake_backend_reset();
      d3d12_fake_rt_reset_records(&rt);
      d3d12_device_clear_removed_for_test(&dev_mem);
      sink_reset();
      memset(queue_mem, 0, sizeof(queue_mem));
      CHECK(create_queue((D3D12DDI_COMMAND_QUEUE_FLAGS)pairs[i].queue_flags,
                         (void *)(uintptr_t)(0x8800 + i), queue_mem) == S_OK);
      CHECK((unsigned)d3d12_queue_flags(queue) == pairs[i].queue_flags);

      init_cmdlist(&list, (D3D12DDI_COMMAND_QUEUE_FLAGS)pairs[i].list_flags,
                   D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
      execute_lists(queue_mem, &list, 1);

      CHECK(submit_call_count() == 1);
      CHECK(d3d12_queue_submissions(queue) == 1);
      CHECK(set_error_count() == 0);
      CHECK(!sink_contains("rejected"));

      destroy_queue(queue_mem);
   }

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 三张命令列表：命令缓冲按列表次序拼接成一批。 */
static void
case_execute_three_lists(void)
{
   static void *a[2] = { (void *)(uintptr_t)0xB0, (void *)(uintptr_t)0xB1 };
   static void *b[1] = { (void *)(uintptr_t)0xB2 };
   static void *c[2] = { (void *)(uintptr_t)0xB3, (void *)(uintptr_t)0xB4 };
   struct test_cmdlist lists[3];
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   const struct d3d12_fake_backend_queue_call *call;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                      (void *)(uintptr_t)0x8100, queue_mem) == S_OK);

   init_cmdlist(&lists[0], D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, a, 2);
   init_cmdlist(&lists[1], D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, b, 1);
   init_cmdlist(&lists[2], D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, c, 2);
   execute_lists(queue_mem, lists, 3);

   CHECK(submit_call_count() == 1);
   call = last_submit_call();
   CHECK(call != NULL && call->count == 5);
   CHECK(call != NULL && call->cmdbuf_values_count == 5);
   CHECK(call != NULL && call->cmdbuf_values[0] == a[0]);
   CHECK(call != NULL && call->cmdbuf_values[1] == a[1]);
   CHECK(call != NULL && call->cmdbuf_values[2] == b[0]);
   CHECK(call != NULL && call->cmdbuf_values[3] == c[0]);
   CHECK(call != NULL && call->cmdbuf_values[4] == c[1]);
   CHECK(call != NULL && call->point == 1);
   CHECK(d3d12_queue_submissions(queue) == 1);
   CHECK(d3d12_queue_last_point(queue) == 1);
   CHECK(set_error_count() == 0);

   destroy_queue(queue_mem);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 0 张命令列表：不提交、不推进完成时间线、不报错。 */
static void
case_execute_zero_lists(void)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                      (void *)(uintptr_t)0x8200, queue_mem) == S_OK);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   queue_table.pfnExecuteCommandLists(hQueue, 0, NULL);

   CHECK(submit_call_count() == 0);
   CHECK(d3d12_queue_submissions(queue) == 0);
   CHECK(d3d12_queue_last_point(queue) == 0);
   CHECK(set_error_count() == 0);

   destroy_queue(queue_mem);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 一份提交被拒绝：核对没有调后端、提交次数与点不变、pfnSetErrorCb 收到
 * D3DDDIERR_DEVICEREMOVED 与原因行。ExecuteCommandLists 经 pfnSetErrorCb 只允许
 * E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED（模块文档 queues/submission/
 * reference.md），E_INVALIDARG 会被运行时当作驱动的关键错误。 */
static void
check_execute_rejected(const char *field, const char *reason,
                       const struct test_cmdlist *lists, UINT count,
                       int null_handle_index)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDLIST handles[4];
   char want[64];
   UINT i;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   /* 开发板实测：计算队列的 QueueFlags 是 0x6。 */
   CHECK(create_queue((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6,
                      (void *)(uintptr_t)0x9000, queue_mem) == S_OK);
   sink_reset();

   memset(handles, 0, sizeof(handles));
   for (i = 0; i < count; i++)
      handles[i].pDrvPrivate = (void *)&lists[i];
   if (null_handle_index >= 0)
      handles[null_handle_index].pDrvPrivate = NULL;

   execute_handles(queue_mem, handles, count);

   CHECK(submit_call_count() == 0);
   CHECK(d3d12_queue_submissions(queue) == 0);
   CHECK(d3d12_queue_last_point(queue) == 0);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   snprintf(want, sizeof(want), "%s=", field);
   CHECK(sink_contains(want));
   CHECK(sink_contains(reason));
   /* 拒绝行写出队列的 QueueFlags 原值与报给运行时的错误码。 */
   CHECK(sink_contains("), queue QueueFlags=0x6, the batch is not submitted"));
   CHECK(sink_contains("reported D3DDDIERR_DEVICEREMOVED (0x88760870) via "
                       "pfnSetErrorCb"));

   destroy_queue(queue_mem);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

static void
case_execute_rejections(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xC0 };
   struct test_cmdlist list;
   struct test_cmdlist pair[2];
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;

   /* 空句柄。 */
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   check_execute_rejected("hCommandList", "is NULL", &list, 1, 0);

   /* 魔数错。 */
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   list.submittable.magic = 0;
   check_execute_rejected("magic", "does not match the submittable magic",
                          &list, 1, -1);

   /* 未关闭。 */
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, false, cmdbufs, 1);
   check_execute_rejected("closed", "is false", &list, 1, -1);

   /* BUNDLE。 */
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_BUNDLE, true, cmdbufs, 1);
   check_execute_rejected("type",
                          "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT",
                          &list, 1, -1);

   /* 类型与队列不符：计算队列收 3D 列表。 */
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   check_execute_rejected("queue_flags",
                          "does not match the queue's QueueFlags",
                          &list, 1, -1);

   /* 计算队列（0x6）不收复制列表（0x4，是 0x6 的子集但类型不同），也不收
    * 直接列表（0x7）；拒绝行写出列表一方的原值。 */
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   check_execute_rejected("queue_flags",
                          "does not match the queue's QueueFlags",
                          &list, 1, -1);
   CHECK(sink_contains("queue_flags=4 (does not match"));
   init_cmdlist(&list, (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   check_execute_rejected("queue_flags",
                          "does not match the queue's QueueFlags",
                          &list, 1, -1);
   CHECK(sink_contains("queue_flags=7 (does not match"));

   /* 第二张不合格时整批不交。 */
   init_cmdlist(&pair[0], D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   init_cmdlist(&pair[1], D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, false, cmdbufs, 1);
   check_execute_rejected("closed", "is false", pair, 2, -1);

   /* 命令缓冲数组为空而条数非 0。 */
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, NULL, 1);
   check_execute_rejected("cmdbufs",
                          "is NULL while cmdbuf_count is not 0", &list, 1, -1);

   /* 列表数组为空而条数非 0。 */
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0x9100, queue_mem) == S_OK);
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   queue_table.pfnExecuteCommandLists(hQueue, 1, NULL);
   CHECK(submit_call_count() == 0);
   CHECK(d3d12_queue_submissions(queue) == 0);
   CHECK(d3d12_queue_last_point(queue) == 0);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("pCommandLists is NULL"));
   CHECK(sink_contains("reported D3DDDIERR_DEVICEREMOVED (0x88760870) via "
                       "pfnSetErrorCb"));
   destroy_queue(queue_mem);

   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 后端提交失败：内存不足报 E_OUTOFMEMORY，其余报 D3DDDIERR_DEVICEREMOVED；
 * 提交次数与点都不前进。 */
static void
case_execute_backend_failure(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xD0 };
   struct test_cmdlist list;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xA000, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);

   d3d12_fake_backend_fail_queue_submit(E_OUTOFMEMORY);
   execute_lists(queue_mem, &list, 1);
   d3d12_fake_backend_fail_queue_submit(S_OK);
   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == E_OUTOFMEMORY);
   CHECK(d3d12_queue_submissions(queue) == 0);
   CHECK(d3d12_queue_last_point(queue) == 0);

   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_fail_queue_submit(E_FAIL);
   execute_lists(queue_mem, &list, 1);
   d3d12_fake_backend_fail_queue_submit(S_OK);
   CHECK(submit_call_count() == 2);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   CHECK(d3d12_queue_submissions(queue) == 0);
   CHECK(d3d12_queue_last_point(queue) == 0);

   destroy_queue(queue_mem);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 没有队列后端（后端表的 queue_submit 为 NULL）：整批不交，报
 * D3DDDIERR_DEVICEREMOVED 而不是 E_FAIL，原因行写出命令缓冲数与报出的错误码。
 * 队列先用完整的假后端建出，提交前换成缺 queue_submit 的副本，提交后换回。 */
static void
case_execute_no_backend(void)
{
   static void *cmdbufs[2] = { (void *)(uintptr_t)0xD8,
                               (void *)(uintptr_t)0xD9 };
   struct test_cmdlist list;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   const struct d3d12_device_backend *saved;
   struct d3d12_device_backend no_submit;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xA100, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 2);

   saved = dev_mem.backend;
   CHECK(saved != NULL);
   if (saved != NULL) {
      no_submit = *saved;
      no_submit.queue_submit = NULL;
      dev_mem.backend = &no_submit;
      execute_lists(queue_mem, &list, 1);
      dev_mem.backend = saved;

      CHECK(submit_call_count() == 0);
      CHECK(set_error_count() == 1);
      CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
      CHECK(last_set_error() != E_FAIL);
      CHECK(d3d12_queue_submissions(queue) == 0);
      CHECK(d3d12_queue_last_point(queue) == 0);
      CHECK(sink_contains("this build has no queue backend, 2 command "
                          "buffer(s) are not submitted, reported "
                          "D3DDDIERR_DEVICEREMOVED (0x88760870)"));
   }

   destroy_queue(queue_mem);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* 同一队列两个线程各提交 50 次：点严格递增、共 100 次、没有丢失。 */
static DWORD WINAPI
submit_thread(void *param)
{
   void *cmdbufs[1];
   struct test_cmdlist list;
   uint32_t i;

   (void)param;
   cmdbufs[0] = (void *)(uintptr_t)0xE000;
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   for (i = 0; i < 50; i++)
      execute_lists(queue_mem, &list, 1);
   return 0;
}

static void
case_execute_concurrent(void)
{
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   HANDLE t1, t2;
   uint64_t prev = 0;
   int i, strictly_increasing = 1;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xB000, queue_mem) == S_OK);

   t1 = CreateThread(NULL, 0, submit_thread, NULL, 0, NULL);
   t2 = CreateThread(NULL, 0, submit_thread, NULL, 0, NULL);
   CHECK(t1 != NULL && t2 != NULL);
   if (t1 != NULL && t2 != NULL) {
      WaitForSingleObject(t1, INFINITE);
      WaitForSingleObject(t2, INFINITE);
   }
   if (t1 != NULL)
      CloseHandle(t1);
   if (t2 != NULL)
      CloseHandle(t2);

   CHECK(submit_call_count() == 100);
   CHECK(d3d12_queue_submissions(queue) == 100);
   CHECK(d3d12_queue_last_point(queue) == 100);
   CHECK(set_error_count() == 0);

   for (i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      const struct d3d12_fake_backend_queue_call *call =
         d3d12_fake_backend_queue_call(i);

      if (strcmp(call->name, "queue:submit") != 0)
         continue;
      if (call->point <= prev)
         strictly_increasing = 0;
      prev = call->point;
   }
   CHECK(strictly_increasing);
   CHECK(prev == 100);

   destroy_queue(queue_mem);
   after = live_counts();
   CHECK(after.contexts == before.contexts);
   CHECK(after.sync_objects == before.sync_objects);
}

/* ---- 设备移除后的提交与拆队列 ---------------------------------------------- */

/* 设备的移除字段：计数按原子的读，where 与静态串比较。 */
static LONG
removed_value(volatile LONG *flag)
{
   return InterlockedCompareExchange(flag, 0, 0);
}

static int
removed_where_is(const char *where)
{
   return dev_mem.removed_where != NULL &&
          strcmp(dev_mem.removed_where, where) == 0;
}

/* 第一次丢弃那一行的条数。 */
static int
drop_line_count(void)
{
   return sink_count("command list(s) dropped");
}

/* 每例从头开始：假后端、运行时记录与设备的移除状态都清零，队列私有内存清零。 */
static void
begin_removed_case(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
}

/* 1. 未移除：一次调用、成功、不报错、设备没有置位。 */
static void
case_removed_submit_succeeds(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE100 };
   struct test_cmdlist list;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;

   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE000, queue_mem) == S_OK);

   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   execute_lists(queue_mem, &list, 1);

   CHECK(submit_call_count() == 1);
   CHECK(d3d12_queue_submissions(queue) == 1);
   CHECK(set_error_count() == 0);
   CHECK(removed_value(&dev_mem.removed) == 0);
   CHECK(drop_line_count() == 0);

   destroy_queue(queue_mem);
}

/* 2. 后端交回 DXGI_ERROR_DEVICE_REMOVED：置位、报一次；之后三批丢弃、只计数，
 * 每台设备第一次丢弃写一行。 */
static void
case_removed_submit_failure(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE110 };
   struct test_cmdlist list;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;

   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE010, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);

   /* 失败的那一次也进后端调用记录：假后端先记一条再回注入的码。 */
   d3d12_fake_backend_fail_queue_submit(DXGI_ERROR_DEVICE_REMOVED);
   execute_lists(queue_mem, &list, 1);
   d3d12_fake_backend_fail_queue_submit(S_OK);

   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   CHECK(d3d12_queue_submissions(queue) == 0);
   CHECK(removed_value(&dev_mem.removed) != 0);
   CHECK(removed_where_is("queue_submit"));

   execute_lists(queue_mem, &list, 1);
   execute_lists(queue_mem, &list, 1);
   execute_lists(queue_mem, &list, 1);

   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 1);
   CHECK(removed_value(&dev_mem.removed_dropped) == 3);
   CHECK(drop_line_count() == 1);

   destroy_queue(queue_mem);
}

/* 3. 后端内存不足：照旧直接报 E_OUTOFMEMORY，不置位、不认领；恢复后下一批仍然
 * 提交。 */
static void
case_removed_submit_oom(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE120 };
   struct test_cmdlist list;
   struct d3d12_queue *queue = (struct d3d12_queue *)queue_mem;

   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE020, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);

   d3d12_fake_backend_fail_queue_submit(E_OUTOFMEMORY);
   execute_lists(queue_mem, &list, 1);
   d3d12_fake_backend_fail_queue_submit(S_OK);

   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == E_OUTOFMEMORY);
   CHECK(removed_value(&dev_mem.removed) == 0);
   CHECK(d3d12_queue_submissions(queue) == 0);

   execute_lists(queue_mem, &list, 1);
   CHECK(submit_call_count() == 2);
   CHECK(d3d12_queue_submissions(queue) == 1);
   CHECK(set_error_count() == 1);

   destroy_queue(queue_mem);
}

/* 4. 后端交回 E_FAIL：置位、报一次移除码；第二批没有新的调用。 */
static void
case_removed_submit_e_fail(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE130 };
   struct test_cmdlist list;

   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE030, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);

   d3d12_fake_backend_fail_queue_submit(E_FAIL);
   execute_lists(queue_mem, &list, 1);
   d3d12_fake_backend_fail_queue_submit(S_OK);

   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   CHECK(removed_value(&dev_mem.removed) != 0);

   execute_lists(queue_mem, &list, 1);
   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 1);

   destroy_queue(queue_mem);
}

/* 5. 列表与队列的 QueueFlags 不符：原因行照旧，置位、报一次；之后合法的批也
 * 丢弃（两批都没有调用）。 */
static void
case_removed_submit_rejected(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE140 };
   struct test_cmdlist list;

   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE040, queue_mem) == S_OK);

   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   execute_lists(queue_mem, &list, 1);

   CHECK(submit_call_count() == 0);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("does not match the queue's QueueFlags"));
   CHECK(removed_value(&dev_mem.removed) != 0);

   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   execute_lists(queue_mem, &list, 1);
   CHECK(submit_call_count() == 0);
   CHECK(set_error_count() == 1);

   destroy_queue(queue_mem);
}

/* 6. 后端 device_lost 为真：不调后端提交、报一次，置位行写出 backend
 * device_lost。 */
static void
case_removed_device_lost(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE150 };
   struct test_cmdlist list;

   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE050, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);

   d3d12_fake_backend_set_device_lost(true);
   execute_lists(queue_mem, &list, 1);
   d3d12_fake_backend_set_device_lost(false);

   CHECK(submit_call_count() == 0);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("first seen at backend device_lost"));
   CHECK(removed_value(&dev_mem.removed) != 0);

   destroy_queue(queue_mem);
}

/* 7. 设备先经别处置位：两批都丢弃、报一次，没再报的次数计数。 */
static void
case_removed_already_marked(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE160 };
   struct test_cmdlist list;

   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE060, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);

   CHECK(d3d12_device_mark_removed(&dev_mem, "test",
                                   DXGI_ERROR_DEVICE_REMOVED));

   execute_lists(queue_mem, &list, 1);
   execute_lists(queue_mem, &list, 1);

   CHECK(submit_call_count() == 0);
   CHECK(set_error_count() == 1);
   CHECK(removed_value(&dev_mem.removed_dropped) == 2);
   CHECK(removed_value(&dev_mem.removed_suppressed) == 1);
   CHECK(drop_line_count() == 1);

   destroy_queue(queue_mem);
}

/* 8. 同一台设备两条队列：A 上失败置位并报一次，B 上的批丢弃、不再报。 */
static void
case_removed_two_queues(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE170 };
   struct test_cmdlist list;
   uint64_t mem_b[64];

   begin_removed_case();
   memset(mem_b, 0, sizeof(mem_b));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE070, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);

   d3d12_fake_backend_fail_queue_submit(DXGI_ERROR_DEVICE_REMOVED);
   execute_lists(queue_mem, &list, 1);
   d3d12_fake_backend_fail_queue_submit(S_OK);
   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 1);

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE071, mem_b) == S_OK);
   execute_lists(mem_b, &list, 1);

   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 1);
   CHECK(removed_value(&dev_mem.removed_dropped) == 1);

   destroy_queue(mem_b);
   destroy_queue(queue_mem);
}

/* 9. 两个线程各用自己的队列各交 50 批，后端一直回 DXGI_ERROR_DEVICE_REMOVED：
 * 报一次，后端调用 1～2 次，其余全部丢弃。 */
struct removed_submit_arg {
   uint64_t mem[64];
};

static DWORD WINAPI
removed_submit_thread(void *param)
{
   struct removed_submit_arg *arg = param;
   void *cmdbufs[1];
   struct test_cmdlist list;
   uint32_t i;

   cmdbufs[0] = (void *)(uintptr_t)0xE180;
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   for (i = 0; i < 50; i++)
      execute_lists(arg->mem, &list, 1);
   return 0;
}

static void
case_removed_concurrent_submit(void)
{
   static struct removed_submit_arg a, b;
   HANDLE t1, t2;

   begin_removed_case();
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE080, a.mem) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE081, b.mem) == S_OK);

   d3d12_fake_backend_fail_queue_submit(DXGI_ERROR_DEVICE_REMOVED);
   t1 = CreateThread(NULL, 0, removed_submit_thread, &a, 0, NULL);
   t2 = CreateThread(NULL, 0, removed_submit_thread, &b, 0, NULL);
   CHECK(t1 != NULL && t2 != NULL);
   if (t1 != NULL && t2 != NULL) {
      WaitForSingleObject(t1, INFINITE);
      WaitForSingleObject(t2, INFINITE);
   }
   if (t1 != NULL)
      CloseHandle(t1);
   if (t2 != NULL)
      CloseHandle(t2);
   d3d12_fake_backend_fail_queue_submit(S_OK);

   CHECK(set_error_count() == 1);
   CHECK(submit_call_count() >= 1);
   CHECK(submit_call_count() <= 2);
   CHECK(removed_value(&dev_mem.removed_dropped) + submit_call_count() == 100);
   CHECK(drop_line_count() == 1);

   destroy_queue(b.mem);
   destroy_queue(a.mem);
}

/* 提交成功处把本批列表所属命令池的最后提交点记到池上（ISS-UMC-KMOD-T564）：
 * 真池、真录制器、真列表录好关闭后经 pfnExecuteCommandLists 交出，池上记下提交
 * 点与后端队列；之后把已完成点设在提交点之前，pfnResetCommandPool 被闸住（不调
 * 后端复位、写原因、记待补做）。 */
static void
case_pool_point_on_submit(void)
{
   static uint64_t list_mem[320];
   D3D12DDI_HCOMMANDLIST handles[1];
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();
   struct d3d12_cmd_pool *pool =
      (struct d3d12_cmd_pool *)marker_pool_mem;
   uint64_t point;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   if (dev_mem.adapter == NULL)
      marker_case_open_adapter();
   CHECK(d3d12_cmd_list_private_size() <= sizeof(list_mem));

   memset(marker_pool_mem, 0, sizeof(marker_pool_mem));
   memset(marker_recorder_mem, 0, sizeof(marker_recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(cmd_pool_create(marker_pool_mem) == S_OK);
   CHECK(cmd_recorder_create(marker_recorder_mem,
                             D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   cmd_recorder_set_target(marker_recorder_mem, marker_pool_mem);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                      (void *)(uintptr_t)0x6A61, queue_mem) == S_OK);
   CHECK(cmd_list_create_real(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                              (D3D12DDI_COMMAND_LIST_FLAGS)0x0, &rt) == S_OK);
   cmd_list_reset_real(list_mem, marker_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x0);
   cmd_list_close_real(list_mem);

   memset(handles, 0, sizeof(handles));
   handles[0].pDrvPrivate = list_mem;
   execute_handles(queue_mem, handles, 1);
   CHECK(submit_call_count() == 1);
   point = d3d12_queue_last_point((const struct d3d12_queue *)queue_mem);
   CHECK(point != 0);
   CHECK(d3d12_cmd_pool_point_count(pool) == 1);

   /* 已完成点在提交点之前：池复位被闸住，后端没收到复位，写原因。 */
   d3d12_fake_backend_set_completed_point(point - 1);
   sink_reset();
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = marker_pool_mem;
   core_table.pfnResetCommandPool(hDevice, hPool);
   CHECK(d3d12_cmd_pool_reset_pending(pool));
   CHECK(sink_contains("pfnResetCommandPool: command pool"));
   CHECK(sink_contains("is not complete"));
   CHECK(sink_contains("reset is pending"));

   /* 点完成之后拆池照常完成；拆队列清掉该队列上的点记录。 */
   d3d12_fake_backend_set_completed_point(point);
   cmd_list_destroy_real(list_mem);
   destroy_queue(queue_mem);
   CHECK(d3d12_cmd_pool_point_count(pool) == 0);
   cmd_recorder_destroy(marker_recorder_mem);
   cmd_pool_destroy(marker_pool_mem);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
}

/* 真实提交路径下的设备提交点提供者（ISS-UMC-KMOD-T564 的 B1）：两张真队列各
 * 交一批后，提交点提供者（d3d12_queue.c 注册给 panvk 的同一对回调）给出各自的
 * (稳定队列槽键, last_point)；点未完成时 done 假、完成后真；再交一批点随提交
 * 前进，新点未完成、到点后为真，同一队列的键在两次快照间不变。队列拆掉后该键
 * 仍是有效槽（标 GONE）：判点按已完成、不再访问假后端已拆的哨兵队列（F1/F3）。 */
static void
case_retire_points_provider(void)
{
   static uint64_t queue_b[64];
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xB10 };
   struct test_cmdlist list_3d, list_c;
   struct d3d12_queue *qa = (struct d3d12_queue *)queue_mem;
   struct d3d12_queue *qb = (struct d3d12_queue *)queue_b;
   struct d3d12_retire_point points[8];
   const void *ka = NULL, *kb = NULL;
   uint64_t pa, pb, pa2;
   unsigned n, i;
   int seen_a = 0, seen_b = 0, gone_before, done_before;
   void *saved_logical_device;

   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_distinct_queues(true);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   /* 本用例的队列是假后端的哨兵，不是真的 PanVK 队列（没有完成时间线）：把逻辑
    * 设备置空让 done 回退到假后端的 queue_point_done 替身；生产路径逻辑设备非空，
    * done 直读时间线、不进内核（见 d3d12_queue.c 的 d3d12_queue_point_done_key）。 */
   saved_logical_device = (void *)dev_mem.logical_device;
   dev_mem.logical_device = NULL;
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   memset(queue_b, 0, sizeof(queue_b));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                      (void *)(uintptr_t)0xB100, queue_mem) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xB101, queue_b) == S_OK);

   init_cmdlist(&list_3d, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   init_cmdlist(&list_c, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   execute_lists(queue_mem, &list_3d, 1);
   execute_lists(queue_b, &list_c, 1);
   CHECK(submit_call_count() == 2);

   pa = d3d12_queue_last_point(qa);
   pb = d3d12_queue_last_point(qb);
   CHECK(pa != 0 && pb != 0 && pa < pb);

   memset(points, 0, sizeof(points));
   n = d3d12_queue_retire_points_for_test(&dev_mem, points, 8);
   CHECK(n == 2);
   for (i = 0; i < n; i++) {
      if (points[i].point == pa) {
         seen_a++;
         ka = points[i].key;
      }
      if (points[i].point == pb) {
         seen_b++;
         kb = points[i].key;
      }
   }
   CHECK(seen_a == 1 && seen_b == 1);
   CHECK(ka != NULL && kb != NULL && ka != kb);

   /* 完成点只到 pa（< pb）：qa 的点完成、qb 的不完成；到 pb 都完成。 */
   d3d12_fake_backend_set_completed_point(pa);
   CHECK(d3d12_queue_retire_point_done_for_test(&dev_mem, ka, pa));
   CHECK(!d3d12_queue_retire_point_done_for_test(&dev_mem, kb, pb));
   d3d12_fake_backend_set_completed_point(pb);
   CHECK(d3d12_queue_retire_point_done_for_test(&dev_mem, kb, pb));

   /* 再交一批：qa 的点随提交前进（提供者取到新点），新点未完成、到点后为真；
    * 同一队列的槽键不变。 */
   execute_lists(queue_mem, &list_3d, 1);
   CHECK(submit_call_count() == 3);
   pa2 = d3d12_queue_last_point(qa);
   CHECK(pa2 > pb);
   memset(points, 0, sizeof(points));
   n = d3d12_queue_retire_points_for_test(&dev_mem, points, 8);
   CHECK(n == 2);
   seen_a = 0;
   for (i = 0; i < n; i++) {
      if (points[i].key == ka) {
         seen_a++;
         CHECK(points[i].point == pa2);
      }
   }
   CHECK(seen_a == 1);
   CHECK(!d3d12_queue_retire_point_done_for_test(&dev_mem, ka, pa2));
   d3d12_fake_backend_set_completed_point(pa2);
   CHECK(d3d12_queue_retire_point_done_for_test(&dev_mem, ka, pa2));

   /* 拆掉 qa：它的稳定槽标 GONE。旧键判点按已完成，不碰假后端已拆的哨兵队列
    * （gone_point_done_calls 不增），快照里只剩 qb。 */
   gone_before = d3d12_fake_backend_gone_queue_point_done_calls();
   destroy_queue(queue_mem);
   done_before = d3d12_fake_backend_queue_point_done_calls();
   CHECK(d3d12_queue_retire_point_done_for_test(&dev_mem, ka, pa2));
   CHECK(d3d12_fake_backend_gone_queue_point_done_calls() == gone_before);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == done_before);
   memset(points, 0, sizeof(points));
   n = d3d12_queue_retire_points_for_test(&dev_mem, points, 8);
   CHECK(n == 1 && points[0].key == kb && points[0].point == pb);

   destroy_queue(queue_b);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   dev_mem.logical_device = (struct panvk_device *)saved_logical_device;
}

/* 借队列改页表（d3d12_queue_borrow_any）期间不长期持有 queue_list_lock 共享：
 * 另一线程在借用尚未归还时应能立即取得链表独占锁（旧实现持共享锁直到归还，
 * 会挡到归还为止；提交内快照再取共享时遇排队写者即自死锁，F2）。借用期间提交
 * 点快照（d3d12_retire_points）也照常可走。 */
static volatile LONG borrow_writer_done;

static DWORD WINAPI
borrow_writer_thread(LPVOID arg)
{
   struct d3d12_device *dev = (struct d3d12_device *)arg;

   AcquireSRWLockExclusive(&dev->queue_list_lock);
   InterlockedExchange(&borrow_writer_done, 1);
   ReleaseSRWLockExclusive(&dev->queue_list_lock);
   return 0;
}

static void
case_borrow_releases_list_lock(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xB20 };
   struct test_cmdlist list;
   struct d3d12_queue *q;
   struct d3d12_retire_point points[8];
   HANDLE t;
   DWORD wait;
   unsigned n;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                      (void *)(uintptr_t)0xB200, queue_mem) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   execute_lists(queue_mem, &list, 1);
   CHECK(submit_call_count() == 1);

   q = d3d12_queue_borrow_any(&dev_mem);
   CHECK(q != NULL);
   if (q == NULL) {
      destroy_queue(queue_mem);
      return;
   }
   InterlockedExchange(&borrow_writer_done, 0);
   t = CreateThread(NULL, 0, borrow_writer_thread, &dev_mem, 0, NULL);
   CHECK(t != NULL);
   wait = WaitForSingleObject(t, 2000);
   CHECK(wait == WAIT_OBJECT_0);
   if (wait == WAIT_OBJECT_0) {
      memset(points, 0, sizeof(points));
      n = d3d12_queue_retire_points_for_test(&dev_mem, points, 8);
      CHECK(n == 1 && points[0].point != 0);
   }
   d3d12_queue_return_borrowed(q);
   if (t != NULL) {
      WaitForSingleObject(t, INFINITE);
      CloseHandle(t);
   }
   destroy_queue(queue_mem);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
}

/* B2：池在录制之后被 ResetCommandPool 复位过，旧列表再提交是违约，整批拒绝、
 * 不调后端提交、写 E 级原因与报移除；合法流程不受影响：Reset 池之后把列表
 * ResetCommandList 重新录制再提交成功；Close→ResetCommandList→提交成功。池里
 * 有已 Close 未提交的列表不阻断合法 Reset（只写非 E 的计数原因），计数在提交、
 * 复位列表与池复位时归零。 */
static uint64_t b2_pool_mem[64];
static uint64_t b2_recorder_mem[64];
static uint64_t b2_list_mem[320];

static void
case_pool_reset_stale_list_rejected(void)
{
   D3D12DDI_HCOMMANDLIST handles[1];
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();
   struct d3d12_cmd_pool *pool =
      (struct d3d12_cmd_pool *)b2_pool_mem;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   if (dev_mem.adapter == NULL)
      marker_case_open_adapter();
   CHECK(d3d12_cmd_list_private_size() <= sizeof(b2_list_mem));

   memset(b2_pool_mem, 0, sizeof(b2_pool_mem));
   memset(b2_recorder_mem, 0, sizeof(b2_recorder_mem));
   memset(b2_list_mem, 0, sizeof(b2_list_mem));
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(cmd_pool_create(b2_pool_mem) == S_OK);
   CHECK(cmd_recorder_create(b2_recorder_mem,
                             D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   cmd_recorder_set_target(b2_recorder_mem, b2_pool_mem);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                      (void *)(uintptr_t)0xB200, queue_mem) == S_OK);
   CHECK(cmd_list_create_real(b2_list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                              (D3D12DDI_COMMAND_LIST_FLAGS)0x0, &rt) == S_OK);

   /* 录制 → Close：池记一张已 Close 未提交的列表。 */
   cmd_list_reset_real(b2_list_mem, b2_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x0);
   cmd_list_close_real(b2_list_mem);
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 1);

   /* 合法 ResetCommandPool：不因已 Close 未提交的列表受阻，写非 E 的计数原因；
    * 复位之后该计数清零。 */
   sink_reset();
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = b2_pool_mem;
   core_table.pfnResetCommandPool(hDevice, hPool);
   CHECK(!d3d12_cmd_pool_reset_pending(pool));
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 0);
   CHECK(sink_contains("closed command list(s) were not submitted"));
   CHECK(sink_contains("the pool reset discards them"));
   CHECK(!sink_contains(" E pfnResetCommandPool"));

   /* 违约：旧列表（Reset 之前录制的）直接提交 → 整批拒绝，不调后端提交，写 E
    * 级原因并按现有拒绝路径报 DEVICEREMOVED。 */
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(handles, 0, sizeof(handles));
   handles[0].pDrvPrivate = b2_list_mem;
   execute_handles(queue_mem, handles, 1);
   CHECK(submit_call_count() == 0);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   CHECK(d3d12_queue_last_point((const struct d3d12_queue *)queue_mem) == 0);
   CHECK(sink_contains(" E pfnExecuteCommandLists: command list 0 rejected: its "
                       "command pool"));
   CHECK(sink_contains("was reset or destroyed after the list was recorded"));
   CHECK(sink_contains("the batch is not submitted"));
   CHECK(removed_value(&dev_mem.removed) != 0);
   CHECK(removed_where_is("pfnExecuteCommandLists: command list pool was reset"));

   /* 恢复设备移除标志，验证合法流程。 */
   d3d12_device_clear_removed_for_test(&dev_mem);

   /* 合法：Reset 池之后把列表 ResetCommandList 重新录制（记新世代）→ Close →
    * 提交成功；点记到池上，未提交计数在 Close 时加一、成功提交后回到 0。 */
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   cmd_list_reset_real(b2_list_mem, b2_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x0);
   cmd_list_close_real(b2_list_mem);
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 1);
   execute_handles(queue_mem, handles, 1);
   CHECK(submit_call_count() == 1);
   CHECK(set_error_count() == 0);
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 0);
   CHECK(d3d12_cmd_pool_point_count(pool) == 1);
   CHECK(d3d12_queue_last_point((const struct d3d12_queue *)queue_mem) != 0);

   /* 合法：Close→ResetCommandList（不复位池）→Close→提交成功；ResetCommandList
    * 把上一次 Close 未提交的那一份计数减掉，Close 再加一、提交后归零。 */
   cmd_list_reset_real(b2_list_mem, b2_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x0);
   cmd_list_close_real(b2_list_mem);
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 1);
   cmd_list_reset_real(b2_list_mem, b2_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x0);
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 0);
   cmd_list_close_real(b2_list_mem);
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 1);
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   execute_handles(queue_mem, handles, 1);
   CHECK(submit_call_count() == 2);
   CHECK(set_error_count() == 0);
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 0);
   CHECK(d3d12_cmd_pool_point_count(pool) == 1);

   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   cmd_list_destroy_real(b2_list_mem);
   destroy_queue(queue_mem);
   cmd_recorder_destroy(b2_recorder_mem);
   cmd_pool_destroy(b2_pool_mem);
}

/* B2：池销毁时池里有已 Close 未提交的列表合法（列表随池作废，写非 E 的计数
 * 原因）；之后该旧列表再提交按世代校验拒绝（池已摘注册表，不碰悬空的
 * submit.pool），整批不交、写 E 级原因；列表销毁不碰已销毁的池。 */
static void
case_pool_destroy_stale_list_rejected(void)
{
   D3D12DDI_HCOMMANDLIST handles[1];
   struct d3d12_cmd_pool *pool =
      (struct d3d12_cmd_pool *)b2_pool_mem;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_device_clear_removed_for_test(&dev_mem);
   sink_reset();
   if (dev_mem.adapter == NULL)
      marker_case_open_adapter();

   memset(b2_pool_mem, 0, sizeof(b2_pool_mem));
   memset(b2_recorder_mem, 0, sizeof(b2_recorder_mem));
   memset(b2_list_mem, 0, sizeof(b2_list_mem));
   memset(queue_mem, 0, sizeof(queue_mem));
   CHECK(cmd_pool_create(b2_pool_mem) == S_OK);
   CHECK(cmd_recorder_create(b2_recorder_mem,
                             D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   cmd_recorder_set_target(b2_recorder_mem, b2_pool_mem);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                      (void *)(uintptr_t)0xB300, queue_mem) == S_OK);
   CHECK(cmd_list_create_real(b2_list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                              (D3D12DDI_COMMAND_LIST_FLAGS)0x0, &rt) == S_OK);
   cmd_list_reset_real(b2_list_mem, b2_recorder_mem,
                       (D3D12DDI_COMMAND_LIST_FLAGS)0x0);
   cmd_list_close_real(b2_list_mem);
   CHECK(d3d12_cmd_pool_closed_unsubmitted(pool) == 1);

   sink_reset();
   cmd_pool_destroy(b2_pool_mem);
   CHECK(!d3d12_cmd_pool_is_created(pool));
   CHECK(sink_contains("closed command list(s) were not submitted"));
   CHECK(sink_contains("the pool destroy discards them"));
   CHECK(!sink_contains(" E pfnDestroyCommandPool"));

   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(handles, 0, sizeof(handles));
   handles[0].pDrvPrivate = b2_list_mem;
   execute_handles(queue_mem, handles, 1);
   CHECK(submit_call_count() == 0);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains(" E pfnExecuteCommandLists: command list 0 rejected: its "
                       "command pool"));
   CHECK(sink_contains("the batch is not submitted"));

   d3d12_device_clear_removed_for_test(&dev_mem);
   cmd_list_destroy_real(b2_list_mem);
   destroy_queue(queue_mem);
   cmd_recorder_destroy(b2_recorder_mem);
}

/* 10. 设备已移除时拆队列：把已移除交给后端、跳过等待；拆队列不报错。 */
static void
case_removed_destroy_skip_wait(void)
{
   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE090, queue_mem) == S_OK);
   CHECK(d3d12_device_mark_removed(&dev_mem, "test",
                                   DXGI_ERROR_DEVICE_REMOVED));

   destroy_queue(queue_mem);

   CHECK(d3d12_fake_backend_last_queue_destroy_skip_wait());
   CHECK(set_error_count() == 0);
}

/* 11. 未移除时拆队列，后端回 DXGI_ERROR_WAIT_TIMEOUT：置位，拆队列期间不报；
 * 之后在另一条队列交一批：不提交，报一次。 */
static void
case_removed_destroy_timeout(void)
{
   static void *cmdbufs[1] = { (void *)(uintptr_t)0xE190 };
   struct test_cmdlist list;
   uint64_t mem_b[64];

   begin_removed_case();
   memset(mem_b, 0, sizeof(mem_b));
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE0A0, queue_mem) == S_OK);

   d3d12_fake_backend_set_queue_destroy_hr(DXGI_ERROR_WAIT_TIMEOUT);
   destroy_queue(queue_mem);
   d3d12_fake_backend_set_queue_destroy_hr(S_OK);

   CHECK(!d3d12_fake_backend_last_queue_destroy_skip_wait());
   CHECK(removed_value(&dev_mem.removed) != 0);
   CHECK(removed_where_is("pfnDestroyCommandQueue"));
   CHECK(set_error_count() == 0);

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE0A1, mem_b) == S_OK);
   init_cmdlist(&list, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                D3D12DDI_COMMAND_LIST_TYPE_DIRECT, true, cmdbufs, 1);
   execute_lists(mem_b, &list, 1);

   CHECK(submit_call_count() == 0);
   CHECK(set_error_count() == 1);
   CHECK(last_set_error() == D3DDDIERR_DEVICEREMOVED);

   destroy_queue(mem_b);
}

/* 12. 未移除时拆队列，后端回 DXGI_ERROR_DEVICE_REMOVED：置位。 */
static void
case_removed_destroy_removed_hr(void)
{
   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE0B0, queue_mem) == S_OK);

   d3d12_fake_backend_set_queue_destroy_hr(DXGI_ERROR_DEVICE_REMOVED);
   destroy_queue(queue_mem);
   d3d12_fake_backend_set_queue_destroy_hr(S_OK);

   CHECK(removed_value(&dev_mem.removed) != 0);
   CHECK(removed_where_is("pfnDestroyCommandQueue"));
}

/* 13. 拆队列成功：设备没有置位。 */
static void
case_removed_destroy_success(void)
{
   begin_removed_case();
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                      (void *)(uintptr_t)0xE0C0, queue_mem) == S_OK);

   d3d12_fake_backend_set_queue_destroy_hr(S_OK);
   destroy_queue(queue_mem);

   CHECK(removed_value(&dev_mem.removed) == 0);
}

int
main(void)
{
   /* 放行门与能力开关装测试输入：视频用例要开一台适配器读视频事实，放行门按
    * 本进程名判定会拒绝（名单里没有 d3d12_queue_test.exe）。 */
   static const struct d3d12_policy_input accept_input = {
      "d3d12queuetest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   queue_video_facts_setup();
   baseline = live_counts();
   setup_table();

   case_table_and_size();
   case_create_and_destroy();
   case_video_decode_queue();
   case_video_encode_queue();
   case_video_decode_queue_av1_off();
   case_video_encode_queue_av1_off();
   case_video_process_queue();
   case_video_nodes_absent();
   case_video_group_step_failure();
   case_video_group_destroy();
   case_video_aux_copy_pair();
   case_video_multiple_type_bits();
   case_accepted_boundaries();
   case_realtime_fallback_once();
   case_rejections();
   case_reject_same_field_different_reasons();
   case_null_arguments();
   case_backend_failure();
   case_destroy_not_created();
   case_concurrent();
   case_timestamp_unavailable();
   case_execute_one_list();
   case_execute_same_type_different_flags();
   case_execute_three_lists();
   case_execute_zero_lists();
   case_execute_rejections();
   case_execute_backend_failure();
   case_execute_no_backend();
   case_execute_concurrent();
   case_removed_submit_succeeds();
   case_removed_submit_failure();
   case_removed_submit_oom();
   case_removed_submit_e_fail();
   case_removed_submit_rejected();
   case_removed_device_lost();
   case_removed_already_marked();
   case_removed_two_queues();
   case_removed_concurrent_submit();
   case_removed_destroy_skip_wait();
   case_removed_destroy_timeout();
   case_removed_destroy_removed_hr();
   case_removed_destroy_success();
   case_marker_submit();
   case_pool_point_on_submit();
   case_retire_points_provider();
   case_borrow_releases_list_lock();
   case_pool_reset_stale_list_rejected();
   case_pool_destroy_stale_list_rejected();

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

   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_queue_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
