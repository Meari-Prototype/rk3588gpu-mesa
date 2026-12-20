/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频列表的辅助命令的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经视频区（d3d12_ddi_area_video）装进三张视频命令列表表之后调用，与运行时
 * 走同一条路：解码与编码两张表的 pfnWriteBufferImmediate、pfnBeginQuery、
 * pfnEndQuery、pfnResolveQueryData 与 pfnSetPredication 装 d3d12_video_aux.c 的
 * 五个入口，处理列表表的同样五项装 3D 列表表的同名实现。设备用假后端与假运行时
 * 建出；视频事实经 d3d12_video_facts.h 的注入钩子传入假的 gdi32（节点 0 "Mali-G610
 * CSF"、1 VDPU381、2 VDPU981、3 VEPU580，0xE08 的版本 2 读数与开发板实测同形）。
 * 缓冲与查询堆经设备核心表真实建出：立即写入的地址按堆的地址区间找所在缓冲，查询
 * 堆的后端查询池与个数按建立时收下的值。
 *
 * 用例与视频辅助命令的用例表逐条对应：
 *   1. 解码列表的立即写入（两项 DEFAULT 与 MARKER_OUT）：一次调用记两条（伴随段
 *      一条、立即写入一条，后者带两项的地址、值与模式）；后端先写第一项、再在
 *      第二项之前录全局屏障、再写第二项，次序与入参相同；执行时那段伴随段按
 *      主上下文信号 P、伴随队列等 P、提交、信号 Q、主上下文等 Q 走一遍。
 *   2. 编码列表的立即写入，pModes 为空：两项都按 DEFAULT，不录屏障。
 *   3. 处理列表的立即写入：与直接列表走同一份 3D 实现，后端调用次数与取值相同。
 *   4. 三类列表各两次 EndQuery(TIMESTAMP)（下标 0 与 Count - 1）：解码与编码的
 *      时间戳录进伴随段（后端写时间戳的池与下标、随后复制进堆的内联缓冲的一项与
 *      一道屏障逐项核对），处理列表照 3D 列表直接录。
 *   5. 下标等于 Count、堆类型是遮挡、BeginQuery(TIMESTAMP)、汇集查询数据（目的为空）：
 *      参数不合法，各写一行原因、忽略这一次调用。清除谓词（资源为空）是合法的调用，
 *      不写原因，只清列表上的谓词。五处都不追加记录，列表不进入出错态。
 *   6. 模式取 3 与 0x80000000（按枚举读回为负）、地址不在任何缓冲里、地址越过
 *      缓冲末尾、查询类型取表外的值：各写一行原因并跳过，列表仍可继续录制。
 *   7. 解码列表的 EndQuery(VIDEO_DECODE_STATISTICS)：记下本列表上最近一条
 *      DecodeFrame 的记录并交延后段；执行时按内核判定 1（完成）把该项写成 Status 0、
 *      宏块数 0。
 *   8. 判定 2、3、4 与枚举外的 0、5，以及 Found 0：都写 Status 3 与整帧块数（H.264
 *      1920×1080 取 8160），原因里带判定与内核读数。
 *   9. HEVC 1920×1080 的失败：CTB 64 的整帧块数 510（30 × 17）。
 *   10. 本列表上没有 DecodeFrame 就录统计：该项写全 0、一行原因、不追加记录。
 *   11. 编码列表与处理列表录解码统计：写原因忽略、不追加记录。
 *   12. 那一帧的作业栅栏等不到：Status 3 与整帧块数、一行原因。
 *   12b. 作业结果不可得的两种原因（那一帧没有提交、组里没有那一帧的上下文）：
 *      都写 Status 3 与整帧块数，两种原因各写一行，同一原因再出现不多写。
 *   13. 解码列表把时间戳堆的下标 0～1 汇集到目的缓冲的偏移 0：伴随段里从堆的内联
 *      缓冲一次缓冲拷贝（源偏移 0、16 字节、目的缓冲与偏移 0）与一道屏障，不复制
 *      查询池。
 *   14. 解码列表把统计堆的下标 0～2 汇集到偏移 72：伴随段里一次缓冲拷贝，96 字节，
 *      源是堆的内部缓冲的偏移 0。
 *   15. 目的偏移 4、区间越过堆的 Count、目的区间越过缓冲大小、查询类型取表外的值：
 *      各写一行原因、忽略，列表不进入出错态、不追加记录、不开伴随段。
 *   16. 解码统计之后紧接解析（同一列表）：解析的伴随段是晚一段的段号，它的等待
 *      P>=n 排在统计的等 X>=n-1 之后（以假件的栅栏值核）。
 *   17. 处理列表解析时间戳：直接经 3D 列表的汇集，从堆的内联缓冲录一次缓冲拷贝与
 *      一道屏障。
 *   17b. 同一个时间戳堆在解码列表上结束下标 2、在处理列表上解析下标 2：结束复制进
 *      内联缓冲的偏移 16，解析从同一偏移复制 8 字节。
 *   18. 解码列表的 SetPredication：参数合格时伴随段把应用缓冲的 8 字节拷进命令池
 *      临时缓冲的一格，记录带快照地址与操作，列表上记下这一份快照；再设一次改用
 *      偏移 8 与 NOT_EQUAL_ZERO；清除只清状态、不录命令，之后录的工作命令带
 *      active 为 0 的快照。
 *   19. SetPredication 的偏移不对齐、越过缓冲、操作取枚举外的 2、资源没建出：各写
 *      一行原因、不追记录、原来的谓词不变、列表仍可录制。
 *   20. video_copy_words 的组数（96、233、236、0 字节 → 24、59、59、0 个字）与派发
 *      （233 字节 → 59 组、推常量 6 个双字；0 字节不派发；源不对齐写原因）。
 *   21. 受管期间录的查询与立即写入：已 SetPredication(EQUAL_ZERO) 的解码列表上录两项
 *      立即写入、一次时间戳结束查询、一帧与它的统计结束查询。记录仍然追加，写入、
 *      MARKER_OUT 屏障与时间戳各录进一段伴随段（三个入口各一段），执行时三段都照
 *      常提交；紧随其后的帧仍带这一份快照：值 0 时跳过（统计项由 0xff 写全 0，并
 *      写一行"作业不存在"的原因），值 5 时判为不跳过。
 * 谓词下"跳过就不提交"的执行一侧另在 d3d12_video_dec_test.c 与
 * d3d12_video_enc_exec_test.c 里核。
 *
 * 另核三张表装上的五项分别是哪个实现（处理列表的五项是 3D 列表的同名入口）。
 * 文档：VID-D12V-AUX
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

#include "d3d12_caps.h"
#include "d3d12_cmd_copy.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_query.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_fence.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_query_heap.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_video_aux.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_dec.h"
#include "d3d12_video_dec_rules.h"
#include "d3d12_video_deferred.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_list.h"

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

/* 子串在收集到的日志里出现的次数。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += strlen(sub);
   }
   return n;
}

/* ---- 视频事实的假 gdi32 与适配器 ------------------------------------------- */

/* 一条解码队列要的视频事实经 d3d12_video_facts.h 的测试钩子注入：一台假适配器回
 * 节点元数据与一次 0xE08 读数。节点名与引擎类型取内核 driver/ddi.c 的
 * FriendlyName 与引擎类型（开发板缺省）；0xE08 取开发板实测的读数形状。注册表里
 * 没有视频开关这些值（开发板缺省）。 */
struct aux_node {
   const wchar_t *name;
   unsigned engine;
};

static const struct aux_node aux_nodes[4] = {
   { L"Mali-G610 CSF", DXGK_ENGINE_TYPE_3D },
   { L"VDPU381", DXGK_ENGINE_TYPE_VIDEO_DECODE },
   { L"VDPU981", DXGK_ENGINE_TYPE_VIDEO_DECODE },
   { L"VEPU580", DXGK_ENGINE_TYPE_VIDEO_ENCODE },
};

static NTSTATUS APIENTRY
aux_enum_adapters2(CONST D3DKMT_ENUMADAPTERS2 *e)
{
   D3DKMT_ENUMADAPTERS2 *m = (D3DKMT_ENUMADAPTERS2 *)e;

   if (m->pAdapters == NULL) {
      m->NumAdapters = 1;
      return (NTSTATUS)0xC0000023L;   /* STATUS_BUFFER_TOO_SMALL */
   }
   if (m->NumAdapters < 1)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   m->pAdapters[0].hAdapter = (D3DKMT_HANDLE)1;
   m->pAdapters[0].AdapterLuid.HighPart = 0;
   m->pAdapters[0].AdapterLuid.LowPart = 0x5100;
   m->pAdapters[0].NumOfSources = 1;
   m->pAdapters[0].bPrecisePresentRegionsPreferred = FALSE;
   return 0;
}

static NTSTATUS APIENTRY
aux_query_adapter_info(CONST D3DKMT_QUERYADAPTERINFO *q)
{
   if (q->hAdapter != (D3DKMT_HANDLE)1)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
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
      size_t i;

      if (ordinal >= 4u)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      md->NodeData.EngineType = (DXGK_ENGINE_TYPE)aux_nodes[ordinal].engine;
      for (i = 0; aux_nodes[ordinal].name[i] != 0 &&
                  i + 1 < DXGK_MAX_METADATA_NAME_LENGTH;
           i++)
         md->NodeData.FriendlyName[i] = (WCHAR)aux_nodes[ordinal].name[i];
      md->NodeData.FriendlyName[i] = 0;
      return 0;
   }
   case KMTQAITYPE_QUERYREGISTRY:
      /* 注册表里没有视频开关这些值（开发板缺省）。 */
      return (NTSTATUS)0xC0000034L;   /* STATUS_OBJECT_NAME_NOT_FOUND */
   default:
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   }
}

static NTSTATUS APIENTRY
aux_escape(CONST D3DKMT_ESCAPE *esc)
{
   rkgpu_esc_hdr *hdr;
   rkgpu_video_state *state;

   if (esc->hAdapter != (D3DKMT_HANDLE)1 ||
       esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE || esc->hDevice != 0 ||
       esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;

   hdr = (rkgpu_esc_hdr *)esc->pPrivateDriverData;
   state = (rkgpu_video_state *)((unsigned char *)esc->pPrivateDriverData +
                                 RKGPU_ESC_ARGS_OFFSET);
   state->Size = 104;
   state->Version = 2;
   state->Nodes = 3;
   state->VideoEnable = 1;
   state->Running = 1;
   hdr->args_size = 104;
   hdr->status = 0;
   return 0;
}

static NTSTATUS APIENTRY
aux_close_adapter(CONST D3DKMT_CLOSEADAPTER *c)
{
   (void)c;
   return 0;
}

static struct d3d12_video_facts_kmt aux_kmt;

/* ---- 设备与表 -------------------------------------------------------------- */

static const struct d3d12_policy_input accept_input = {
   "d3d12videoauxtest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
   NULL, NULL, NULL, NULL,
};
static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 decode_list;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 process_list;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 encode_list;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 decode_queue;

static D3D12DDIARG_OPENADAPTER open_args;

/* 0 号命令列表表与三张视频列表表的运行时句柄哨兵。 */
#define TEST_TABLE_HANDLE ((void *)0xA11CE5u)
#define TEST_DECODE_TABLE ((void *)0xA11CE10u)
#define TEST_PROCESS_TABLE ((void *)0xA11CE20u)
#define TEST_ENCODE_TABLE ((void *)0xA11CE40u)

/* 运行时给的队列、池、录制器、列表与查询堆的私有内存。列表的私有内存按视频列表
 * 与 3D 列表两者的较大者给足（一块按 4 KiB），查询堆按对象的私有内存给足。 */
#define LIST_MEM_BYTES 4096u
#define HEAP_MEM_BYTES 512u
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化，按其返回值
 * 给足。 */
#define RES_MEM_BYTES 768u

static _Alignas(16) unsigned char queue_mem[512];
static _Alignas(16) unsigned char pool_mem[1024];
static _Alignas(16) unsigned char recorder_mem[256];
static _Alignas(16) unsigned char list_mem[LIST_MEM_BYTES];
static _Alignas(16) unsigned char list_mem2[LIST_MEM_BYTES];
static _Alignas(16) unsigned char heap_mem[HEAP_MEM_BYTES];
static _Alignas(16) unsigned char heap_mem2[HEAP_MEM_BYTES];
static _Alignas(16) unsigned char res_heap_mem[1024];
static _Alignas(16) unsigned char res_mem_a[RES_MEM_BYTES];
static _Alignas(16) unsigned char res_mem_b[RES_MEM_BYTES];
/* 一块从没建出资源的内存：拒绝用例拿它当"资源没建出"的句柄（magic 为 0）。 */
static _Alignas(16) unsigned char res_mem_never[RES_MEM_BYTES];

/* 资源堆与两个放置缓冲的运行时句柄与清除值（与 d3d12_cmd_copy_test.c 同样的形状：
 * 0x40000740 起按项递增）。 */
static const D3D12DDI_CLEAR_VALUES aux_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static D3D12DDI_HPROTECTEDRESOURCESESSION_0030
session_none(void)
{
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;

   memset(&session, 0, sizeof(session));
   return session;
}

static D3D12DDI_HRTRESOURCE
rt_resource_none(void)
{
   D3D12DDI_HRTRESOURCE hRT;

   memset(&hRT, 0, sizeof(hRT));
   return hRT;
}

/* 空资源句柄：拒绝用例只核原因行，不建资源。 */
static D3D12DDI_HRESOURCE
resource_none(void)
{
   D3D12DDI_HRESOURCE hResource;

   memset(&hResource, 0, sizeof(hResource));
   return hResource;
}

/* 指向一块建出的资源（放在堆里的缓冲）的句柄。 */
static D3D12DDI_HRESOURCE
resource_handle_at(void *res_mem)
{
   D3D12DDI_HRESOURCE hResource;

   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = res_mem;
   return hResource;
}

static void
video_facts_setup(void)
{
   aux_kmt.enum_adapters2 = (void *)aux_enum_adapters2;
   aux_kmt.query_adapter_info = (void *)aux_query_adapter_info;
   aux_kmt.escape = (void *)aux_escape;
   aux_kmt.close_adapter = (void *)aux_close_adapter;
   d3d12_video_facts_set_test_kmt(&aux_kmt);
   /* 空串按"实验开关未设"处理，这台电脑恰好设了它时单测也能隔离。 */
   d3d12_video_facts_set_test_video_caps_env("");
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
   if (FAILED(rt.funcs.pfnFillDDITable(open_args.hAdapter, type, table, bytes, 0,
                                       hrt_table))) {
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
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
   d3d12_ddi_area_queries(&table_list);
   d3d12_ddi_area_queues(&table_list);

   fill_table(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &cl_table, sizeof(cl_table),
              TEST_TABLE_HANDLE);
   fill_table(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE, &decode_list,
              sizeof(decode_list), TEST_DECODE_TABLE);
   fill_table(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS, &process_list,
              sizeof(process_list), TEST_PROCESS_TABLE);
   fill_table(D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE, &encode_list,
              sizeof(encode_list), TEST_ENCODE_TABLE);
   fill_table(D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE, &decode_queue,
              sizeof(decode_queue), TEST_TABLE_HANDLE);
}

/* ---- 缓冲与查询堆 ---------------------------------------------------------- */

/* 一个只放缓冲的堆（两个放置缓冲在同一个堆的 64 KiB 对齐偏移上）。 */
static HRESULT
create_buffer_heap(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(res_heap_mem, 0, sizeof(res_heap_mem));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 131072;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = res_heap_mem;
   memset(&hResource, 0, sizeof(hResource));
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                              rt_resource_none(), NULL, NULL,
                                              session_none(), hResource);
}

/* 在已有堆的偏移上放一个 64 KiB 的缓冲（B 从 0x10000 起，两个缓冲同址不同偏移）。 */
static HRESULT
create_placed_buffer(void *res_mem, UINT64 offset)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(res_mem, 0, RES_MEM_BYTES);
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = 65536;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = res_heap_mem;
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), NULL, hHeap, rt_resource_none(), &desc, &aux_clear_values,
      session_none(), hResource);
}

