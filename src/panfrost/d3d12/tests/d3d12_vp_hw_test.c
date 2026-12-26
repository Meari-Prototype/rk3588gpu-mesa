/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理硬件（RGA3 与 IEP2）的单测（meson test，套件 d3d12-video，名称
 * VID-D11V-RGA (vp hw)；框架约定见 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 覆盖：
 *   1. d3d12_vp_hw_available 四组视频事实；
 *   2. d3d12_video_group_plan_build 的处理计划（双硬件、只有 IEP2、无硬件与拒绝）；
 *   3. 解码与编码计划在节点映射带 rga3/iep2 时条目不变且 companion_main 为 0；
 *   4. d3d12_video_role_name 与 d3d12_video_fence_job_of 的 HW_RGA3 / HW_IEP2；
 *   5. d3d12_queue_create 建处理队列走上下文组、建组失败回退单 PanVK 队列，以及
 *      VideoVpHw = 0 时保持单 PanVK 队列。
 *   6. 带上下文组的处理队列提交时，设备上有一条未完成的保留资源初始化点记录
 *      （队列 0xA0 点 7）：在交任何工作之前，伴随队列的上下文上 GPU 等它一次，排在
 *      第一次主线提交与段起点信号之前；同一版记录再提交一批时不再等；GPU 等待回
 *      E_FAIL 时这一批不提交，设备按移除报告。
 *   7. IEP2 执行段（编排在 vcore 的 vcore_iep2_runner）：写表与共用向量
 *      vcore_iep2_vectors.h 逐条相同、复用、反馈、失败只作废复用状态、用户序号按
 *      队列分配（两个处理器共用上下文不重号、会话重置不回到 1）、接力失败也记围栏。
 * 文档：VID-D12V
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif
#include <d3dkmthk.h>

#include "rk3588gpu_wddm.h"
#include "rockchip/vcore/vcore_c.h"

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_query_heap.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_queue_rules.h"
#include "d3d12_video_res.h"
#include "d3d12_video_vp.h"
#include "d3d12_vp_hw.h"

#include "rockchip/rga3/rga3.h"
#include "rockchip/iep2/iep2_regs.h"
#include "rockchip/iep2/iep2_session.h"
#include "rockchip/iep2/iep2_wtab.h"
#include "rockchip/vcore/vcore_rga3_route.h"
#include "rockchip/vcore/vcore_iep2_vectors.h"
#include "panfrost/lib/kmod/pan_wddm_kmod_video.h"
#include "util/u_atomic.h"

struct pan_kmod_allocator;
struct pan_kmod_dev *pan_wddm_kmod_dev_create_from_d3d12(
   void *h_rt_adapter, void *h_rt_device, const void *kt_callbacks,
   const void *adapter_callbacks, const void *core_layer_callbacks,
   uint32_t core_layer_version, void **out_xctx, uint32_t flags,
   const struct pan_kmod_allocator *allocator);
void pan_kmod_dev_destroy(struct pan_kmod_dev *dev);
void pan_wddm_xport_d3d12_ctx_free(void *xctx);
void pan_wddm_xport_d3d12_queue_begin(void *xctx, void *h_rt_command_queue);
void pan_wddm_xport_d3d12_queue_end(void *xctx);

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[64 * 1024];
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

/* ---- 假 KMT 与适配器配置 --------------------------------------------------- */

struct fake_node {
   const wchar_t *name;
   unsigned engine;
};

struct fake_vp_adapter {
   unsigned luid_low;
   unsigned node_count;
   struct fake_node nodes[8];
   int vp_hw_present;
   int vp_hw_is_dword;
   uint32_t vp_hw_dword;
   int e08_ok;
};

static struct fake_vp_adapter g_adapter;
static unsigned g_adapter_count;
static struct d3d12_video_facts_kmt g_kmt;

static NTSTATUS APIENTRY
vp_enum_adapters2(CONST D3DKMT_ENUMADAPTERS2 *e)
{
   D3DKMT_ENUMADAPTERS2 *m = (D3DKMT_ENUMADAPTERS2 *)e;
   unsigned i;

   if (m->pAdapters == NULL) {
      m->NumAdapters = (ULONG)g_adapter_count;
      return (NTSTATUS)0xC0000023L;
   }
   if (m->NumAdapters < (ULONG)g_adapter_count)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   for (i = 0; i < g_adapter_count; i++) {
      m->pAdapters[i].hAdapter = (D3DKMT_HANDLE)(i + 1);
      m->pAdapters[i].AdapterLuid.HighPart = 0;
      m->pAdapters[i].AdapterLuid.LowPart = (LONG)g_adapter.luid_low;
      m->pAdapters[i].NumOfSources = 1;
      m->pAdapters[i].bPrecisePresentRegionsPreferred = FALSE;
   }
   return 0;
}

static NTSTATUS APIENTRY
vp_query_adapter_info(CONST D3DKMT_QUERYADAPTERINFO *q)
{
   unsigned i;

   if (q->hAdapter != 1)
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

      if (ordinal >= g_adapter.node_count)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      md->NodeData.EngineType = (DXGK_ENGINE_TYPE)g_adapter.nodes[ordinal].engine;
      for (i = 0; g_adapter.nodes[ordinal].name[i] != 0 &&
                  i + 1 < DXGK_MAX_METADATA_NAME_LENGTH;
           i++)
         md->NodeData.FriendlyName[i] = (WCHAR)g_adapter.nodes[ordinal].name[i];
      md->NodeData.FriendlyName[i] = 0;
      return 0;
   }
   case KMTQAITYPE_QUERYREGISTRY: {
      D3DDDI_QUERYREGISTRY_INFO *info =
         (D3DDDI_QUERYREGISTRY_INFO *)q->pPrivateDriverData;

      if (info->QueryType != (D3DDDI_QUERYREGISTRY_TYPE)1u ||
          info->ValueType != REG_DWORD)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      if (wcscmp(info->ValueName, L"VideoVpHw") == 0) {
         if (!g_adapter.vp_hw_present)
            return (NTSTATUS)0xC0000034L;
         if (!g_adapter.vp_hw_is_dword)
            return (NTSTATUS)0xC000000DL;
         info->Status = 0;
         info->OutputValueSize = 4;
         info->OutputDword = (UINT)g_adapter.vp_hw_dword;
         return 0;
      }
      return (NTSTATUS)0xC0000034L;
   }
   default:
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   }
}

static NTSTATUS APIENTRY
vp_escape(CONST D3DKMT_ESCAPE *esc)
{
   rkgpu_esc_hdr *hdr;
   rkgpu_video_state *state;

   if (esc->hAdapter != 1 || esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE ||
       esc->hDevice != 0 || esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;

   if (!g_adapter.e08_ok)
      return (NTSTATUS)0xC0000001L;

   hdr = (rkgpu_esc_hdr *)esc->pPrivateDriverData;
   state = (rkgpu_video_state *)((unsigned char *)esc->pPrivateDriverData +
                                 RKGPU_ESC_ARGS_OFFSET);
   state->Size = 104;
   state->Version = 2;
   state->Nodes = g_adapter.node_count > 0 ? g_adapter.node_count - 1 : 0;
   state->VideoEnable = 1;
   state->Running = 1;
   hdr->args_size = 104;
   hdr->status = 0;
   return 0;
}

static NTSTATUS APIENTRY
vp_close_adapter(CONST D3DKMT_CLOSEADAPTER *c)
{
   (void)c;
   return 0;
}

/* ---- 假设备、表与队列辅助 ------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static D3D12DDIARG_OPENADAPTER open_args;
static _Alignas(16) unsigned char queue_mem[512];

static const struct d3d12_policy_input accept_input = {
   "d3d12vphwtest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
   NULL, NULL, NULL, NULL,
};
static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static void
setup_adapter(int has_rga3, int has_iep2, int vp_hw_present, uint32_t vp_hw_dword)
{
   unsigned idx = 0;

   memset(&g_adapter, 0, sizeof(g_adapter));
   g_adapter.luid_low = 0x5200;
   g_adapter.nodes[idx].name = L"Mali-G610 CSF";
   g_adapter.nodes[idx++].engine = DXGK_ENGINE_TYPE_3D;
   g_adapter.nodes[idx].name = L"VDPU381";
   g_adapter.nodes[idx++].engine = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   g_adapter.nodes[idx].name = L"VDPU981";
   g_adapter.nodes[idx++].engine = DXGK_ENGINE_TYPE_VIDEO_DECODE;
   g_adapter.nodes[idx].name = L"VEPU580";
   g_adapter.nodes[idx++].engine = DXGK_ENGINE_TYPE_VIDEO_ENCODE;
   if (has_rga3) {
      g_adapter.nodes[idx].name = L"RGA3";
      g_adapter.nodes[idx++].engine = DXGK_ENGINE_TYPE_VIDEO_PROCESSING;
   }
   if (has_iep2) {
      g_adapter.nodes[idx].name = L"IEP2";
      g_adapter.nodes[idx++].engine = DXGK_ENGINE_TYPE_VIDEO_PROCESSING;
   }
   g_adapter.node_count = idx;
   g_adapter.vp_hw_present = vp_hw_present;
   g_adapter.vp_hw_is_dword = 1;
   g_adapter.vp_hw_dword = vp_hw_dword;
   g_adapter.e08_ok = 1;
   g_adapter_count = 1;

   g_kmt.enum_adapters2 = (void *)vp_enum_adapters2;
   g_kmt.query_adapter_info = (void *)vp_query_adapter_info;
   g_kmt.escape = (void *)vp_escape;
   g_kmt.close_adapter = (void *)vp_close_adapter;
   d3d12_video_facts_set_test_kmt(&g_kmt);
   d3d12_video_facts_set_test_video_caps_env("");
}

static void
create_test_device(int has_rga3, int has_iep2, int vp_hw_present,
                   uint32_t vp_hw_dword)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   struct d3d12_ddi_tables table_list;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   d3d12_fake_backend_reset();
   sink_reset();
   setup_adapter(has_rga3, has_iep2, vp_hw_present, vp_hw_dword);

   memset(&open_args, 0, sizeof(open_args));
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(d3d12_device_create(open_args.hAdapter, &args) == S_OK);

   memset(&core_table, 0, sizeof(core_table));
   memset(&queue_table, 0, sizeof(queue_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_queue = &queue_table;
   d3d12_ddi_area_queues(&table_list);
}

static void
destroy_test_device(void)
{
   d3d12_device_destroy(make_device());
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

static HRESULT
create_process_queue(void *mem)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;

   memset(mem, 0, sizeof(queue_mem));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS;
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

/* ---- 用例 1：可用性 -------------------------------------------------------- */

static struct d3d12_video_facts
make_facts(uint32_t rga3_node, uint32_t iep2_node, int e08_ok, uint32_t vp_kind,
           uint32_t vp_value)
{
   struct d3d12_video_facts f;

   memset(&f, 0, sizeof(f));
   f.nodes_read = 1;
   f.node_ordinal[D3D12_VIDEO_UNIT_RGA3 - 1] = rga3_node;
   f.node_ordinal[D3D12_VIDEO_UNIT_IEP2 - 1] = iep2_node;
   f.e08_ok = e08_ok;
   f.e08_size = e08_ok ? 104u : 0u;
   f.e08_version = e08_ok ? 2u : 0u;
   f.e08_nodes = 5u;
   f.e08_video_enable = 1u;
   f.e08_running = 1u;
   f.vp_hw.kind = vp_kind;
   f.vp_hw.value = vp_value;
   return f;
}

static void
case_availability(void)
{
   struct d3d12_video_facts f;

   /* 1. 两个节点都在且开关不设：7、8 都可用。 */
   f = make_facts(4u, 5u, 1, (uint32_t)D3D12_VIDEO_SWITCH_MISSING, 0u);
   CHECK(d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_RGA3));
   CHECK(d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_IEP2));
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_VDPU381));
   CHECK(!d3d12_vp_hw_available(NULL, D3D12_VIDEO_UNIT_RGA3));

   /* 2. VideoVpHw = 0：7、8 都不可用。 */
   f = make_facts(4u, 5u, 1, (uint32_t)D3D12_VIDEO_SWITCH_OFF_VALUE, 0u);
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_RGA3));
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_IEP2));

   /* VideoVpHw = 1：7、8 都可用。 */
   f = make_facts(4u, 5u, 1, (uint32_t)D3D12_VIDEO_SWITCH_ON, 1u);
   CHECK(d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_RGA3));
   CHECK(d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_IEP2));

   /* 3. 只有单元 7：只有 7 可用。 */
   f = make_facts(4u, 0u, 1, (uint32_t)D3D12_VIDEO_SWITCH_MISSING, 0u);
   CHECK(d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_RGA3));
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_IEP2));

   /* 4. 读数不认：
    *    - 0xE08 不认时 IEP2 不可用（RGA3 仅按节点与开关判）；
    *    - 没有认出节点映射（nodes_read=0，节点序全 0）时两者都不可用；
    *    - VideoVpHw 非 DWORD 时按缺省放行（只有读到 DWORD = 0 才关闭）。 */
   f = make_facts(0u, 5u, 0, (uint32_t)D3D12_VIDEO_SWITCH_MISSING, 0u);
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_RGA3));
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_IEP2));

   f = make_facts(0u, 0u, 0, (uint32_t)D3D12_VIDEO_SWITCH_MISSING, 0u);
   f.nodes_read = 0;
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_RGA3));
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_IEP2));

   f = make_facts(4u, 5u, 0, (uint32_t)D3D12_VIDEO_SWITCH_WRONG_TYPE, 0u);
   CHECK(d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_RGA3));
   CHECK(!d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_IEP2));

   f = make_facts(4u, 5u, 1, (uint32_t)D3D12_VIDEO_SWITCH_WRONG_TYPE, 0u);
   CHECK(d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_RGA3));
   CHECK(d3d12_vp_hw_available(&f, D3D12_VIDEO_UNIT_IEP2));
}

/* ---- 用例 2～5：上下文组计划 ---------------------------------------------- */

static void
case_process_plans(void)
{
   struct d3d12_video_node_map nodes;
   struct d3d12_video_classes classes;
   struct d3d12_video_group_plan plan;
   const char *reason = NULL;

   memset(&classes, 0, sizeof(classes));
   classes.process_capable = 1;

   /* 2. RGA3 + IEP2。 */
   memset(&nodes, 0, sizeof(nodes));
   nodes.rga3 = 4u;
   nodes.iep2 = 5u;
   CHECK(d3d12_video_group_plan_build(
      D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, &nodes, &classes, &plan,
      &reason));
   CHECK(reason == NULL);
   CHECK(plan.count == 2u);
   CHECK(plan.companion == 1);
   CHECK(plan.companion_main == 1);
   CHECK(plan.entry[0].role == D3D12_VIDEO_ROLE_HW_RGA3);
   CHECK(plan.entry[0].node == 4u);
   CHECK(plan.entry[0].unit == D3D12_VIDEO_UNIT_RGA3);
   CHECK(plan.entry[1].role == D3D12_VIDEO_ROLE_HW_IEP2);
   CHECK(plan.entry[1].node == 5u);
   CHECK(plan.entry[1].unit == D3D12_VIDEO_UNIT_IEP2);

   /* 3. 只有 IEP2。 */
   nodes.rga3 = 0u;
   nodes.iep2 = 5u;
   CHECK(d3d12_video_group_plan_build(
      D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, &nodes, &classes, &plan,
      &reason));
   CHECK(reason == NULL);
   CHECK(plan.count == 1u);
   CHECK(plan.companion == 1);
   CHECK(plan.companion_main == 1);
   CHECK(plan.entry[0].role == D3D12_VIDEO_ROLE_HW_IEP2);
   CHECK(plan.entry[0].node == 5u);
   CHECK(plan.entry[0].unit == D3D12_VIDEO_UNIT_IEP2);

   /* 4. 无节点：收下，count=0，companion=0，companion_main=0。 */
   nodes.rga3 = 0u;
   nodes.iep2 = 0u;
   CHECK(d3d12_video_group_plan_build(
      D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, &nodes, &classes, &plan,
      &reason));
   CHECK(reason == NULL);
   CHECK(plan.count == 0u);
   CHECK(plan.companion == 0);
   CHECK(plan.companion_main == 0);

   /* process_capable 为 0：拒绝。 */
   classes.process_capable = 0;
   nodes.rga3 = 4u;
   CHECK(!d3d12_video_group_plan_build(
      D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, &nodes, &classes, &plan,
      &reason));
   CHECK(reason != NULL);
   CHECK(plan.count == 0u && plan.companion == 0 && plan.companion_main == 0);
}

static void
check_plans_equal(const struct d3d12_video_group_plan *a,
                  const struct d3d12_video_group_plan *b)
{
   uint32_t i;

   CHECK(a->count == b->count);
   CHECK(a->companion == b->companion);
   CHECK(a->companion_main == b->companion_main);
   for (i = 0; i < a->count && i < D3D12_VIDEO_GROUP_PLAN_MAX; i++) {
      CHECK(a->entry[i].role == b->entry[i].role);
      CHECK(a->entry[i].node == b->entry[i].node);
      CHECK(a->entry[i].unit == b->entry[i].unit);
   }
}

static void
case_decode_encode_plan_unchanged(void)
{
   struct d3d12_video_node_map base[2];
   struct d3d12_video_classes classes;
   size_t idx;

   memset(base, 0, sizeof(base));
   /* 1. 开发板缺省。 */
   base[0].vdpu381 = 1u;
   base[0].vdpu981 = 2u;
   base[0].vepu580 = 3u;
   /* 2. AV1 关、全部解码单元打开。 */
   base[1].vdpu381 = 1u;
   base[1].vepu580 = 2u;
   base[1].vdpu121 = 3u;
   base[1].rkjpegd = 4u;

   memset(&classes, 0, sizeof(classes));
   classes.decode_capable = 1;
   classes.encode_capable = 1;

   for (idx = 0; idx < 2; idx++) {
      struct d3d12_video_node_map with_vp = base[idx];
      struct d3d12_video_group_plan p_base, p_vp;
      const char *reason = NULL;

      with_vp.rga3 = 4u;
      with_vp.iep2 = 5u;

      CHECK(d3d12_video_group_plan_build(
         D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &base[idx], &classes,
         &p_base, &reason));
      CHECK(d3d12_video_group_plan_build(
         D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &with_vp, &classes,
         &p_vp, &reason));
      CHECK(p_base.companion_main == 0);
      check_plans_equal(&p_base, &p_vp);

      CHECK(d3d12_video_group_plan_build(
         D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, &base[idx], &classes,
         &p_base, &reason));
      CHECK(d3d12_video_group_plan_build(
         D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, &with_vp, &classes,
         &p_vp, &reason));
      CHECK(p_base.companion_main == 0);
      check_plans_equal(&p_base, &p_vp);
   }
}

/* ---- 用例 6：角色与栅栏 ---------------------------------------------------- */

static void
case_roles_and_fences(void)
{
   CHECK(strcmp(d3d12_video_role_name(D3D12_VIDEO_ROLE_HW_RGA3), "HW_RGA3") ==
         0);
   CHECK(strcmp(d3d12_video_role_name(D3D12_VIDEO_ROLE_HW_IEP2), "HW_IEP2") ==
         0);
   CHECK(d3d12_video_fence_job_of(D3D12_VIDEO_ROLE_HW_RGA3) ==
         D3D12_VIDEO_FENCE_JOB_HW_RGA3);
   CHECK(d3d12_video_fence_job_of(D3D12_VIDEO_ROLE_HW_IEP2) ==
         D3D12_VIDEO_FENCE_JOB_HW_IEP2);
}

/* ---- 用例 7～9：建处理队列与回退 ------------------------------------------- */