static void
destroy_resource(void *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = res_heap_mem;
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 拆缓冲用的堆：放置缓冲不单独拥有，随堆一并拆掉（与 d3d12_cmd_copy_test.c 的
 * destroy_buffer 同一做法，交一个缓冲的句柄）。 */
static void
destroy_buffer_heap(void)
{
   destroy_resource(res_mem_a);
}

static uint64_t
resource_address(void *res_mem)
{
   return d3d12_resource_address((const struct d3d12_resource *)res_mem);
}

static void *
resource_buffer(void *res_mem)
{
   return d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem,
                                        NULL);
}

/* 建一个查询堆：时间戳按 Count=4（下标 0 与 Count - 1 是单测的取值），遮挡堆按
 * Count=4（只用来核"堆类型不收时间戳"）。 */
static HRESULT
create_query_heap(void *mem, D3D12DDI_QUERY_HEAP_TYPE type, unsigned count)
{
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 args;
   D3D12DDI_HQUERYHEAP hHeap;
   HRESULT hr;

   memset(mem, 0, HEAP_MEM_BYTES);
   memset(&args, 0, sizeof(args));
   args.Type = type;
   args.Count = count;
   args.NodeMask = 0;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   /* 遮挡与视频解码统计两类堆建立时驱动把内部缓冲清零，只在建堆期间打开可写映射
    * （不开时映射交回只读哨兵）；建出的内存对象在释放之前一直按可写映射处理。本文件
    * 其余用例按缺省的导入取值核对，因此建完即关。 */
   d3d12_fake_backend_set_writable_mapping(1);
   hr = core_table.pfnCreateQueryHeap(make_device(), &args, hHeap);
   d3d12_fake_backend_set_writable_mapping(0);
   return hr;
}

static void
destroy_query_heap(void *mem)
{
   D3D12DDI_HQUERYHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyQueryHeap(make_device(), hHeap);
}

static D3D12DDI_HQUERYHEAP
heap_handle_at(void *mem)
{
   D3D12DDI_HQUERYHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   return hHeap;
}

/* 查询堆的后端查询池（写时间戳与复制结果时按它传回后端表）。 */
static void *
pool_of(void *mem)
{
   return d3d12_query_heap_backend_pool(
      (const struct d3d12_query_heap *)mem);
}

/* ---- 队列、池、录制器与列表 ------------------------------------------------- */

static HRESULT
create_queue(D3D12DDI_COMMAND_QUEUE_FLAGS flags, void *mem)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;

   memset(&args, 0, sizeof(args));
   args.QueueFlags = flags;
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = mem;
   return core_table.pfnCreateCommandQueue(make_device(), &args, hQueue,
                                           hRTQueue);
}

static void
destroy_queue(void *mem)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   core_table.pfnDestroyCommandQueue(make_device(), hQueue);
}

static HRESULT
create_pool_at(void *mem)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&args, 0, sizeof(args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   return core_table.pfnCreateCommandPool(make_device(), &args, hPool);
}

static void
destroy_pool(void *mem)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   core_table.pfnDestroyCommandPool(make_device(), hPool);
}

static HRESULT
create_recorder_at(void *mem, D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(&args, 0, sizeof(args));
   args.QueueFlags = flags;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   return core_table.pfnCreateCommandRecorder(make_device(), &args, hRecorder);
}

static void
destroy_recorder(void *mem)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
}

static void
set_recorder_target(void *recorder, void *pool)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder;
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool;
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(), hRecorder,
                                                       hPool);
}

static HRESULT
create_list_at(void *mem, D3D12DDI_COMMAND_QUEUE_FLAGS flags, UINT64 id)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = flags;
   args.ID = id;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = mem;
   return core_table.pfnCreateCommandList(make_device(), &args, hList, hRTList);
}

static void
destroy_list(void *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   core_table.pfnDestroyCommandList(make_device(), hList);
}

static D3D12DDI_HCOMMANDLIST
list_handle_at(void *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   return hList;
}

/* 一张列表从建到录制态：池、录制器（列表的队列类型）、列表，并复位一次。 */
static void
begin_list(void *mem, D3D12DDI_COMMAND_QUEUE_FLAGS flags, UINT64 id,
           D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *table_3d,
           D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 *table_decode,
           D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 *table_encode)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(mem, 0, LIST_MEM_BYTES);
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, flags) == S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_list_at(mem, flags, id) == S_OK);

   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   if (table_decode != NULL)
      table_decode->pfnResetCommandList(list_handle_at(mem), &reset_args);
   else if (table_encode != NULL)
      table_encode->pfnResetCommandList(list_handle_at(mem), &reset_args);
   else
      table_3d->pfnResetCommandList(list_handle_at(mem), &reset_args);
}

static void
close_video_list(void *mem, PFND3D12DDI_CLOSECOMMANDLIST close_entry)
{
   close_entry(list_handle_at(mem));
}