static void
case_process_queue_create(void)
{
   const struct d3d12_fake_backend_group_call *gcall;
   const struct d3d12_fake_backend_group_stats *stats;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   void *group;

   create_test_device(1, 1, 0, 0u);
   CHECK(create_process_queue(queue_mem) == S_OK);

   CHECK(d3d12_fake_backend_group_call_count() == 1);
   gcall = d3d12_fake_backend_group_call(0);
   CHECK(gcall != NULL);
   if (gcall != NULL) {
      CHECK(strcmp(gcall->name, "video:group_create") == 0);
      CHECK(gcall->returned);
      CHECK(gcall->plan.count == 2u);
      CHECK(gcall->plan.companion == 1);
      CHECK(gcall->plan.companion_main == 1);
      CHECK(gcall->plan.entry[0].role == D3D12_VIDEO_ROLE_HW_RGA3);
      CHECK(gcall->plan.entry[0].node == 4u);
      CHECK(gcall->plan.entry[0].unit == D3D12_VIDEO_UNIT_RGA3);
      CHECK(gcall->plan.entry[1].role == D3D12_VIDEO_ROLE_HW_IEP2);
      CHECK(gcall->plan.entry[1].node == 5u);
      CHECK(gcall->plan.entry[1].unit == D3D12_VIDEO_UNIT_IEP2);
   }

   CHECK(d3d12_fake_backend_queue_call_count() == 0);
   CHECK(d3d12_queue_is_created(q));
   group = d3d12_queue_video_group(q);
   CHECK(group != NULL);
   CHECK(d3d12_queue_backend_queue(q) == d3d12_fake_backend_group_companion(group));
   CHECK(sink_contains("role HW_RGA3"));
   CHECK(sink_contains("role HW_IEP2"));
   CHECK(sink_contains("role COMPANION"));

   destroy_queue(queue_mem);
   stats = d3d12_fake_backend_group_stats();
   CHECK(stats != NULL);
   if (stats != NULL) {
      CHECK(stats->context_creates == stats->context_destroys);
      CHECK(stats->fence_creates == stats->fence_destroys);
      CHECK(stats->companion_creates == stats->companion_destroys);
   }
   destroy_test_device();
}

static void
case_process_queue_group_fail(void)
{
   const struct d3d12_fake_backend_queue_call *qcall;
   const struct d3d12_fake_backend_group_stats *stats;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;

   create_test_device(1, 1, 0, 0u);
   d3d12_fake_backend_fail_group_create(1, E_FAIL);

   CHECK(create_process_queue(queue_mem) == S_OK);
   CHECK(sink_contains("d3d12: video-hw process queue "));
   CHECK(sink_contains("the video context group is not built"));
   CHECK(sink_contains("the queue has one PanVK queue"));

   CHECK(d3d12_fake_backend_queue_call_count() == 1);
   qcall = d3d12_fake_backend_queue_call(0);
   CHECK(qcall != NULL && strcmp(qcall->name, "queue:create") == 0);
   CHECK(d3d12_queue_is_created(q));
   CHECK(d3d12_queue_video_group(q) == NULL);
   CHECK(d3d12_queue_backend_queue(q) != NULL);

   destroy_queue(queue_mem);
   CHECK(d3d12_fake_backend_queue_call_count() == 2);
   qcall = d3d12_fake_backend_queue_call(1);
   CHECK(qcall != NULL && strcmp(qcall->name, "queue:destroy") == 0);
   stats = d3d12_fake_backend_group_stats();
   CHECK(stats != NULL && stats->context_creates == stats->context_destroys);
   destroy_test_device();
}

static void
case_process_queue_switch_zero(void)
{
   const struct d3d12_fake_backend_queue_call *qcall;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;

   create_test_device(1, 1, 1, 0u);
   CHECK(create_process_queue(queue_mem) == S_OK);

   CHECK(d3d12_fake_backend_group_call_count() == 0);
   CHECK(d3d12_fake_backend_queue_call_count() == 1);
   qcall = d3d12_fake_backend_queue_call(0);
   CHECK(qcall != NULL && strcmp(qcall->name, "queue:create") == 0);
   CHECK(d3d12_queue_is_created(q));
   CHECK(d3d12_queue_video_group(q) == NULL);
   CHECK(!sink_contains("d3d12: video-hw "));

   destroy_queue(queue_mem);
   destroy_test_device();
}

/* ---- 用例 10：VideoVpHw 读数与汇总行 --------------------------------------- */

static void
case_facts_vp_hw(void)
{
   struct d3d12_video_facts f;

   setup_adapter(1, 1, 0, 0u);
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_video_facts_read(&f);
   CHECK(f.nodes_read == 1);
   CHECK(f.node_ordinal[D3D12_VIDEO_UNIT_RGA3 - 1] == 4u);
   CHECK(f.node_ordinal[D3D12_VIDEO_UNIT_IEP2 - 1] == 5u);
   CHECK(f.vp_hw.kind == (uint32_t)D3D12_VIDEO_SWITCH_MISSING);
   CHECK(f.vp_hw.value == 0u);
   CHECK(sink_contains("RGA3=4 IEP2=5"));
   CHECK(sink_contains("video-caps-switch=off vp-hw-switch=missing(0)"));

   g_adapter.vp_hw_present = 1;
   g_adapter.vp_hw_is_dword = 1;
   g_adapter.vp_hw_dword = 0u;
   sink_reset();
   d3d12_video_facts_read(&f);
   CHECK(f.vp_hw.kind == (uint32_t)D3D12_VIDEO_SWITCH_OFF_VALUE);
   CHECK(f.vp_hw.value == 0u);
   CHECK(sink_contains("vp-hw-switch=off-value(0)"));

   g_adapter.vp_hw_dword = 1u;
   sink_reset();
   d3d12_video_facts_read(&f);
   CHECK(f.vp_hw.kind == (uint32_t)D3D12_VIDEO_SWITCH_ON);
   CHECK(f.vp_hw.value == 1u);
   CHECK(sink_contains("vp-hw-switch=on(1)"));

   g_adapter.vp_hw_dword = 2u;
   sink_reset();
   d3d12_video_facts_read(&f);
   CHECK(f.vp_hw.kind == (uint32_t)D3D12_VIDEO_SWITCH_OFF_VALUE);
   CHECK(f.vp_hw.value == 2u);
   CHECK(sink_contains("vp-hw-switch=off-value(2)"));

   g_adapter.vp_hw_is_dword = 0;
   sink_reset();
   d3d12_video_facts_read(&f);
   CHECK(f.vp_hw.kind == (uint32_t)D3D12_VIDEO_SWITCH_WRONG_TYPE);
   CHECK(f.vp_hw.value == 0u);
   CHECK(sink_contains("vp-hw-switch=wrong-type(0)"));
}

/* ---- 用例 11～18：处理列表分段与分段执行 ------------------------------- */

enum seg_trace_kind {
   SEG_TRACE_QUEUE_SUBMIT = 1,
   SEG_TRACE_GPU_SIGNAL = 2,
   SEG_TRACE_GPU_WAIT = 3,
   SEG_TRACE_GROUP_SUBMIT = 4,
   SEG_TRACE_GPU_WAIT_QUEUE = 5,
};

struct seg_trace_event {
   enum seg_trace_kind kind;
   uint32_t count;
   uint32_t init_count;
   void *cmdbufs[8];
   enum d3d12_video_role role;
   enum d3d12_video_fence_select fence;
   uint64_t value;
};

static struct seg_trace_event g_trace[64];
static uint32_t g_trace_count;
static uint64_t g_override_job_fence;
static uint32_t g_fake_cmdbuf_seq;
static struct d3d12_device_backend g_wrap_backend;
static struct d3d12_cmd_backend g_wrap_cmd;
static struct d3d12_video_backend g_wrap_video_backend;

static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 seg_cl_table;
static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 seg_vp_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 seg_vq_table;

/* RGA3 用例对视频后端 S1 map32 与 group_submit 写的只读/注错钩子（放在本测试的
 * 包装子表上，不改 d3d12_fake_backend.c）。 */
struct rga3_test_map_rule {
   D3DKMT_HANDLE alloc;
   HRESULT hr;
   uint64_t va;
};

static struct rga3_test_map_rule g_map_rules[4];
static uint32_t g_map_rule_count;
static HRESULT g_wrap_group_submit_rga3_hr = S_OK;
static RKG_VID_SUB_PRIV g_last_rga3_priv;
static uint32_t g_last_rga3_priv_bytes;
static uint32_t g_rga3_group_submit_calls;

static const struct d3d12_resource *g_rgb_sub_surfs[8];
static uint32_t g_rgb_sub_surf_count;
static D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 rga3_vid_dev_table;

static void
trace_reset(void)
{
   memset(g_trace, 0, sizeof(g_trace));
   g_trace_count = 0;
   g_override_job_fence = 0;
   g_fake_cmdbuf_seq = 0;
   memset(g_map_rules, 0, sizeof(g_map_rules));
   g_map_rule_count = 0;
   g_wrap_group_submit_rga3_hr = S_OK;
   memset(&g_last_rga3_priv, 0, sizeof(g_last_rga3_priv));
   g_last_rga3_priv_bytes = 0;
   g_rga3_group_submit_calls = 0;
}

static HRESULT
wrap_cmdbuf_acquire(struct d3d12_device *dev, void *pool, void *reuse,
                    void **out_cmdbuf)
{
   HRESULT hr = d3d12_fake_backend_table()->cmd->cmdbuf_acquire(dev, pool, reuse,
                                                           out_cmdbuf);

   if (SUCCEEDED(hr) && reuse == NULL && out_cmdbuf != NULL)
      *out_cmdbuf = (void *)(uintptr_t)(0xCB000000u + ++g_fake_cmdbuf_seq);
   return hr;
}

static HRESULT
wrap_queue_submit(struct d3d12_device *dev, void *queue,
                  void *const *init_query_pools,
                  uint32_t init_query_pool_count, void *const *cmdbufs,
                  uint32_t count, uint64_t *out_point)
{
   if (g_trace_count < 64u) {
      struct seg_trace_event *e = &g_trace[g_trace_count++];
      uint32_t i;

      e->kind = SEG_TRACE_QUEUE_SUBMIT;
      e->count = count;
      e->init_count = init_query_pool_count;
      for (i = 0; i < count && i < 8u; i++)
         e->cmdbufs[i] = cmdbufs[i];
   }
   return d3d12_fake_backend_table()->queue_submit(
      dev, queue, init_query_pools, init_query_pool_count, cmdbufs, count,
      out_point);
}

static HRESULT
wrap_group_gpu_signal(void *group, enum d3d12_video_role role,
                      enum d3d12_video_fence_select which_fence,
                      uint64_t value)
{
   if (g_trace_count < 64u) {
      struct seg_trace_event *e = &g_trace[g_trace_count++];

      e->kind = SEG_TRACE_GPU_SIGNAL;
      e->role = role;
      e->fence = which_fence;
      e->value = value;
   }
   return d3d12_fake_backend_table()->video->group_gpu_signal(
      group, role, which_fence, value);
}

/* IEP2 接力失败的注入：只在等 HW_IEP2 作业栅栏（d3d12_video_exec_join 的那一次）时
 * 回这个失败码，别的等待（段起点等）照常转给假后端。iep2_exec_setup_device 清零。 */
static HRESULT g_iep2_join_inject_hr;

static HRESULT
wrap_group_gpu_wait(void *group, enum d3d12_video_role role,
                    enum d3d12_video_fence_select which_fence, uint64_t value)
{
   if (g_trace_count < 64u) {
      struct seg_trace_event *e = &g_trace[g_trace_count++];

      e->kind = SEG_TRACE_GPU_WAIT;
      e->role = role;
      e->fence = which_fence;
      e->value = value;
   }
   if (which_fence == D3D12_VIDEO_FENCE_JOB_HW_IEP2 &&
       FAILED(g_iep2_join_inject_hr))
      return g_iep2_join_inject_hr;
   return d3d12_fake_backend_table()->video->group_gpu_wait(group, role,
                                                            which_fence, value);
}

static HRESULT
wrap_group_gpu_wait_queue(void *group, enum d3d12_video_role role,
                          void *backend_queue, uint64_t point)
{
   if (g_trace_count < 64u) {
      struct seg_trace_event *e = &g_trace[g_trace_count++];

      e->kind = SEG_TRACE_GPU_WAIT_QUEUE;
      e->role = role;
      e->cmdbufs[0] = backend_queue;
      e->value = point;
   }
   return d3d12_fake_backend_table()->video->group_gpu_wait_queue(
      group, role, backend_queue, point);
}

static HRESULT
wrap_group_submit(void *group, enum d3d12_video_role role, const void *table,
                  uint32_t table_bytes, uint32_t frame, const char *tag,
                  uint64_t *out_fence)
{
   uint64_t dummy = 0;
   HRESULT hr;

   if (g_trace_count < 64u) {
      struct seg_trace_event *e = &g_trace[g_trace_count++];

      e->kind = SEG_TRACE_GROUP_SUBMIT;
      e->role = role;
   }
   if (role == D3D12_VIDEO_ROLE_HW_RGA3) {
      g_rga3_group_submit_calls++;
      if (table != NULL && table_bytes == sizeof(g_last_rga3_priv)) {
         g_last_rga3_priv = *(const RKG_VID_SUB_PRIV *)table;
         g_last_rga3_priv_bytes = table_bytes;
      }
      if (FAILED(g_wrap_group_submit_rga3_hr))
         return g_wrap_group_submit_rga3_hr;
   }
   hr = d3d12_fake_backend_table()->video->group_submit(
      group, role, table, table_bytes, frame, tag,
      out_fence != NULL ? out_fence : &dummy);
   if (SUCCEEDED(hr) && g_override_job_fence != 0 && out_fence != NULL)
      *out_fence = g_override_job_fence;
   return hr;
}

/* 命令缓冲上录进的派发趟数：假后端的命令调用记录按命令缓冲归类。 */
static unsigned
dispatch_count_for_cmdbuf(const void *cmdbuf)
{
   int i, n = d3d12_fake_backend_cmd_call_count();
   unsigned count = 0u;

   for (i = 0; i < n; ++i) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && c->cmdbuf == cmdbuf && c->name != NULL &&
          strcmp(c->name, "cmd:dispatch") == 0)
         count++;
   }
   return count;
}

struct vp_test_objs {
   void *pool_mem;
   void *rec_mem;
   void *list_mem;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDLIST hList;
};

static void
seg_setup_device(int has_rga3, int has_iep2, int vp_hw_present,
                 uint32_t vp_hw_dword, bool install_trace)
{
   struct d3d12_ddi_tables tables;

   memset(d3d12_vp_hw_table, 0, sizeof(d3d12_vp_hw_table));
   trace_reset();
   create_test_device(has_rga3, has_iep2, vp_hw_present, vp_hw_dword);

   if (install_trace) {
      g_wrap_backend = *d3d12_fake_backend_table();
      g_wrap_video_backend = *d3d12_fake_backend_table()->video;
      g_wrap_video_backend.group_gpu_signal = wrap_group_gpu_signal;
      g_wrap_video_backend.group_gpu_wait = wrap_group_gpu_wait;
      g_wrap_video_backend.group_submit = wrap_group_submit;
      g_wrap_video_backend.group_gpu_wait_queue = wrap_group_gpu_wait_queue;
      g_wrap_cmd = *g_wrap_backend.cmd;
      g_wrap_cmd.cmdbuf_acquire = wrap_cmdbuf_acquire;
      g_wrap_backend.cmd = &g_wrap_cmd;
      g_wrap_backend.queue_submit = wrap_queue_submit;
      g_wrap_backend.video = &g_wrap_video_backend;
      dev_mem.backend = &g_wrap_backend;
   }

   memset(&seg_cl_table, 0, sizeof(seg_cl_table));
   d3d12_ddi_stubs_video_process_list(&seg_vp_table);
   memset(&seg_vq_table, 0, sizeof(seg_vq_table));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
   tables.command_list = &seg_cl_table;
   d3d12_ddi_area_command_lists(&tables);
   d3d12_ddi_area_queries(&tables);

   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
   tables.video_process_list = &seg_vp_table;
   tables.video_queue = &seg_vq_table;
   tables.video_queue_type = D3D12_DDI_VIDEO_QUEUE_PROCESS;
   d3d12_ddi_area_video(&tables);
}

static void
seg_teardown_device(void)
{
   memset(d3d12_vp_hw_table, 0, sizeof(d3d12_vp_hw_table));
   dev_mem.backend = d3d12_fake_backend_table();
   d3d12_fake_backend_install();
   destroy_test_device();
}

static void
vp_objs_begin(struct vp_test_objs *o)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 rec_args;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(o, 0, sizeof(*o));
   o->pool_mem = calloc(1, d3d12_cmd_pool_private_size());
   o->rec_mem = calloc(1, d3d12_cmd_recorder_private_size());
   o->list_mem = calloc(1, d3d12_cmd_list_private_size());
   CHECK(o->pool_mem != NULL && o->rec_mem != NULL && o->list_mem != NULL);

   o->hPool.pDrvPrivate = o->pool_mem;
   o->hRecorder.pDrvPrivate = o->rec_mem;
   o->hList.pDrvPrivate = o->list_mem;

   memset(&pool_args, 0, sizeof(pool_args));
   pool_args.PoolFlags = 0;
   CHECK(core_table.pfnCreateCommandPool(make_device(), &pool_args, o->hPool) ==
         S_OK);

   memset(&rec_args, 0, sizeof(rec_args));
   rec_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS;
   CHECK(core_table.pfnCreateCommandRecorder(make_device(), &rec_args,
                                             o->hRecorder) == S_OK);
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(),
                                                       o->hRecorder, o->hPool);

   memset(&list_args, 0, sizeof(list_args));
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS;
   list_args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   CHECK(core_table.pfnCreateCommandList(make_device(), &list_args, o->hList,
                                         hRTList) == S_OK);

   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder = o->hRecorder;
   seg_vp_table.pfnResetCommandList(o->hList, &reset_args);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)o->list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
vp_objs_end(struct vp_test_objs *o)
{
   core_table.pfnDestroyCommandList(make_device(), o->hList);
   core_table.pfnDestroyCommandRecorder(make_device(), o->hRecorder);
   core_table.pfnDestroyCommandPool(make_device(), o->hPool);
   free(o->list_mem);
   free(o->rec_mem);
   free(o->pool_mem);
}

static void
record_uav_barrier(D3D12DDI_HCOMMANDLIST hList)
{
   D3D12DDIARG_RESOURCE_BARRIER_0022 b;

   memset(&b, 0, sizeof(b));
   b.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
   seg_vp_table.pfnResourceBarrier(hList, 1, &b);
}

static void
record_segmented_list(struct vp_test_objs *o, const void *proc,
                      uint32_t payload_tag, void **out_a, void **out_b,
                      void **out_c)
{
   void *fb = NULL;
   const struct d3d12_queue_submittable *sub;

   record_uav_barrier(o->hList);
   CHECK(d3d12_vp_hw_seg_begin(o->hList, D3D12_VP_HW_RGA3, proc, &payload_tag,
                               sizeof(payload_tag), &fb) == S_OK);
   CHECK(fb != NULL);
   record_uav_barrier(o->hList);
   CHECK(d3d12_vp_hw_seg_end(o->hList) == S_OK);
   record_uav_barrier(o->hList);
   seg_vp_table.pfnCloseCommandList(o->hList);

   sub = (const struct d3d12_queue_submittable *)o->list_mem;
   CHECK(sub->closed);
   if (out_a != NULL && sub->cmdbuf_count >= 1u)
      *out_a = sub->cmdbufs[0];
   if (out_c != NULL && sub->cmdbuf_count >= 2u)
      *out_c = sub->cmdbufs[1];
   if (out_b != NULL)
      *out_b = fb;
}

static uint32_t g_fake_run_calls;
static HRESULT g_fake_run_hr;
static uint32_t g_fake_run_frame;

static HRESULT
fake_hw_run_submit_and_join(struct d3d12_video_exec *ex,
                            const struct d3d12_vp_hw_seg *s)
{
   RKG_VID_SUB_PRIV table;
   uint64_t fence = 0;
   HRESULT hr;

   (void)s;
   g_fake_run_calls++;
   memset(&table, 0, sizeof(table));
   hr = d3d12_video_exec_submit(ex, D3D12_VIDEO_ROLE_HW_RGA3, &table,
                                sizeof(table), g_fake_run_frame++, "vp-rga3",
                                &fence);
   if (FAILED(hr))
      return hr;
   return d3d12_video_exec_join(ex, D3D12_VIDEO_ROLE_HW_RGA3, fence);
}

static HRESULT
fake_hw_run_fixed_hr(struct d3d12_video_exec *ex,
                     const struct d3d12_vp_hw_seg *s)
{
   (void)ex;
   (void)s;
   g_fake_run_calls++;
   return g_fake_run_hr;
}