static void
end_list(void)
{
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

static void
end_list2(void)
{
   destroy_list(list_mem2);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

static struct d3d12_video_list *
video_list_of(void *mem)
{
   return (struct d3d12_video_list *)mem;
}

/* 按解码队列表执行一批列表。 */
static void
execute_decode_batch(const D3D12DDI_HCOMMANDLIST *lists, UINT count)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   decode_queue.pfnExecuteCommandLists(hQueue, count, lists);
}

/* ---- 逐项核对 -------------------------------------------------------------- */

/* 从第 from 条起找下一条名为 name 的后端命令，回下标；没有时回 -1。伴随段在录制
 * 时会取用命令缓冲（"cmd:cmdbuf_acquire"）、换段时结束上一条（"cmd:cmdbuf_end"），
 * 这些项与写入混在同一份调用记录里，因此按名字找，不按下标数。 */
static int
find_cmd(int from, const char *name)
{
   int count = d3d12_fake_backend_cmd_call_count();
   int i;

   for (i = from; i < count; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         return i;
   }
   return -1;
}

/* [from, count) 里名为 name 的后端命令条数。 */
static int
count_cmd(int from, const char *name)
{
   int count = d3d12_fake_backend_cmd_call_count();
   int found = 0;
   int i;

   for (i = from; i < count; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         found++;
   }
   return found;
}

/* 第 i 条后端命令是"cmd:update_buffer"，缓冲、偏移、大小与值逐项相同。不过时把
 * 实际取值写出来。 */
static void
check_update_at(int i, void *buffer, uint64_t offset, uint32_t value)
{
   const struct d3d12_fake_backend_cmd_call *rec =
      d3d12_fake_backend_cmd_call(i);
   uint32_t actual = rec != NULL && rec->data != NULL
                        ? *(const uint32_t *)rec->data
                        : 0u;

   if (rec == NULL || strcmp(rec->name, "cmd:update_buffer") != 0 ||
       rec->dst_buffer != buffer || rec->offset != offset || rec->size != 4 ||
       rec->data == NULL || actual != value) {
      fprintf(stderr,
              "FAIL %d: cmd %d is update_buffer %p+%llu size=%llu value=0x%08x, "
              "want %p+%llu size=4 value=0x%08x\n",
              __LINE__, i, rec != NULL ? rec->dst_buffer : NULL,
              rec != NULL ? (unsigned long long)rec->offset : 0ull,
              rec != NULL ? (unsigned long long)rec->size : 0ull,
              actual, buffer, (unsigned long long)offset, value);
      fails++;
   }
}

/* 第 i 条后端命令是 MARKER_OUT 的全局屏障（与 3D 列表的同名入口同一组常量）。 */
static void
check_marker_barrier_at(int i)
{
   const struct d3d12_fake_backend_cmd_call *rec =
      d3d12_fake_backend_cmd_call(i);

   if (rec == NULL || strcmp(rec->name, "cmd:barrier") != 0 ||
       rec->src_stages != D3D12_CMD_STAGE_ALL_COMMANDS ||
       rec->src_access != D3D12_CMD_ACCESS_MEMORY_WRITE ||
       rec->dst_stages !=
          (D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST)) {
      fprintf(stderr, "FAIL %d: cmd %d is \"%s\" stages=%llu/%llu -> %llu/%llu, "
              "want the MARKER_OUT barrier\n", __LINE__, i,
              rec != NULL ? rec->name : "(null)",
              rec != NULL ? (unsigned long long)rec->src_stages : 0ull,
              rec != NULL ? (unsigned long long)rec->src_access : 0ull,
              rec != NULL ? (unsigned long long)rec->dst_stages : 0ull,
              rec != NULL ? (unsigned long long)rec->dst_access : 0ull);
      fails++;
   }
}

/* 第 i 条后端命令是"cmd:write_timestamp"，查询池与下标逐项相同。 */
static void
check_timestamp_at(int i, void *pool, uint32_t index)
{
   const struct d3d12_fake_backend_cmd_call *rec =
      d3d12_fake_backend_cmd_call(i);

   if (rec == NULL || strcmp(rec->name, "cmd:write_timestamp") != 0 ||
       rec->query_pool != pool || rec->index != index) {
      fprintf(stderr, "FAIL %d: cmd %d is \"%s\" pool=%p index=%u, want "
              "cmd:write_timestamp pool=%p index=%u\n", __LINE__, i,
              rec != NULL ? rec->name : "(null)",
              rec != NULL ? rec->query_pool : NULL,
              rec != NULL ? rec->index : 0u, pool, index);
      fails++;
   }
}

/* 第 i 条后端命令起是时间戳结束的后两步：这一个下标复制进堆的内联缓冲（池、下标、
 * 1 项、步长 8，目的偏移 index × 8），随后一道传输写到传输读写的屏障。 */
static void
check_timestamp_copy_at(int i, void *pool, void *inline_buffer, uint32_t index)
{
   const struct d3d12_fake_backend_cmd_call *copy =
      d3d12_fake_backend_cmd_call(i);
   const struct d3d12_fake_backend_cmd_call *barrier =
      d3d12_fake_backend_cmd_call(i + 1);

   if (copy == NULL || strcmp(copy->name, "cmd:copy_query_results") != 0 ||
       copy->query_pool != pool || copy->first != index || copy->count != 1u ||
       copy->dst_buffer != inline_buffer ||
       copy->offset != (uint64_t)index * 8u || copy->stride != 8u) {
      fprintf(stderr, "FAIL %d: cmd %d is \"%s\" pool=%p first=%u count=%u "
              "buffer=%p offset=%llu, want cmd:copy_query_results pool=%p "
              "first=%u count=1 buffer=%p offset=%llu stride=8\n", __LINE__, i,
              copy != NULL ? copy->name : "(null)",
              copy != NULL ? copy->query_pool : NULL,
              copy != NULL ? copy->first : 0u, copy != NULL ? copy->count : 0u,
              copy != NULL ? copy->dst_buffer : NULL,
              copy != NULL ? (unsigned long long)copy->offset : 0ull, pool,
              index, inline_buffer, (unsigned long long)index * 8u);
      fails++;
   }
   if (barrier == NULL || strcmp(barrier->name, "cmd:barrier") != 0 ||
       barrier->src_stages != D3D12_CMD_STAGE_ALL_TRANSFER ||
       barrier->src_access != D3D12_CMD_ACCESS_TRANSFER_WRITE ||
       barrier->dst_stages != D3D12_CMD_STAGE_ALL_TRANSFER ||
       barrier->dst_access !=
          (D3D12_CMD_ACCESS_TRANSFER_READ | D3D12_CMD_ACCESS_TRANSFER_WRITE)) {
      fprintf(stderr, "FAIL %d: cmd %d is \"%s\", want the transfer barrier "
              "after the timestamp copy\n", __LINE__, i + 1,
              barrier != NULL ? barrier->name : "(null)");
      fails++;
   }
}

/* 第 i 条后端命令起是时间戳解析的两步：从堆的内联缓冲复制 [start × 8,
 * (start + count) × 8) 到目的缓冲的 dst_offset，随后一道传输读到传输写的屏障。 */
static void
check_timestamp_resolve_at(int i, void *inline_buffer, void *dst,
                           uint64_t dst_offset, uint32_t start, uint32_t count)
{
   const struct d3d12_fake_backend_cmd_call *copy =
      d3d12_fake_backend_cmd_call(i);
   const struct d3d12_fake_backend_cmd_call *barrier =
      d3d12_fake_backend_cmd_call(i + 1);

   if (copy == NULL || strcmp(copy->name, "cmd:copy_buffer") != 0 ||
       copy->src_buffer != inline_buffer ||
       copy->src_offset != (uint64_t)start * 8u ||
       copy->size != (uint64_t)count * 8u || copy->dst_buffer != dst ||
       copy->dst_offset != dst_offset) {
      fprintf(stderr, "FAIL %d: cmd %d is \"%s\" src=%p+%llu size=%llu "
              "dst=%p+%llu, want cmd:copy_buffer src=%p+%llu size=%llu "
              "dst=%p+%llu\n", __LINE__, i,
              copy != NULL ? copy->name : "(null)",
              copy != NULL ? copy->src_buffer : NULL,
              copy != NULL ? (unsigned long long)copy->src_offset : 0ull,
              copy != NULL ? (unsigned long long)copy->size : 0ull,
              copy != NULL ? copy->dst_buffer : NULL,
              copy != NULL ? (unsigned long long)copy->dst_offset : 0ull,
              inline_buffer, (unsigned long long)start * 8u,
              (unsigned long long)count * 8u, dst,
              (unsigned long long)dst_offset);
      fails++;
   }
   if (barrier == NULL || strcmp(barrier->name, "cmd:barrier") != 0 ||
       barrier->src_stages != D3D12_CMD_STAGE_ALL_TRANSFER ||
       barrier->src_access != D3D12_CMD_ACCESS_TRANSFER_READ ||
       barrier->dst_stages != D3D12_CMD_STAGE_ALL_TRANSFER ||
       barrier->dst_access != D3D12_CMD_ACCESS_TRANSFER_WRITE) {
      fprintf(stderr, "FAIL %d: cmd %d is \"%s\", want the transfer barrier "
              "after the timestamp resolve\n", __LINE__, i + 1,
              barrier != NULL ? barrier->name : "(null)");
      fails++;
   }
}

/* 查询堆的内联缓冲（时间戳的结束复制进它、解析从它复制）。 */
static void *
inline_of(void *mem)
{
   return d3d12_query_heap_inline_buffer((const struct d3d12_query_heap *)mem);
}
/* 一张视频列表的一条记录：种类与载荷的项数。 */
static const struct d3d12_video_cmd_record *
record_at(const struct d3d12_video_list *list, unsigned index)
{
   const struct d3d12_video_cmd_record *record =
      d3d12_video_list_first_record(list);
   unsigned i;

   for (i = 0; record != NULL && i < index; ++i)
      record = record->next;
   return record;
}

/* 一批只含一段伴随段：主上下文信号 P、伴随队列等 P、提交一条命令缓冲、信号 Q、
 * 主上下文等 Q。P 与 Q 都是这一段在队列上的段号。 */
static void
check_one_segment(uint64_t segment)
{
   static const char *const ops[5] = {
      "MAIN signal P=%llu", "COMPANION wait P>=%llu", "COMPANION submit 1",
      "COMPANION signal Q=%llu", "MAIN wait Q>=%llu",
   };
   char want[64];
   unsigned i;

   CHECK(d3d12_fake_backend_video_op_count() == 5);
   for (i = 0; i < 5; i++) {
      const char *op = d3d12_fake_backend_video_op((int)i);

      snprintf(want, sizeof(want), ops[i], (unsigned long long)segment);
      if (op == NULL || strcmp(op, want) != 0) {
         fprintf(stderr, "FAIL %d: video op #%u is \"%s\", want \"%s\"\n",
                 __LINE__, i, op != NULL ? op : "(null)", want);
         fails++;
      }
   }
}

/* 视频子表的操作串里名为 text 的条数。延后段的工作线程与提交它的主线程并发写这些
 * 记录，取之前先等目标操作出现（与 d3d12_video_dec_test.c 的 exec_wait_x 同一做法）。 */
static int
video_op_count(const char *text)
{
   int count = d3d12_fake_backend_video_op_count();
   int found = 0;
   int i;

   for (i = 0; i < count; i++) {
      const char *op = d3d12_fake_backend_video_op(i);

      if (op != NULL && strcmp(op, text) == 0)
         found++;
   }
   return found;
}

/* 一段伴随段的四项带段号的操作按名字逐条核对：一批里有延后段时操作串比一段长，不能
 * 按总数判（check_one_segment 只用于整批只有一段的用例）。"COMPANION submit 1" 不带
 * 段号，一批里每个伴随段各出现一次，由调用方按段数另核。 */
static void
check_segment_ops(uint64_t segment)
{
   static const char *const ops[4] = {
      "MAIN signal P=%llu", "COMPANION wait P>=%llu",
      "COMPANION signal Q=%llu", "MAIN wait Q>=%llu",
   };
   char want[64];
   unsigned i;

   for (i = 0; i < 4; i++) {
      snprintf(want, sizeof(want), ops[i], (unsigned long long)segment);
      if (video_op_count(want) != 1) {
         fprintf(stderr, "FAIL %d: video op \"%s\" appears %d time(s), want 1\n",
                 __LINE__, want, video_op_count(want));
         fails++;
      }
   }
}

/* 等第 segment 段延后段的完成（工作线程 CPU 信号 X），上限 timeout_ms。 */
static int
exec_wait_x(uint32_t segment, int timeout_ms)
{
   char text[32];
   DWORD start = GetTickCount();

   snprintf(text, sizeof text, "cpu signal X=%u", segment);
   for (;;) {
      /* 先取假后端的变化计数再查，再等计数变化：信号一到即醒，不按毫秒轮询。 */
      unsigned seen = d3d12_fake_backend_video_changes();
      int waited;

      if (video_op_count(text) > 0)
         return 1;
      waited = (int)(GetTickCount() - start);
      if (waited >= timeout_ms)
         return 0;
      d3d12_fake_backend_video_wait_change(seen, (unsigned)(timeout_ms - waited));
   }
}

/* ---- 解码统计的夹具 -------------------------------------------------------- */

/* 假解码器堆：统计段读整帧的块数只用它的编码格式与样本宽高（真路径上是那一帧
 * 记录里的堆）。 */
static struct d3d12_video_decoder_heap fake_heap;

static void
fake_heap_init(uint32_t codec, uint32_t width, uint32_t height)
{
   memset(&fake_heap, 0, sizeof(fake_heap));
   fake_heap.magic = D3D12_VIDEO_DECODER_HEAP_MAGIC;
   fake_heap.codec = codec;
   fake_heap.width = width;
   fake_heap.height = height;
}

/* 假解码帧的结果与执行器：真路径上工作线程的任务 d3d12_video_dec_run 把结果写进
 * 记录；这里在调用线程上写同一份，统计段在同一个工作线程上按记录次序排它之后。 */
static struct d3d12_video_dec_result fake_frame_result;
static int fake_decode_calls;

static HRESULT
fake_decode_exec(struct d3d12_video_exec *ex, const void *payload)
{
   struct d3d12_video_dec_cmd *cmd = (struct d3d12_video_dec_cmd *)payload;

   (void)ex;
   fake_decode_calls++;
   if (cmd == NULL)
      return E_INVALIDARG;
   cmd->result = fake_frame_result;
   return S_OK;
}

/* 在列表上追加一条 DECODE_FRAME 记录并返回它的载荷。堆固定用上面的假堆。 */
static struct d3d12_video_dec_cmd *
append_decode_frame(struct d3d12_video_list *list, uint32_t frame)
{
   struct d3d12_video_dec_cmd *cmd =
      (struct d3d12_video_dec_cmd *)d3d12_video_list_append(
         list, D3D12_VIDEO_CMD_DECODE_FRAME, sizeof(*cmd));

   if (cmd == NULL)
      return NULL;
   memset(cmd, 0, sizeof(*cmd));
   cmd->heap = &fake_heap;
   cmd->frame = frame;
   return cmd;
}

/* 统计堆第 index 项的四个 64 位字段。 */
static void
check_stats_item(void *mem, uint32_t index, uint64_t status, uint64_t mb,
                 uint64_t frame_rate, uint64_t bit_rate)
{
   const struct d3d12_query_heap *heap =
      (const struct d3d12_query_heap *)mem;
   D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022 item;
   void *cpu = d3d12_query_heap_video_decode_stats_cpu(heap);

   memset(&item, 0, sizeof(item));
   if (cpu != NULL)
      memcpy(&item, (const uint8_t *)cpu + (size_t)index * 32u, sizeof(item));
   if (cpu == NULL || item.Status != status ||
       item.NumMacroblocksAffected != mb ||
       item.FrameRate.Numerator != (uint32_t)frame_rate ||
       item.FrameRate.Denominator != 0u ||
       item.BitRate != (uint32_t)bit_rate) {
      fprintf(stderr, "FAIL %d: statistics item %u is status=%llu mb=%llu "
              "rate=%u/%u bitrate=%u (cpu %p), want status=%llu mb=%llu rate=%llu "
              "bitrate=%llu\n",
              __LINE__, index, (unsigned long long)item.Status,
              (unsigned long long)item.NumMacroblocksAffected,
              item.FrameRate.Numerator, item.FrameRate.Denominator,
              item.BitRate, cpu, (unsigned long long)status,
              (unsigned long long)mb, (unsigned long long)frame_rate,
              (unsigned long long)bit_rate);
      fails++;
   }
}

/* 装一个统计堆并换掉执行器表的 DECODE_FRAME 一行；退出时恢复。 */
static HRESULT (*saved_decode_exec)(struct d3d12_video_exec *ex,
                                    const void *payload);

static void
stats_install(void)
{
   saved_decode_exec =
      d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute;
   d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute = fake_decode_exec;
   fake_decode_calls = 0;
   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
}

static void
stats_uninstall(void)
{
   d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute = saved_decode_exec;
   d3d12_video_aux_set_test_dec_result(NULL, 0u);
}

/* 只做谓词判定的假解码帧执行器：延后段的任务调 d3d12_video_dec_run 的第 2b 步同一个
 * 入口（d3d12_video_aux_predicate_skip），被跳过时写 skipped=1 与 Status NONE，不跳过
 * 时只计数。公共层的其余步骤不在本用例里；两路的完整执行见 d3d12_video_dec_test.c。 */
struct fake_gate_job {
   struct d3d12_video_dec_cmd cmd;
   struct d3d12_video_dec_cmd *record;
   struct d3d12_device *dev;
};

static int fake_gate_ran;
static int fake_gate_submitted;

static HRESULT
fake_gate_run(struct d3d12_video_worker *w, void *payload)
{
   struct fake_gate_job *job = payload;
   struct d3d12_video_dec_result result;

   fake_gate_ran++;
   memset(&result, 0, sizeof(result));
   if (job == NULL)
      return S_OK;
   if (d3d12_video_aux_predicate_skip(w, job->dev, &job->cmd.predicate,
                                      "decode frame")) {
      result.skipped = 1u;
      result.status = D3D12_VIDEO_DEC_STATUS_NONE;
   } else {
      fake_gate_submitted++;
   }
   if (job->record != NULL)
      job->record->result = result;
   return S_OK;
}

static HRESULT
fake_gate_exec(struct d3d12_video_exec *ex, const void *payload)
{
   const struct d3d12_video_dec_cmd *record = payload;
   struct fake_gate_job job;
   struct d3d12_video_job desc;

   if (ex == NULL || record == NULL)
      return E_INVALIDARG;
   memset(&job, 0, sizeof(job));
   job.cmd = *record;
   job.cmd.queue = ex->queue;
   job.record = (struct d3d12_video_dec_cmd *)record;
   job.dev = ex->dev;
   memset(&desc, 0, sizeof(desc));
   desc.name = "fake decode gate";
   desc.run = fake_gate_run;
   desc.payload = &job;
   desc.payload_bytes = sizeof(job);
   return d3d12_video_exec_defer(ex, &desc);
}

static HRESULT (*saved_gate_exec)(struct d3d12_video_exec *ex,
                                  const void *payload);

static void
gate_install(void)
{
   saved_gate_exec =
      d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute;
   d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute = fake_gate_exec;
   fake_gate_ran = 0;
   fake_gate_submitted = 0;
}

static void
gate_uninstall(void)
{
   d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute = saved_gate_exec;
}

/* 全部清空：假后端、假运行时、日志与私有内存。 */
static void
clear_state(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(queue_mem, 0, sizeof(queue_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(list_mem2, 0, sizeof(list_mem2));
   d3d12_device_clear_removed_for_test(&dev_mem);
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 1：解码列表的立即写入（DEFAULT 与 MARKER_OUT）。 */
static void
case_decode_write_buffer_immediate(void)
{
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 params[2];
   D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[2];
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_aux_wbi_cmd *wbi;
   const struct d3d12_video_cmd_companion *segment;
   D3D12DDI_HCOMMANDLIST list;
   uint64_t addr_a, addr_b;
   void *buf_a;
   uint64_t value_a = 0x12345678u;
   uint64_t value_b = 0xa5a5a5a5u;
   int n, first, barrier, second;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   CHECK(create_placed_buffer(res_mem_b, 0x10000) == S_OK);
   buf_a = resource_buffer(res_mem_a);
   addr_a = resource_address(res_mem_a);
   addr_b = resource_address(res_mem_b);
   CHECK(buf_a != NULL && addr_a != 0 && addr_b == addr_a + 0x10000);

   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1,
              NULL, &decode_list, NULL);

   memset(params, 0, sizeof(params));
   memset(modes, 0, sizeof(modes));
   params[0].Dst = addr_a + 0x100u;
   params[0].Value = (UINT)value_a;
   modes[0] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
   params[1].Dst = addr_b + 0x200u;
   params[1].Value = (UINT)value_b;
   modes[1] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;

   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 2, params,
                                      modes);

   /* 一项 DEFAULT 先写，第二项 MARKER_OUT 先录全局屏障再写。伴随段在录制时另取
    * 用一条命令缓冲（"cmd:cmdbuf_acquire"），它不计在这几条里。 */
   CHECK(count_cmd(n, "cmd:update_buffer") == 2);
   CHECK(count_cmd(n, "cmd:barrier") == 1);
   first = find_cmd(n, "cmd:update_buffer");
   check_update_at(first, buf_a, 0x100u, (uint32_t)value_a);
   barrier = find_cmd(first + 1, "cmd:barrier");
   check_marker_barrier_at(barrier);
   second = find_cmd(barrier + 1, "cmd:update_buffer");
   check_update_at(second, buf_a, 0x10000u + 0x200u, (uint32_t)value_b);

   /* 两条记录：伴随段一条、立即写入一条（载荷是两项）。 */
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 2);
   record = record_at(video_list_of(list_mem), 0);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   if (record != NULL) {
      segment = d3d12_video_cmd_payload(record);
      CHECK(segment->count == 1);
      CHECK(segment->cmdbufs[0] ==
            d3d12_fake_backend_cmd_call(n)->cmdbuf);
   }
   record = record_at(video_list_of(list_mem), 1);
   CHECK(record != NULL &&
         record->kind == D3D12_VIDEO_CMD_WRITE_BUFFER_IMMEDIATE);
   if (record != NULL) {
      wbi = d3d12_video_cmd_payload(record);
      CHECK(wbi->count == 2);
      CHECK(wbi->items[0].dst == addr_a + 0x100u);
      CHECK(wbi->items[0].value == (uint32_t)value_a);
      CHECK(wbi->items[0].mode ==
            (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT);
      CHECK(wbi->items[1].dst == addr_b + 0x200u);
      CHECK(wbi->items[1].value == (uint32_t)value_b);
      CHECK(wbi->items[1].mode ==
            (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT);
   }

   close_video_list(list_mem, decode_list.pfnCloseCommandList);

   list = list_handle_at(list_mem);
   execute_decode_batch(&list, 1);
   check_one_segment(1);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(!d3d12_device_is_removed(&dev_mem));

   end_list();
   destroy_queue(queue_mem);
   destroy_buffer_heap();
}

/* 2：编码列表的立即写入，pModes 为空按 DEFAULT。 */
static void
case_encode_write_buffer_immediate(void)
{
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 params[2];
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_aux_wbi_cmd *wbi;
   uint64_t addr_a;
   void *buf_a;
   int n, first, second;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   CHECK(create_placed_buffer(res_mem_b, 0x10000) == S_OK);
   buf_a = resource_buffer(res_mem_a);
   addr_a = resource_address(res_mem_a);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1,
              NULL, NULL, &encode_list);

   memset(params, 0, sizeof(params));
   params[0].Dst = addr_a + 0x40u;
   params[0].Value = 0x11112222u;
   params[1].Dst = addr_a + 0x1040u;
   params[1].Value = 0x33334444u;

   n = d3d12_fake_backend_cmd_call_count();
   encode_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 2, params, NULL);

   /* 两项都按 DEFAULT：没有屏障，只有两次写（另有伴随段取用的一条命令缓冲）。 */
   CHECK(count_cmd(n, "cmd:update_buffer") == 2);
   CHECK(count_cmd(n, "cmd:barrier") == 0);
   first = find_cmd(n, "cmd:update_buffer");
   check_update_at(first, buf_a, 0x40u, 0x11112222u);
   second = find_cmd(first + 1, "cmd:update_buffer");
   check_update_at(second, buf_a, 0x1040u, 0x33334444u);

   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 2);
   record = record_at(video_list_of(list_mem), 1);
   CHECK(record != NULL &&
         record->kind == D3D12_VIDEO_CMD_WRITE_BUFFER_IMMEDIATE);
   if (record != NULL) {
      wbi = d3d12_video_cmd_payload(record);
      CHECK(wbi->count == 2);
      CHECK(wbi->items[0].mode ==
            (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT);
      CHECK(wbi->items[1].mode ==
            (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT);
   }

   close_video_list(list_mem, encode_list.pfnCloseCommandList);
   end_list();
   destroy_buffer_heap();
}

/* 3：处理列表的立即写入走 3D 列表的实现，调用次数与取值与直接列表相同。 */
static void
case_process_write_buffer_immediate(void)
{
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 params[2];
   D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[2];
   uint64_t addr_a;
   void *buf_a;
   int n3d, nproc, first, second;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   CHECK(create_placed_buffer(res_mem_b, 0x10000) == S_OK);
   buf_a = resource_buffer(res_mem_a);
   addr_a = resource_address(res_mem_a);

   memset(params, 0, sizeof(params));
   memset(modes, 0, sizeof(modes));
   params[0].Dst = addr_a + 0x80u;
   params[0].Value = 0x01020304u;
   modes[0] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN;
   params[1].Dst = addr_a + 0x10080u;
   params[1].Value = 0x05060708u;
   modes[1] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;

   /* 直接列表：3D 列表表的同名入口。MARKER_IN 与 DEFAULT 都不录屏障。 */
   begin_list(list_mem2, D3D12DDI_COMMAND_QUEUE_FLAG_3D, 1, &cl_table, NULL, NULL);
   n3d = d3d12_fake_backend_cmd_call_count();
   cl_table.pfnWriteBufferImmediate(list_handle_at(list_mem2), 2, params, modes);
   CHECK(count_cmd(n3d, "cmd:update_buffer") == 2);
   CHECK(count_cmd(n3d, "cmd:barrier") == 0);
   first = find_cmd(n3d, "cmd:update_buffer");
   check_update_at(first, buf_a, 0x80u, 0x01020304u);
   second = find_cmd(first + 1, "cmd:update_buffer");
   check_update_at(second, buf_a, 0x10000u + 0x80u, 0x05060708u);
   cl_table.pfnCloseCommandList(list_handle_at(list_mem2));
   end_list2();

   /* 处理列表：同一个 3D 对象、同一个实现，调用次数与值逐项相同。 */
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, 2,
              &cl_table, NULL, NULL);
   CHECK(d3d12_cmd_list_is_created((struct d3d12_cmd_list *)list_mem));
   nproc = d3d12_fake_backend_cmd_call_count();
   process_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 2, params,
                                       modes);
   CHECK(count_cmd(nproc, "cmd:update_buffer") == 2);
   CHECK(count_cmd(nproc, "cmd:barrier") == 0);
   first = find_cmd(nproc, "cmd:update_buffer");
   check_update_at(first, buf_a, 0x80u, 0x01020304u);
   second = find_cmd(first + 1, "cmd:update_buffer");
   check_update_at(second, buf_a, 0x10000u + 0x80u, 0x05060708u);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   process_list.pfnCloseCommandList(list_handle_at(list_mem));
   end_list();
   destroy_buffer_heap();
}