static int
count_error_cbs(void)
{
   int i, n = 0;

   for (i = 0; i < d3d12_fake_rt_record_count(&rt); i++) {
      if (strcmp(d3d12_fake_rt_record(&rt, i)->name, "pfnSetErrorCb") == 0)
         n++;
   }
   return n;
}

static HRESULT
last_error_cb(void)
{
   int i;

   for (i = d3d12_fake_rt_record_count(&rt) - 1; i >= 0; i--) {
      const struct d3d12_fake_rt_record *r = d3d12_fake_rt_record(&rt, i);

      if (strcmp(r->name, "pfnSetErrorCb") == 0)
         return r->hr;
   }
   return S_OK;
}

static void
case_seg_record_and_reset(void)
{
   struct vp_test_objs o;
   void *a = NULL, *b = NULL, *c = NULL;
   const struct d3d12_queue_submittable *sub;
   const void *proc = (const void *)(uintptr_t)0xCAFE0001u;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   uint32_t payload = 0x12345678u;

   seg_setup_device(1, 1, 0, 0u, true);
   vp_objs_begin(&o);

   record_segmented_list(&o, proc, payload, &a, &b, &c);
   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->cmdbuf_count == 2u);
   CHECK(sub->cmdbufs[0] == a);
   CHECK(sub->cmdbufs[1] == c);
   CHECK(sub->vp_hw_seg_count == 1u);
   CHECK(sub->vp_hw_segs != NULL);
   if (sub->vp_hw_segs != NULL && sub->vp_hw_segs[0] != NULL) {
      const struct d3d12_vp_hw_seg *seg = sub->vp_hw_segs[0];

      CHECK(seg->kind == D3D12_VP_HW_RGA3);
      CHECK(seg->proc == proc);
      CHECK(seg->before == 1u);
      CHECK(seg->fallback_cmdbuf == b);
      CHECK(seg->rec_bytes == sizeof(payload));
      CHECK(seg->rec != NULL &&
            memcmp(seg->rec, &payload, sizeof(payload)) == 0);
   }
   CHECK(a != NULL && b != NULL && c != NULL);
   CHECK(a != b && b != c && a != c);

   /* 复位：回到单槽主线，没有段。 */
   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder = o.hRecorder;
   seg_vp_table.pfnResetCommandList(o.hList, &reset_args);
   record_uav_barrier(o.hList);
   seg_vp_table.pfnCloseCommandList(o.hList);
   CHECK(sub->closed);
   CHECK(sub->cmdbuf_count == 1u);
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->vp_hw_segs == NULL);

   vp_objs_end(&o);
   seg_teardown_device();
}

static void
case_seg_execute_order(void)
{
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   void *a = NULL, *b = NULL, *c = NULL;

   seg_setup_device(1, 1, 0, 0u, true);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   record_segmented_list(&o, (const void *)(uintptr_t)0x1001u, 1u, &a, &b, &c);

   d3d12_vp_hw_table[D3D12_VP_HW_RGA3].run = fake_hw_run_submit_and_join;
   g_fake_run_calls = 0;
   g_fake_run_frame = 0;
   g_override_job_fence = 7u;
   trace_reset();
   g_override_job_fence = 7u;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);

   CHECK(g_fake_run_calls == 1u);
   CHECK(d3d12_queue_submissions(q) == 1u);
   CHECK(d3d12_queue_last_point(q) != 0u);
   CHECK(g_trace_count == 6u);
   if (g_trace_count == 6u) {
      CHECK(g_trace[0].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[0].count == 1u && g_trace[0].cmdbufs[0] == a);
      CHECK(g_trace[1].kind == SEG_TRACE_GPU_SIGNAL &&
            g_trace[1].role == D3D12_VIDEO_ROLE_COMPANION &&
            g_trace[1].fence == D3D12_VIDEO_FENCE_SEG_START &&
            g_trace[1].value == 1u);
      CHECK(g_trace[2].kind == SEG_TRACE_GPU_WAIT &&
            g_trace[2].role == D3D12_VIDEO_ROLE_HW_RGA3 &&
            g_trace[2].fence == D3D12_VIDEO_FENCE_SEG_START &&
            g_trace[2].value == 1u);
      CHECK(g_trace[3].kind == SEG_TRACE_GROUP_SUBMIT &&
            g_trace[3].role == D3D12_VIDEO_ROLE_HW_RGA3);
      CHECK(g_trace[4].kind == SEG_TRACE_GPU_WAIT &&
            g_trace[4].role == D3D12_VIDEO_ROLE_COMPANION &&
            g_trace[4].fence == D3D12_VIDEO_FENCE_JOB_HW_RGA3 &&
            g_trace[4].value == 7u);
      CHECK(g_trace[5].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[5].count == 1u && g_trace[5].cmdbufs[0] == c);
   }

   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

/* 设备上放一条初始化点记录（与 d3d12_reserved.c 写记录同一做法）与摘掉全部记录。 */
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

static void
case_seg_execute_init_wait(void)
{
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   void *const queue_a = (void *)(uintptr_t)0xA0u;
   void *a = NULL, *b = NULL, *c = NULL;

   seg_setup_device(1, 1, 0, 0u, true);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   record_segmented_list(&o, (const void *)(uintptr_t)0x1001u, 1u, &a, &b, &c);
   d3d12_vp_hw_table[D3D12_VP_HW_RGA3].run = fake_hw_run_submit_and_join;
   g_fake_run_calls = 0;
   g_override_job_fence = 7u;
   init_record_put(queue_a, 7u);
   d3d12_fake_backend_set_completed_point(0u);
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;

   /* 第一批：伴随队列先等（0xA0，7），再交主线片段 a、信号段起点。 */
   trace_reset();
   g_override_job_fence = 7u;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);
   CHECK(g_trace_count == 7u);
   if (g_trace_count == 7u) {
      CHECK(g_trace[0].kind == SEG_TRACE_GPU_WAIT_QUEUE &&
            g_trace[0].role == D3D12_VIDEO_ROLE_COMPANION &&
            g_trace[0].cmdbufs[0] == queue_a && g_trace[0].value == 7u);
      CHECK(g_trace[1].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[1].cmdbufs[0] == a);
      CHECK(g_trace[2].kind == SEG_TRACE_GPU_SIGNAL &&
            g_trace[2].role == D3D12_VIDEO_ROLE_COMPANION &&
            g_trace[2].fence == D3D12_VIDEO_FENCE_SEG_START);
   }
   CHECK(d3d12_queue_submissions(q) == 1u);

   /* 第二批：同一版记录已在伴随队列上等过，不再等。 */
   trace_reset();
   g_override_job_fence = 7u;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);
   CHECK(g_trace_count == 6u);
   CHECK(g_trace_count == 0u || g_trace[0].kind == SEG_TRACE_QUEUE_SUBMIT);
   CHECK(d3d12_queue_submissions(q) == 2u);

   /* 新的一版记录、GPU 等待失败：这一批什么都不交，设备按移除报告一次。 */
   init_record_put(queue_a, 9u);
   d3d12_fake_backend_fail_video_gpu_wait_queue(E_FAIL);
   trace_reset();
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);
   CHECK(g_trace_count == 1u && g_trace[0].kind == SEG_TRACE_GPU_WAIT_QUEUE &&
         g_trace[0].value == 9u);
   CHECK(d3d12_queue_submissions(q) == 2u);
   CHECK(d3d12_device_is_removed(&dev_mem));
   d3d12_fake_backend_fail_video_gpu_wait_queue(S_OK);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   init_record_clear();

   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

static void
case_seg_fallback_with_group(void)
{
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   struct d3d12_vp_hw_totals totals;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   void *a = NULL, *b = NULL, *c = NULL;

   seg_setup_device(1, 1, 0, 0u, true);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   record_segmented_list(&o, (const void *)(uintptr_t)0x1002u, 2u, &a, &b, &c);

   d3d12_vp_hw_table[D3D12_VP_HW_RGA3].run = fake_hw_run_fixed_hr;
   g_fake_run_calls = 0;
   g_fake_run_hr = S_FALSE;
   trace_reset();

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);

   CHECK(g_fake_run_calls == 1u);
   CHECK(d3d12_queue_submissions(q) == 1u);
   CHECK(g_trace_count == 3u);
   if (g_trace_count == 3u) {
      CHECK(g_trace[0].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[0].count == 1u && g_trace[0].cmdbufs[0] == a);
      CHECK(g_trace[1].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[1].count == 1u && g_trace[1].cmdbufs[0] == b);
      CHECK(g_trace[2].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[2].count == 1u && g_trace[2].cmdbufs[0] == c);
   }
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.fallback == 1u);

   sink_reset();
   destroy_queue(queue_mem);
   CHECK(sink_contains("d3d12: video-hw totals queue="));
   CHECK(sink_contains("rga3-segs=0 iep2-runs=0 iep2-reuse=0 fallback=1"));

   vp_objs_end(&o);
   seg_teardown_device();
}

static void
case_seg_no_group(void)
{
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   struct d3d12_vp_hw_totals totals;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   void *a = NULL, *b = NULL, *c = NULL;

   /* VideoVpHw = 0 使处理队列不建上下文组（只有一条 PanVK 队列）。 */
   seg_setup_device(1, 1, 1, 0u, true);
   CHECK(create_process_queue(queue_mem) == S_OK);
   CHECK(d3d12_queue_video_group(q) == NULL);
   vp_objs_begin(&o);
   record_segmented_list(&o, (const void *)(uintptr_t)0x1003u, 3u, &a, &b, &c);

   d3d12_vp_hw_table[D3D12_VP_HW_RGA3].run = fake_hw_run_submit_and_join;
   g_fake_run_calls = 0;
   trace_reset();
   sink_reset();

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);

   CHECK(g_fake_run_calls == 0u);
   CHECK(d3d12_queue_submissions(q) == 1u);
   CHECK(g_trace_count == 1u);
   if (g_trace_count == 1u) {
      CHECK(g_trace[0].kind == SEG_TRACE_QUEUE_SUBMIT);
      CHECK(g_trace[0].count == 3u);
      CHECK(g_trace[0].cmdbufs[0] == a);
      CHECK(g_trace[0].cmdbufs[1] == b);
      CHECK(g_trace[0].cmdbufs[2] == c);
   }
   CHECK(sink_contains("no-context"));
   CHECK(sink_count("no-context") == 1);

   /* 同一队列再执行一次：no-context 仍只有一行。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);
   CHECK(sink_count("no-context") == 1);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.fallback == 2u);

   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

static void
case_seg_fail_stops(void)
{
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   void *a = NULL, *b = NULL, *c = NULL;

   seg_setup_device(1, 1, 0, 0u, true);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   record_segmented_list(&o, (const void *)(uintptr_t)0x1004u, 4u, &a, &b, &c);

   d3d12_vp_hw_table[D3D12_VP_HW_RGA3].run = fake_hw_run_fixed_hr;
   g_fake_run_calls = 0;
   g_fake_run_hr = DXGI_ERROR_DEVICE_REMOVED;
   trace_reset();
   d3d12_fake_rt_reset_records(&rt);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);

   CHECK(g_fake_run_calls == 1u);
   CHECK(g_trace_count == 1u);
   if (g_trace_count == 1u) {
      CHECK(g_trace[0].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[0].count == 1u && g_trace[0].cmdbufs[0] == a);
   }
   CHECK(d3d12_queue_submissions(q) == 0u);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(count_error_cbs() == 1);
   CHECK(last_error_cb() == D3DDDIERR_DEVICEREMOVED);

   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

static void
case_unsegmented_query_heap_unchanged(void)
{
   struct vp_test_objs o;
   void *heap_mem;
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 heap_args;
   D3D12DDI_HQUERYHEAP hHeap;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   const struct d3d12_queue_submittable *sub;
   void *a = NULL, *b = NULL, *c = NULL;

   seg_setup_device(1, 1, 0, 0u, true);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);

   heap_mem = calloc(1, d3d12_query_heap_private_size());
   CHECK(heap_mem != NULL);
   memset(&heap_args, 0, sizeof(heap_args));
   /* 管线统计堆：首次提交时要初始化查询池（时间戳堆不需要，解析读建堆时清零的
    * 内联缓冲），用它核查询堆的登记与初始化的位置。 */
   heap_args.Type = D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS;
   heap_args.Count = 8u;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   CHECK(core_table.pfnCreateQueryHeap(make_device(), &heap_args, hHeap) ==
         S_OK);

   /* 单命令缓冲路径（无段）含一个查询堆：与起点相同，一次 queue_submit 且
    * init_query_pool_count == 1。 */
   seg_vp_table.pfnBeginQuery(o.hList, hHeap,
                              D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0u);
   seg_vp_table.pfnEndQuery(o.hList, hHeap,
                            D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0u);
   seg_vp_table.pfnCloseCommandList(o.hList);
   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->cmdbuf_count == 1u);
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->query_heap_count == 1u);

   trace_reset();
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);
   CHECK(g_trace_count == 1u);
   if (g_trace_count == 1u) {
      CHECK(g_trace[0].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[0].count == 1u && g_trace[0].init_count == 1u);
   }

   /* 换新查询堆再测一次：在段切换之后查询堆登记仍保留，且初始化只放在第
    * 一次 queue_submit。 */
   core_table.pfnDestroyQueryHeap(make_device(), hHeap);
   memset(heap_mem, 0, d3d12_query_heap_private_size());
   CHECK(core_table.pfnCreateQueryHeap(make_device(), &heap_args, hHeap) ==
         S_OK);
   {
      D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;

      memset(&reset_args, 0, sizeof(reset_args));
      reset_args.hDrvCommandRecorder = o.hRecorder;
      seg_vp_table.pfnResetCommandList(o.hList, &reset_args);
   }
   seg_vp_table.pfnBeginQuery(o.hList, hHeap,
                              D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0u);
   seg_vp_table.pfnEndQuery(o.hList, hHeap,
                            D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0u);
   record_segmented_list(&o, (const void *)(uintptr_t)0x1005u, 5u, &a, &b, &c);
   CHECK(sub->query_heap_count == 1u);
   d3d12_vp_hw_table[D3D12_VP_HW_RGA3].run = fake_hw_run_submit_and_join;
   trace_reset();
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1, &o.hList);
   CHECK(g_trace_count == 6u);
   if (g_trace_count == 6u) {
      CHECK(g_trace[0].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[0].init_count == 1u && g_trace[0].cmdbufs[0] == a);
      CHECK(g_trace[5].kind == SEG_TRACE_QUEUE_SUBMIT &&
            g_trace[5].init_count == 0u && g_trace[5].cmdbufs[0] == c);
   }

   core_table.pfnDestroyQueryHeap(make_device(), hHeap);
   free(heap_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

struct queue_gone_probe {
   void *last_group;
   uint32_t calls;
};

static void
on_queue_gone(void *group, void *user)
{
   struct queue_gone_probe *p = (struct queue_gone_probe *)user;

   p->last_group = group;
   p->calls++;
}

static void
case_queue_gone_hook(void)
{
   struct queue_gone_probe probe;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   void *group;

   memset(&probe, 0, sizeof(probe));
   seg_setup_device(1, 1, 0, 0u, false);
   CHECK(create_process_queue(queue_mem) == S_OK);
   group = d3d12_queue_video_group(q);
   CHECK(group != NULL);

   CHECK(d3d12_vp_hw_queue_gone_register(on_queue_gone, &probe));
   destroy_queue(queue_mem);
   CHECK(probe.calls == 1u);
   CHECK(probe.last_group == group);
   d3d12_vp_hw_queue_gone_unregister(on_queue_gone, &probe);

   seg_teardown_device();
}

/* ---- RGA3 录制期预判与执行期提交、回退单测 -------------------------------- */

#define T28_DXGI_NV12 103u
#define T28_DXGI_BGRA 87u
#define T28_CS_RGB_FULL_G22_P709 0u
#define T28_CS_YCBCR_STUDIO_G22_P709 8u

struct rga3_test_surf {
   void *heap_mem;
   struct d3d12_resource res;
   D3DKMT_HANDLE alloc;
};

static HRESULT
hw_wrap_map32(struct d3d12_device *dev, D3DKMT_HANDLE allocation,
              uint64_t bytes, uint64_t *out_va32)
{
   uint32_t i;

   for (i = 0u; i < g_map_rule_count; ++i) {
      if (g_map_rules[i].alloc == allocation) {
         if (out_va32 != NULL)
            *out_va32 = SUCCEEDED(g_map_rules[i].hr) ? g_map_rules[i].va : 0u;
         return g_map_rules[i].hr;
      }
   }
   return d3d12_fake_backend_table()->video->map32(dev, allocation, bytes,
                                                   out_va32);
}

static HRESULT
hw_wrap_image_subresource(struct d3d12_device *dev, void *image, unsigned plane,
                          unsigned mip_level, unsigned array_layer,
                          struct d3d12_texture_subresource_info *out_info)
{
   uint32_t i;

   (void)plane;
   (void)mip_level;
   (void)array_layer;
   for (i = 0u; i < g_rgb_sub_surf_count; ++i) {
      if (image == (const void *)g_rgb_sub_surfs[i] && out_info != NULL) {
         const struct d3d12_resource *res = g_rgb_sub_surfs[i];
         uint32_t pitch = (uint32_t)res->desc.Width * 4u;

         memset(out_info, 0, sizeof(*out_info));
         out_info->row_pitch = pitch;
         out_info->size = (uint64_t)pitch * res->desc.Height;
         out_info->depth_pitch = out_info->size;
         out_info->array_pitch = out_info->size;
         return S_OK;
      }
   }
   return d3d12_fake_backend_table()->image_subresource(
      dev, image, plane, mip_level, array_layer, out_info);
}

static void
rga3_setup_device(int has_rga3, int has_iep2, int vp_hw_present,
                  uint32_t vp_hw_dword)
{
   struct d3d12_ddi_tables tables;

   g_rgb_sub_surf_count = 0u;
   memset(g_rgb_sub_surfs, 0, sizeof(g_rgb_sub_surfs));
   seg_setup_device(has_rga3, has_iep2, vp_hw_present, vp_hw_dword, true);
   d3d12_vp_hw_rga3_register();

   g_wrap_video_backend.map32 = hw_wrap_map32;
   g_wrap_backend.image_subresource = hw_wrap_image_subresource;

   d3d12_ddi_stubs_video_device(&rga3_vid_dev_table);
   memset(&tables, 0, sizeof(tables));
   tables.video_device = &rga3_vid_dev_table;
   d3d12_ddi_area_video(&tables);
}

static void
rga3_map_rule_set(D3DKMT_HANDLE alloc, HRESULT hr, uint64_t va)
{
   CHECK(g_map_rule_count < 4u);
   if (g_map_rule_count < 4u) {
      g_map_rules[g_map_rule_count].alloc = alloc;
      g_map_rules[g_map_rule_count].hr = hr;
      g_map_rules[g_map_rule_count].va = va;
      g_map_rule_count++;
   }
}

static void
rga3_surf_init(struct rga3_test_surf *s, DXGI_FORMAT fmt, uint32_t w,
               uint32_t h, uint64_t addr, uint64_t c_offset_override)
{
   D3D12DDIARG_CREATEHEAP_0001 hd;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;

   memset(s, 0, sizeof(*s));
   s->heap_mem = calloc(1, d3d12_heap_private_size());
   CHECK(s->heap_mem != NULL);

   memset(&hd, 0, sizeof(hd));
   hd.ByteSize = 16u * 1024u * 1024u;
   hd.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   hd.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   hd.CreationNodeMask = 1u;
   hd.VisibleNodeMask = 1u;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   hHeap.pDrvPrivate = s->heap_mem;
   hRTHeap.handle = s->heap_mem;
   CHECK(d3d12_heap_create(make_device(), hHeap, hRTHeap, &hd) == S_OK);
   s->alloc = d3d12_heap_allocation((struct d3d12_heap *)s->heap_mem);
   CHECK(s->alloc != 0u);

   s->res.type = D3D12DDI_RT_TEXTURE2D;
   s->res.heap = (struct d3d12_heap *)s->heap_mem;
   s->res.texture.image = &s->res;
   s->res.texture.format = fmt;
   s->res.texture.layout = D3D12_IMAGE_LAYOUT_LINEAR;
   s->res.texture.subresource_count = 1u;
   s->res.desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   s->res.desc.Format = fmt;
   s->res.desc.Width = w;
   s->res.desc.Height = h;
   s->res.desc.MipLevels = 1u;
   s->res.desc.DepthOrArraySize = 1u;
   s->res.address = addr;
   s->res.size = 16u * 1024u * 1024u;

   if (fmt == (DXGI_FORMAT)T28_DXGI_NV12) {
      struct d3d12_video_res_layout layout;

      memset(&layout, 0, sizeof(layout));
      CHECK(d3d12_video_res_layout_fill(fmt, w, h, 1u,
                                        D3D12_VIDEO_RES_KIND_PLAIN, &layout));
      if (c_offset_override != 0u) {
         layout.row_pitch = w;
         layout.plane_offset[1] = c_offset_override;
      }
      d3d12_video_res_cache_set(&s->res.texture.video, &layout);
   } else {
      CHECK(g_rgb_sub_surf_count < 8u);
      g_rgb_sub_surfs[g_rgb_sub_surf_count++] = &s->res;
   }
}

static void
rga3_surf_destroy(struct rga3_test_surf *s)
{
   D3D12DDI_HHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = s->heap_mem;
   if (s->heap_mem != NULL) {
      d3d12_heap_destroy(make_device(), hHeap);
      free(s->heap_mem);
      s->heap_mem = NULL;
   }
}

static struct d3d12_video_processor *
rga3_create_proc(void **out_mem, uint32_t in_fmt, uint32_t in_cs,
                 uint32_t out_fmt, uint32_t out_cs, uint32_t w, uint32_t h)
{
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 args;
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 stream_desc;
   D3D12DDI_HVIDEOPROCESSOR_0020 hProc;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 no_session;
   SIZE_T sz;
   void *mem;

   memset(&no_session, 0, sizeof(no_session));
   memset(&stream_desc, 0, sizeof(stream_desc));
   stream_desc.Format = (DXGI_FORMAT)in_fmt;
   stream_desc.ColorSpace = (DXGI_COLOR_SPACE_TYPE)in_cs;
   stream_desc.SourceAspectRatio.Numerator = 1u;
   stream_desc.SourceAspectRatio.Denominator = 1u;
   stream_desc.DestinationAspectRatio = stream_desc.SourceAspectRatio;
   stream_desc.FrameRate.Numerator = 30u;
   stream_desc.FrameRate.Denominator = 1u;
   stream_desc.SourceSizeRange.MaxWidth = w;
   stream_desc.SourceSizeRange.MaxHeight = h;
   stream_desc.SourceSizeRange.MinWidth = 1u;
   stream_desc.SourceSizeRange.MinHeight = 1u;
   stream_desc.DestinationSizeRange = stream_desc.SourceSizeRange;
   stream_desc.FilterFlags = D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_NONE;
   stream_desc.StereoFormat = D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_MONO;
   stream_desc.DeinterlaceMode =
      D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_NONE;
   stream_desc.EnableAlphaBlending = TRUE;
   stream_desc.EnableAutoProcessing = FALSE;

   memset(&args, 0, sizeof(args));
   args.NodeMask = 0u;
   args.OutputStream.Format = (DXGI_FORMAT)out_fmt;
   args.OutputStream.ColorSpace = (DXGI_COLOR_SPACE_TYPE)out_cs;
   args.OutputStream.AlphaFillMode =
      D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_OPAQUE;
   args.OutputStream.BackgroundColor[3] = 1.0f;
   args.OutputStream.FrameRate.Numerator = 30u;
   args.OutputStream.FrameRate.Denominator = 1u;
   args.pInputStreams = &stream_desc;
   args.NumInputStreams = 1u;
   args.hDrvProtectedResourceSession = no_session;

   sz = rga3_vid_dev_table.pfnCalcPrivateVideoProcessorSize(make_device(), &args);
   mem = calloc(1, sz);
   CHECK(mem != NULL);
   memset(&hProc, 0, sizeof(hProc));
   hProc.pDrvPrivate = mem;
   CHECK(rga3_vid_dev_table.pfnCreateVideoProcessor(make_device(), &args,
                                                   hProc) == S_OK);
   *out_mem = mem;
   return (struct d3d12_video_processor *)mem;
}

static void
rga3_destroy_proc(void *mem)
{
   D3D12DDI_HVIDEOPROCESSOR_0020 hProc;

   memset(&hProc, 0, sizeof(hProc));
   hProc.pDrvPrivate = mem;
   rga3_vid_dev_table.pfnDestroyVideoProcessor(make_device(), hProc);
   free(mem);
}

static void
rga3_fill_frame_args(D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
                     D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in,
                     struct rga3_test_surf *in_surf,
                     struct rga3_test_surf *out_surf, uint32_t sw, uint32_t sh,
                     uint32_t dw, uint32_t dh, BOOL alpha_enable, float alpha)
{
   memset(out, 0, sizeof(*out));
   out->OutputStream[0].hDrvTexture2D.pDrvPrivate = &out_surf->res;
   out->TargetRectangle.right = (LONG)dw;
   out->TargetRectangle.bottom = (LONG)dh;

   memset(in, 0, sizeof(*in));
   in->InputStream[0].hDrvInputTexture.pDrvPrivate = &in_surf->res;
   in->Transform.SourceRectangle.right = (LONG)sw;
   in->Transform.SourceRectangle.bottom = (LONG)sh;
   in->Transform.DestinationRectangle.right = (LONG)dw;
   in->Transform.DestinationRectangle.bottom = (LONG)dh;
   in->AlphaBlending.Enable = alpha_enable;
   in->AlphaBlending.Alpha = alpha;
}

static void
rga3_record_frame(struct vp_test_objs *o, struct d3d12_video_processor *proc,
                  const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
                  const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in)
{
   D3D12DDI_HVIDEOPROCESSOR_0020 hProc;

   memset(&hProc, 0, sizeof(hProc));
   hProc.pDrvPrivate = proc;
   seg_vp_table.pfnProcessFrame(o->hList, hProc, out, in, 1u);
   seg_vp_table.pfnCloseCommandList(o->hList);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)o->list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
}