/* 4：三类列表各两次 EndQuery(TIMESTAMP)（下标 0 与 Count - 1）。 */
static void
case_end_query_timestamp(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_aux_query_cmd *query;
   void *pool;
   unsigned i;
   int n, first, second;

   clear_state();
   CHECK(create_query_heap(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) ==
         S_OK);
   pool = d3d12_query_heap_backend_pool(
      (const struct d3d12_query_heap *)heap_mem);
   CHECK(pool != NULL);

   /* 解码列表：两次各开一段伴随段，时间戳录进那一段。 */
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u);
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 3u);
   CHECK(count_cmd(n, "cmd:write_timestamp") == 2);
   first = find_cmd(n, "cmd:write_timestamp");
   check_timestamp_at(first, pool, 0u);
   check_timestamp_copy_at(first + 1, pool, inline_of(heap_mem), 0u);
   second = find_cmd(first + 1, "cmd:write_timestamp");
   check_timestamp_at(second, pool, 3u);
   check_timestamp_copy_at(second + 1, pool, inline_of(heap_mem), 3u);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 4);
   record = record_at(video_list_of(list_mem), 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_END_QUERY);
   if (record != NULL) {
      query = d3d12_video_cmd_payload(record);
      CHECK(query->heap == heap_mem && query->pool == pool);
      CHECK(query->index == 0u);
      CHECK(query->query_type == (uint32_t)D3D12DDI_QUERY_TYPE_TIMESTAMP);
   }
   record = record_at(video_list_of(list_mem), 3);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_END_QUERY);
   if (record != NULL) {
      query = d3d12_video_cmd_payload(record);
      CHECK(query->index == 3u);
   }
   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();

   /* 编码列表：同一份实现。 */
   /* 假后端的命令调用记录只有 32 项：每类列表之前清一次记录。 */
   d3d12_fake_backend_reset();
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 2, NULL,
              NULL, &encode_list);
   n = d3d12_fake_backend_cmd_call_count();
   encode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u);
   encode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 3u);
   CHECK(count_cmd(n, "cmd:write_timestamp") == 2);
   first = find_cmd(n, "cmd:write_timestamp");
   check_timestamp_at(first, pool, 0u);
   check_timestamp_copy_at(first + 1, pool, inline_of(heap_mem), 0u);
   second = find_cmd(first + 1, "cmd:write_timestamp");
   check_timestamp_at(second, pool, 3u);
   check_timestamp_copy_at(second + 1, pool, inline_of(heap_mem), 3u);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 4);
   encode_list.pfnCloseCommandList(list_handle_at(list_mem));
   end_list();

   /* 处理列表：照 3D 列表直接录进它自己的命令缓冲。 */
   /* 假后端的命令调用记录只有 32 项：每类列表之前清一次记录。 */
   d3d12_fake_backend_reset();
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, 3,
              &cl_table, NULL, NULL);
   n = d3d12_fake_backend_cmd_call_count();
   for (i = 0; i < 2; i++) {
      process_list.pfnEndQuery(list_handle_at(list_mem),
                               heap_handle_at(heap_mem),
                               D3D12DDI_QUERY_TYPE_TIMESTAMP,
                               i == 0 ? 0u : 3u);
   }
   CHECK(count_cmd(n, "cmd:write_timestamp") == 2);
   first = find_cmd(n, "cmd:write_timestamp");
   check_timestamp_at(first, pool, 0u);
   check_timestamp_copy_at(first + 1, pool, inline_of(heap_mem), 0u);
   second = find_cmd(first + 1, "cmd:write_timestamp");
   check_timestamp_at(second, pool, 3u);
   check_timestamp_copy_at(second + 1, pool, inline_of(heap_mem), 3u);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   process_list.pfnCloseCommandList(list_handle_at(list_mem));
   end_list();

   destroy_query_heap(heap_mem);
}

/* 5：四处参数不合法（下标等于 Count、堆类型是遮挡、BeginQuery、汇集查询数据的目的
 * 为空）各写一行原因并忽略；清除谓词是合法的调用，不写原因。五处都不追加记录。 */
static void
case_rejections(void)
{
   const struct d3d12_video_cmd_record *record;
   struct d3d12_video_predicate_snapshot predicate;
   int n, first;

   clear_state();
   CHECK(create_query_heap(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) ==
         S_OK);
   CHECK(create_query_heap(heap_mem2, D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION, 4) ==
         S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);

   /* 下标等于 Count（4）：写原因、忽略，不录命令、不追加记录。 */
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 4u);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 0);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_contains("EndIndex=4"));
   CHECK(sink_contains("count=4"));

   /* 时间戳查询配遮挡堆：写原因、忽略。 */
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem2),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 0);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_contains("does not accept QueryType=2"));

   /* 时间戳没有开始阶段。 */
   sink_reset();
   decode_list.pfnBeginQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                             D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u);
   CHECK(sink_contains("a timestamp query has no begin phase"));
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 0);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 汇集查询数据的目的句柄为空：写原因、忽略。 */
   sink_reset();
   decode_list.pfnResolveQueryData(list_handle_at(list_mem),
                                   heap_handle_at(heap_mem),
                                   D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u, 4u,
                                   resource_none(), 0u);
   CHECK(sink_contains("pfnResolveQueryData"));
   CHECK(sink_contains("StartElement=0, ElementCount=4"));
   /* 设谓词的资源为空是清除：不写原因、不录命令，两次调用都不追加记录。 */
   sink_reset();
   decode_list.pfnSetPredication(list_handle_at(list_mem), resource_none(),
                                 0u, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(!sink_contains("pfnSetPredication"));
   d3d12_video_list_predicate(video_list_of(list_mem), &predicate);
   CHECK(predicate.active == 0u);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 0);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 视频解码统计查询配时间戳堆：堆类型不符，写原因、忽略。 */
   sink_reset();
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           0u);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 0);
   CHECK(sink_contains("does not accept QueryType"));

   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();

   /* 一个合法的调用之后，记录与后端调用都正常（前面的拒绝没有留下状态）。 */
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 2, NULL,
              &decode_list, NULL);
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u);
   CHECK(count_cmd(n, "cmd:write_timestamp") == 1);
   first = find_cmd(n, "cmd:write_timestamp");
   check_timestamp_at(first, pool_of(heap_mem), 0u);
   record = record_at(video_list_of(list_mem), 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_END_QUERY);
   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();

   destroy_query_heap(heap_mem2);
   destroy_query_heap(heap_mem);
}

/* 6：模式与查询类型的表外取值、地址不在缓冲里、地址越过缓冲末尾。 */
static void
case_out_of_enum(void)
{
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 params[1];
   D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[1];
   uint64_t addr_a;
   int n;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   addr_a = resource_address(res_mem_a);
   CHECK(create_query_heap(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) ==
         S_OK);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);

   /* 模式 3（表外的下一个取值）。 */
   memset(params, 0, sizeof(params));
   memset(modes, 0, sizeof(modes));
   params[0].Dst = addr_a;
   params[0].Value = 1u;
   modes[0] = (D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032)3;
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 1, params,
                                      modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("mode=3 is not one of"));

   /* 模式 0x80000000（按枚举读回为负）：按无符号读回仍是表外值。 */
   modes[0] = (D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032)0x80000000u;
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 1, params,
                                      modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("mode=2147483648 is not one of"));

   /* 地址不是 4 字节对齐。 */
   modes[0] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
   params[0].Dst = addr_a + 2u;
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 1, params,
                                      modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("is not 4-byte aligned"));

   /* 地址不在任何建出的缓冲里（堆的区间之外）。 */
   params[0].Dst = addr_a + 0x40000u;
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 1, params,
                                      modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("is not inside any created buffer"));


   /* Count 为 0：什么都不录。 */
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 0, params,
                                      modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 0);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 查询类型取表外的值 99：写原因、忽略。 */
   sink_reset();
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           (D3D12DDI_QUERY_TYPE)99, 0u);
   CHECK(sink_contains("QueryType=99"));
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 0);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();
   destroy_query_heap(heap_mem);
   destroy_buffer_heap();
}

/* 7：一帧 H.264 1920×1080 解码完成（内核判定 1）：Status 0、宏块数 0、其余 0。 */
static void
case_decode_statistics_done(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_aux_query_cmd *query;
   struct d3d12_video_dec_cmd *frame_cmd;
   struct d3d12_video_list *vl;
   rkgpu_video_dec_result result;
   D3D12DDI_HCOMMANDLIST list;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);

   vl = video_list_of(list_mem);
   frame_cmd = append_decode_frame(vl, 1u);
   CHECK(frame_cmd != NULL);
   decode_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 1u);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_video_list_record_count(vl) == 2);
   record = record_at(vl, 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_END_QUERY);
   if (record != NULL) {
      query = d3d12_video_cmd_payload(record);
      CHECK(query->heap == heap_mem);
      CHECK(query->query_type ==
            (uint32_t)D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS);
      CHECK(query->index == 1u);
      CHECK(query->decode_record == frame_cmd);
   }
   close_video_list(list_mem, decode_list.pfnCloseCommandList);

   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.status = 0u;
   fake_frame_result.mb_count = 8160u;
   fake_frame_result.fence = 0u;
   fake_frame_result.seq = 7u;
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   memset(&result, 0, sizeof(result));
   result.Size = (uint32_t)sizeof(result);
   result.Version = (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION;
   result.Found = 1u;
   result.Fence = 1u;
   result.Verdict = (uint32_t)RKGPU_VID_DEC_RD_DONE;
   result.UserSeq = 7u;
   d3d12_video_aux_set_test_dec_result(&result, 1u);

   list = list_handle_at(list_mem);
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(1u, 10000));
   CHECK(fake_decode_calls == 1);
   check_stats_item(heap_mem, 1u, 0u, 0u, 0u, 0u);
   CHECK(!d3d12_device_is_removed(&dev_mem));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   stats_uninstall();
   end_list();
   destroy_queue(queue_mem);
   destroy_query_heap(heap_mem);
}

/* 8：判定 2（失败，读数取开发板实测的一次解码页错误）、3（超时）、4（页错误）、
 * 枚举外的 0 与 5，以及内核环里没有这一项（Found 0）：都按失败写——Status 3、
 * 宏块数 8160（1920×1088 ÷ 256），原因里带判定与读数。 */
static void
case_decode_statistics_failures(void)
{
   static const uint32_t verdicts[6] = {
      (uint32_t)RKGPU_VID_DEC_RD_FAIL, (uint32_t)RKGPU_VID_DEC_RD_TIMEOUT,
      (uint32_t)RKGPU_VID_DEC_RD_FAULT, 0u, 5u,
      (uint32_t)RKGPU_VID_DEC_RD_FAIL,
   };
   static const uint32_t founds[6] = { 1u, 1u, 1u, 1u, 1u, 0u };
   struct d3d12_video_list *vl;
   rkgpu_video_dec_result results[6];
   D3D12DDI_HCOMMANDLIST list;
   unsigned i;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           8) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);

   vl = video_list_of(list_mem);
   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.status = (uint32_t)D3D12_VIDEO_DEC_STATUS_RESTART;
   fake_frame_result.mb_count = 8160u;
   fake_frame_result.fence = 0u;
   fake_frame_result.seq = 7u;
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   for (i = 0; i < 6u; i++) {
      CHECK(append_decode_frame(vl, i + 1u) != NULL);
      decode_list.pfnEndQuery(
         list_handle_at(list_mem), heap_handle_at(heap_mem),
         D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, i);
      /* 每一项的结果按次序注入：读数与开发板实测的页错误同形（VDPU381 的 0x380
       * 为 0，INT_STATUS 为 1，读回成功）。 */
      memset(&results[i], 0, sizeof(results[i]));
      results[i].Size = (uint32_t)sizeof(results[i]);
      results[i].Version = (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION;
      results[i].Found = founds[i];
      results[i].Fence = 1u;
      results[i].Verdict = verdicts[i];
      results[i].Status = 0u;
      results[i].MmuStatus = 1u;
      results[i].ReadOk = 1u;
      results[i].UserSeq = 7u;
   }
   CHECK(d3d12_video_list_record_count(vl) == 12);
   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   d3d12_video_aux_set_test_dec_result(results, 6u);

   list = list_handle_at(list_mem);
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(6u, 15000));
   CHECK(fake_decode_calls == 6);
   for (i = 0; i < 6u; i++)
      check_stats_item(heap_mem, i, 3u, 8160u, 0u, 0u);
   CHECK(sink_contains("verdict=0"));
   CHECK(sink_contains("verdict=5"));
   CHECK(sink_contains("Found 0"));
   CHECK(sink_contains("status-read=0x00000000"));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   stats_uninstall();
   end_list();
   destroy_queue(queue_mem);
   destroy_query_heap(heap_mem);
}

/* 8b：作业完成（判定 1）而解码核报告了码流错误。H.264 1920×1080，整帧 8160 块。
 * 第 0 项是开发板实测的坏帧（片数据中间 16 字节取反）：0x380 = 0x107，出错状态字
 * 全 0，内核给 ErrRead 1、StreamErr 0，仍是 Status 0。其余各项按位作答：
 *   缓冲空 0x10、无出错宏块       → 2（CONTINUE_SKIP_DISPLAY），宏块数不知道 0xFFFFFFFF；
 *   整帧出错 0x01、无出错宏块     → 2，整帧 8160；
 *   解析出错 0x06 + 出错宏块 12   → 1（CONTINUE），12；
 *   检测出错 0x22 + 出错宏块 9000 → 1，夹到 8160；
 *   ErrRead 0（没有解码核读数）而 StreamErr 非 0 → 不看位，Status 0。 */
static void
case_decode_statistics_stream_errors(void)
{
   static const uint32_t serr[6] = { 0u, 0x10u, 0x01u, 0x06u, 0x22u, 0x10u };
   static const uint32_t mbs[6] = { 0u, 0u, 0u, 12u, 9000u, 0u };
   static const uint32_t read[6] = { 1u, 1u, 1u, 1u, 1u, 0u };
   static const uint32_t sta[6] = { 0x107u, 0x147u, 0x107u, 0x107u, 0x107u, 0x147u };
   static const uint64_t want_status[6] = { 0u, 2u, 2u, 1u, 1u, 0u };
   static const uint64_t want_mb[6] = { 0u, 0xFFFFFFFFull, 8160u, 12u, 8160u, 0u };
   struct d3d12_video_list *vl;
   rkgpu_video_dec_result results[6];
   D3D12DDI_HCOMMANDLIST list;
   unsigned i;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           8) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);

   vl = video_list_of(list_mem);
   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.fence = 0u;
   fake_frame_result.seq = 7u;
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   for (i = 0; i < 6u; i++) {
      CHECK(append_decode_frame(vl, i + 1u) != NULL);
      decode_list.pfnEndQuery(
         list_handle_at(list_mem), heap_handle_at(heap_mem),
         D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, i);
      memset(&results[i], 0, sizeof(results[i]));
      results[i].Size = (uint32_t)sizeof(results[i]);
      results[i].Version = (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION;
      results[i].Found = 1u;
      results[i].Fence = 1u;
      results[i].Verdict = (uint32_t)RKGPU_VID_DEC_RD_DONE;
      results[i].Status = sta[i];
      results[i].ReadOk = 1u;
      results[i].UserSeq = 7u;
      results[i].ErrRead = read[i];
      results[i].StreamErr = serr[i];
      results[i].ErrMbs = mbs[i];
   }
   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   d3d12_video_aux_set_test_dec_result(results, 6u);

   list = list_handle_at(list_mem);
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(6u, 15000));
   CHECK(fake_decode_calls == 6);
   for (i = 0; i < 6u; i++)
      check_stats_item(heap_mem, i, want_status[i], want_mb[i], 0u, 0u);
   CHECK(sink_contains("stream-error=0x10 error-mbs=0 status-read=0x00000147 slice-errors=0x00"));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   stats_uninstall();
   end_list();
   destroy_queue(queue_mem);
   destroy_query_heap(heap_mem);
}

/* 8b2：提交前片头核对查出的错误，与解码核读数合成一处回答。H.264 320×240，整帧 300
 * 块；每项的结果都是判定完成（0x380 = 0x107，开发板实测的坏帧同值）：
 *   0 好帧：片头无错误、解码核无码流错误（ErrRead 1、StreamErr 0）      → 0；
 *   1 第一片缺失（片头 0x40 较重，缺 75 个宏块）                       → 2，75；
 *   2 first_mb_in_slice 越界（0x10 较重）                            → 2，不知道；
 *   3 片表多报字节（0x100 较轻）                                     → 1，不知道；
 *   4 片头 0x100 较轻 + 解码核缓冲空 0x10 + 出错宏块 12（两个来源同时有）→ 2，12。
 * 宏块数取两个来源中较大的一个：第 4 项解码核的 12 大于缺片宏块 0。 */
static void
case_decode_statistics_slice_errors(void)
{
   static const uint32_t serr[5] = { 0u, 0x40u, 0x10u, 0x100u, 0x100u };
   static const uint32_t severe[5] = { 0u, 1u, 1u, 0u, 0u };
   static const uint32_t missing[5] = { 0u, 75u, 0u, 0u, 0u };
   static const uint32_t kern[5] = { 0u, 0u, 0u, 0u, 0x10u };
   static const uint32_t kern_mbs[5] = { 0u, 0u, 0u, 0u, 12u };
   static const uint64_t want_status[5] = { 0u, 2u, 2u, 1u, 2u };
   static const uint64_t want_mb[5] = { 0u, 75u, 0xFFFFFFFFull, 0xFFFFFFFFull, 12u };
   rkgpu_video_dec_result result;
   struct d3d12_video_list *vl;
   D3D12DDI_HCOMMANDLIST list;
   unsigned i;

   for (i = 0; i < 5u; i++) {
      clear_state();
      stats_install();
      CHECK(create_query_heap(
               heap_mem, D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
               4) == S_OK);
      CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                         queue_mem) == S_OK);
      begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
                 &decode_list, NULL);
      fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 320u, 240u);
      vl = video_list_of(list_mem);
      CHECK(append_decode_frame(vl, 1u) != NULL);
      decode_list.pfnEndQuery(
         list_handle_at(list_mem), heap_handle_at(heap_mem),
         D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u);
      close_video_list(list_mem, decode_list.pfnCloseCommandList);

      memset(&fake_frame_result, 0, sizeof(fake_frame_result));
      fake_frame_result.seq = 7u;
      fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
      fake_frame_result.slice_errors = serr[i];
      fake_frame_result.slice_severe = severe[i];
      fake_frame_result.missing_mbs = missing[i];
      memset(&result, 0, sizeof(result));
      result.Size = (uint32_t)sizeof(result);
      result.Version = (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION;
      result.Found = 1u;
      result.Fence = 1u;
      result.Verdict = (uint32_t)RKGPU_VID_DEC_RD_DONE;
      result.Status = i == 4u ? 0x147u : 0x107u;
      result.ReadOk = 1u;
      result.UserSeq = 7u;
      result.ErrRead = 1u;
      result.StreamErr = kern[i];
      result.ErrMbs = kern_mbs[i];
      d3d12_video_aux_set_test_dec_result(&result, 1u);

      list = list_handle_at(list_mem);
      execute_decode_batch(&list, 1);
      CHECK(exec_wait_x(1u, 10000));
      check_stats_item(heap_mem, 0u, want_status[i], want_mb[i], 0u, 0u);
      if (i == 1u)
         CHECK(sink_contains("stream-error=0x00 error-mbs=0 status-read=0x00000107 "
                             "slice-errors=0x40 missing-mbs=75"));
      if (i == 4u)
         CHECK(sink_contains("stream-error=0x10 error-mbs=12 status-read=0x00000147 "
                             "slice-errors=0x100 missing-mbs=0"));

      stats_uninstall();
      end_list();
      destroy_queue(queue_mem);
      destroy_query_heap(heap_mem);
   }
}

/* 8c：内核驱动写回的结果项是上一版布局（40 字节、版本 1，不带码流错误三个字段；
 * 内核驱动与用户态驱动不是同一个驱动包里的）：按结果不可得写 Status 3、宏块数
 * 8160，原因行写出不符的字段与取值和三个布局字段的读数与期望值，不写 NT 码。 */
static void
case_decode_statistics_layout_mismatch(void)
{
   struct d3d12_video_list *vl;
   rkgpu_video_dec_result result;
   D3D12DDI_HCOMMANDLIST list;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);
   vl = video_list_of(list_mem);
   CHECK(append_decode_frame(vl, 1u) != NULL);
   decode_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u);
   close_video_list(list_mem, decode_list.pfnCloseCommandList);

   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.status = 0u;
   fake_frame_result.mb_count = 8160u;
   fake_frame_result.fence = 0u;
   fake_frame_result.seq = 7u;
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   memset(&result, 0, sizeof(result));
   result.Size = 40u;
   result.Version = 1u;
   result.Found = 1u;
   result.Fence = 1u;
   result.Verdict = (uint32_t)RKGPU_VID_DEC_RD_DONE;
   result.UserSeq = 7u;
   d3d12_video_aux_set_test_dec_result(&result, 1u);

   list = list_handle_at(list_mem);
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(1u, 10000));
   check_stats_item(heap_mem, 0u, 3u, 8160u, 0u, 0u);
   CHECK(sink_contains("does not have the result layout this driver reads "
                       "(field=Size value=40; Size=40 expected 56, Version=1 "
                       "expected 2, UserSeq=7 expected 7); the kernel driver and "
                       "the user-mode driver are not from the same package; the "
                       "item is written as Status 3 (RESTART) with 8160 block(s)"));
   CHECK(!sink_contains("NT 0x"));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   stats_uninstall();
   end_list();
   destroy_queue(queue_mem);
   destroy_query_heap(heap_mem);
}

/* 9：HEVC 1920×1080、CTB 64 的失败：宏块数 510（30 × 17）。 */
static void
case_decode_statistics_hevc(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_aux_query_cmd *query;
   struct d3d12_video_list *vl;
   rkgpu_video_dec_result result;
   D3D12DDI_HCOMMANDLIST list;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   fake_heap_init(D3D12_VIDEO_DEC_CODEC_HEVC_MAIN, 1920u, 1080u);
   vl = video_list_of(list_mem);
   CHECK(append_decode_frame(vl, 1u) != NULL);
   decode_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u);
   record = record_at(vl, 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_END_QUERY);
   if (record != NULL) {
      query = d3d12_video_cmd_payload(record);
      CHECK(query->index == 0u);
   }
   close_video_list(list_mem, decode_list.pfnCloseCommandList);

   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.status = (uint32_t)D3D12_VIDEO_DEC_STATUS_RESTART;
   fake_frame_result.fence = 0u;
   fake_frame_result.seq = 3u;
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   memset(&result, 0, sizeof(result));
   result.Size = (uint32_t)sizeof(result);
   result.Version = (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION;
   result.Found = 1u;
   result.Fence = 1u;
   result.Verdict = (uint32_t)RKGPU_VID_DEC_RD_FAIL;
   result.UserSeq = 3u;
   d3d12_video_aux_set_test_dec_result(&result, 1u);

   list = list_handle_at(list_mem);
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(1u, 10000));
   check_stats_item(heap_mem, 0u, 3u, 510u, 0u, 0u);

   stats_uninstall();
   end_list();
   destroy_queue(queue_mem);
   destroy_query_heap(heap_mem);
}

/* 10：本列表上没有 DecodeFrame 就录统计：写全 0、一行原因、不追加记录。 */
static void
case_decode_statistics_without_frame(void)
{
   struct d3d12_video_list *vl;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   vl = video_list_of(list_mem);
   sink_reset();
   decode_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 2u);
   CHECK(sink_contains("no DecodeFrame record precedes"));
   CHECK(d3d12_video_list_record_count(vl) == 0);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   check_stats_item(heap_mem, 2u, 0u, 0u, 0u, 0u);
   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   stats_uninstall();
   end_list();
   destroy_query_heap(heap_mem);
}

/* 11：编码列表与处理列表录解码统计：写原因忽略，不追加记录。 */
static void
case_decode_statistics_wrong_list(void)
{
   struct d3d12_video_list *vl;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);

   /* 编码列表：同一个入口、按列表类别拒绝。 */
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, NULL,
              NULL, &encode_list);
   vl = video_list_of(list_mem);
   sink_reset();
   encode_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u);
   CHECK(sink_contains("only on a video decode command list"));
   CHECK(d3d12_video_list_record_count(vl) == 0);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   encode_list.pfnCloseCommandList(list_handle_at(list_mem));
   end_list();

   /* 处理列表：装 3D 列表的结束查询，按查询类型拒绝。 */
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, 2,
              &cl_table, NULL, NULL);
   sink_reset();
   process_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u);
   CHECK(sink_contains("not handled by this entry"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   process_list.pfnCloseCommandList(list_handle_at(list_mem));
   end_list();

   stats_uninstall();
   destroy_query_heap(heap_mem);
}

/* 12：那一帧的作业栅栏等不到（CPU 等回超时）：写 Status 3 与整帧块数、一行原因。 */
static void
case_decode_statistics_wait_failure(void)
{
   struct d3d12_video_list *vl;
   D3D12DDI_HCOMMANDLIST list;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);
   vl = video_list_of(list_mem);
   CHECK(append_decode_frame(vl, 1u) != NULL);
   decode_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 3u);
   close_video_list(list_mem, decode_list.pfnCloseCommandList);

   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.fence = 1u;
   fake_frame_result.seq = 9u;
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   /* 假后端的 CPU 等直接回超时，不真的等到栅栏值（本用例只核失败那一路）。 */
   d3d12_fake_backend_fail_group_cpu_wait((long)DXGI_ERROR_WAIT_TIMEOUT);
   sink_reset();

   list = list_handle_at(list_mem);
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(1u, 10000));
   CHECK(sink_contains("the CPU wait of the frame's job fence failed"));
   check_stats_item(heap_mem, 3u, 3u, 8160u, 0u, 0u);
   d3d12_fake_backend_fail_group_cpu_wait((long)S_OK);

   stats_uninstall();
   end_list();
   destroy_queue(queue_mem);
   destroy_query_heap(heap_mem);
}