static void
case_rga3_route_and_exec_match_j1(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf in_s, out_s;
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   const struct d3d12_queue_submittable *sub;
   struct d3d12_vp_hw_totals totals;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct d3d12_video_vp_planes planes[2];
   const char *why = NULL;

   /* 1a：1920x1080 NV12 BT.709 有限 -> 1920x1080 BGRA BT.709 全范围。 */
   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);

   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);

   {
      struct d3d12_video_res_layout layout;

      CHECK(d3d12_video_res_layout_get(&in_s.res, &layout));
      memset(planes, 0, sizeof(planes));
      planes[0].plane[0].gpu_va = in_s.res.address + layout.plane_offset[0];
      planes[0].plane[0].pitch = (uint32_t)layout.row_pitch;
      planes[0].plane[0].linear = 1;
      planes[0].plane[1].gpu_va = in_s.res.address + layout.plane_offset[1];
      planes[0].plane[1].pitch = (uint32_t)layout.row_pitch;
      planes[0].plane[1].linear = 1;
      planes[1].plane[0].gpu_va = out_s.res.address;
      planes[1].plane[0].pitch = 1920u * 4u;
      planes[1].plane[0].linear = 1;
      CHECK(d3d12_video_vp_route_of(&dev_mem, proc, &out_args, &in_args, 1u,
                                    planes, false, &why) ==
            D3D12_VIDEO_VP_ROUTE_RGA3);
      CHECK(why != NULL && strcmp(why, "rga3") == 0);
   }

   rga3_record_frame(&o, proc, &out_args, &in_args);
   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->vp_hw_seg_count == 1u);
   CHECK(sub->cmdbuf_count == 2u);
   if (sub->vp_hw_seg_count == 1u) {
      const struct vcore_rga3_route_in *stored =
         (const struct vcore_rga3_route_in *)sub->vp_hw_segs[0]->rec;

      CHECK(sub->vp_hw_segs[0]->kind == D3D12_VP_HW_RGA3);
      CHECK(sub->vp_hw_segs[0]->proc == proc);
      /* 录制段内保存的中立描述基址必须清 0。 */
      CHECK(stored->layer[0].surf.y_addr == 0u);
      CHECK(stored->layer[0].surf.c_addr == 0u);
      CHECK(stored->out_surf.y_addr == 0u);
   }

   /* 这一帧的 PanVK 派发录在后备命令缓冲上；主线两侧的命令缓冲没有重复派发。 */
   if (sub->vp_hw_seg_count == 1u)
      CHECK(dispatch_count_for_cmdbuf(sub->vp_hw_segs[0]->fallback_cmdbuf) >= 1u);
   if (sub->cmdbuf_count == 2u) {
      CHECK(dispatch_count_for_cmdbuf(sub->cmdbufs[0]) == 0u);
      CHECK(dispatch_count_for_cmdbuf(sub->cmdbufs[1]) == 0u);
   }

   rga3_map_rule_set(in_s.alloc, S_OK, 0x10000000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);

   CHECK(g_rga3_group_submit_calls == 1u);
   CHECK(g_last_rga3_priv_bytes == sizeof(RKG_VID_SUB_PRIV));
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.rga3_segs == 1u);
   CHECK(totals.fallback == 0u);
   {
      struct rga3_job expect_job;
      RKG_VID_SUB_PRIV expect_priv;
      struct d3d12_video_res_layout layout;

      CHECK(d3d12_video_res_layout_get(&in_s.res, &layout));
      memset(&expect_job, 0, sizeof(expect_job));
      expect_job.layer[0].src.format = RGA3_FMT_NV12;
      expect_job.layer[0].src.y_addr =
         (uint32_t)(0x10000000ull + layout.plane_offset[0]);
      expect_job.layer[0].src.c_addr =
         (uint32_t)(0x10000000ull + layout.plane_offset[1]);
      expect_job.layer[0].src.pitch = (uint32_t)layout.row_pitch;
      expect_job.layer[0].src.width = 1920u;
      expect_job.layer[0].src.height = 1080u;
      expect_job.layer[0].crop.w = 1920u;
      expect_job.layer[0].crop.h = 1080u;
      expect_job.layer[0].dst.w = 1920u;
      expect_job.layer[0].dst.h = 1080u;
      expect_job.layer[0].cs = RGA3_CS_709_LIMITED;
      expect_job.layer[0].global_alpha = 255u;
      expect_job.layer_count = 1u;
      expect_job.out.format = RGA3_FMT_B8G8R8A8;
      expect_job.out.y_addr = 0x20000000u;
      expect_job.out.pitch = 1920u * 4u;
      expect_job.out.width = 1920u;
      expect_job.out.height = 1080u;
      expect_job.out_rect.w = 1920u;
      expect_job.out_rect.h = 1080u;
      expect_job.out_cs = RGA3_CS_RGB_FULL;
      expect_job.out_alpha = RGA3_ALPHA_OPAQUE;
      memset(&expect_priv, 0, sizeof(expect_priv));
      CHECK(rga3_build(&expect_job, &expect_priv, NULL) == RGA3_OK);
      CHECK(memcmp(&g_last_rga3_priv, &expect_priv, sizeof(expect_priv)) == 0);

      /* 同一份中立描述经公共层换算再建表，与执行上交的写表逐字节相同。 */
      {
         struct vcore_rga3_route_in same;
         struct vcore_rga3_route_out direct;
         RKG_VID_SUB_PRIV direct_priv;

         same = *(const struct vcore_rga3_route_in *)sub->vp_hw_segs[0]->rec;
         same.layer[0].surf.y_addr =
            (uint32_t)(0x10000000ull + layout.plane_offset[0]);
         same.layer[0].surf.c_addr =
            (uint32_t)(0x10000000ull + layout.plane_offset[1]);
         same.out_surf.y_addr = 0x20000000u;
         memset(&direct, 0, sizeof(direct));
         CHECK(vcore_rga3_route(&same, &direct) == VCORE_RGA3_ROUTE_OK);
         memset(&direct_priv, 0, sizeof(direct_priv));
         CHECK(rga3_build(&direct.job, &direct_priv, NULL) == RGA3_OK);
         CHECK(memcmp(&g_last_rga3_priv, &direct_priv, sizeof(direct_priv)) == 0);
      }
   }

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();

   /* 1b：对齐公共层 J1（1920x1080 NV12 -> 1280x720 BGRA，c_offset = 0x1FE000）。 */
   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u,
                  0xA0000000ull, 0x1FE000ull);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1280u, 720u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1280u, 720u, FALSE, 1.0f);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   rga3_map_rule_set(in_s.alloc, S_OK, 0x10000000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);
   CHECK(g_rga3_group_submit_calls == 1u);
   {
      struct rga3_job j1_job;
      RKG_VID_SUB_PRIV j1_priv;

      memset(&j1_job, 0, sizeof(j1_job));
      j1_job.layer[0].src.format = RGA3_FMT_NV12;
      j1_job.layer[0].src.y_addr = 0x10000000u;
      j1_job.layer[0].src.c_addr = 0x101FE000u;
      j1_job.layer[0].src.pitch = 1920u;
      j1_job.layer[0].src.width = 1920u;
      j1_job.layer[0].src.height = 1080u;
      j1_job.layer[0].crop.w = 1920u;
      j1_job.layer[0].crop.h = 1080u;
      j1_job.layer[0].dst.w = 1280u;
      j1_job.layer[0].dst.h = 720u;
      j1_job.layer[0].cs = RGA3_CS_709_LIMITED;
      j1_job.layer[0].global_alpha = 255u;
      j1_job.layer_count = 1u;
      j1_job.out.format = RGA3_FMT_B8G8R8A8;
      j1_job.out.y_addr = 0x20000000u;
      j1_job.out.pitch = 5120u;
      j1_job.out.width = 1280u;
      j1_job.out.height = 720u;
      j1_job.out_rect.w = 1280u;
      j1_job.out_rect.h = 720u;
      j1_job.out_cs = RGA3_CS_RGB_FULL;
      j1_job.out_alpha = RGA3_ALPHA_OPAQUE;
      memset(&j1_priv, 0, sizeof(j1_priv));
      CHECK(rga3_build(&j1_job, &j1_priv, NULL) == RGA3_OK);
      CHECK(memcmp(&g_last_rga3_priv, &j1_priv, sizeof(j1_priv)) == 0);
   }

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();

   /* 设备丢失（DXGI_ERROR_DEVICE_REMOVED）：停批并上报移除，不误判为普通停用。 */
   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   rga3_map_rule_set(in_s.alloc, S_OK, 0x10000000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   g_wrap_group_submit_rga3_hr = DXGI_ERROR_DEVICE_REMOVED;
   d3d12_fake_rt_reset_records(&rt);
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(count_error_cbs() == 1);
   CHECK(last_error_cb() == D3DDDIERR_DEVICEREMOVED);
   CHECK(p_atomic_read(&proc->rga3_disabled) == 0);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

/* 开发板 -vproc 的 vproc_nv12_bgra_709 一项按 64x64 配帧：NV12 BT.709 有限
 * 范围到 BGRA 全范围，无旋转、无 alpha。RGA3 的最小尺寸是 68x2（rga3.h 的
 * RGA3_IN_MIN_W、RGA3_OUT_MIN_W 与 rga3_win.c、rga3_wr.c 的矩形核对），这一帧
 * 的输出矩形先被拒，只录 PanVK；处理器上同一原因只写一行。 */
static void
case_rga3_board_vproc_nv12_bgra_709(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf in_s, out_s;
   struct vp_test_objs o;
   const struct d3d12_queue_submittable *sub;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;

   rga3_setup_device(1, 0, 1, 1u);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 64u, 64u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 64u, 64u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 64u, 64u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 64u, 64u, 64u, 64u,
                        FALSE, 1.0f);

   sink_reset();
   rga3_record_frame(&o, proc, &out_args, &in_args);
   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->cmdbuf_count == 1u);
   CHECK(dispatch_count_for_cmdbuf(sub->cmdbufs[0]) >= 1u);
   CHECK(sink_contains("video: ProcessFrame route=panvk"));
   CHECK(sink_contains("reason=lib-size"));
   CHECK(sink_contains("field=out.rect"));
   CHECK(sink_contains("value=0x40"));

   /* 同一处理器再录一帧同尺寸：原因行仍只有一行。 */
   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder = o.hRecorder;
   seg_vp_table.pfnResetCommandList(o.hList, &reset_args);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->cmdbuf_count == 1u);
   CHECK(sink_count("reason=lib-size") == 1);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   seg_teardown_device();
}

static void
case_rga3_reject_once_and_lut_composite(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf in_s, out_s;
   struct vp_test_objs o;
   const struct d3d12_queue_submittable *sub;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   struct d3d12_video_vp_planes planes[2];
   const char *why = NULL;

   rga3_setup_device(1, 0, 1, 1u);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   /* 启用半透明混合，RGA3 预路由拒绝，只写 PanVK 且同一原因只写第一次。 */
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, TRUE, 0.5f);

   sink_reset();
   rga3_record_frame(&o, proc, &out_args, &in_args);
   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->cmdbuf_count == 1u);
   CHECK(sink_count("d3d12: video-hw ") == 1);

   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder = o.hRecorder;
   seg_vp_table.pfnResetCommandList(o.hList, &reset_args);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sink_count("d3d12: video-hw ") == 1);
   rga3_destroy_proc(proc_mem);

   /* 启用 LUT 复合级时必须退回 PanVK，且每个处理器只写第一次。 */
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);
   memset(planes, 0, sizeof(planes));
   planes[0].plane[0].gpu_va = in_s.res.address;
   planes[0].plane[0].pitch = 1920u;
   planes[0].plane[0].linear = 1;
   planes[0].plane[1].gpu_va = in_s.res.address + 0x1FE000ull;
   planes[0].plane[1].pitch = 1920u;
   planes[0].plane[1].linear = 1;
   planes[1].plane[0].gpu_va = out_s.res.address;
   planes[1].plane[0].pitch = 1920u * 4u;
   planes[1].plane[0].linear = 1;
   sink_reset();
   CHECK(d3d12_video_vp_route_of(&dev_mem, proc, &out_args, &in_args, 1u,
                                 planes, true, &why) ==
         D3D12_VIDEO_VP_ROUTE_PANVK);
   CHECK(why != NULL && strcmp(why, "lut-composite") == 0);
   CHECK(d3d12_video_vp_route_of(&dev_mem, proc, &out_args, &in_args, 1u,
                                 planes, true, &why) ==
         D3D12_VIDEO_VP_ROUTE_PANVK);
   CHECK(sink_count("reason=lut-composite") == 1);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   seg_teardown_device();
}

static void
case_rga3_switch_zero(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf in_s, out_s;
   struct vp_test_objs o;
   const struct d3d12_queue_submittable *sub;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;

   rga3_setup_device(1, 0, 1, 0u);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);

   sink_reset();
   rga3_record_frame(&o, proc, &out_args, &in_args);
   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->cmdbuf_count == 1u);
   CHECK(sink_count("d3d12: video-hw ") == 0);
   CHECK(sink_contains("video: ProcessFrame route=panvk"));

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   seg_teardown_device();
}

static void
case_rga3_run_va32_fail_fallback(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf in_s, out_s;
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_vp_hw_totals totals;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;

   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);
   rga3_record_frame(&o, proc, &out_args, &in_args);

   rga3_map_rule_set(in_s.alloc, E_FAIL, 0u);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   sink_reset();
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);

   CHECK(g_rga3_group_submit_calls == 0u);
   CHECK(sink_contains("d3d12: video-hw "));
   CHECK(sink_contains("field=input-va"));
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.rga3_segs == 0u);
   CHECK(totals.fallback == 1u);

   /* 同一处理器再运行一次同原因：日志不重，且仍走后备提交。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);
   CHECK(sink_count("field=input-va") == 1);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.fallback == 2u);

   /* 输出 S1 交回 VA = 0 时写 field=output-va 一次并走后备提交。 */
   g_map_rule_count = 0u;
   rga3_map_rule_set(in_s.alloc, S_OK, 0x10000000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0u);
   sink_reset();
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);
   CHECK(sink_contains("d3d12: video-hw "));
   CHECK(sink_contains("field=output-va"));
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.rga3_segs == 0u);
   CHECK(totals.fallback == 3u);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();

   /* 设备丢失（DXGI_ERROR_DEVICE_REMOVED）：停批并上报移除，不误判为普通停用。 */
   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   rga3_map_rule_set(in_s.alloc, S_OK, 0x10000000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   g_wrap_group_submit_rga3_hr = DXGI_ERROR_DEVICE_REMOVED;
   d3d12_fake_rt_reset_records(&rt);
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(count_error_cbs() == 1);
   CHECK(last_error_cb() == D3DDDIERR_DEVICEREMOVED);
   CHECK(p_atomic_read(&proc->rga3_disabled) == 0);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

static void
case_rga3_run_addr_limit_fallback(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf in_s, out_s;
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_vp_hw_totals totals;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;

   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);
   rga3_record_frame(&o, proc, &out_args, &in_args);

   rga3_map_rule_set(in_s.alloc, S_OK, 0xFFE00000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   sink_reset();
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);

   CHECK(g_rga3_group_submit_calls == 0u);
   CHECK(sink_contains("d3d12: video-hw "));
   CHECK(sink_contains("lib-address"));
   CHECK(sink_contains("0xffe00000"));
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.rga3_segs == 0u);
   CHECK(totals.fallback == 1u);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();

   /* 设备丢失（DXGI_ERROR_DEVICE_REMOVED）：停批并上报移除，不误判为普通停用。 */
   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   rga3_map_rule_set(in_s.alloc, S_OK, 0x10000000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   g_wrap_group_submit_rga3_hr = DXGI_ERROR_DEVICE_REMOVED;
   d3d12_fake_rt_reset_records(&rt);
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(count_error_cbs() == 1);
   CHECK(last_error_cb() == D3DDDIERR_DEVICEREMOVED);
   CHECK(p_atomic_read(&proc->rga3_disabled) == 0);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

static void
case_rga3_run_submit_fail_disables_proc(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf in_s, out_s;
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   const struct d3d12_queue_submittable *sub;
   struct d3d12_vp_hw_totals totals;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   struct d3d12_video_vp_planes planes[2];
   const char *why = NULL;

   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);
   rga3_record_frame(&o, proc, &out_args, &in_args);

   rga3_map_rule_set(in_s.alloc, S_OK, 0x10000000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   g_wrap_group_submit_rga3_hr = E_FAIL;
   sink_reset();
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);

   CHECK(g_rga3_group_submit_calls == 1u);
   CHECK(p_atomic_read(&proc->rga3_disabled) == 1);
   CHECK(sink_contains("d3d12: video-hw "));
   CHECK(sink_contains("rga3 context"));
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.rga3_segs == 0u);
   CHECK(totals.fallback == 1u);

   /* 同一处理器再录一帧：前置判定直接回 disabled，只录 PanVK。 */
   memset(planes, 0, sizeof(planes));
   planes[0].plane[0].gpu_va = in_s.res.address;
   planes[0].plane[0].pitch = 1920u;
   planes[0].plane[0].linear = 1;
   planes[0].plane[1].gpu_va = in_s.res.address + 0x1FE000ull;
   planes[0].plane[1].pitch = 1920u;
   planes[0].plane[1].linear = 1;
   planes[1].plane[0].gpu_va = out_s.res.address;
   planes[1].plane[0].pitch = 1920u * 4u;
   planes[1].plane[0].linear = 1;
   CHECK(d3d12_video_vp_route_of(&dev_mem, proc, &out_args, &in_args, 1u,
                                 planes, false, &why) ==
         D3D12_VIDEO_VP_ROUTE_PANVK);
   CHECK(why != NULL && strcmp(why, "disabled") == 0);

   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder = o.hRecorder;
   seg_vp_table.pfnResetCommandList(o.hList, &reset_args);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->cmdbuf_count == 1u);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();

   /* 设备丢失（DXGI_ERROR_DEVICE_REMOVED）：停批并上报移除，不误判为普通停用。 */
   rga3_setup_device(1, 0, 1, 1u);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = rga3_create_proc(&proc_mem, T28_DXGI_NV12,
                           T28_CS_YCBCR_STUDIO_G22_P709, T28_DXGI_BGRA,
                           T28_CS_RGB_FULL_G22_P709, 1920u, 1080u);
   rga3_surf_init(&in_s, (DXGI_FORMAT)T28_DXGI_NV12, 1920u, 1080u, 0xA0000000ull,
                  0u);
   rga3_surf_init(&out_s, (DXGI_FORMAT)T28_DXGI_BGRA, 1920u, 1080u,
                  0xB0000000ull, 0u);
   rga3_fill_frame_args(&out_args, &in_args, &in_s, &out_s, 1920u, 1080u,
                        1920u, 1080u, FALSE, 1.0f);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   rga3_map_rule_set(in_s.alloc, S_OK, 0x10000000ull);
   rga3_map_rule_set(out_s.alloc, S_OK, 0x20000000ull);
   g_wrap_group_submit_rga3_hr = DXGI_ERROR_DEVICE_REMOVED;
   d3d12_fake_rt_reset_records(&rt);
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(count_error_cbs() == 1);
   CHECK(last_error_cb() == D3DDDIERR_DEVICEREMOVED);
   CHECK(p_atomic_read(&proc->rga3_disabled) == 0);

   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&in_s);
   rga3_destroy_proc(proc_mem);
   vp_objs_end(&o);
   destroy_queue(queue_mem);
   seg_teardown_device();
}

/* ---- IEP2 每流会话与内部资源单测 ----------------------------------------- */

static SRWLOCK g_iep2_wait_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_iep2_wait_cv = CONDITION_VARIABLE_INIT;
static uint64_t g_iep2_fence_val;
static int g_iep2_wait_calls;
static void *g_iep2_last_wait_group;
static enum d3d12_video_fence_select g_iep2_last_wait_fence;
static uint64_t g_iep2_last_wait_value;
static uint32_t g_iep2_last_wait_timeout;
static HRESULT g_iep2_wait_inject_hr = S_OK;

static HRESULT
hw_wrap_group_gpu_signal(void *group, enum d3d12_video_role role,
                         enum d3d12_video_fence_select which_fence,
                         uint64_t value)
{
   HRESULT hr = wrap_group_gpu_signal(group, role, which_fence, value);

   if (which_fence == D3D12_VIDEO_FENCE_JOB_HW_IEP2) {
      AcquireSRWLockExclusive(&g_iep2_wait_lock);
      g_iep2_fence_val = value;
      WakeAllConditionVariable(&g_iep2_wait_cv);
      ReleaseSRWLockExclusive(&g_iep2_wait_lock);
   }
   return hr;
}

static HRESULT
hw_wrap_group_cpu_wait(void *group, enum d3d12_video_fence_select which_fence,
                       uint64_t value, uint32_t timeout_ms)
{
   if (which_fence == D3D12_VIDEO_FENCE_JOB_HW_IEP2) {
      AcquireSRWLockExclusive(&g_iep2_wait_lock);
      g_iep2_wait_calls++;
      g_iep2_last_wait_group = group;
      g_iep2_last_wait_fence = which_fence;
      g_iep2_last_wait_value = value;
      g_iep2_last_wait_timeout = timeout_ms;
      if (FAILED(g_iep2_wait_inject_hr)) {
         HRESULT hr = g_iep2_wait_inject_hr;

         ReleaseSRWLockExclusive(&g_iep2_wait_lock);
         return hr;
      }
      while (g_iep2_fence_val < value) {
         SleepConditionVariableSRW(&g_iep2_wait_cv, &g_iep2_wait_lock, INFINITE,
                                   0);
      }
      ReleaseSRWLockExclusive(&g_iep2_wait_lock);
      return S_OK;
   }
   return d3d12_fake_backend_table()->video->group_cpu_wait(group, which_fence,
                                                            value, timeout_ms);
}

static void
iep2_setup_device(int has_rga3, int has_iep2)
{
   AcquireSRWLockExclusive(&g_iep2_wait_lock);
   g_iep2_fence_val = 0u;
   g_iep2_wait_calls = 0;
   g_iep2_last_wait_group = NULL;
   g_iep2_last_wait_fence = (enum d3d12_video_fence_select)0;
   g_iep2_last_wait_value = 0u;
   g_iep2_last_wait_timeout = 0u;
   g_iep2_wait_inject_hr = S_OK;
   ReleaseSRWLockExclusive(&g_iep2_wait_lock);

   rga3_setup_device(has_rga3, has_iep2, 1, 1u);
   g_wrap_video_backend.group_gpu_signal = hw_wrap_group_gpu_signal;
   g_wrap_video_backend.group_cpu_wait = hw_wrap_group_cpu_wait;
   d3d12_fake_backend_video_images(&g_wrap_backend);
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_backend_set_map_fill(0xCDu);
}

static struct d3d12_video_processor *
iep2_create_proc(void **out_mem, uint32_t stream_count, uint32_t max_w,
                 uint32_t max_h)
{
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 stream_descs[2];
   D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 args;
   D3D12DDI_HVIDEOPROCESSOR_0020 hProc;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 no_session;
   SIZE_T sz;
   void *mem;
   uint32_t i;

   CHECK(stream_count >= 1u && stream_count <= 2u);
   memset(&no_session, 0, sizeof(no_session));
   memset(stream_descs, 0, sizeof(stream_descs));
   for (i = 0u; i < stream_count; i++) {
      stream_descs[i].Format = (DXGI_FORMAT)T28_DXGI_NV12;
      stream_descs[i].ColorSpace =
         (DXGI_COLOR_SPACE_TYPE)T28_CS_YCBCR_STUDIO_G22_P709;
      stream_descs[i].SourceAspectRatio.Numerator = 1u;
      stream_descs[i].SourceAspectRatio.Denominator = 1u;
      stream_descs[i].DestinationAspectRatio = stream_descs[i].SourceAspectRatio;
      stream_descs[i].FrameRate.Numerator = 30u;
      stream_descs[i].FrameRate.Denominator = 1u;
      stream_descs[i].SourceSizeRange.MaxWidth = max_w;
      stream_descs[i].SourceSizeRange.MaxHeight = max_h;
      stream_descs[i].SourceSizeRange.MinWidth = 1u;
      stream_descs[i].SourceSizeRange.MinHeight = 1u;
      stream_descs[i].DestinationSizeRange = stream_descs[i].SourceSizeRange;
      stream_descs[i].FilterFlags = D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_NONE;
      stream_descs[i].StereoFormat = D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_MONO;
      stream_descs[i].DeinterlaceMode =
         D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM;
      stream_descs[i].NumPastFrames = 1u;
      stream_descs[i].NumFutureFrames = 1u;
      stream_descs[i].EnableAlphaBlending = FALSE;
      stream_descs[i].EnableAutoProcessing = FALSE;
   }

   memset(&args, 0, sizeof(args));
   args.NodeMask = 0u;
   args.OutputStream.Format = (DXGI_FORMAT)T28_DXGI_NV12;
   args.OutputStream.ColorSpace =
      (DXGI_COLOR_SPACE_TYPE)T28_CS_YCBCR_STUDIO_G22_P709;
   args.OutputStream.AlphaFillMode =
      D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_OPAQUE;
   args.OutputStream.BackgroundColor[3] = 1.0f;
   args.OutputStream.FrameRate.Numerator = 30u;
   args.OutputStream.FrameRate.Denominator = 1u;
   args.pInputStreams = stream_descs;
   args.NumInputStreams = stream_count;
   args.hDrvProtectedResourceSession = no_session;

   sz = rga3_vid_dev_table.pfnCalcPrivateVideoProcessorSize(make_device(), &args);
   mem = calloc(1, sz);
   CHECK(mem != NULL);
   memset(&hProc, 0, sizeof(hProc));
   hProc.pDrvPrivate = mem;
   CHECK(rga3_vid_dev_table.pfnCreateVideoProcessor(make_device(), &args,
                                                   hProc) == S_OK);
   *out_mem = mem;
   return (struct d3d12_video_processor *)mem;
}

static void
check_buffer_zero_filled(struct d3d12_resource *res, UINT64 expected_bytes)
{
   struct d3d12_heap *heap = d3d12_resource_heap(res);
   D3D12DDI_HHEAP hHeap;
   void *ptr = NULL;
   UINT64 byte_size;
   const uint8_t *bytes;
   UINT64 i;

   CHECK(res != NULL);
   CHECK(heap != NULL);
   CHECK(d3d12_resource_size(res) >= expected_bytes);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap;
   CHECK(d3d12_heap_map(make_device(), hHeap, &ptr) == S_OK);
   CHECK(ptr != NULL);
   byte_size = d3d12_heap_byte_size(heap);
   CHECK(byte_size >= expected_bytes);
   bytes = (const uint8_t *)ptr;
   for (i = 0u; i < byte_size; i++) {
      if (bytes[i] != 0u) {
         CHECK(bytes[i] == 0u);
         break;
      }
   }
   d3d12_heap_unmap(make_device(), hHeap);
}

static void
check_layout_matches_nv12(const struct d3d12_resource *res, uint32_t w,
                          uint32_t h)
{
   struct d3d12_video_res_layout got;
   struct d3d12_video_res_layout expect;

   CHECK(res != NULL);
   CHECK(d3d12_video_res_layout_get(res, &got));
   CHECK(d3d12_video_res_layout_fill((DXGI_FORMAT)T28_DXGI_NV12, w, h, 1u,
                                     D3D12_VIDEO_RES_KIND_PLAIN, &expect));
   CHECK(got.format == expect.format);
   CHECK(got.width == expect.width);
   CHECK(got.height == expect.height);
   CHECK(got.layers == expect.layers);
   CHECK(got.row_pitch == expect.row_pitch);
   CHECK(got.aligned_height == expect.aligned_height);
   CHECK(got.plane_offset[0] == expect.plane_offset[0]);
   CHECK(got.plane_offset[1] == expect.plane_offset[1]);
   CHECK(got.slice_size == expect.slice_size);
   CHECK(got.total_size == expect.total_size);
}

static void
check_session_five_va32(struct d3d12_vp_iep2_session *session)
{
   struct d3d12_resource *res[5];
   uint64_t va[5];
   unsigned i, j;

   d3d12_vp_iep2_session_get_resources(session, &res[0], &res[1], &res[2],
                                       &res[3], &res[4]);
   for (i = 0u; i < 5u; i++) {
      CHECK(res[i] != NULL);
      va[i] = 0u;
      CHECK(d3d12_video_res_va32(&dev_mem, res[i], &va[i]) == S_OK);
      CHECK(va[i] != 0u && va[i] < (1ull << 32));
      for (j = 0u; j < i; j++)
         CHECK(va[i] != va[j]);
   }
}

static void
case_iep2_session_create_and_va32(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct d3d12_vp_iep2_session *s;
   struct d3d12_resource *dst0 = NULL, *dst1 = NULL;
   struct d3d12_resource *md = NULL, *mv = NULL, *roi = NULL;
   const struct iep2_session *iep2;
   struct d3d12_video_res_layout ref_layout;

   iep2_setup_device(1, 1);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   /* 处理器建立时不提前占用 IEP2 会话显存。 */
   CHECK(proc->iep2_sessions[0] == NULL);

   /* 非法入参与超界宽高应被拒绝且回空。 */
   CHECK(d3d12_vp_iep2_session_get(NULL, proc, 0u, 720u, 480u) == NULL);
   CHECK(d3d12_vp_iep2_session_get(&dev_mem, NULL, 0u, 720u, 480u) == NULL);
   CHECK(d3d12_vp_iep2_session_get(&dev_mem, proc, D3D12_VIDEO_VP_MAX_STREAMS,
                                   720u, 480u) == NULL);
   CHECK(d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 0u, 480u) == NULL);
   CHECK(d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 1922u, 480u) == NULL);
   CHECK(d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 721u, 480u) == NULL);
   CHECK(proc->iep2_sessions[0] == NULL);

   /* 720x480 首次取会话：建好 2 张 NV12 输出与清零后的 MD/MV/ROI 三块缓冲。 */
   s = d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 720u, 480u);
   CHECK(s != NULL);
   CHECK(proc->iep2_sessions[0] == s);

   d3d12_vp_iep2_session_get_resources(s, &dst0, &dst1, &md, &mv, &roi);
   check_layout_matches_nv12(dst0, 720u, 480u);
   check_layout_matches_nv12(dst1, 720u, 480u);
   check_buffer_zero_filled(md, IEP2_MD_BYTES);
   check_buffer_zero_filled(mv, IEP2_MV_BYTES);
   check_buffer_zero_filled(roi, IEP2_ROI_BYTES);
   check_session_five_va32(s);

   CHECK(d3d12_video_res_layout_fill((DXGI_FORMAT)T28_DXGI_NV12, 720u, 480u, 1u,
                                     D3D12_VIDEO_RES_KIND_PLAIN, &ref_layout));
   iep2 = d3d12_vp_iep2_session_iep2(s);
   CHECK(iep2 != NULL);
   CHECK(iep2->width == 720u && iep2->height == 480u);
   CHECK(iep2->src_stride == ref_layout.row_pitch);
   CHECK(iep2->dst_stride == ref_layout.row_pitch);
   CHECK(iep2->next_seq == 1ull);

   rga3_destroy_proc(proc_mem);
   seg_teardown_device();
}

static void
case_iep2_session_reuse(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct d3d12_vp_iep2_session *s1, *s2;
   struct d3d12_resource *a[5], *b[5];
   int alloc_before;
   unsigned i;

   iep2_setup_device(1, 1);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   s1 = d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 720u, 480u);
   CHECK(s1 != NULL);
   d3d12_vp_iep2_session_get_resources(s1, &a[0], &a[1], &a[2], &a[3], &a[4]);
   alloc_before = d3d12_fake_backend_memory_call_count();

   s2 = d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 720u, 480u);
   CHECK(s2 == s1);
   CHECK(d3d12_fake_backend_memory_call_count() == alloc_before);
   d3d12_vp_iep2_session_get_resources(s2, &b[0], &b[1], &b[2], &b[3], &b[4]);
   for (i = 0u; i < 5u; i++)
      CHECK(a[i] == b[i]);

   rga3_destroy_proc(proc_mem);
   seg_teardown_device();
}

static void
case_iep2_session_rebuild_on_resize(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct d3d12_vp_iep2_session *s1, *s2;
   struct d3d12_resource *dst0 = NULL, *dst1 = NULL;
   struct d3d12_resource *md = NULL, *mv = NULL, *roi = NULL;
   const struct iep2_session *iep2;
   int i, frees = 0;

   iep2_setup_device(1, 1);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   s1 = d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 720u, 480u);
   CHECK(s1 != NULL);
   sink_reset();

   s2 = d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 1280u, 720u);
   CHECK(s2 != NULL);
   CHECK(proc->iep2_sessions[0] == s2);

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *mc =
         d3d12_fake_backend_memory_call(i);

      if (mc != NULL && strcmp(mc->name, "memory:free") == 0)
         frees++;
   }
   CHECK(frees >= 5);

   d3d12_vp_iep2_session_get_resources(s2, &dst0, &dst1, &md, &mv, &roi);
   check_layout_matches_nv12(dst0, 1280u, 720u);
   check_layout_matches_nv12(dst1, 1280u, 720u);
   check_session_five_va32(s2);
   iep2 = d3d12_vp_iep2_session_iep2(s2);
   CHECK(iep2 != NULL && iep2->width == 1280u && iep2->height == 720u);

   rga3_destroy_proc(proc_mem);
   seg_teardown_device();
}

static void
case_iep2_session_create_fail_oom(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;

   iep2_setup_device(1, 1);
   proc = iep2_create_proc(&proc_mem, 2u, 1920u, 1088u);

   /* 纹理堆导入注入 E_OUTOFMEMORY：建立回空且不留部分资源。 */
   sink_reset();
   d3d12_fake_backend_fail_memory_import(E_OUTOFMEMORY);
   CHECK(d3d12_vp_iep2_session_get(&dev_mem, proc, 1u, 720u, 480u) == NULL);
   CHECK(proc->iep2_sessions[1] == NULL);
   CHECK(sink_contains("stream=1"));
   CHECK(sink_contains("720x480"));
   CHECK(sink_contains("0x8007000e"));
   d3d12_fake_backend_fail_memory_import(S_OK);

   /* 两张 NV12 纹理建成后再于内部缓冲建 VkBuffer 失败：已建纹理须一并回收。 */
   sink_reset();
   d3d12_fake_backend_fail_buffer_create(E_OUTOFMEMORY);
   CHECK(d3d12_vp_iep2_session_get(&dev_mem, proc, 1u, 720u, 480u) == NULL);
   CHECK(proc->iep2_sessions[1] == NULL);
   CHECK(sink_contains("0x8007000e"));
   d3d12_fake_backend_fail_buffer_create(S_OK);

   /* 确认失败后同流再次恢复成功仍可建立会话，且销毁无泄漏。 */
   CHECK(d3d12_vp_iep2_session_get(&dev_mem, proc, 1u, 720u, 480u) != NULL);

   rga3_destroy_proc(proc_mem);
   seg_teardown_device();
}