/* 12b：作业结果不可得的三种原因各写一行。同一张列表执行四次，四次之间不清日志
 * 计数：第一次那一帧没有提交（用户序号 0，原因 notSubmitted）；第二次那一帧的
 * 角色不在上下文组里（原因 noContext，取枚举之外的角色值）；第三次再出现
 * notSubmitted，不多写；第四次上下文在组里但设备没有 kmod 设备（原因
 * noDevice）。四次都写 Status 3 与整帧块数。 */
#define AUX_STATS_UNAVAILABLE "the frame's job result is not available"

static void
case_decode_statistics_unavailable(void)
{
   struct d3d12_video_list *vl;
   D3D12DDI_HCOMMANDLIST list;

   clear_state();
   stats_install();
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);
   vl = video_list_of(list_mem);
   CHECK(append_decode_frame(vl, 1u) != NULL);
   decode_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 2u);
   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   list = list_handle_at(list_mem);
   sink_reset();

   /* 没有提交：用户序号 0。 */
   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(1u, 10000));
   check_stats_item(heap_mem, 2u, 3u, 8160u, 0u, 0u);
   CHECK(sink_count(AUX_STATS_UNAVAILABLE " (reason=notSubmitted, seq=0") ==
         1);

   /* 组里没有这个角色：枚举之外的角色值（取最后一个角色加 1），取上下文失败。 */
   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.seq = 9u;
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_HW_IEP2 + 1u;
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(2u, 10000));
   check_stats_item(heap_mem, 2u, 3u, 8160u, 0u, 0u);
   CHECK(sink_count(AUX_STATS_UNAVAILABLE " (reason=noContext, seq=9") == 1);
   CHECK(sink_contains("role=unknown"));

   /* 同一原因再出现：不多写。 */
   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(3u, 10000));
   check_stats_item(heap_mem, 2u, 3u, 8160u, 0u, 0u);
   CHECK(sink_count(AUX_STATS_UNAVAILABLE) == 2);

   /* 上下文在组里、没有注入结果，但设备取不到 kmod 设备（物理设备与 kmod 设备
    * 两个指针都为空）：不发转义，原因 noDevice。假后端的物理设备只是一个占位
    * 字节，读不出 kmod 一项，因此这一次把它暂时置空，执行完再放回。 */
   {
      struct panvk_physical_device *saved_pdev = dev_mem.physical_device;

      memset(&fake_frame_result, 0, sizeof(fake_frame_result));
      fake_frame_result.seq = 9u;
      fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
      CHECK(dev_mem.kmod_device == NULL);
      dev_mem.physical_device = NULL;
      execute_decode_batch(&list, 1);
      CHECK(exec_wait_x(4u, 10000));
      dev_mem.physical_device = saved_pdev;
      check_stats_item(heap_mem, 2u, 3u, 8160u, 0u, 0u);
      CHECK(sink_count(AUX_STATS_UNAVAILABLE " (reason=noDevice, seq=9") ==
            1);
      CHECK(sink_count(AUX_STATS_UNAVAILABLE) == 3);
   }
   CHECK(!d3d12_device_is_removed(&dev_mem));

   stats_uninstall();
   end_list();
   destroy_queue(queue_mem);
   destroy_query_heap(heap_mem);
}

/* 13：解码列表把时间戳堆的下标 0～1 汇集到目的缓冲的偏移 0：伴随段里从堆的内联
 * 缓冲一次缓冲拷贝（16 字节），随后一道屏障。 */
static void
case_resolve_timestamp(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_cmd_companion *segment;
   const struct d3d12_fake_backend_cmd_call *copy;
   void *pool;
   void *dst;
   uint64_t dst_base = 0;
   int n, at;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   dst = d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem_a,
                                       &dst_base);
   CHECK(dst != NULL && dst_base == 0);
   CHECK(create_query_heap(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) ==
         S_OK);
   pool = pool_of(heap_mem);
   CHECK(pool != NULL);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnResolveQueryData(list_handle_at(list_mem),
                                   heap_handle_at(heap_mem),
                                   D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u, 2u,
                                   resource_handle_at(res_mem_a), 0u);

   /* 一次缓冲拷贝：源是堆的内联缓冲的 [0, 16)，目的缓冲与偏移 0；随后一道屏障。
    * 不复制查询池。 */
   CHECK(count_cmd(n, "cmd:copy_query_results") == 0);
   CHECK(count_cmd(n, "cmd:copy_buffer") == 1);
   at = find_cmd(n, "cmd:copy_buffer");
   check_timestamp_resolve_at(at, inline_of(heap_mem), dst, 0u, 0u, 2u);
   copy = d3d12_fake_backend_cmd_call(at);
   (void)pool;

   /* 两条记录：伴随段一条（复制录在它的命令缓冲里）、汇集一条。 */
   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 2);
   record = record_at(video_list_of(list_mem), 0);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   if (record != NULL) {
      segment = d3d12_video_cmd_payload(record);
      CHECK(segment->count == 1);
      CHECK(segment->cmdbufs[0] == (copy != NULL ? copy->cmdbuf : NULL));
   }
   record = record_at(video_list_of(list_mem), 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_RESOLVE_QUERY_DATA);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();
   destroy_query_heap(heap_mem);
   destroy_buffer_heap();
}

/* 14：解码列表把统计堆的下标 0～2 汇集到偏移 72：伴随段里一次缓冲拷贝，96 字节，
 * 源是堆的内部缓冲的偏移 0。 */
static void
case_resolve_decode_statistics(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_cmd_companion *segment;
   const struct d3d12_fake_backend_cmd_call *copy;
   void *src;
   void *dst;
   uint64_t dst_base = 0;
   int n, at;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   dst = d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem_a,
                                       &dst_base);
   CHECK(dst != NULL && dst_base == 0);
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   src = d3d12_query_heap_video_decode_stats_buffer(
      (const struct d3d12_query_heap *)heap_mem);
   CHECK(src != NULL);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnResolveQueryData(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u, 3u,
      resource_handle_at(res_mem_a), 72u);

   /* 一次拷贝：目的偏移 72、源是堆的内部缓冲的偏移 0、3 项 × 32 字节 = 96 字节。 */
   CHECK(count_cmd(n, "cmd:copy_buffer") == 1);
   at = find_cmd(n, "cmd:copy_buffer");
   copy = d3d12_fake_backend_cmd_call(at);
   if (copy == NULL || strcmp(copy->name, "cmd:copy_buffer") != 0 ||
       copy->dst_buffer != dst || copy->dst_offset != 72u ||
       copy->src_buffer != src || copy->src_offset != 0u || copy->size != 96u) {
      fprintf(stderr, "FAIL %d: copy_buffer dst=%p+%llu src=%p+%llu size=%llu, "
              "want dst=%p+72 src=%p+0 size=96\n", __LINE__,
              copy != NULL ? copy->dst_buffer : NULL,
              copy != NULL ? (unsigned long long)copy->dst_offset : 0ull,
              copy != NULL ? copy->src_buffer : NULL,
              copy != NULL ? (unsigned long long)copy->src_offset : 0ull,
              copy != NULL ? (unsigned long long)copy->size : 0ull, dst, src);
      fails++;
   }

   CHECK(d3d12_video_list_record_count(video_list_of(list_mem)) == 2);
   record = record_at(video_list_of(list_mem), 0);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   if (record != NULL) {
      segment = d3d12_video_cmd_payload(record);
      CHECK(segment->count == 1);
      CHECK(segment->cmdbufs[0] == (copy != NULL ? copy->cmdbuf : NULL));
   }
   record = record_at(video_list_of(list_mem), 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_RESOLVE_QUERY_DATA);
   CHECK(d3d12_video_list_state(video_list_of(list_mem)) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();
   destroy_query_heap(heap_mem);
   destroy_buffer_heap();
}

/* 15：目的偏移 4、区间越过堆的 Count、目的区间越过缓冲大小、查询类型取表外的值：
 * 各写一行原因、忽略，列表不进入出错态、不追加记录、不开伴随段。 */
static void
case_resolve_rejections(void)
{
   struct d3d12_video_list *vl;
   int n;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   CHECK(create_query_heap(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) ==
         S_OK);
   CHECK(create_query_heap(heap_mem2,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   vl = video_list_of(list_mem);

   /* 目的偏移 4：不是 8 的倍数。 */
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnResolveQueryData(
      list_handle_at(list_mem), heap_handle_at(heap_mem2),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u, 1u,
      resource_handle_at(res_mem_a), 4u);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_video_list_record_count(vl) == 0);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_contains("DestinationOffset=4 is not 8-byte aligned"));

   /* 区间越过堆的 Count（4）：3 + 2。 */
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnResolveQueryData(
      list_handle_at(list_mem), heap_handle_at(heap_mem2),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 3u, 2u,
      resource_handle_at(res_mem_a), 0u);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_video_list_record_count(vl) == 0);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_contains("StartElement=3 plus ElementCount=2 exceeds the query heap"));

   /* 目的区间越过缓冲大小（65536）：偏移等于大小，一项 8 字节放不下。 */
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnResolveQueryData(list_handle_at(list_mem),
                                   heap_handle_at(heap_mem),
                                   D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u, 1u,
                                   resource_handle_at(res_mem_a), 65536u);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_video_list_record_count(vl) == 0);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_contains("exceeds the destination buffer"));

   /* 查询类型取表外的值 99。 */
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnResolveQueryData(list_handle_at(list_mem),
                                   heap_handle_at(heap_mem),
                                   (D3D12DDI_QUERY_TYPE)99, 0u, 1u,
                                   resource_handle_at(res_mem_a), 0u);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_video_list_record_count(vl) == 0);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_contains("QueryType=99"));

   /* 0 项什么也不做（不是拒绝）。 */
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnResolveQueryData(list_handle_at(list_mem),
                                   heap_handle_at(heap_mem),
                                   D3D12DDI_QUERY_TYPE_TIMESTAMP, 0u, 0u,
                                   resource_handle_at(res_mem_a), 0u);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_video_list_record_count(vl) == 0);

   /* 一个合法的调用之后记录与后端调用都正常（前面的拒绝没有留下状态）。 */
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnResolveQueryData(list_handle_at(list_mem),
                                   heap_handle_at(heap_mem),
                                   D3D12DDI_QUERY_TYPE_TIMESTAMP, 1u, 2u,
                                   resource_handle_at(res_mem_a), 8u);
   CHECK(count_cmd(n, "cmd:copy_buffer") == 1);
   CHECK(d3d12_video_list_record_count(vl) == 2);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);

   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();
   destroy_query_heap(heap_mem2);
   destroy_query_heap(heap_mem);
   destroy_buffer_heap();
}

/* 16：解码统计之后紧接解析（同一列表）：解析的伴随段是晚一段的段号，它等 P>=n
 * 排在统计的等 X>=n-1 之后，所以复制读到的是延后段写下的一项。 */
static void
case_resolve_after_statistics(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_cmd_companion *segment = NULL;
   const struct d3d12_fake_backend_cmd_call *copy;
   struct d3d12_video_dec_cmd *frame_cmd;
   struct d3d12_video_list *vl;
   rkgpu_video_dec_result result;
   D3D12DDI_HCOMMANDLIST list;
   void *src;
   void *dst;
   uint64_t dst_base = 0;
   int n, at;

   clear_state();
   stats_install();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   dst = d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem_a,
                                       &dst_base);
   CHECK(dst != NULL);
   CHECK(create_query_heap(heap_mem,
                           D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                           4) == S_OK);
   src = d3d12_query_heap_video_decode_stats_buffer(
      (const struct d3d12_query_heap *)heap_mem);
   CHECK(src != NULL);
   CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                      queue_mem) == S_OK);
   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);

   vl = video_list_of(list_mem);
   frame_cmd = append_decode_frame(vl, 1u);
   CHECK(frame_cmd != NULL);
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnEndQuery(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u);
   decode_list.pfnResolveQueryData(
      list_handle_at(list_mem), heap_handle_at(heap_mem),
      D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS, 0u, 1u,
      resource_handle_at(res_mem_a), 0u);

   /* 四条记录：解码一帧、结束查询（延后段）、解析的伴随段、解析一条。复制录在
    * 结束查询之后的那一段命令缓冲里。 */
   CHECK(d3d12_video_list_record_count(vl) == 4);
   record = record_at(vl, 0);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_DECODE_FRAME);
   record = record_at(vl, 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_END_QUERY);
   record = record_at(vl, 2);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   if (record != NULL) {
      segment = d3d12_video_cmd_payload(record);
      CHECK(segment->count == 1);
   }
   record = record_at(vl, 3);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_RESOLVE_QUERY_DATA);
   at = find_cmd(n, "cmd:copy_buffer");
   copy = d3d12_fake_backend_cmd_call(at);
   CHECK(copy != NULL && strcmp(copy->name, "cmd:copy_buffer") == 0);
   if (copy != NULL && segment != NULL) {
      CHECK(copy->cmdbuf == segment->cmdbufs[0]);
      CHECK(copy->src_buffer == src && copy->src_offset == 0u);
      CHECK(copy->dst_buffer == dst && copy->dst_offset == 0u);
      CHECK(copy->size == 32u);
   }
   close_video_list(list_mem, decode_list.pfnCloseCommandList);

   memset(&fake_frame_result, 0, sizeof(fake_frame_result));
   fake_frame_result.status = 0u;
   fake_frame_result.mb_count = 8160u;
   fake_frame_result.fence = 0u;
   fake_frame_result.seq = 7u;
   fake_frame_result.role = (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN;
   memset(&result, 0, sizeof(result));
   result.Size = (uint32_t)sizeof(result);
   result.Version = (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION;
   result.Found = 1u;
   result.Fence = 1u;
   result.Verdict = (uint32_t)RKGPU_VID_DEC_RD_DONE;
   result.UserSeq = 7u;
   d3d12_video_aux_set_test_dec_result(&result, 1u);

   list = list_handle_at(list_mem);
   execute_decode_batch(&list, 1);
   CHECK(exec_wait_x(1u, 10000));

   /* 段号：延后段 1（主上下文信号 P=1、等 X>=1），解析的伴随段 2（等 P>=2）。
    * 主上下文的 P=2 排在等 X>=1 之后，因此伴随队列等到 P>=2 时 X>=1 已满足。 */
   CHECK(d3d12_fake_backend_video_op_count() >= 8);
   {
      static const char *const want[7] = {
         "MAIN signal P=1", "MAIN wait X>=1", "MAIN signal P=2",
         "COMPANION wait P>=2", "COMPANION submit 1", "COMPANION signal Q=2",
         "MAIN wait Q>=2",
      };
      unsigned i;

      for (i = 0; i < 7u; i++) {
         const char *op = d3d12_fake_backend_video_op((int)i);

         if (op == NULL || strcmp(op, want[i]) != 0) {
            fprintf(stderr, "FAIL %d: video op #%u is \"%s\", want \"%s\"\n",
                    __LINE__, i, op != NULL ? op : "(null)", want[i]);
            fails++;
         }
      }
   }
   CHECK(video_op_count("cpu signal X=1") == 1);
   CHECK(!d3d12_device_is_removed(&dev_mem));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   stats_uninstall();
   end_list();
   destroy_queue(queue_mem);
   destroy_query_heap(heap_mem);
   destroy_buffer_heap();
}

/* 17：处理列表解析时间戳：直接经 3D 列表的汇集，从堆的内联缓冲录一次缓冲拷贝，
 * 随后一道屏障。 */
static void
case_process_resolve_timestamp(void)
{
   const struct d3d12_fake_backend_cmd_call *copy;
   void *pool;
   void *dst;
   uint64_t dst_base = 0;
   int n, at;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   dst = d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem_a,
                                       &dst_base);
   CHECK(dst != NULL);
   CHECK(create_query_heap(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) ==
         S_OK);
   pool = pool_of(heap_mem);
   CHECK(pool != NULL);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, 1,
              &cl_table, NULL, NULL);
   n = d3d12_fake_backend_cmd_call_count();
   process_list.pfnResolveQueryData(list_handle_at(list_mem),
                                    heap_handle_at(heap_mem),
                                    D3D12DDI_QUERY_TYPE_TIMESTAMP, 1u, 2u,
                                    resource_handle_at(res_mem_a), 8u);
   CHECK(count_cmd(n, "cmd:copy_query_results") == 0);
   CHECK(count_cmd(n, "cmd:copy_buffer") == 1);
   at = find_cmd(n, "cmd:copy_buffer");
   check_timestamp_resolve_at(at, inline_of(heap_mem), dst, dst_base + 8u, 1u,
                              2u);
   copy = d3d12_fake_backend_cmd_call(at);
   CHECK(copy != NULL && copy->src_buffer != NULL);
   (void)pool;
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   process_list.pfnCloseCommandList(list_handle_at(list_mem));
   end_list();
   destroy_query_heap(heap_mem);
   destroy_buffer_heap();
}

/* 17b：同一个时间戳堆，解码列表结束下标 2（伴随段里写池、复制进内联缓冲的偏移
 * 16、屏障），处理列表（3D 实现）解析下标 2：从同一块内联缓冲的偏移 16 复制
 * 8 字节，两条录制路径读写的是同一项。 */
static void
case_timestamp_cross_list(void)
{
   void *pool;
   void *dst;
   uint64_t dst_base = 0;
   int n, at;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   dst = d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem_a,
                                       &dst_base);
   CHECK(dst != NULL);
   CHECK(create_query_heap(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) ==
         S_OK);
   pool = pool_of(heap_mem);
   CHECK(pool != NULL && inline_of(heap_mem) != NULL);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 2u);
   at = find_cmd(n, "cmd:write_timestamp");
   check_timestamp_at(at, pool, 2u);
   check_timestamp_copy_at(at + 1, pool, inline_of(heap_mem), 2u);
   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, 2,
              &cl_table, NULL, NULL);
   n = d3d12_fake_backend_cmd_call_count();
   process_list.pfnResolveQueryData(list_handle_at(list_mem),
                                    heap_handle_at(heap_mem),
                                    D3D12DDI_QUERY_TYPE_TIMESTAMP, 2u, 1u,
                                    resource_handle_at(res_mem_a), 0u);
   CHECK(count_cmd(n, "cmd:copy_query_results") == 0);
   at = find_cmd(n, "cmd:copy_buffer");
   check_timestamp_resolve_at(at, inline_of(heap_mem), dst, dst_base, 2u, 1u);
   process_list.pfnCloseCommandList(list_handle_at(list_mem));
   end_list();

   destroy_query_heap(heap_mem);
   destroy_buffer_heap();
}

/* 18. 解码与编码列表的 SetPredication：参数合格时把应用缓冲的 8 字节拷进命令池临时
 * 缓冲的一格（伴随段一条拷贝）、追加一条 SET_PREDICATION 记录，并把这一格的地址与
 * 操作记进列表；清除（资源为空）只清列表状态、不录命令；之后录的工作命令带这一份
 * 快照。 */