struct iep2_signal_ctx {
   void *group;
   uint64_t fence;
};

static DWORD WINAPI
iep2_signal_thread_proc(LPVOID param)
{
   struct iep2_signal_ctx *ctx = (struct iep2_signal_ctx *)param;

   Sleep(15u);
   dev_mem.backend->video->group_gpu_signal(
      ctx->group, D3D12_VIDEO_ROLE_HW_IEP2, D3D12_VIDEO_FENCE_JOB_HW_IEP2,
      ctx->fence);
   return 0u;
}

static void
case_iep2_destroy_wait_and_queue_gone_uaf(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct d3d12_vp_iep2_session *s;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   void *group;
   void *got_group = NULL;
   uint64_t got_fence = 0u;
   struct iep2_signal_ctx sig_ctx;
   HANDLE th;
   int frees = 0, i;

   /* 一：绑定未完成围栏 5，拆处理器前先阻塞等待 HW_IEP2 作业围栏。 */
   iep2_setup_device(1, 1);
   CHECK(create_process_queue(queue_mem) == S_OK);
   group = d3d12_queue_video_group(q);
   CHECK(group != NULL);

   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);
   s = d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 720u, 480u);
   CHECK(s != NULL);
   d3d12_vp_iep2_session_set_fence(s, group, 5ull);
   d3d12_vp_iep2_session_get_fence(s, &got_group, &got_fence);
   CHECK(got_group == group && got_fence == 5ull);

   sig_ctx.group = group;
   sig_ctx.fence = 5ull;
   th = CreateThread(NULL, 0u, iep2_signal_thread_proc, &sig_ctx, 0u, NULL);
   CHECK(th != NULL);

   rga3_destroy_proc(proc_mem);
   if (th != NULL) {
      WaitForSingleObject(th, INFINITE);
      CloseHandle(th);
   }
   CHECK(g_iep2_wait_calls == 1);
   CHECK(g_iep2_last_wait_group == group);
   CHECK(g_iep2_last_wait_fence == D3D12_VIDEO_FENCE_JOB_HW_IEP2);
   CHECK(g_iep2_last_wait_value == 5ull);
   CHECK(g_iep2_last_wait_timeout == D3D12_VIDEO_CPU_WAIT_INFINITE);

   destroy_queue(queue_mem);
   seg_teardown_device();

   /* 二：等待失败时记录原因一次并继续释放全部 5 个内部资源。 */
   iep2_setup_device(1, 1);
   CHECK(create_process_queue(queue_mem) == S_OK);
   group = d3d12_queue_video_group(q);
   CHECK(group != NULL);

   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);
   s = d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 720u, 480u);
   CHECK(s != NULL);
   d3d12_vp_iep2_session_set_fence(s, group, 7ull);
   g_iep2_wait_inject_hr = DXGI_ERROR_DEVICE_REMOVED;
   sink_reset();
   rga3_destroy_proc(proc_mem);
   CHECK(g_iep2_wait_calls == 1);
   CHECK(sink_contains("wait"));
   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *mc =
         d3d12_fake_backend_memory_call(i);

      if (mc != NULL && strcmp(mc->name, "memory:free") == 0)
         frees++;
   }
   CHECK(frees >= 5);

   destroy_queue(queue_mem);
   seg_teardown_device();

   /* 三：队列先于处理器销毁，队列先拆钩子须自动清零匹配会话里的组指针。 */
   iep2_setup_device(1, 1);
   CHECK(create_process_queue(queue_mem) == S_OK);
   group = d3d12_queue_video_group(q);
   CHECK(group != NULL);

   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);
   s = d3d12_vp_iep2_session_get(&dev_mem, proc, 0u, 1280u, 720u);
   CHECK(s != NULL);
   d3d12_vp_iep2_session_set_fence(s, group, 9ull);

   destroy_queue(queue_mem);
   got_group = (void *)(uintptr_t)1;
   got_fence = 1u;
   d3d12_vp_iep2_session_get_fence(s, &got_group, &got_fence);
   CHECK(got_group == NULL && got_fence == 0u);

   rga3_destroy_proc(proc_mem);
   CHECK(g_iep2_wait_calls == 0);

   seg_teardown_device();
}

/* ---- IEP2 硬件去隔行录制、bob 后备与执行单测 ----------------------------- */

#define IEP2_TEST_MAX_MAP_RULES 16u
#define IEP2_TEST_MAX_UPDATES 32u

struct iep2_test_update_rec {
   void *cmdbuf;
   uint64_t size;
   unsigned char data[4096];
};

static struct {
   D3DKMT_HANDLE alloc;
   HRESULT hr;
   uint64_t va;
} g_iep2_map_rules[IEP2_TEST_MAX_MAP_RULES];
static uint32_t g_iep2_map_rule_count;

static struct iep2_test_update_rec g_iep2_updates[IEP2_TEST_MAX_UPDATES];
static uint32_t g_iep2_update_count;

static uint32_t g_iep2_group_submit_calls;
static uint32_t g_iep2_last_priv_bytes;
static RKG_VID_SUB_ENC_PRIV g_iep2_last_priv;
static HRESULT g_iep2_submit_inject_hr;
static uint64_t g_iep2_last_submit_fence;
static int g_iep2_omit_context;

#define IEP2_FAKE_RT_CTX_HANDLE ((HANDLE)(uintptr_t)0x55AA1001ull)
#define IEP2_FAKE_RT_CMDQ_HANDLE ((void *)(uintptr_t)0x55AA2000ull)

static uint32_t g_iep2_esc_calls;
static uint64_t g_iep2_esc_last_seq;
static uint64_t g_iep2_esc_last_hctx;
static int g_iep2_esc_return_valid;
static uint32_t g_iep2_esc_mv_hist[RKGPU_VIEP_MV_COUNT];
static void *g_iep2_xport_ctx;
static uint64_t g_iep2_kmod_hctx;
static struct pan_kmod_dev *g_iep2_kmod_dev;

static HRESULT APIENTRY CALLBACK
iep2_kt_lock2(HANDLE hd, D3DDDICB_LOCK2 *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_unlock2(HANDLE hd, CONST D3DDDICB_UNLOCK2 *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_create_sync2(HANDLE hd, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_destroy_sync(HANDLE hd, CONST D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_wait_cpu(HANDLE hd, CONST D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_signal_cpu(HANDLE hd,
                   CONST D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_wait_gpu(HANDLE hd, CONST D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_signal_gpu2(HANDLE hd,
                    CONST D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_create_pq(HANDLE hd, D3DDDICB_CREATEPAGINGQUEUE *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_destroy_pq(HANDLE hd, CONST D3DDDI_DESTROYPAGINGQUEUE *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_map_gpuva(HANDLE hd, D3DDDI_MAPGPUVIRTUALADDRESS *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_free_gpuva(HANDLE hd, CONST D3DDDICB_FREEGPUVIRTUALADDRESS *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_make_resident(HANDLE hd, D3DDDI_MAKERESIDENT *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_kt_submit_cmd(HANDLE hd, CONST D3DDDICB_SUBMITCOMMAND *p)
{
   (void)hd;
   (void)p;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_rt_create_ctx_cb(D3D12DDI_HRTCOMMANDQUEUE hRTQueue,
                      D3DDDICB_CREATECONTEXTVIRTUAL *cc)
{
   (void)hRTQueue;
   if (cc == NULL)
      return E_INVALIDARG;
   cc->hContext = IEP2_FAKE_RT_CTX_HANDLE;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_rt_destroy_ctx_cb(D3D12DDI_HRTCOMMANDQUEUE hRTQueue,
                       CONST D3DDDICB_DESTROYCONTEXT *dc)
{
   (void)hRTQueue;
   (void)dc;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
iep2_rt_escape_cb(HANDLE hRTAdapter, CONST D3DDDICB_ESCAPE *e)
{
   rkgpu_esc_hdr *h;

   (void)hRTAdapter;
   if (e == NULL || e->pPrivateDriverData == NULL ||
       e->PrivateDriverDataSize < RKGPU_ESC_ARGS_OFFSET)
      return E_INVALIDARG;
   h = (rkgpu_esc_hdr *)e->pPrivateDriverData;

   if (h->code == (uint32_t)RKGPU_ESC_PANTHOR_DEV_QUERY) {
      if (e->PrivateDriverDataSize >=
          RKGPU_ESC_ARGS_OFFSET + sizeof(struct rkgpu_panthor_dev_query)) {
         struct rkgpu_panthor_dev_query *q =
            (struct rkgpu_panthor_dev_query *)((uint8_t *)h +
                                               RKGPU_ESC_ARGS_OFFSET);
         if (q->pointer + q->size <= e->PrivateDriverDataSize) {
            uint8_t *out = (uint8_t *)h + q->pointer;

            switch (q->type) {
            case RKGPU_PANTHOR_DEV_QUERY_GPU_INFO:
               *(struct rkgpu_panthor_gpu_info *)out =
                  (struct rkgpu_panthor_gpu_info){
                     .gpu_id = 0xa8670005u,
                     .gpu_rev = 5u,
                     .mem_features = 0x301u,
                     .mmu_features = 0x00002830u,
                     .thread_features = 0x04010000u,
                     .max_threads = 2048u,
                     .thread_max_workgroup_size = 1024u,
                     .thread_max_barrier_size = 256u,
                     .shader_present = 0x50005u,
                     .l2_present = 0xfu,
                     .tiler_present = 0x1u,
                     .tiler_features = 0x0809u,
                     /* 开发板实测 GPU_COHERENCY_PROTOCOL 为 31（NONE） */
                     .selected_coherency = RKGPU_PANTHOR_GPU_COHERENCY_NONE,
                  };
               break;
            case RKGPU_PANTHOR_DEV_QUERY_CSIF_INFO:
               *(struct rkgpu_panthor_csif_info *)out =
                  (struct rkgpu_panthor_csif_info){
                     .csg_slot_count = 8u,
                     .cs_slot_count = 8u,
                     .cs_reg_count = 96u,
                     .scoreboard_slot_count = 8u,
                  };
               break;
            case RKGPU_PANTHOR_DEV_QUERY_TIMESTAMP_INFO:
               *(struct rkgpu_panthor_timestamp_info *)out =
                  (struct rkgpu_panthor_timestamp_info){
                     .timestamp_frequency = 24000000u,
                     .current_timestamp = 1u,
                  };
               break;
            case RKGPU_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO:
               *(struct rkgpu_panthor_group_priorities_info *)out =
                  (struct rkgpu_panthor_group_priorities_info){
                     .allowed_mask = 0xfu,
                  };
               break;
            default:
               break;
            }
         }
      }
      h->status = 0;
      return S_OK;
   }

   if (h->code == (uint32_t)RKGPU_ESC_VIDEO_IEP_RESULT) {
      rkgpu_esc_video_enc_result_in *in;
      rkgpu_video_iep_result *out;
      uint64_t seq;

      g_iep2_esc_calls++;
      g_iep2_esc_last_hctx = (uint64_t)(uintptr_t)e->hContext;
      in = (rkgpu_esc_video_enc_result_in *)((uint8_t *)h +
                                             RKGPU_ESC_ARGS_OFFSET);
      out = (rkgpu_video_iep_result *)((uint8_t *)h + RKGPU_ESC_ARGS_OFFSET);
      seq = in->seq;
      g_iep2_esc_last_seq = seq;

      memset(out, 0, sizeof(*out));
      out->Size = (uint32_t)sizeof(*out);
      out->Version = (uint32_t)RKGPU_VIDEO_IEP_RESULT_VERSION;
      out->UserSeq = seq;
      out->Fence = (uint32_t)seq;
      out->Verdict = (uint32_t)RKGPU_VID_IEP_RD_DONE;
      if (g_iep2_esc_return_valid) {
         out->ReadOk = 1u;
         out->Status = 1u; /* bit0: 帧完成 */
         memcpy(out->MvHist, g_iep2_esc_mv_hist, sizeof(out->MvHist));
      } else {
         out->ReadOk = 0u;
      }
      h->args_size = (uint32_t)sizeof(*out);
      h->status = 0;
      return S_OK;
   }

   return E_INVALIDARG;
}

static HRESULT
iep2_wrap_map32(struct d3d12_device *dev, D3DKMT_HANDLE allocation,
                uint64_t bytes, uint64_t *out_va32)
{
   uint32_t i;

   for (i = 0u; i < g_iep2_map_rule_count; ++i) {
      if (g_iep2_map_rules[i].alloc == allocation) {
         if (out_va32 != NULL) {
            *out_va32 =
               SUCCEEDED(g_iep2_map_rules[i].hr) ? g_iep2_map_rules[i].va : 0u;
         }
         return g_iep2_map_rules[i].hr;
      }
   }
   return d3d12_fake_backend_table()->video->map32(dev, allocation, bytes,
                                                   out_va32);
}

static HRESULT
iep2_wrap_update_buffer(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                        uint64_t offset, uint64_t size, const void *data)
{
   if (g_iep2_update_count < IEP2_TEST_MAX_UPDATES && data != NULL &&
       size <= sizeof(g_iep2_updates[0].data)) {
      struct iep2_test_update_rec *u = &g_iep2_updates[g_iep2_update_count++];

      u->cmdbuf = cmdbuf;
      u->size = size;
      memcpy(u->data, data, (size_t)size);
   }
   return d3d12_fake_backend_table()->cmd->cmd_update_buffer(dev, cmdbuf, buffer,
                                                        offset, size, data);
}

static bool
iep2_wrap_group_info(void *group, struct d3d12_video_group_info *info)
{
   uint32_t i, w = 0u;

   if (!d3d12_fake_backend_table()->video->group_info(group, info))
      return false;
   if (info == NULL)
      return true;
   if (g_iep2_kmod_hctx != 0u && !g_iep2_omit_context) {
      for (i = 0u; i < info->role_count; ++i) {
         if (info->role[i].role == D3D12_VIDEO_ROLE_HW_IEP2)
            info->role[i].context = (void *)(uintptr_t)g_iep2_kmod_hctx;
      }
   }
   if (!g_iep2_omit_context)
      return true;
   for (i = 0u; i < info->role_count; ++i) {
      if (info->role[i].role == D3D12_VIDEO_ROLE_HW_IEP2)
         continue;
      if (w != i)
         info->role[w] = info->role[i];
      w++;
   }
   info->role_count = w;
   return true;
}

static HRESULT
iep2_wrap_group_submit(void *group, enum d3d12_video_role role,
                       const void *table, uint32_t table_bytes, uint32_t frame,
                       const char *tag, uint64_t *out_fence)
{
   uint64_t local_fence = 0u;
   uint64_t *fp = out_fence != NULL ? out_fence : &local_fence;
   HRESULT hr;

   if (role == D3D12_VIDEO_ROLE_HW_IEP2) {
      g_iep2_group_submit_calls++;
      g_iep2_last_priv_bytes = table_bytes;
      if (table != NULL && table_bytes == sizeof(g_iep2_last_priv))
         g_iep2_last_priv = *(const RKG_VID_SUB_ENC_PRIV *)table;
      if (FAILED(g_iep2_submit_inject_hr))
         return g_iep2_submit_inject_hr;
   }
   hr = wrap_group_submit(group, role, table, table_bytes, frame, tag, fp);
   if (SUCCEEDED(hr) && role == D3D12_VIDEO_ROLE_HW_IEP2) {
      g_iep2_last_submit_fence = *fp;
      hw_wrap_group_gpu_signal(group, role, D3D12_VIDEO_FENCE_JOB_HW_IEP2,
                               *fp);
   }
   return hr;
}

static void
iep2_map_rule_set(D3DKMT_HANDLE alloc, HRESULT hr, uint64_t va)
{
   uint32_t i;

   for (i = 0u; i < g_iep2_map_rule_count; ++i) {
      if (g_iep2_map_rules[i].alloc == alloc) {
         g_iep2_map_rules[i].hr = hr;
         g_iep2_map_rules[i].va = va;
         return;
      }
   }
   CHECK(g_iep2_map_rule_count < IEP2_TEST_MAX_MAP_RULES);
   if (g_iep2_map_rule_count < IEP2_TEST_MAX_MAP_RULES) {
      g_iep2_map_rules[g_iep2_map_rule_count].alloc = alloc;
      g_iep2_map_rules[g_iep2_map_rule_count].hr = hr;
      g_iep2_map_rules[g_iep2_map_rule_count].va = va;
      g_iep2_map_rule_count++;
   }
}

static void
iep2_exec_setup_device(int with_kmod)
{
   g_iep2_map_rule_count = 0u;
   memset(g_iep2_map_rules, 0, sizeof(g_iep2_map_rules));
   g_iep2_update_count = 0u;
   memset(g_iep2_updates, 0, sizeof(g_iep2_updates));
   g_iep2_group_submit_calls = 0u;
   g_iep2_last_priv_bytes = 0u;
   memset(&g_iep2_last_priv, 0, sizeof(g_iep2_last_priv));
   g_iep2_submit_inject_hr = S_OK;
   g_iep2_last_submit_fence = 0u;
   g_iep2_join_inject_hr = S_OK;
   g_iep2_omit_context = 0;
   g_iep2_esc_calls = 0u;
   g_iep2_esc_last_seq = 0u;
   g_iep2_esc_last_hctx = 0u;
   g_iep2_esc_return_valid = 0;
   memset(g_iep2_esc_mv_hist, 0, sizeof(g_iep2_esc_mv_hist));
   g_iep2_xport_ctx = NULL;
   g_iep2_kmod_hctx = 0u;
   g_iep2_kmod_dev = NULL;

   iep2_setup_device(0, 1);
   d3d12_vp_hw_iep2_register();
   g_wrap_cmd = *g_wrap_backend.cmd;
   g_wrap_cmd.cmd_update_buffer = iep2_wrap_update_buffer;
   g_wrap_backend.cmd = &g_wrap_cmd;
   g_wrap_video_backend.map32 = iep2_wrap_map32;
   g_wrap_video_backend.group_info = iep2_wrap_group_info;
   g_wrap_video_backend.group_submit = iep2_wrap_group_submit;

   if (with_kmod) {
      rt.kt_cbs.pfnLock2Cb = iep2_kt_lock2;
      rt.kt_cbs.pfnUnlock2Cb = iep2_kt_unlock2;
      rt.kt_cbs.pfnEscapeCb = iep2_rt_escape_cb;
      rt.kt_cbs.pfnCreateSynchronizationObject2Cb = iep2_kt_create_sync2;
      rt.kt_cbs.pfnDestroySynchronizationObjectCb = iep2_kt_destroy_sync;
      rt.kt_cbs.pfnWaitForSynchronizationObjectFromCpuCb = iep2_kt_wait_cpu;
      rt.kt_cbs.pfnSignalSynchronizationObjectFromCpuCb = iep2_kt_signal_cpu;
      rt.kt_cbs.pfnWaitForSynchronizationObjectFromGpuCb = iep2_kt_wait_gpu;
      rt.kt_cbs.pfnSignalSynchronizationObjectFromGpu2Cb = iep2_kt_signal_gpu2;
      rt.kt_cbs.pfnCreatePagingQueueCb = iep2_kt_create_pq;
      rt.kt_cbs.pfnDestroyPagingQueueCb = iep2_kt_destroy_pq;
      rt.kt_cbs.pfnMapGpuVirtualAddressCb = iep2_kt_map_gpuva;
      rt.kt_cbs.pfnFreeGpuVirtualAddressCb = iep2_kt_free_gpuva;
      rt.kt_cbs.pfnMakeResidentCb = iep2_kt_make_resident;
      rt.kt_cbs.pfnSubmitCommandCb = iep2_kt_submit_cmd;
      rt.um_cbs.pfnCreateContextVirtualCb = iep2_rt_create_ctx_cb;
      rt.um_cbs.pfnDestroyContextCb = iep2_rt_destroy_ctx_cb;

      g_iep2_kmod_dev = pan_wddm_kmod_dev_create_from_d3d12(
         open_args.hRTAdapter.handle, &rt, &rt.kt_cbs, &rt.cbs, &rt.um_cbs,
         0x0062u, &g_iep2_xport_ctx, 0u, NULL);
      CHECK(g_iep2_kmod_dev != NULL && g_iep2_xport_ctx != NULL);

      pan_wddm_xport_d3d12_queue_begin(g_iep2_xport_ctx,
                                       IEP2_FAKE_RT_CMDQ_HANDLE);
      CHECK(pan_wddm_kmod_video_create_context_node(
               g_iep2_kmod_dev, 5u, (uint32_t)RKG_VID_SUB_UNIT_IEP2,
               &g_iep2_kmod_hctx) == 0);
      pan_wddm_xport_d3d12_queue_end(g_iep2_xport_ctx);
      CHECK(g_iep2_kmod_hctx != 0u);
      dev_mem.kmod_device = g_iep2_kmod_dev;
   }
}

static void
iep2_exec_teardown_device(void)
{
   dev_mem.kmod_device = NULL;
   if (g_iep2_kmod_dev != NULL) {
      if (g_iep2_kmod_hctx != 0u) {
         pan_wddm_kmod_video_destroy_context(g_iep2_kmod_dev,
                                             g_iep2_kmod_hctx);
         g_iep2_kmod_hctx = 0u;
      }
      pan_kmod_dev_destroy(g_iep2_kmod_dev);
      g_iep2_kmod_dev = NULL;
   }
   if (g_iep2_xport_ctx != NULL) {
      pan_wddm_xport_d3d12_ctx_free(g_iep2_xport_ctx);
      g_iep2_xport_ctx = NULL;
   }
   seg_teardown_device();
}

static void
iep2_nv12_surf_init(struct rga3_test_surf *s, uint32_t w, uint32_t h,
                    uint64_t addr, uint64_t c_offset_keep_pitch)
{
   rga3_surf_init(s, (DXGI_FORMAT)T28_DXGI_NV12, w, h, addr, 0u);
   if (c_offset_keep_pitch != 0u) {
      struct d3d12_video_res_layout layout;

      CHECK(d3d12_video_res_layout_get(&s->res, &layout));
      layout.plane_offset[1] = c_offset_keep_pitch;
      d3d12_video_res_cache_set(&s->res.texture.video, &layout);
   }
}

static void
iep2_fill_custom_frame_args(
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in,
   struct rga3_test_surf *cur_s, struct rga3_test_surf *out_s, uint32_t w,
   uint32_t h, uint32_t field_type, uint32_t output_index, uint32_t flags,
   UINT num_past, D3D12DDI_HRESOURCE *past_handles, UINT num_future,
   D3D12DDI_HRESOURCE *future_handles)
{
   rga3_fill_frame_args(out, in, cur_s, out_s, w, h, w, h, FALSE, 1.0f);
   in->FieldType = (D3D12DDI_VIDEO_FIELD_TYPE_0020)field_type;
   in->RateInfo.OutputIndex = output_index;
   in->Flags = (D3D12DDI_VIDEO_PROCESS_INPUT_STREAM_FLAGS_0020)flags;
   in->InputStream[0].ReferenceInfo.NumPastFrames = num_past;
   in->InputStream[0].ReferenceInfo.hDrvPastFrames = past_handles;
   in->InputStream[0].ReferenceInfo.NumFutureFrames = num_future;
   in->InputStream[0].ReferenceInfo.hDrvFutureFrames = future_handles;
}

static const struct iep2_test_update_rec *
iep2_find_update_for_cmdbuf(const void *cmdbuf)
{
   uint32_t i;

   for (i = 0u; i < g_iep2_update_count; ++i) {
      if (g_iep2_updates[i].cmdbuf == cmdbuf)
         return &g_iep2_updates[i];
   }
   return NULL;
}

static void
iep2_map_session_addrs(struct d3d12_video_processor *proc, uint32_t stream)
{
   struct d3d12_vp_iep2_session *sess;
   struct d3d12_resource *dst0 = NULL, *dst1 = NULL, *md = NULL, *mv = NULL,
                         *roi = NULL;

   CHECK(proc != NULL && stream < D3D12_VIDEO_VP_MAX_STREAMS);
   sess = proc->iep2_sessions[stream];
   CHECK(sess != NULL);
   d3d12_vp_iep2_session_get_resources(sess, &dst0, &dst1, &md, &mv, &roi);
   CHECK(dst0 != NULL && dst1 != NULL && md != NULL && mv != NULL &&
         roi != NULL);
   iep2_map_rule_set(d3d12_heap_allocation(d3d12_resource_heap(md)), S_OK,
                     0x02000000ull);
   iep2_map_rule_set(d3d12_heap_allocation(d3d12_resource_heap(mv)), S_OK,
                     0x02200000ull);
   iep2_map_rule_set(d3d12_heap_allocation(d3d12_resource_heap(roi)), S_OK,
                     0x02210000ull);
   iep2_map_rule_set(d3d12_heap_allocation(d3d12_resource_heap(dst0)), S_OK,
                     0x03000000ull);
   iep2_map_rule_set(d3d12_heap_allocation(d3d12_resource_heap(dst1)), S_OK,
                     0x03100000ull);
}

/* 自定义去隔行用例 1：CUSTOM 顶场优先 OutputIndex 0、过去 2 将来 1 的录制。 */
static void
case_iep2_record_with_refs(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s[2], fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[2], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o;
   const struct d3d12_queue_submittable *sub;
   const struct d3d12_vp_iep2_rec *rec;
   struct d3d12_vp_iep2_session *sess;
   struct d3d12_resource *dst0 = NULL, *dst1 = NULL;
   const struct iep2_test_update_rec *fb_u, *main_u;
   const struct d3d12_video_vp_layer_params *fb_layer, *main_layer;
   const struct d3d12_video_vp_output_params *fb_out;

   iep2_exec_setup_device(0);
   vp_objs_begin(&o);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0u);
   iep2_nv12_surf_init(&past_s[0], 720u, 480u, 0xA1000000ull, 0u);
   iep2_nv12_surf_init(&past_s[1], 720u, 480u, 0xA2000000ull, 0u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA3000000ull, 0u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA4000000ull, 0u);
   memset(past_h, 0, sizeof(past_h));
   memset(fut_h, 0, sizeof(fut_h));
   past_h[0].pDrvPrivate = &past_s[0].res;
   past_h[1].pDrvPrivate = &past_s[1].res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 2u, past_h, 1u, fut_h);

   sink_reset();
   rga3_record_frame(&o, proc, &out_args, &in_args);

   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->vp_hw_seg_count == 1u);
   CHECK(sub->cmdbuf_count == 2u);
   CHECK(sub->vp_hw_segs[0]->kind == D3D12_VP_HW_IEP2);
   CHECK(sub->vp_hw_segs[0]->proc == proc);
   rec = (const struct d3d12_vp_iep2_rec *)sub->vp_hw_segs[0]->rec;
   CHECK(rec != NULL);
   CHECK(rec->stream == 0u && rec->width == 720u && rec->height == 480u);
   CHECK(rec->cur_res.pDrvPrivate == &cur_s.res);
   CHECK(rec->past_res.pDrvPrivate == &past_s[1].res);
   CHECK(rec->future_res.pDrvPrivate == &fut_s.res);
   CHECK(rec->field_order == 0u && rec->output_index == 0u);

   sess = proc->iep2_sessions[0];
   CHECK(sess != NULL);
   d3d12_vp_iep2_session_get_resources(sess, &dst0, &dst1, NULL, NULL, NULL);
   CHECK(dst0 != NULL && dst1 != NULL);

   /* 后备命令缓冲走 bob 入口写入会话输出 0。 */
   CHECK(dispatch_count_for_cmdbuf(sub->vp_hw_segs[0]->fallback_cmdbuf) ==
         4u);
   fb_u = iep2_find_update_for_cmdbuf(sub->vp_hw_segs[0]->fallback_cmdbuf);
   CHECK(fb_u != NULL &&
         fb_u->size == sizeof(*fb_layer) + sizeof(*fb_out));
   fb_layer = (const struct d3d12_video_vp_layer_params *)fb_u->data;
   fb_out = (const struct d3d12_video_vp_output_params *)(fb_layer + 1);
   CHECK(fb_layer->field == 0);
   CHECK(fb_layer->plane0_addr == cur_s.res.address);
   CHECK(fb_out->plane0_addr == d3d12_resource_address(dst0));

   /* 主线后续命令缓冲（cmdbufs[1]）改为读取会话输出 0 并按逐行处理。 */
   CHECK(dispatch_count_for_cmdbuf(sub->cmdbufs[1]) == 4u);
   main_u = iep2_find_update_for_cmdbuf(sub->cmdbufs[1]);
   CHECK(main_u != NULL);
   main_layer = (const struct d3d12_video_vp_layer_params *)main_u->data;
   CHECK(main_layer->field == D3D12_VIDEO_VP_FIELD_PROGRESSIVE);
   CHECK(main_layer->plane0_addr == d3d12_resource_address(dst0));

   vp_objs_end(&o);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&past_s[1]);
   rga3_surf_destroy(&past_s[0]);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 2：CUSTOM 缺参考帧（NumPastFrames = 0 或 NumFutureFrames = 0）时
 * 无硬件段，按 bob 照起点录。 */
static void
case_iep2_record_missing_refs_fallback_bob(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o, o_nfut;
   const struct d3d12_queue_submittable *sub;
   const struct iep2_test_update_rec *u;
   const struct d3d12_video_vp_layer_params *layer;

   iep2_exec_setup_device(0);
   vp_objs_begin(&o);
   vp_objs_begin(&o_nfut);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA2000000ull, 0u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA3000000ull, 0u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA4000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 0u, NULL, 1u, fut_h);

   sink_reset();
   rga3_record_frame(&o, proc, &out_args, &in_args);

   sub = (const struct d3d12_queue_submittable *)o.list_mem;
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->cmdbuf_count == 1u);
   CHECK(proc->iep2_sessions[0] == NULL);
   u = iep2_find_update_for_cmdbuf(sub->cmdbufs[0]);
   CHECK(u != NULL);
   layer = (const struct d3d12_video_vp_layer_params *)u->data;
   CHECK(layer->field == 0);
   CHECK(layer->plane0_addr == cur_s.res.address);

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 1u, 0u, 1u, past_h, 0u, NULL);
   rga3_record_frame(&o_nfut, proc, &out_args, &in_args);
   sub = (const struct d3d12_queue_submittable *)o_nfut.list_mem;
   CHECK(sub->vp_hw_seg_count == 0u);
   CHECK(sub->cmdbuf_count == 1u);
   CHECK(proc->iep2_sessions[0] == NULL);
   u = iep2_find_update_for_cmdbuf(sub->cmdbufs[0]);
   CHECK(u != NULL);
   layer = (const struct d3d12_video_vp_layer_params *)u->data;
   CHECK(layer->field == 1);
   CHECK(layer->plane0_addr == cur_s.res.address);

   /* 录制期原因行：第一帧缺过去帧、第二帧缺将来帧，都记为 refs-missing；同一
    * 处理器同一原因只写第一次，所以两帧之后仍只有一行，字段与取值来自第一帧。 */
   CHECK(sink_count("d3d12: video-hw iep2 ") == 1);
   CHECK(sink_count("reason=refs-missing") == 1);
   CHECK(sink_contains("field=past"));
   CHECK(sink_contains("value=0"));
   CHECK(sink_contains("fallback=bob"));

   vp_objs_end(&o_nfut);
   vp_objs_end(&o);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 3：同一张 OutputIndex 0 的列表执行两次时，两次都提交。 */
static void
case_iep2_exec_same_list_twice_runs_twice(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_vp_hw_totals totals;

   iep2_exec_setup_device(0);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0x60000u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA1000000ull, 0x60000u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA2000000ull, 0x60000u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA3000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o, proc, &out_args, &in_args);

   iep2_map_rule_set(cur_s.alloc, S_OK, 0x01000000ull);
   iep2_map_rule_set(fut_s.alloc, S_OK, 0x01100000ull);
   iep2_map_rule_set(past_s.alloc, S_OK, 0x01200000ull);
   iep2_map_session_addrs(proc, 0u);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);

   CHECK(g_iep2_group_submit_calls == 2u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 2u);
   CHECK(totals.iep2_reuse == 0u);
   CHECK(totals.fallback == 0u);

   vp_objs_end(&o);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   destroy_queue(queue_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 4：常速两场（OutputIndex 0、1，三帧相同）：第一张提交且写表逐条
 * 匹配 720x480 TFF 的写表（A_ADDR；目的行距与色度偏移取会话 NV12 实距），
 * 第二张复用不提交。 */
static void
case_iep2_exec_two_fields_run_and_reuse_ref(void)
{
   /* 720x480 I5O2 TFF 写表的期望取共用向量 vcore_iep2_vectors.h（与 vcore 与 D3D11 的
    * 单测同一份）；三帧、两帧输出与三块缓冲的地址由下面的映射规则设定，取值与向量
    * 相同。 */
   const struct vcore_iep2_vec_entry *ref = vcore_iep2_vec_wtab_720x480_tff;
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o0, o1;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_vp_hw_totals totals;
   const struct d3d12_queue_submittable *sub0, *sub1;
   struct d3d12_resource *dst0 = NULL, *dst1 = NULL;
   const struct iep2_test_update_rec *u0, *u1;
   const struct d3d12_video_vp_layer_params *l0, *l1;
   uint32_t i;

   iep2_exec_setup_device(0);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o0);
   vp_objs_begin(&o1);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0x60000u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA1000000ull, 0x60000u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA2000000ull, 0x60000u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA3000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o0, proc, &out_args, &in_args);

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 1u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o1, proc, &out_args, &in_args);

   d3d12_vp_iep2_session_get_resources(proc->iep2_sessions[0], &dst0, &dst1,
                                       NULL, NULL, NULL);
   CHECK(dst0 != NULL && dst1 != NULL);
   sub0 = (const struct d3d12_queue_submittable *)o0.list_mem;
   sub1 = (const struct d3d12_queue_submittable *)o1.list_mem;
   u0 = iep2_find_update_for_cmdbuf(sub0->cmdbufs[1]);
   u1 = iep2_find_update_for_cmdbuf(sub1->cmdbufs[1]);
   CHECK(u0 != NULL && u1 != NULL);
   l0 = (const struct d3d12_video_vp_layer_params *)u0->data;
   l1 = (const struct d3d12_video_vp_layer_params *)u1->data;
   CHECK(l0->plane0_addr == d3d12_resource_address(dst0));
   CHECK(l1->plane0_addr == d3d12_resource_address(dst1));

   iep2_map_rule_set(cur_s.alloc, S_OK, 0x01000000ull);
   iep2_map_rule_set(fut_s.alloc, S_OK, 0x01100000ull);
   iep2_map_rule_set(past_s.alloc, S_OK, 0x01200000ull);
   iep2_map_session_addrs(proc, 0u);

   /* 共用向量的入参与本用例的设定相同：三帧亮度按映射规则，色度偏移 0x60000；两帧
    * 输出与三块缓冲按 iep2_map_session_addrs；会话 NV12 的行距 768。 */
   CHECK(VCORE_IEP2_VEC_WIDTH == 720u && VCORE_IEP2_VEC_HEIGHT == 480u);
   CHECK(VCORE_IEP2_VEC_FIELD_ORDER == IEP2_FIELD_TFF);
   CHECK(VCORE_IEP2_VEC_CUR_Y == 0x01000000u &&
         VCORE_IEP2_VEC_CUR_UV == 0x01000000u + 0x60000u);
   CHECK(VCORE_IEP2_VEC_NXT_Y == 0x01100000u &&
         VCORE_IEP2_VEC_NXT_UV == 0x01100000u + 0x60000u);
   CHECK(VCORE_IEP2_VEC_PRE_Y == 0x01200000u &&
         VCORE_IEP2_VEC_PRE_UV == 0x01200000u + 0x60000u);
   CHECK(VCORE_IEP2_VEC_MD == 0x02000000u && VCORE_IEP2_VEC_MV == 0x02200000u &&
         VCORE_IEP2_VEC_ROI == 0x02210000u);
   CHECK(VCORE_IEP2_VEC_TOP_Y == 0x03000000u &&
         VCORE_IEP2_VEC_BOT_Y == 0x03100000u);
   CHECK(VCORE_IEP2_VEC_WTAB_COUNT == IEP2_WTAB_ENTRIES);
   CHECK(sizeof(vcore_iep2_vec_wtab_720x480_tff) /
            sizeof(vcore_iep2_vec_wtab_720x480_tff[0]) ==
         IEP2_WTAB_ENTRIES);
   {
      const struct iep2_session *is =
         d3d12_vp_iep2_session_iep2(proc->iep2_sessions[0]);
      CHECK(is != NULL && is->dst_stride == VCORE_IEP2_VEC_DST_STRIDE);
   }

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);

   CHECK(g_iep2_group_submit_calls == 1u);
   CHECK(g_iep2_last_priv_bytes == sizeof(RKG_VID_SUB_ENC_PRIV));
   CHECK(g_iep2_last_priv.Table.Magic == RKG_VID_SUB_PRIV_MAGIC);
   CHECK(g_iep2_last_priv.Table.Version == RKG_VID_SUB_PRIV_VERSION);
   CHECK(g_iep2_last_priv.Table.Unit == RKG_VID_SUB_UNIT_IEP2);
   CHECK(g_iep2_last_priv.Table.Format == RKG_VID_SUB_FMT_IEP2);
   CHECK(g_iep2_last_priv.Table.Count == IEP2_WTAB_ENTRIES);
   CHECK(g_iep2_last_priv.UserSeq == 1ull);
   for (i = 0u; i < IEP2_WTAB_ENTRIES; ++i) {
      CHECK(g_iep2_last_priv.Table.Entry[i].Reg == ref[i].reg);
      CHECK(g_iep2_last_priv.Table.Entry[i].Value == ref[i].val);
   }

   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o1.hList);
   CHECK(g_iep2_group_submit_calls == 1u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 1u);
   CHECK(totals.iep2_reuse == 1u);
   CHECK(totals.fallback == 0u);

   /* 倒序再执行 OutputIndex 0 时不再复用，重新提交一次。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);
   CHECK(g_iep2_group_submit_calls == 2u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 2u);
   CHECK(totals.iep2_reuse == 1u);

   vp_objs_end(&o1);
   vp_objs_end(&o0);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   destroy_queue(queue_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 4b：底场优先（BFF）读写 dst[1]/dst[0]，以及倒序（OutputIndex 1 后 0）重提交。 */
static void
case_iep2_exec_odd_even_bff_and_reverse(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o0, o1;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_vp_hw_totals totals;
   const struct d3d12_queue_submittable *sub0, *sub1;
   struct d3d12_resource *dst0 = NULL, *dst1 = NULL;
   const struct iep2_test_update_rec *u0, *u1, *fb0, *fb1;
   const struct d3d12_video_vp_layer_params *l0, *l1, *fbl0, *fbl1;
   uint32_t i, field_val = 0xFFFFFFFFu;

   iep2_exec_setup_device(0);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o0);
   vp_objs_begin(&o1);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0x60000u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA1000000ull, 0x60000u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA2000000ull, 0x60000u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA3000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               2u, 0u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o0, proc, &out_args, &in_args);
   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               2u, 1u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o1, proc, &out_args, &in_args);

   d3d12_vp_iep2_session_get_resources(proc->iep2_sessions[0], &dst0, &dst1,
                                       NULL, NULL, NULL);
   CHECK(dst0 != NULL && dst1 != NULL);
   sub0 = (const struct d3d12_queue_submittable *)o0.list_mem;
   sub1 = (const struct d3d12_queue_submittable *)o1.list_mem;
   fb0 = iep2_find_update_for_cmdbuf(sub0->vp_hw_segs[0]->fallback_cmdbuf);
   fb1 = iep2_find_update_for_cmdbuf(sub1->vp_hw_segs[0]->fallback_cmdbuf);
   u0 = iep2_find_update_for_cmdbuf(sub0->cmdbufs[1]);
   u1 = iep2_find_update_for_cmdbuf(sub1->cmdbufs[1]);
   CHECK(fb0 != NULL && fb1 != NULL && u0 != NULL && u1 != NULL);
   fbl0 = (const struct d3d12_video_vp_layer_params *)fb0->data;
   fbl1 = (const struct d3d12_video_vp_layer_params *)fb1->data;
   l0 = (const struct d3d12_video_vp_layer_params *)u0->data;
   l1 = (const struct d3d12_video_vp_layer_params *)u1->data;
   /* BFF：OutputIndex 0 用场 1 / dst1，OutputIndex 1 用场 0 / dst0。 */
   CHECK(fbl0->field == 1 && l0->plane0_addr == d3d12_resource_address(dst1));
   CHECK(fbl1->field == 0 && l1->plane0_addr == d3d12_resource_address(dst0));

   iep2_map_rule_set(cur_s.alloc, S_OK, 0x01000000ull);
   iep2_map_rule_set(fut_s.alloc, S_OK, 0x01100000ull);
   iep2_map_rule_set(past_s.alloc, S_OK, 0x01200000ull);
   iep2_map_session_addrs(proc, 0u);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;

   /* 先场 1 再场 0：倒序两条都提交，不复用。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o1.hList);
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);
   CHECK(g_iep2_group_submit_calls == 2u);
   for (i = 0u; i < IEP2_WTAB_ENTRIES; ++i) {
      if (g_iep2_last_priv.Table.Entry[i].Reg == 0x040u)
         field_val = g_iep2_last_priv.Table.Entry[i].Value;
   }
   CHECK(field_val == 0x0002FF21u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 2u);
   CHECK(totals.iep2_reuse == 0u);

   /* 紧接着 OutputIndex 1（三帧及 BFF 均与场 0 相同）：复用不提交。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o1.hList);
   CHECK(g_iep2_group_submit_calls == 2u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 2u);
   CHECK(totals.iep2_reuse == 1u);

   vp_objs_end(&o1);
   vp_objs_end(&o0);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   destroy_queue(queue_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 5：0xE0C ReadOk = 0 不污染，ReadOk = 1 写入真运动矢量表
 * （对照 0x00EDF90D 的真运动矢量表），随后带 FRAME_DISCONTINUITY 的帧复位会话，
 * 写表真运动矢量表回到全 0。 */
static void
case_iep2_exec_discontinuity_resets_gmv(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o1, o1b, o2, o3;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   uint32_t i;

   iep2_exec_setup_device(1);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o1);
   vp_objs_begin(&o1b);
   vp_objs_begin(&o2);
   vp_objs_begin(&o3);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0x60000u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA1000000ull, 0x60000u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA2000000ull, 0x60000u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA3000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o1, proc, &out_args, &in_args);
   rga3_record_frame(&o1b, proc, &out_args, &in_args);
   rga3_record_frame(&o2, proc, &out_args, &in_args);
   iep2_fill_custom_frame_args(
      &out_args, &in_args, &cur_s, &out_s, 720u, 480u, 1u, 0u,
      (uint32_t)D3D12DDI_VIDEO_PROCESS_INPUT_STREAM_FLAG_0020_FRAME_DISCONTINUITY,
      1u, past_h, 1u, fut_h);
   rga3_record_frame(&o3, proc, &out_args, &in_args);

   iep2_map_rule_set(cur_s.alloc, S_OK, 0x01000000ull);
   iep2_map_rule_set(fut_s.alloc, S_OK, 0x01100000ull);
   iep2_map_rule_set(past_s.alloc, S_OK, 0x01200000ull);
   iep2_map_session_addrs(proc, 0u);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;

   /* 第 1 帧：首次提交，没有上一作业，不发 0xE0C。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o1.hList);
   CHECK(g_iep2_group_submit_calls == 1u);
   CHECK(g_iep2_esc_calls == 0u);

   /* 第 1b 帧：0xE0C 回 ReadOk = 0（结果尚未写回）时真运动矢量保持全 0。 */
   g_iep2_esc_return_valid = 0;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o1b.hList);
   CHECK(g_iep2_esc_calls == 1u);
   CHECK(g_iep2_esc_last_seq == 1ull);
   CHECK(g_iep2_esc_last_hctx == (uint64_t)(uintptr_t)IEP2_FAKE_RT_CTX_HANDLE);
   for (i = 0u; i < IEP2_WTAB_ENTRIES; ++i) {
      if (g_iep2_last_priv.Table.Entry[i].Reg == 0x128u ||
          g_iep2_last_priv.Table.Entry[i].Reg == 0x12Cu)
         CHECK(g_iep2_last_priv.Table.Entry[i].Value == 0x00000000u);
   }

   /* 设 MvHist 表，第 2 帧通过 0xE0C 反馈填入 0x128/0x12C。 */
   g_iep2_esc_return_valid = 1;
   _Static_assert(VCORE_IEP2_VEC_HIST_WORDS == RKGPU_VIEP_MV_COUNT,
                  "vector histogram must be RKGPU_VIEP_MV_COUNT words");
   memcpy(g_iep2_esc_mv_hist, vcore_iep2_vec_hist, sizeof(g_iep2_esc_mv_hist));
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o2.hList);
   CHECK(g_iep2_esc_calls == 2u);
   CHECK(g_iep2_esc_last_seq == 2ull);
   CHECK(g_iep2_esc_last_hctx == (uint64_t)(uintptr_t)IEP2_FAKE_RT_CTX_HANDLE);
   CHECK(g_iep2_group_submit_calls == 3u);
   for (i = 0u; i < IEP2_WTAB_ENTRIES; ++i) {
      if (g_iep2_last_priv.Table.Entry[i].Reg == 0x128u)
         CHECK(g_iep2_last_priv.Table.Entry[i].Value ==
               VCORE_IEP2_VEC_HIST_MV_TRU0);
      if (g_iep2_last_priv.Table.Entry[i].Reg == 0x12Cu)
         CHECK(g_iep2_last_priv.Table.Entry[i].Value ==
               VCORE_IEP2_VEC_HIST_MV_TRU1);
   }

   /* 第 3 帧：带 FRAME_DISCONTINUITY，写表真运动矢量表回全 0。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o3.hList);
   CHECK(g_iep2_group_submit_calls == 4u);
   CHECK(g_iep2_esc_calls == 2u);
   /* 用户序号按队列递增，重置会话不回到 1，避免取到复位前同号作业的旧结果。 */
   CHECK(g_iep2_last_priv.UserSeq == 4ull);
   for (i = 0u; i < IEP2_WTAB_ENTRIES; ++i) {
      if (g_iep2_last_priv.Table.Entry[i].Reg == 0x128u ||
          g_iep2_last_priv.Table.Entry[i].Reg == 0x12Cu)
         CHECK(g_iep2_last_priv.Table.Entry[i].Value == 0x00000000u);
   }

   vp_objs_end(&o3);
   vp_objs_end(&o2);
   vp_objs_end(&o1b);
   vp_objs_end(&o1);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   destroy_queue(queue_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 6：队列组里没有 HW_IEP2 上下文时，run 回 S_FALSE 并提交后备。 */
static void
case_iep2_exec_no_context_fallback(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   const struct d3d12_queue_submittable *sub;
   struct d3d12_vp_hw_totals totals;
   uint32_t i;
   int saw_fb = 0;

   iep2_exec_setup_device(0);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA1000000ull, 0u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA2000000ull, 0u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA3000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o, proc, &out_args, &in_args);
   sub = (const struct d3d12_queue_submittable *)o.list_mem;

   g_iep2_omit_context = 1;
   sink_reset();
   g_trace_count = 0u;
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o.hList);

   CHECK(g_iep2_group_submit_calls == 0u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 0u);
   CHECK(totals.fallback == 1u);
   CHECK(sink_contains("reason=no-context"));
   for (i = 0u; i < g_trace_count; ++i) {
      if (g_trace[i].kind == SEG_TRACE_QUEUE_SUBMIT && g_trace[i].count == 1u &&
          g_trace[i].cmdbufs[0] == sub->vp_hw_segs[0]->fallback_cmdbuf)
         saw_fb = 1;
   }
   CHECK(saw_fb == 1);

   vp_objs_end(&o);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   destroy_queue(queue_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 7：S1 映射失败与 group_submit 回 E_FAIL 时提交后备、作废复用状态且仅写一次原因，
 * 下一场 OutputIndex 1 仍按 RUN 提交；设备丢失时上报移除。 */
static void
case_iep2_exec_submit_fail_resets_and_logs_once(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o0, o1;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_vp_hw_totals totals;

   iep2_exec_setup_device(0);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o0);
   vp_objs_begin(&o1);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0x60000u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA1000000ull, 0x60000u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA2000000ull, 0x60000u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA3000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o0, proc, &out_args, &in_args);
   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 1u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o1, proc, &out_args, &in_args);

   iep2_map_rule_set(cur_s.alloc, E_FAIL, 0u);
   iep2_map_rule_set(fut_s.alloc, S_OK, 0x01100000ull);
   iep2_map_rule_set(past_s.alloc, S_OK, 0x01200000ull);
   iep2_map_session_addrs(proc, 0u);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;

   /* S1 取输入地址失败：退回后备且原因只写一次。 */
   sink_reset();
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);
   CHECK(sink_count("reason=input-va") == 1);
   CHECK(g_iep2_group_submit_calls == 0u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.fallback == 2u);
   CHECK(totals.iep2_runs == 0u);

   iep2_map_rule_set(cur_s.alloc, S_OK, 0x01000000ull);
   sink_reset();
   g_iep2_submit_inject_hr = E_FAIL;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);
   CHECK(sink_count("submit failed") == 1);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.fallback == 4u);
   CHECK(totals.iep2_runs == 0u);
   /* 失败只作废复用状态、不整份重置会话：两次提交失败的作业序号保留（整份重置会回到
    * next_seq == 1），复用状态停在作废位（输出帧号 1、三帧地址为 0）。 */
   {
      const struct iep2_session *is =
         d3d12_vp_iep2_session_iep2(proc->iep2_sessions[0]);
      CHECK(is != NULL && is->next_seq == 3u && is->last_seq == 2u);
      CHECK(is != NULL && is->last_output_index == 1u && is->last_cur_y == 0u &&
            is->last_nxt_y == 0u && is->last_pre_y == 0u);
   }

   /* 复用状态已被作废，恢复提交后 OutputIndex 1 仍走 RUN 而非误复用。 */
   g_iep2_submit_inject_hr = S_OK;
   g_iep2_group_submit_calls = 0u;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o1.hList);
   CHECK(g_iep2_group_submit_calls == 1u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 1u);
   CHECK(totals.iep2_reuse == 0u);

   /* 设备丢失时中止整批并触发设备移除回调。 */
   d3d12_fake_rt_reset_records(&rt);
   g_iep2_submit_inject_hr = DXGI_ERROR_DEVICE_REMOVED;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);
   CHECK(last_error_cb() == D3DDDIERR_DEVICEREMOVED ||
         d3d12_device_is_removed(&dev_mem) != 0);

   vp_objs_end(&o1);
   vp_objs_end(&o0);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   destroy_queue(queue_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 8：同一处理队列上的两个处理器（各一路）共用队列组的 HW_IEP2
 * 上下文。用户序号按队列分配：第一轮两处理器依次是 1、2；第二轮（帧号 0 不复用，
 * 必走运行）各按自己上一作业的用户序号发 0xE0C（1、2），新的用户序号依次是 3、4。
 * 旧实现取会话的作业序号，第一轮是 1、1，第二轮两次 0xE0C 都带 1，取到的是另一路
 * 的直方图。 */
static void
case_iep2_exec_two_procs_share_context_user_seq(void)
{
   void *proc_mem_a = NULL, *proc_mem_b = NULL;
   struct d3d12_video_processor *proc_a, *proc_b;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs oa, ob;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_vp_hw_totals totals;

   iep2_exec_setup_device(1);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&oa);
   vp_objs_begin(&ob);
   proc_a = iep2_create_proc(&proc_mem_a, 1u, 1920u, 1088u);
   proc_b = iep2_create_proc(&proc_mem_b, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0x60000u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA1000000ull, 0x60000u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA2000000ull, 0x60000u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA3000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&oa, proc_a, &out_args, &in_args);
   rga3_record_frame(&ob, proc_b, &out_args, &in_args);

   iep2_map_rule_set(cur_s.alloc, S_OK, 0x01000000ull);
   iep2_map_rule_set(fut_s.alloc, S_OK, 0x01100000ull);
   iep2_map_rule_set(past_s.alloc, S_OK, 0x01200000ull);
   iep2_map_session_addrs(proc_a, 0u);
   iep2_map_session_addrs(proc_b, 0u);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;

   /* 第一轮：两处理器各交一次；没有上一作业，不发 0xE0C。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &oa.hList);
   CHECK(g_iep2_group_submit_calls == 1u);
   CHECK(g_iep2_last_priv.UserSeq == 1ull);
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &ob.hList);
   CHECK(g_iep2_group_submit_calls == 2u);
   CHECK(g_iep2_last_priv.UserSeq == 2ull);
   CHECK(g_iep2_esc_calls == 0u);

   /* 第二轮：各按自己上一作业的用户序号取结果，新作业接着本队列的序号。 */
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &oa.hList);
   CHECK(g_iep2_esc_calls == 1u);
   CHECK(g_iep2_esc_last_seq == 1ull);
   CHECK(g_iep2_esc_last_hctx == (uint64_t)(uintptr_t)IEP2_FAKE_RT_CTX_HANDLE);
   CHECK(g_iep2_last_priv.UserSeq == 3ull);
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &ob.hList);
   CHECK(g_iep2_esc_calls == 2u);
   CHECK(g_iep2_esc_last_seq == 2ull);
   CHECK(g_iep2_last_priv.UserSeq == 4ull);
   CHECK(g_iep2_group_submit_calls == 4u);

   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 4u);
   CHECK(totals.iep2_reuse == 0u);
   CHECK(totals.fallback == 0u);
   CHECK(totals.iep2_user_seq == 4u);

   vp_objs_end(&ob);
   vp_objs_end(&oa);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem_b);
   rga3_destroy_proc(proc_mem_a);
   destroy_queue(queue_mem);
   iep2_exec_teardown_device();
}