static void
case_set_predication(void)
{
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_aux_predicate_cmd *predicate_cmd;
   struct d3d12_video_predicate_snapshot snap;
   struct d3d12_video_list *vl;
   const struct d3d12_fake_backend_cmd_call *copy;
   uint64_t addr_a, slot_va = 0;
   void *buf_a;
   int n, at;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   CHECK(create_placed_buffer(res_mem_b, 0x10000) == S_OK);
   buf_a = resource_buffer(res_mem_a);
   addr_a = resource_address(res_mem_a);
   CHECK(buf_a != NULL && addr_a != 0);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);
   vl = video_list_of(list_mem);

   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnSetPredication(list_handle_at(list_mem),
                                 resource_handle_at(res_mem_a), 0u,
                                 D3D12DDI_PREDICATION_OP_EQUAL_ZERO);

   /* 一次 8 字节拷贝：应用缓冲的偏移 0 → 命令池临时缓冲里新分配的一格。 */
   CHECK(count_cmd(n, "cmd:copy_buffer") == 1);
   at = find_cmd(n, "cmd:copy_buffer");
   copy = d3d12_fake_backend_cmd_call(at);
   CHECK(copy != NULL);
   if (copy != NULL) {
      CHECK(copy->src_buffer == buf_a);
      CHECK(copy->src_offset == 0u);
      CHECK(copy->size == 8u);
   }
   /* 快照格来自命令池的临时缓冲：池上多了 8 字节。 */
   CHECK(d3d12_cmd_pool_scratch_bytes(d3d12_video_list_pool(vl)) == 8);

   /* 两条记录：伴随段一条（拷贝录在它的命令缓冲里）、设谓词一条。 */
   CHECK(d3d12_video_list_record_count(vl) == 2);
   record = record_at(vl, 0);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   if (record != NULL && copy != NULL) {
      const struct d3d12_video_cmd_companion *segment =
         d3d12_video_cmd_payload(record);

      CHECK(segment->count == 1);
      CHECK(segment->cmdbufs[0] == copy->cmdbuf);
   }
   record = record_at(vl, 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_SET_PREDICATION);
   if (record != NULL) {
      predicate_cmd = d3d12_video_cmd_payload(record);
      CHECK(predicate_cmd->op ==
            (uint32_t)D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
      CHECK(predicate_cmd->value_va == addr_a);
      CHECK(predicate_cmd->slot_va != 0u);
      slot_va = predicate_cmd->slot_va;
   }

   /* 列表上记下了这一份快照：操作与快照格的地址逐项相同。 */
   d3d12_video_list_predicate(vl, &snap);
   CHECK(snap.active == 1u);
   CHECK(snap.op == (uint32_t)D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(snap.value_va == slot_va);

   /* 第二次设谓词（偏移 8、NOT_EQUAL_ZERO）：上一段已结束，新开一段伴随段，同样一次
    * 8 字节拷贝。 */
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnSetPredication(list_handle_at(list_mem),
                                 resource_handle_at(res_mem_a), 8u,
                                 D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
   CHECK(count_cmd(n, "cmd:copy_buffer") == 1);
   CHECK(d3d12_video_list_record_count(vl) == 4);
   CHECK(d3d12_cmd_pool_scratch_bytes(d3d12_video_list_pool(vl)) == 16);
   record = record_at(vl, 3);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_SET_PREDICATION);
   if (record != NULL) {
      predicate_cmd = d3d12_video_cmd_payload(record);
      CHECK(predicate_cmd->op ==
            (uint32_t)D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
      CHECK(predicate_cmd->value_va == addr_a + 8u);
      CHECK(predicate_cmd->slot_va != 0u && predicate_cmd->slot_va != slot_va);
   }
   d3d12_video_list_predicate(vl, &snap);
   CHECK(snap.active == 1u);
   CHECK(snap.op == (uint32_t)D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
   CHECK(snap.value_va != 0u && snap.value_va != slot_va);

   /* 清除：资源为空，不录命令、记录不增加，列表上没有谓词。 */
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnSetPredication(list_handle_at(list_mem), resource_none(), 0u,
                                 D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(count_cmd(n, "cmd:copy_buffer") == 0);
   CHECK(count_cmd(n, "cmd:barrier") == 0);
   CHECK(d3d12_video_list_record_count(vl) == 4);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   d3d12_video_list_predicate(vl, &snap);
   CHECK(snap.active == 0u && snap.op == 0u && snap.value_va == 0u);

   /* 之后录的一条工作命令带"不受谓词管"：快照 active 为 0。 */
   {
      struct d3d12_video_dec_cmd *frame = append_decode_frame(vl, 1u);

      CHECK(frame != NULL);
      if (frame != NULL) {
         d3d12_video_list_predicate(vl, &frame->predicate);
         CHECK(frame->predicate.active == 0u);
      }
   }
   CHECK(d3d12_video_list_record_count(vl) == 5);

   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();
   destroy_buffer_heap();
}

/* 19. SetPredication 的参数不合法：偏移不按 8 对齐、8 字节越过缓冲、操作取枚举外的
 * 2、资源没建出。各写一行原因、忽略这一次调用，列表原来的谓词不变、不追加记录、
 * 不进入出错态。 */
static void
case_set_predication_rejections(void)
{
   struct d3d12_video_predicate_snapshot snap;
   struct d3d12_video_list *vl;
   D3D12DDI_HCOMMANDLIST list;
   int records;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   CHECK(create_placed_buffer(res_mem_b, 0x10000) == S_OK);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 1, NULL,
              NULL, &encode_list);
   vl = video_list_of(list_mem);
   list = list_handle_at(list_mem);

   /* 先设一次合格的谓词，用例核对各次拒绝都不改变它。 */
   encode_list.pfnSetPredication(list, resource_handle_at(res_mem_a), 0u,
                                 D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   d3d12_video_list_predicate(vl, &snap);
   CHECK(snap.active == 1u);
   records = d3d12_video_list_record_count(vl);

   sink_reset();
   encode_list.pfnSetPredication(list, resource_handle_at(res_mem_a), 4u,
                                 D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_contains("AlignedBufferOffset=4"));
   CHECK(sink_contains("is not a multiple of 8 bytes"));

   sink_reset();
   encode_list.pfnSetPredication(list, resource_handle_at(res_mem_a), 65536u,
                                 D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_contains("plus 8 bytes does not fit"));

   sink_reset();
   encode_list.pfnSetPredication(list, resource_handle_at(res_mem_a), 0u,
                                 (D3D12DDI_PREDICATION_OP)2);
   CHECK(sink_contains("Operation=2"));

   /* 没建出的资源（magic 为 0）：按"没建出"拒绝。 */
   sink_reset();
   memset(res_mem_never, 0, sizeof(res_mem_never));
   encode_list.pfnSetPredication(list, resource_handle_at(res_mem_never), 0u,
                                 D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_contains("was not created"));

   CHECK(d3d12_video_list_record_count(vl) == records);
   CHECK(d3d12_video_list_state(vl) == D3D12_CMD_LIST_STATE_RECORDING);
   d3d12_video_list_predicate(vl, &snap);
   CHECK(snap.active == 1u &&
         snap.op == (uint32_t)D3D12DDI_PREDICATION_OP_EQUAL_ZERO &&
         snap.value_va != 0u);

   close_video_list(list_mem, encode_list.pfnCloseCommandList);
   end_list();
   destroy_buffer_heap();
}

/* 受管期间录的三个入口与紧随其后的一帧：调用方先注入这一次的谓词值，本函数在已开
 * 始的解码列表上设一次 EQUAL_ZERO 谓词，再录两项立即写入（DEFAULT 与 MARKER_OUT）、
 * 一次时间戳结束查询（下标 3）、一帧；stats_heap 不为空时再录这一帧的统计结束查询
 * （下标 1）。录制期的记录条数与后端调用在这里核：这三个入口不受列表的谓词状态影
 * 响，随后的一帧带 active 为 1 的快照。回帧的载荷。 */
static struct d3d12_video_dec_cmd *
record_under_predicate(void *stats_heap)
{
   static const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[2] = {
      D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT,
      D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT,
   };
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 params[2];
   const struct d3d12_video_cmd_record *record;
   const struct d3d12_video_aux_query_cmd *query;
   const struct d3d12_video_aux_wbi_cmd *wbi;
   struct d3d12_video_dec_cmd *frame;
   struct d3d12_video_list *vl = video_list_of(list_mem);
   void *pool = pool_of(heap_mem2);
   uint64_t addr_a = resource_address(res_mem_a);
   void *buf_a = resource_buffer(res_mem_a);
   int n, first, second;

   memset(params, 0, sizeof(params));
   params[0].Dst = addr_a + 0x100u;
   params[0].Value = 0x11223344u;
   params[1].Dst = addr_a + 0x1040u;
   params[1].Value = 0x55667788u;

   /* 设谓词：一次 8 字节快照拷贝，不录屏障；记录是伴随段一条、设谓词一条。 */
   n = d3d12_fake_backend_cmd_call_count();
   decode_list.pfnSetPredication(list_handle_at(list_mem),
                                 resource_handle_at(res_mem_a), 0u,
                                 D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(count_cmd(n, "cmd:copy_buffer") == 1);
   CHECK(count_cmd(n, "cmd:barrier") == 0);
   CHECK(d3d12_video_list_record_count(vl) == 2);
   record = record_at(vl, 0);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   record = record_at(vl, 1);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_SET_PREDICATION);

   /* 两项立即写入：列表上一条记录是设谓词（不是伴随段），因此另开一段伴随段，
    * 记录是伴随段一条、写入一条；两次写数据，MARKER_OUT 的那一项之前一次屏障。 */
   decode_list.pfnWriteBufferImmediate(list_handle_at(list_mem), 2, params, modes);
   CHECK(count_cmd(n, "cmd:update_buffer") == 2);
   CHECK(count_cmd(n, "cmd:barrier") == 1);
   first = find_cmd(n, "cmd:update_buffer");
   check_update_at(first, buf_a, 0x100u, 0x11223344u);
   second = find_cmd(first + 1, "cmd:update_buffer");
   check_update_at(second, buf_a, 0x1040u, 0x55667788u);
   CHECK(d3d12_video_list_record_count(vl) == 4);
   record = record_at(vl, 2);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   record = record_at(vl, 3);
   CHECK(record != NULL &&
         record->kind == D3D12_VIDEO_CMD_WRITE_BUFFER_IMMEDIATE);
   if (record != NULL) {
      wbi = d3d12_video_cmd_payload(record);
      CHECK(wbi->count == 2u);
      CHECK(wbi->items[0].dst == params[0].Dst);
      CHECK(wbi->items[0].value == (uint32_t)params[0].Value);
      CHECK(wbi->items[1].dst == params[1].Dst);
      CHECK(wbi->items[1].value == (uint32_t)params[1].Value);
      CHECK(wbi->items[1].mode ==
            (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT);
   }

   /* 时间戳结束查询：同样另开一段伴随段（上一段以写入记录结束），写时间戳的池与
    * 下标逐项相同。 */
   decode_list.pfnEndQuery(list_handle_at(list_mem), heap_handle_at(heap_mem2),
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 3u);
   CHECK(count_cmd(n, "cmd:write_timestamp") == 1);
   check_timestamp_at(find_cmd(n, "cmd:write_timestamp"), pool, 3u);
   CHECK(d3d12_video_list_record_count(vl) == 6);
   record = record_at(vl, 4);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_COMPANION);
   record = record_at(vl, 5);
   CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_END_QUERY);
   if (record != NULL) {
      query = d3d12_video_cmd_payload(record);
      CHECK(query->query_type == (uint32_t)D3D12DDI_QUERY_TYPE_TIMESTAMP);
      CHECK(query->index == 3u);
      CHECK(query->pool == pool);
   }

   /* 紧随其后的一帧仍受这一份快照管（列表的谓词状态没有被前面的入口改动）。 */
   frame = append_decode_frame(vl, 1u);
   CHECK(frame != NULL);
   if (frame != NULL) {
      frame->codec = fake_heap.codec;
      d3d12_video_list_predicate(vl, &frame->predicate);
      CHECK(frame->predicate.active == 1u);
   }
   CHECK(d3d12_video_list_record_count(vl) == 7);

   if (stats_heap != NULL) {
      decode_list.pfnEndQuery(list_handle_at(list_mem),
                              heap_handle_at(stats_heap),
                              D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS,
                              1u);
      CHECK(d3d12_video_list_record_count(vl) == 8);
      record = record_at(vl, 7);
      CHECK(record != NULL && record->kind == D3D12_VIDEO_CMD_END_QUERY);
      if (record != NULL) {
         query = d3d12_video_cmd_payload(record);
         CHECK(query->heap == stats_heap);
         CHECK(query->index == 1u);
         CHECK(query->decode_record == frame);
      }
   }
   return frame;
}

/* 20. video_copy_words 的组数：一个调用拷一个 32 位字，字节数向上取整到 4 的倍数
 * （96 字节 24 个字、233 字节 59 个字、0 字节 0 个），组数取 (字数,1,1)。 */
static void
case_copy_words(void)
{
   const struct d3d12_fake_backend_cmd_call *dispatch;
   void *cmdbuf;
   uint64_t addr_a, addr_b;
   int n, at, i, found = 0;

   clear_state();
   CHECK(create_buffer_heap() == S_OK);
   CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
   CHECK(create_placed_buffer(res_mem_b, 0x10000) == S_OK);
   addr_a = resource_address(res_mem_a);
   addr_b = resource_address(res_mem_b);
   CHECK(addr_a != 0 && addr_b != 0);

   begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1, NULL,
              &decode_list, NULL);

   CHECK(d3d12_video_aux_copy_words(96u) == 24u);
   CHECK(d3d12_video_aux_copy_words(233u) == 59u);
   CHECK(d3d12_video_aux_copy_words(236u) == 59u);
   CHECK(d3d12_video_aux_copy_words(0u) == 0u);

   cmdbuf = d3d12_video_list_companion_cmdbuf(video_list_of(list_mem));
   CHECK(cmdbuf != NULL);

   /* 233 字节 → 59 组：一个字一组。推常量 24 字节 = 6 个双字。 */
   n = d3d12_fake_backend_cmd_call_count();
   CHECK(d3d12_video_aux_copy_words_dispatch(&dev_mem, cmdbuf, addr_a, addr_b,
                                             233u, "test copy") == S_OK);
   CHECK(count_cmd(n, "cmd:dispatch") == 1);
   at = find_cmd(n, "cmd:dispatch");
   dispatch = d3d12_fake_backend_cmd_call(at);
   CHECK(dispatch != NULL);
   if (dispatch != NULL) {
      CHECK(dispatch->cmdbuf == cmdbuf);
      CHECK(dispatch->group[0] == 59u);
      CHECK(dispatch->group[1] == 1u);
      CHECK(dispatch->group[2] == 1u);
   }
   CHECK(count_cmd(n, "cmd:bind_compute_shader") == 1);
   for (i = 0; i < d3d12_fake_backend_bind_call_count(); i++) {
      const struct d3d12_fake_backend_bind_call *bind =
         d3d12_fake_backend_bind_call(i);

      if (bind != NULL && strcmp(bind->name, "bind:cmd_push_root") == 0) {
         found = 1;
         CHECK(bind->dwords == 6u);
      }
   }
   CHECK(found == 1);

   /* 0 字节：只写详细行，不派发。 */
   CHECK(d3d12_video_aux_copy_words_dispatch(&dev_mem, cmdbuf, addr_a, addr_b,
                                             0u, "empty copy") == S_OK);
   CHECK(count_cmd(n, "cmd:dispatch") == 1);
   CHECK(count_cmd(n, "cmd:bind_compute_shader") == 1);

   /* 源不按 4 字节对齐：写一行原因、不派发。 */
   sink_reset();
   CHECK(d3d12_video_aux_copy_words_dispatch(&dev_mem, cmdbuf, addr_a + 1u,
                                             addr_b, 8u,
                                             "misaligned copy") ==
         E_INVALIDARG);
   CHECK(sink_contains("both addresses are 4-byte aligned and not 0"));
   CHECK(count_cmd(n, "cmd:dispatch") == 1);

   close_video_list(list_mem, decode_list.pfnCloseCommandList);
   end_list();
   destroy_buffer_heap();
}

/* 21. 受管期间录的查询与立即写入仍然执行；紧随其后的帧仍按判定跳过或提交。值 0 时
 * 帧跳过：统计项由 0xff 写全 0（"作业不存在"）并写一行原因；值 5 时判为不跳过。 */
static void
case_records_under_predicate(void)
{
   const struct d3d12_video_dec_cmd *frame;
   const struct d3d12_fake_backend_cmd_call *dispatch;
   void *stats_cpu;
   D3D12DDI_HCOMMANDLIST list;
   unsigned i;
   int n, at;

   /* 值 0、EQUAL_ZERO：跳过。三个入口仍然执行，帧不提交，统计项写全 0。 */
   {
      static const uint64_t values[1] = { 0u };

      clear_state();
      CHECK(create_buffer_heap() == S_OK);
      CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
      CHECK(create_placed_buffer(res_mem_b, 0x10000) == S_OK);
      CHECK(create_query_heap(heap_mem2,
                              D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) == S_OK);
      CHECK(create_query_heap(
               heap_mem, D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
               4) == S_OK);
      CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                         queue_mem) == S_OK);
      begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1,
                 NULL, &decode_list, NULL);
      fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);
      fake_heap.dev = &dev_mem;

      /* 统计项先填 0xff：执行之后变全 0 说明统计段写过它。 */
      stats_cpu = d3d12_query_heap_video_decode_stats_cpu(
         (const struct d3d12_query_heap *)heap_mem);
      CHECK(stats_cpu != NULL);
      if (stats_cpu != NULL)
         memset((uint8_t *)stats_cpu + 32u, 0xff, 32u);

      d3d12_video_aux_set_test_predicate_value(values, 1u);
      frame = record_under_predicate(heap_mem);
      CHECK(frame != NULL);
      close_video_list(list_mem, decode_list.pfnCloseCommandList);

      sink_reset();
      n = d3d12_fake_backend_cmd_call_count();
      list = list_handle_at(list_mem);
      execute_decode_batch(&list, 1);
      /* 设谓词、写入、时间戳各一段伴随段（k=1、2、3），跳过的帧一段（k=4），
       * 统计一段（k=5）。 */
      CHECK(exec_wait_x(5u, 15000));

      /* 第一段（设谓词的快照）仍然提交；另两段也各提交一次。 */
      check_segment_ops(1u);
      CHECK(video_op_count("COMPANION submit 1") == 3);
      /* 跳过之前先判谓词：8 字节的快照拷贝按整字派发 2 组。 */
      CHECK(count_cmd(n, "cmd:dispatch") == 1);
      at = find_cmd(n, "cmd:dispatch");
      dispatch = d3d12_fake_backend_cmd_call(at);
      CHECK(dispatch != NULL && dispatch->group[0] == 2u);
      /* 判定为跳过：帧不提交，统计项的 32 字节写全 0 并写一行原因。 */
      CHECK(video_op_count("SHADOW_MAIN submit") == 0);
      CHECK(frame->result.skipped == 1u);
      CHECK(frame->result.status == (uint32_t)D3D12_VIDEO_DEC_STATUS_NONE);
      CHECK(sink_contains("the frame was predicated off (skipped=1), there is "
                          "no job"));
      if (stats_cpu != NULL) {
         const uint8_t *raw = (const uint8_t *)stats_cpu + 32u;
         int all_zero = 1;

         for (i = 0; i < 32u; i++)
            if (raw[i] != 0u)
               all_zero = 0;
         CHECK(all_zero == 1);
      }
      check_stats_item(heap_mem, 1u, 0u, 0u, 0u, 0u);

      d3d12_video_aux_set_test_predicate_value(NULL, 0u);
      end_list();
      destroy_queue(queue_mem);
      destroy_query_heap(heap_mem);
      destroy_query_heap(heap_mem2);
      destroy_buffer_heap();
   }

   /* 值 5、EQUAL_ZERO：判定为不跳过。假执行器只接判定（d3d12_video_dec_run 的第 2b
    * 步同一入口），公共层不运行：这里核谓词值仍然判、结果 skipped 为 0、判为执行的那
    * 一路计数为 1。完整提交见 d3d12_video_dec_test.c 的谓词用例。 */
   {
      static const uint64_t values[1] = { 5u };

      clear_state();
      CHECK(create_buffer_heap() == S_OK);
      CHECK(create_placed_buffer(res_mem_a, 0) == S_OK);
      CHECK(create_placed_buffer(res_mem_b, 0x10000) == S_OK);
      CHECK(create_query_heap(heap_mem2,
                              D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4) == S_OK);
      CHECK(create_queue(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                         queue_mem) == S_OK);
      gate_install();
      begin_list(list_mem, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 1,
                 NULL, &decode_list, NULL);
      fake_heap_init(D3D12_VIDEO_DEC_CODEC_H264, 1920u, 1080u);
      fake_heap.dev = &dev_mem;

      d3d12_video_aux_set_test_predicate_value(values, 1u);
      frame = record_under_predicate(NULL);
      CHECK(frame != NULL);
      close_video_list(list_mem, decode_list.pfnCloseCommandList);

      n = d3d12_fake_backend_cmd_call_count();
      list = list_handle_at(list_mem);
      execute_decode_batch(&list, 1);
      /* 三段伴随段（k=1、2、3）之后，这一帧是 k=4。 */
      CHECK(exec_wait_x(4u, 15000));
      check_segment_ops(1u);
      CHECK(video_op_count("COMPANION submit 1") == 3);
      /* 判定先做：8 字节的谓词值快照按整字派发 2 组，随后判为不跳过。 */
      CHECK(count_cmd(n, "cmd:dispatch") == 1);
      at = find_cmd(n, "cmd:dispatch");
      dispatch = d3d12_fake_backend_cmd_call(at);
      CHECK(dispatch != NULL && dispatch->group[0] == 2u);
      CHECK(fake_gate_ran == 1);
      CHECK(fake_gate_submitted == 1);
      CHECK(frame->result.skipped == 0u);

      d3d12_video_aux_set_test_predicate_value(NULL, 0u);
      gate_uninstall();
      end_list();
      destroy_queue(queue_mem);
      destroy_query_heap(heap_mem2);
      destroy_buffer_heap();
   }
}

/* 另核：三张列表表的五项装的是哪个实现。 */
static void
case_tables(void)
{
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 decode_stub;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 process_stub;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 encode_stub;

   d3d12_ddi_stubs_video_decode_list(&decode_stub);
   d3d12_ddi_stubs_video_process_list(&process_stub);
   d3d12_ddi_stubs_video_encode_list(&encode_stub);

   /* 解码与编码：辅助命令的五个入口是 d3d12_video_aux.c 的实现，不再是桩。 */
   CHECK(decode_list.pfnWriteBufferImmediate ==
         d3d12_video_aux_write_buffer_immediate);
   CHECK(decode_list.pfnBeginQuery == d3d12_video_aux_begin_query);
   CHECK(decode_list.pfnEndQuery == d3d12_video_aux_end_query);
   CHECK(decode_list.pfnResolveQueryData == d3d12_video_aux_resolve_query_data);
   CHECK(decode_list.pfnSetPredication == d3d12_video_aux_set_predication);
   CHECK(encode_list.pfnWriteBufferImmediate ==
         d3d12_video_aux_write_buffer_immediate);
   CHECK(encode_list.pfnBeginQuery == d3d12_video_aux_begin_query);
   CHECK(encode_list.pfnEndQuery == d3d12_video_aux_end_query);
   CHECK(encode_list.pfnResolveQueryData == d3d12_video_aux_resolve_query_data);
   CHECK(encode_list.pfnSetPredication == d3d12_video_aux_set_predication);
   CHECK(decode_stub.pfnWriteBufferImmediate !=
         decode_list.pfnWriteBufferImmediate);
   CHECK(encode_stub.pfnEndQuery != encode_list.pfnEndQuery);

   /* 处理列表：五项直接装 3D 列表表的同名实现（谓词是 3D 的那一项）。 */
   CHECK(process_list.pfnWriteBufferImmediate ==
         d3d12_cmd_list_write_buffer_immediate);
   CHECK(process_list.pfnBeginQuery == d3d12_cmd_list_begin_query);
   CHECK(process_list.pfnEndQuery == d3d12_cmd_list_end_query);
   CHECK(process_list.pfnResolveQueryData == d3d12_cmd_list_resolve_query_data);
   CHECK(process_list.pfnSetPredication == d3d12_cmd_list_set_predication);
   CHECK(process_stub.pfnSetPredication != process_list.pfnSetPredication);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_tables();

   case_tables();
   case_decode_write_buffer_immediate();
   case_encode_write_buffer_immediate();
   case_process_write_buffer_immediate();
   case_end_query_timestamp();
   case_rejections();
   case_out_of_enum();
   case_decode_statistics_done();
   case_decode_statistics_failures();
   case_decode_statistics_stream_errors();
   case_decode_statistics_slice_errors();
   case_decode_statistics_layout_mismatch();
   case_decode_statistics_hevc();
   case_decode_statistics_without_frame();
   case_decode_statistics_wrong_list();
   case_decode_statistics_wait_failure();
   case_decode_statistics_unavailable();
   case_resolve_timestamp();
   case_resolve_decode_statistics();
   case_resolve_rejections();
   case_resolve_after_statistics();
   case_process_resolve_timestamp();
   case_timestamp_cross_list();
   case_set_predication();
   case_set_predication_rejections();
   case_copy_words();
   case_records_under_predicate();

   destroy_device();

   if (fails != 0) {
      fprintf(stderr, "d3d12_video_aux_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_video_aux_test: PASS (0 checks failed)\n");
   return 0;
}