/* 自定义去隔行用例 9：接力（主上下文 GPU 等 HW_IEP2 作业栅栏）失败、不是设备移除：
 * 本段退回后备并只写一次 join failed；作业已经交给硬件，会话围栏记的是本队列的组与
 * 这次提交的栅栏（拆会话要等它）；复用状态已作废，下一场 OutputIndex 1 走 RUN 而非
 * 复用。 */
static void
case_iep2_exec_join_fail_keeps_fence(void)
{
   void *proc_mem = NULL;
   struct d3d12_video_processor *proc;
   struct rga3_test_surf cur_s, past_s, fut_s, out_s;
   D3D12DDI_HRESOURCE past_h[1], fut_h[1];
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct vp_test_objs o0, o1;
   struct d3d12_queue *q = (struct d3d12_queue *)queue_mem;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   struct d3d12_vp_hw_totals totals;
   void *got_group = NULL;
   uint64_t got_fence = 0u;

   iep2_exec_setup_device(0);
   CHECK(create_process_queue(queue_mem) == S_OK);
   vp_objs_begin(&o0);
   vp_objs_begin(&o1);
   proc = iep2_create_proc(&proc_mem, 1u, 1920u, 1088u);

   iep2_nv12_surf_init(&cur_s, 720u, 480u, 0xA0000000ull, 0x60000u);
   iep2_nv12_surf_init(&fut_s, 720u, 480u, 0xA1000000ull, 0x60000u);
   iep2_nv12_surf_init(&past_s, 720u, 480u, 0xA2000000ull, 0x60000u);
   iep2_nv12_surf_init(&out_s, 720u, 480u, 0xA3000000ull, 0u);
   past_h[0].pDrvPrivate = &past_s.res;
   fut_h[0].pDrvPrivate = &fut_s.res;

   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 0u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o0, proc, &out_args, &in_args);
   iep2_fill_custom_frame_args(&out_args, &in_args, &cur_s, &out_s, 720u, 480u,
                               1u, 1u, 0u, 1u, past_h, 1u, fut_h);
   rga3_record_frame(&o1, proc, &out_args, &in_args);

   iep2_map_rule_set(cur_s.alloc, S_OK, 0x01000000ull);
   iep2_map_rule_set(fut_s.alloc, S_OK, 0x01100000ull);
   iep2_map_rule_set(past_s.alloc, S_OK, 0x01200000ull);
   iep2_map_session_addrs(proc, 0u);

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;

   sink_reset();
   g_iep2_join_inject_hr = E_FAIL;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o0.hList);
   CHECK(g_iep2_group_submit_calls == 1u);
   CHECK(g_iep2_last_submit_fence != 0u);
   CHECK(sink_count("join failed") == 1);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.fallback == 1u);
   CHECK(totals.iep2_runs == 0u);
   d3d12_vp_iep2_session_get_fence(proc->iep2_sessions[0], &got_group,
                                   &got_fence);
   CHECK(got_group != NULL && got_group == d3d12_queue_video_group(q));
   CHECK(got_fence == g_iep2_last_submit_fence);

   /* 复用状态已作废：恢复接力后 OutputIndex 1 走 RUN。 */
   g_iep2_join_inject_hr = S_OK;
   seg_vq_table.pfnExecuteCommandLists(hQueue, 1u, &o1.hList);
   CHECK(g_iep2_group_submit_calls == 2u);
   d3d12_vp_hw_queue_totals(q, &totals);
   CHECK(totals.iep2_runs == 1u);
   CHECK(totals.iep2_reuse == 0u);
   CHECK(totals.fallback == 1u);
   d3d12_vp_iep2_session_get_fence(proc->iep2_sessions[0], &got_group,
                                   &got_fence);
   CHECK(got_fence == g_iep2_last_submit_fence);

   vp_objs_end(&o1);
   vp_objs_end(&o0);
   rga3_surf_destroy(&out_s);
   rga3_surf_destroy(&past_s);
   rga3_surf_destroy(&fut_s);
   rga3_surf_destroy(&cur_s);
   rga3_destroy_proc(proc_mem);
   destroy_queue(queue_mem);
   iep2_exec_teardown_device();
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);

   CHECK(d3d12_vp_hw_table[D3D12_VP_HW_RGA3].run == d3d12_vp_rga3_run);
   CHECK(d3d12_vp_hw_table[D3D12_VP_HW_IEP2].run == d3d12_vp_iep2_run);

   case_facts_vp_hw();
   case_availability();
   case_process_plans();
   case_decode_encode_plan_unchanged();
   case_roles_and_fences();
   case_process_queue_create();
   case_process_queue_group_fail();
   case_process_queue_switch_zero();
   case_seg_record_and_reset();
   case_seg_execute_order();
   case_seg_execute_init_wait();
   case_seg_fallback_with_group();
   case_seg_no_group();
   case_seg_fail_stops();
   case_unsegmented_query_heap_unchanged();
   case_queue_gone_hook();
   case_rga3_route_and_exec_match_j1();
   case_rga3_board_vproc_nv12_bgra_709();
   case_rga3_reject_once_and_lut_composite();
   case_rga3_switch_zero();
   case_rga3_run_va32_fail_fallback();
   case_rga3_run_addr_limit_fallback();
   case_rga3_run_submit_fail_disables_proc();
   case_iep2_session_create_and_va32();
   case_iep2_session_reuse();
   case_iep2_session_rebuild_on_resize();
   case_iep2_session_create_fail_oom();
   case_iep2_destroy_wait_and_queue_gone_uaf();
   case_iep2_record_with_refs();
   case_iep2_record_missing_refs_fallback_bob();
   case_iep2_exec_same_list_twice_runs_twice();
   case_iep2_exec_two_fields_run_and_reuse_ref();
   case_iep2_exec_odd_even_bff_and_reverse();
   case_iep2_exec_discontinuity_resets_gmv();
   case_iep2_exec_no_context_fallback();
   case_iep2_exec_submit_fail_resets_and_logs_once();
   case_iep2_exec_two_procs_share_context_user_seq();
   case_iep2_exec_join_fail_keeps_fence();

   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);
   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_vp_hw_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
