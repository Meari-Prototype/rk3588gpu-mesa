/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 派发的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见模块
 * 文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口 pfnDispatch（命令列表表下标 4，d3d12_cmd_dispatch.c）经
 * d3d12_ddi_area_command_lists 装进命令列表表之后调用，与运行时走的是同一条
 * 路。前十个用例的设备用假后端与假运行时建出，管线状态用真的翻译与假后端的
 * 编译从语料建出；第十一个用例把内部逻辑设备建在公共的假 kmod 设备上，管线
 * 状态与命令池、命令缓冲都走真的后端表（模块文档
 * rk3588gpu-win/docs/d3d12/commands/dispatch/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：pfnDispatch 装进命令列表表下标 4；管线状态的两个只读查询在
 *      建成的对象上交出编译结果与摘要四项，不是建成的指针上返回空与假。
 *   2. 状态门：已建、已关闭与没有建出的列表派发被拒（不写命令、不报错误）。
 *   3. 没有管线状态：写原因、跳过，不写命令。
 *   4. 存下的句柄不是建成的管线状态：写原因、跳过。
 *   5. 没有根签名：写原因、跳过。
 *   6. 根签名摘要四项不符（版本、参数个数、静态采样器个数、推常量双字数）：
 *      写原因、跳过；列表与管线状态各用不同的对象说明核对的是摘要。
 *   7. 维数取 0、1、65535、65536（三个维位各一遍）：任一维为 0 什么也不做
 *      （绑定也不发生）；65535 照录；65536 写原因、跳过。
 *   8. 第一次派发绑定并上传（绑编译结果一次、推常量一次、派发一次），第二次
 *      只派发；新录一张列表之后重新绑定（重绑的记账随新命令缓冲清空）。
 *   9. 换管线状态后重绑：两份管线状态建在两个根签名对象上（摘要相同），换
 *      之后派发重新绑定。
 *  10. 上传失败（注入 cmd_push_root 返回 E_OUTOFMEMORY）时不派发、不绑定，报
 *      列表错误一次，列表进入出错态；出错态再派发不再报错。
 *  11. 真实管线状态在假 kmod 设备上经真后端派发一次：内部实例、物理设备与
 *      逻辑设备建在假 kmod 设备上（语料与编译接入的写法），四套绑定布局经真
 *      的后端表建出，cs_root_constants 配根常量加根 UAV 的根签名建成管线状态
 *      （真的翻译与真的 PanVK 编译），命令池、录制器与列表走真的后端表取用
 *      命令缓冲，设根签名与根常量后派发成功（上传、绑定与派发都录进真的命令
 *      缓冲，关闭结束命令缓冲），两个只读查询交出真的编译结果与摘要；拆完
 *      之后假传输的分配数与销毁数相等。
 *
 * 输入说明：维数按"未定、未指定"逐个输入（0、1、65535、65536，三个维位各
 * 一遍）。
 */
// 文档：D12-CMD-DISP

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_dispatch.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_root.h"
#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_kmod.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"

#include "panvk_d3d12.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_adapter_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12dispatchtest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 日志收集（拒绝原因写在断言里核对） ------------------------------------ */

static char sink_buf[16 * 1024];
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
static D3D12DDIARG_OPENADAPTER open_args;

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
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   d3d12_ddi_area_command_lists(&table_list);
}

/* ---- 根签名、着色器与管线状态的辅助 ---------------------------------------- */

/* 运行时给的私有内存。根签名四块（空签名、根常量加根 UAV 两块、单个根常量
 * 一块）、着色器三块与管线状态三块各一块；池、录制器与列表各一块（列表对象
 * 内嵌根参数的两份状态，给足）。 */
static _Alignas(8) unsigned char rsig_empty_mem[4096];
static _Alignas(8) unsigned char rsig_const_mem[4096];
static _Alignas(8) unsigned char rsig_const2_mem[4096];
static _Alignas(8) unsigned char rsig_mismatch_mem[4096];
static _Alignas(8) unsigned char shader_empty_mem[4096];
static _Alignas(8) unsigned char shader_const_mem[4096];
static _Alignas(8) unsigned char shader_const2_mem[4096];
static _Alignas(8) unsigned char pso_empty_mem[256];
static _Alignas(8) unsigned char pso_const_mem[256];
static _Alignas(8) unsigned char pso_const2_mem[256];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

/* 开发板实测的哈希（与翻译单测同一份）。 */
static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

static D3D12DDI_HROOTSIGNATURE
rsig_handle(unsigned char *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

/* 按参数建一个根签名对象。参数为 NULL 时建空签名。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature(D3D12DDI_HDEVICE hDevice, unsigned char *mem,
                      D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE h;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = count;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   memset(mem, 0, 4096);
   h = rsig_handle(mem);
   if (d3d12_root_signature_create(hDevice, &args, h) != S_OK) {
      CHECK(false);
      memset(&h, 0, sizeof(h));
   }
   return h;
}

static void
destroy_root_signature(D3D12DDI_HDEVICE hDevice, unsigned char *mem)
{
   d3d12_root_signature_destroy(hDevice, rsig_handle(mem));
}

static void
root_constants_param(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT reg, UINT space,
                     UINT dwords)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Constants.ShaderRegister = reg;
   param->Constants.RegisterSpace = space;
   param->Constants.Num32BitValues = dwords;
}

static void
root_descriptor_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
                      D3D12DDI_ROOT_PARAMETER_TYPE type, UINT reg, UINT space)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = type;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Descriptor.ShaderRegister = reg;
   param->Descriptor.RegisterSpace = space;
   param->Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
}

/* 根常量加根 UAV 的两个参数（语料 cs_root_constants 读 b0 的四个字、写 u0）。 */
static void
const_uav_params(D3D12DDI_ROOT_PARAMETER_0013 *params)
{
   root_constants_param(&params[0], 0, 0, 4);
   root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
}

/* 用一份语料建出着色器对象。 */
static D3D12DDI_HSHADER
create_shader(D3D12DDI_HDEVICE hDevice,
              const struct d3d12_dxil_corpus_entry *entry, unsigned char *mem)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDI_HSHADER h;
   SIZE_T size;

   memset(&sig, 0, sizeof(sig));
   memset(&args, 0, sizeof(args));
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   size = d3d12_shader_calc_private_size(hDevice, &args);
   CHECK(size > 0 && size <= 4096);
   memset(mem, 0, 4096);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_shader_create_compute(hDevice, &args, h);
   return h;
}

static void
destroy_shader(D3D12DDI_HDEVICE hDevice, unsigned char *mem)
{
   D3D12DDI_HSHADER h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_shader_destroy(hDevice, h);
}

/* 用语料与根签名建出计算管线状态。 */
static D3D12DDI_HPIPELINESTATE
create_pipeline(D3D12DDI_HDEVICE hDevice,
                const struct d3d12_dxil_corpus_entry *entry,
                unsigned char *shader_mem,
                D3D12DDI_HROOTSIGNATURE hRootSignature, unsigned char *pso_mem)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;

   hShader = create_shader(hDevice, entry, shader_mem);
   memset(&args, 0, sizeof(args));
   args.hComputeShader = hShader;
   args.hRootSignature = hRootSignature;
   args.SampleMask = 0xffffffff; /* 开发板实测 */
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1; /* 开发板实测 */
   args.NodeMask = 0x1;       /* 开发板实测 */
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(pso_mem, 0, 256);
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = pso_mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   if (d3d12_pipeline_create(hDevice, &args, hPso, hRtPso) != S_OK) {
      CHECK(false);
      memset(&hPso, 0, sizeof(hPso));
   }
   return hPso;
}

static void
destroy_pipeline(D3D12DDI_HDEVICE hDevice, unsigned char *pso_mem)
{
   D3D12DDI_HPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pso_mem;
   d3d12_pipeline_destroy(hDevice, h);
}

/* ---- 池、录制器与列表的辅助 ------------------------------------------------ */

static HRESULT
create_pool(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(&args, 0, sizeof(args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   return core_table.pfnCreateCommandPool(make_device(), &args, hPool);
}

static HRESULT
create_recorder(void)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   return core_table.pfnCreateCommandRecorder(make_device(), &args, hRecorder);
}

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

static D3D12DDI_HCOMMANDLIST
list_handle(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static D3D12DDI_HPIPELINESTATE
pso_handle(unsigned char *mem)
{
   D3D12DDI_HPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static void
create_list(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt; /* 错误回调经它记录 */
   CHECK(core_table.pfnCreateCommandList(make_device(), &args,
                                         list_handle(list_mem),
                                         hRTList) == S_OK);
}

static void
destroy_list(void)
{
   core_table.pfnDestroyCommandList(make_device(), list_handle(list_mem));
}

static void
reset_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   cl_table.pfnResetCommandList(list_handle(list_mem), &args);
}

static void
close_list(void)
{
   cl_table.pfnCloseCommandList(list_handle(list_mem));
}

/* 建池、录制器与列表并复位列表：回到录制态。 */
static void
begin_recording(void)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_list();
   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   destroy_list();
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnDestroyCommandPool(make_device(), hPool);
}

/* ---- 后端调用的计数辅助 ---------------------------------------------------- */

static int cmd_mark;

static void
cmd_mark_now(void)
{
   cmd_mark = d3d12_fake_backend_cmd_call_count();
}

static int
cmd_count_since(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   int count = 0;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_cmd_call *
cmd_last_since(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   const struct d3d12_fake_backend_cmd_call *found = NULL;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

static int bind_mark;

static void
bind_mark_now(void)
{
   bind_mark = d3d12_fake_backend_bind_call_count();
}

static int
bind_count_since(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   int count = 0;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_bind_call *
bind_last_since(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   const struct d3d12_fake_backend_bind_call *found = NULL;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

/* 列表错误回调（pfnSetCommandListErrorCb）收到的错误条数：记录里 hr 非 S_OK
 * 的项（选表回调的记录 table 非空、hr 为 S_OK，不计入）。 */
static int
list_error_count(void)
{
   int n = d3d12_fake_rt_cmdlist_count(&rt);
   int i;
   int count = 0;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_rt_cmdlist_cb *rec = d3d12_fake_rt_cmdlist(&rt, i);

      if (rec != NULL && rec->table == NULL && rec->hr != S_OK)
         count++;
   }
   return count;
}

/* ---- 1. 按区填表与两个只读查询 --------------------------------------------- */

static void
case_table_entries(void)
{
   CHECK(cl_table.pfnDispatch == d3d12_cmd_list_dispatch);
}

static void
case_pipeline_queries(void)
{
   struct d3d12_pipeline_root_signature rsig;

   /* 建成的对象：编译结果是假后端交出的哨兵，摘要四项与建参数一致（空签名：
    * 1.2 版、0 个参数、0 个静态采样器、0 个推常量双字）。 */
   CHECK(d3d12_pipeline_get_shader(
            (const struct d3d12_pipeline *)pso_empty_mem) != NULL);
   CHECK(d3d12_pipeline_get_root_signature(
            (const struct d3d12_pipeline *)pso_empty_mem, &rsig));
   CHECK(rsig.version == D3D12_RSIG_VERSION_1_2);
   CHECK(rsig.num_parameters == 0);
   CHECK(rsig.num_static_samplers == 0);
   CHECK(rsig.push_constant_dwords == 0);

   /* 不是建成的指针：查询返回空与假，out 不动。 */
   CHECK(d3d12_pipeline_get_shader(NULL) == NULL);
   CHECK(d3d12_pipeline_get_shader(
            (const struct d3d12_pipeline *)rsig_empty_mem) == NULL);
   memset(&rsig, 0xaa, sizeof(rsig));
   CHECK(!d3d12_pipeline_get_root_signature(NULL, &rsig));
   CHECK(!d3d12_pipeline_get_root_signature(
            (const struct d3d12_pipeline *)rsig_empty_mem, &rsig));
   CHECK(rsig.version == 0xaaaaaaaa && rsig.num_parameters == 0xaaaaaaaa);
}

/* ---- 2. 状态门 ------------------------------------------------------------- */

static void
case_state_gates(void)
{
   /* 记录与失败注入清零（假表保持装着）：假后端的记录数组有限，各组只看
    * 本组的调用记录。 */
   d3d12_fake_backend_reset();

   /* 已建（没有复位过）：拒绝，不写命令、不报错误。 */
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_list();
   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(list_error_count() == 0);
   end_recording();

   /* 已关闭：拒绝。 */
   begin_recording();
   close_list();
   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(list_error_count() == 0);
   end_recording();

   /* 没有建出的句柄：拒绝。 */
   {
      uint64_t garbage[4];
      D3D12DDI_HCOMMANDLIST h;

      memset(garbage, 0, sizeof(garbage));
      memset(&h, 0, sizeof(h));
      h.pDrvPrivate = garbage;
      cmd_mark_now();
      cl_table.pfnDispatch(h, 1, 1, 1);
      CHECK(cmd_count_since("cmd:dispatch") == 0);
   }
}

/* ---- 3～7. 派发的各项拒绝与维数 -------------------------------------------- */

static void
case_rejections_and_dims(D3D12DDI_HROOTSIGNATURE h_empty,
                         D3D12DDI_HROOTSIGNATURE h_mismatch)
{
   struct d3d12_pipeline_root_signature rsig;

   d3d12_fake_backend_reset();

   /* 3. 没有管线状态：写原因、跳过。 */
   begin_recording();
   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(list_error_count() == 0);
   CHECK(sink_contains("no pipeline state is set"));
   end_recording();

   /* 4. 存下的句柄不是建成的管线状态：SetPipelineState 只存指针，派发用只读
    * 查询核对建成标记。 */
   begin_recording();
   {
      D3D12DDI_HPIPELINESTATE h;

      memset(&h, 0, sizeof(h));
      h.pDrvPrivate = rsig_mismatch_mem; /* 不是管线状态对象 */
      cl_table.pfnSetPipelineState(list_handle(list_mem), h);
   }
   sink_reset();
   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(list_error_count() == 0);
   CHECK(sink_contains("is not a created compute pipeline state"));
   end_recording();

   /* 5. 没有根签名：设了管线状态、没设根签名，跳过。 */
   begin_recording();
   cl_table.pfnSetPipelineState(list_handle(list_mem), pso_handle(pso_const_mem));
   sink_reset();
   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(sink_contains("no root signature is set"));
   end_recording();

   /* 6. 摘要四项不符：列表的根签名（1 个根常量）与管线状态的（根常量加根
    * UAV）参数个数与推常量双字数都不一致；两边是不同的对象。 */
   begin_recording();
   cl_table.pfnSetPipelineState(list_handle(list_mem), pso_handle(pso_const_mem));
   cl_table.pfnSetComputeRootSignature(list_handle(list_mem), h_mismatch);
   sink_reset();
   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(sink_contains("does not match the pipeline state"));
   end_recording();

   /* 7. 维数：设空签名的管线状态与同一个根签名，之后逐组派发。
    *    任一维为 0 什么也不做（绑定也不发生）；65535 照录；65536 拒绝。 */
   begin_recording();
   cl_table.pfnSetPipelineState(list_handle(list_mem), pso_handle(pso_empty_mem));
   cl_table.pfnSetComputeRootSignature(list_handle(list_mem), h_empty);
   CHECK(d3d12_pipeline_get_root_signature(
            (const struct d3d12_pipeline *)pso_empty_mem, &rsig));
   CHECK(rsig.push_constant_dwords == 0);

   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 0, 1, 1);
   cl_table.pfnDispatch(list_handle(list_mem), 1, 0, 1);
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   cl_table.pfnDispatch(list_handle(list_mem), 65535, 1, 1);
   cl_table.pfnDispatch(list_handle(list_mem), 1, 65535, 1);
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 65535);
   CHECK(cmd_count_since("cmd:dispatch") == 3);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *rec =
         cmd_last_since("cmd:dispatch");

      CHECK(rec != NULL && rec->group[0] == 1 && rec->group[1] == 1 &&
            rec->group[2] == 65535);
   }

   sink_reset();
   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 65536, 1, 1);
   cl_table.pfnDispatch(list_handle(list_mem), 1, 65536, 1);
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 65536);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(list_error_count() == 0);
   CHECK(sink_contains("exceed the per-dimension limit 65535"));
   end_recording();
}

/* ---- 8～10. 上传、重绑与上传失败 ------------------------------------------- */

static void
case_upload_and_rebind(D3D12DDI_HROOTSIGNATURE h_const,
                       D3D12DDI_HROOTSIGNATURE h_const2)
{
   const UINT constants[4] = { 11, 22, 33, 44 };
   struct d3d12_pipeline_root_signature rsig;

   d3d12_fake_backend_reset();

   /* 8. 第一次派发绑定并上传，第二次只派发。管线状态与列表都建在同一个根
    * 签名（4 个根常量加根 UAV，推常量 6 个双字）上。 */
   CHECK(d3d12_pipeline_get_root_signature(
            (const struct d3d12_pipeline *)pso_const_mem, &rsig));
   CHECK(rsig.push_constant_dwords == 6);

   begin_recording();
   cl_table.pfnSetPipelineState(list_handle(list_mem), pso_handle(pso_const_mem));
   cl_table.pfnSetComputeRootSignature(list_handle(list_mem), h_const);
   cl_table.pfnSetComputeRoot32BitConstants(list_handle(list_mem), 0, 4,
                                            constants, 0);

   cmd_mark_now();
   bind_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 2, 3, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *rec =
         cmd_last_since("cmd:dispatch");

      CHECK(rec != NULL && rec->group[0] == 2 && rec->group[1] == 3 &&
            rec->group[2] == 1);
   }
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");

      CHECK(push != NULL && push->dwords == 6);
   }
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)list_mem) ==
         (const void *)pso_const_mem);

   /* 第二次派发：上传与绑定都不再发生，只有一次派发。 */
   cmd_mark_now();
   bind_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   end_recording();

   /* 新录一张列表之后重新绑定：重绑的记账随新命令缓冲清空。 */
   begin_recording();
   cl_table.pfnSetPipelineState(list_handle(list_mem), pso_handle(pso_const_mem));
   cl_table.pfnSetComputeRootSignature(list_handle(list_mem), h_const);
   cl_table.pfnSetComputeRoot32BitConstants(list_handle(list_mem), 0, 4,
                                            constants, 0);
   cmd_mark_now();
   bind_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   end_recording();

   /* 9. 换管线状态后重绑：第二份管线状态建在另一个根签名对象上（摘要相同），
    * 换之后派发重新绑定。 */
   begin_recording();
   cl_table.pfnSetPipelineState(list_handle(list_mem), pso_handle(pso_const_mem));
   cl_table.pfnSetComputeRootSignature(list_handle(list_mem), h_const);
   cl_table.pfnSetComputeRoot32BitConstants(list_handle(list_mem), 0, 4,
                                            constants, 0);
   cmd_mark_now();
   bind_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   cl_table.pfnSetPipelineState(list_handle(list_mem), pso_handle(pso_const2_mem));
   cmd_mark_now();
   bind_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)list_mem) ==
         (const void *)pso_const2_mem);
   end_recording();
}

/* 10. 上传失败：注入 cmd_push_root 返回 E_OUTOFMEMORY（本用例自己的一张后端
 * 表，其余各项仍是假后端）。派发不录、不绑定，报列表错误一次，列表进入
 * 出错态。 */
static HRESULT
fail_cmd_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                   const uint32_t *push, uint32_t dwords)
{
   (void)dev;
   (void)cmdbuf;
   (void)stages;
   (void)push;
   (void)dwords;
   return E_OUTOFMEMORY;
}

static void
case_upload_failure(D3D12DDI_HROOTSIGNATURE h_const)
{
   struct d3d12_device_backend fail_backend;
   struct d3d12_cmd_backend fail_cmd;
   const struct d3d12_device_backend *saved = dev_mem.backend;
   const UINT constants[4] = { 1, 2, 3, 4 };

   d3d12_fake_backend_reset();
   sink_reset();
   fail_backend = *d3d12_fake_backend_table();
   fail_cmd = *fail_backend.cmd;
   fail_cmd.cmd_push_root = fail_cmd_push_root;
   fail_backend.cmd = &fail_cmd;
   dev_mem.backend = &fail_backend;

   begin_recording();
   cl_table.pfnSetPipelineState(list_handle(list_mem), pso_handle(pso_const_mem));
   cl_table.pfnSetComputeRootSignature(list_handle(list_mem), h_const);
   cl_table.pfnSetComputeRoot32BitConstants(list_handle(list_mem), 0, 4,
                                            constants, 0);
   cmd_mark_now();
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(list_error_count() == 1);
   CHECK(sink_contains("d3d12_root_apply_compute returned HRESULT "
                       "0x8007000e"));

   /* 出错态按转换表忽略：再派发不再报错，也不写命令。 */
   cl_table.pfnDispatch(list_handle(list_mem), 1, 1, 1);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(list_error_count() == 1);
   end_recording();

   dev_mem.backend = saved;
}

/* ---- 11. 假 kmod 设备上经真后端派发一次 ------------------------------------ */

/* 真的后端表（d3d12_device_panvk.c 定义，d3d12_device.c 以同一写法引用）。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

static struct d3d12_fake_kmod real_fk;
static struct d3d12_device real_dev;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 real_core;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 real_cl;
static uint64_t real_pool_mem[64];
static uint64_t real_recorder_mem[64];
static uint64_t real_list_mem[320];
static _Alignas(8) unsigned char real_rsig_mem[4096];
static _Alignas(8) unsigned char real_shader_mem[4096];
static _Alignas(8) unsigned char real_pso_mem[256];

static int real_errors;

static VOID APIENTRY CALLBACK
real_set_error_cb(D3D10DDI_HRTDEVICE hRTDevice, HRESULT hr)
{
   (void)hRTDevice;
   (void)hr;
   real_errors++;
}

static D3D12DDI_HDEVICE
real_device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &real_dev;
   return h;
}

static D3D12DDI_HCOMMANDLIST
real_list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = real_list_mem;
   return h;
}

static void
case_real_backend_dispatch(void)
{
   struct panvk_instance *instance = NULL;
   struct panvk_physical_device *phys = NULL;
   struct panvk_device *ldev = NULL;
   struct pan_kmod_dev *preset;
   struct d3d12_ddi_tables table_list;
   struct d3d12_pipeline_root_signature rsig;
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 rec_args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDI_HRTCOMMANDLIST hRTList;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HROOTSIGNATURE hRsig;
   D3D12DDI_HPIPELINESTATE hPso;
   const UINT constants[4] = { 5, 6, 7, 8 };
   VkResult result;

   /* 内部实例、物理设备与逻辑设备建在公共的假 kmod 设备上（语料与编译接入
    * 的写法，模块文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/）。 */
   d3d12_fake_kmod_init(&real_fk);
   real_fk.props = true;
   preset = d3d12_fake_kmod_build_dev(&real_fk, &real_fk.full_xport);
   CHECK(preset != NULL);
   if (preset == NULL)
      return;
   result = panvk_d3d12_internal_instance_create(&instance);
   CHECK(result == VK_SUCCESS && instance != NULL);
   if (instance == NULL)
      return;
   result = panvk_d3d12_internal_physical_device_create(instance, preset,
                                                        &phys);
   CHECK(result == VK_SUCCESS && phys != NULL);
   if (phys == NULL)
      goto out;
   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL);
   if (ldev == NULL)
      goto out;

   /* 设备对象就地构造：后端表指真的 PanVK 一侧，四套绑定布局经真的入口建出。 */
   memset(&real_dev, 0, sizeof(real_dev));
   real_dev.hRTDevice.handle = (void *)0x5566;
   real_dev.um_callbacks.pfnSetErrorCb = real_set_error_cb;
   real_dev.backend = &d3d12_device_backend_panvk;
   real_dev.logical_device = ldev;
   CHECK(real_dev.backend->binding_layouts_create(&real_dev) == S_OK);

   memset(&real_core, 0, sizeof(real_core));
   memset(&real_cl, 0, sizeof(real_cl));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &real_core;
   table_list.command_list = &real_cl;
   d3d12_ddi_area_command_lists(&table_list);

   /* 根签名（4 个根常量加根 UAV）、着色器与管线状态：真的翻译与真的 PanVK
    * 编译。 */
   const_uav_params(params);
   hRsig = create_root_signature(real_device_handle(), real_rsig_mem, params, 2);
   CHECK(hRsig.pDrvPrivate != NULL);
   hPso = create_pipeline(real_device_handle(),
                          &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS],
                          real_shader_mem, hRsig, real_pso_mem);
   CHECK(hPso.pDrvPrivate != NULL);
   CHECK(real_errors == 0);

   /* 两个只读查询：真的编译结果与摘要四项（1.2 版、2 个参数、0 个静态采样器、
    * 6 个推常量双字）。 */
   CHECK(d3d12_pipeline_get_shader(
            (const struct d3d12_pipeline *)real_pso_mem) != NULL);
   CHECK(d3d12_pipeline_get_root_signature(
            (const struct d3d12_pipeline *)real_pso_mem, &rsig));
   CHECK(rsig.version == D3D12_RSIG_VERSION_1_2);
   CHECK(rsig.num_parameters == 2);
   CHECK(rsig.num_static_samplers == 0);
   CHECK(rsig.push_constant_dwords == 6);

   /* 命令池、录制器与列表：池经真的后端表建在内部逻辑设备上，复位经真的取用
    * 交出真的命令缓冲。 */
   memset(real_pool_mem, 0, sizeof(real_pool_mem));
   memset(&pool_args, 0, sizeof(pool_args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = real_pool_mem;
   CHECK(real_core.pfnCreateCommandPool(real_device_handle(), &pool_args,
                                        hPool) == S_OK);
   memset(real_recorder_mem, 0, sizeof(real_recorder_mem));
   memset(&rec_args, 0, sizeof(rec_args));
   rec_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = real_recorder_mem;
   CHECK(real_core.pfnCreateCommandRecorder(real_device_handle(), &rec_args,
                                            hRecorder) == S_OK);
   {
      D3D12DDI_HCOMMANDPOOL_0040 hPoolTarget;

      memset(&hPoolTarget, 0, sizeof(hPoolTarget));
      hPoolTarget.pDrvPrivate = real_pool_mem;
      real_core.pfnCommandRecorderSetCommandPoolAsTarget(
         real_device_handle(), hRecorder, hPoolTarget);
   }
   memset(real_list_mem, 0, sizeof(real_list_mem));
   memset(&list_args, 0, sizeof(list_args));
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   list_args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = (void *)0x7788;
   CHECK(real_core.pfnCreateCommandList(real_device_handle(), &list_args,
                                        real_list_handle(), hRTList) == S_OK);
   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder.pDrvPrivate = real_recorder_mem;
   real_cl.pfnResetCommandList(real_list_handle(), &reset_args);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)real_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 设根签名与根常量后派发：上传（真的推常量）、绑定（真的编译结果）与派发
    * 都录进真的命令缓冲。 */
   real_cl.pfnSetPipelineState(real_list_handle(), hPso);
   real_cl.pfnSetComputeRootSignature(real_list_handle(), hRsig);
   real_cl.pfnSetComputeRoot32BitConstants(real_list_handle(), 0, 4, constants,
                                           0);
   real_cl.pfnDispatch(real_list_handle(), 1, 1, 1);
   CHECK(real_errors == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)real_list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_cmd_list_compute_bound((struct d3d12_cmd_list *)real_list_mem) ==
         (const void *)real_pso_mem);

   /* 关闭：全局屏障与结束命令缓冲都经真的后端表。 */
   real_cl.pfnCloseCommandList(real_list_handle());
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)real_list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(real_errors == 0);

   real_core.pfnDestroyCommandList(real_device_handle(), real_list_handle());
   real_core.pfnDestroyCommandRecorder(real_device_handle(), hRecorder);
   real_core.pfnDestroyCommandPool(real_device_handle(), hPool);
   destroy_pipeline(real_device_handle(), real_pso_mem);
   destroy_shader(real_device_handle(), real_shader_mem);
   destroy_root_signature(real_device_handle(), real_rsig_mem);
   real_dev.backend->binding_layouts_destroy(&real_dev);

out:
   if (ldev != NULL)
      panvk_d3d12_internal_logical_device_destroy(ldev);
   if (phys != NULL)
      panvk_d3d12_internal_physical_device_destroy(phys);
   if (instance != NULL)
      panvk_d3d12_internal_instance_destroy(instance);
   CHECK(real_errors == 0);
   CHECK(real_fk.allocs == real_fk.alloc_frees);
}

/* ---- 用例表 ---------------------------------------------------------------- */

/* 计算准备的两条状态门与摘要比较：列表没有建出（根参数状态与堆状态取不到）
 * 时 d3d12_cmd_compute_check 写原因、回假，行尾按调用方的名称写"dispatch"或
 * "indirect execution"，计数键按入口各记；摘要比较四项都相同才相符，任一个
 * 指针为空回假并把摘要清零。 */
static void
case_compute_gate(void)
{
   struct d3d12_cmd_compute compute;
   struct d3d12_pipeline_root_signature pso;
   struct d3d12_root_signature_layout layout;

   sink_reset();
   memset(&compute, 0x5a, sizeof(compute));
   CHECK(!d3d12_cmd_compute_check("pfnDispatch", "dispatch", NULL, &compute));
   CHECK(sink_contains("is not available, the dispatch is skipped"));
   CHECK(!d3d12_cmd_compute_check("pfnExecuteIndirect", "indirect execution",
                                  NULL, &compute));
   CHECK(sink_contains("is not available, the indirect execution is skipped"));

   memset(&pso, 0, sizeof(pso));
   memset(&layout, 0x5a, sizeof(layout));
   CHECK(!d3d12_root_signature_matches_pipeline(NULL, &pso, &layout));
   CHECK(layout.version == 0 && layout.num_parameters == 0 &&
         layout.num_static_samplers == 0 && layout.push_constant_dwords == 0);
   CHECK(!d3d12_root_signature_matches_pipeline(NULL, NULL, NULL));
}

int
main(void)
{
   D3D12DDI_HROOTSIGNATURE h_empty;
   D3D12DDI_HROOTSIGNATURE h_const;
   D3D12DDI_HROOTSIGNATURE h_const2;
   D3D12DDI_HROOTSIGNATURE h_mismatch;

   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();

   /* 根签名：空签名（cs_empty 配它）、根常量加根 UAV 的两个对象（两份管线状态分
    * 别建在它们上，摘要相同）与单个根常量的一个对象（只有列表用它，摘要与
    * 两份管线状态都不符）。 */
   h_empty = create_root_signature(make_device(), rsig_empty_mem, NULL, 0);
   {
      D3D12DDI_ROOT_PARAMETER_0013 params[2];

      const_uav_params(params);
      h_const = create_root_signature(make_device(), rsig_const_mem, params, 2);
      h_const2 =
         create_root_signature(make_device(), rsig_const2_mem, params, 2);
   }
   {
      D3D12DDI_ROOT_PARAMETER_0013 params[1];

      root_constants_param(&params[0], 0, 0, 1);
      h_mismatch =
         create_root_signature(make_device(), rsig_mismatch_mem, params, 1);
   }

   /* 管线状态：cs_empty 配空签名、cs_root_constants 配根常量加根 UAV 的两份。 */
   create_pipeline(make_device(),
                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY],
                   shader_empty_mem, h_empty, pso_empty_mem);
   create_pipeline(make_device(),
                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS],
                   shader_const_mem, h_const, pso_const_mem);
   create_pipeline(make_device(),
                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS],
                   shader_const2_mem, h_const2, pso_const2_mem);
   CHECK(d3d12_pipeline_get_shader(
            (const struct d3d12_pipeline *)pso_const_mem) != NULL);

   /* 管线状态建成之后着色器对象即可销毁（对象不引用着色器对象的内存）。 */
   destroy_shader(make_device(), shader_empty_mem);
   destroy_shader(make_device(), shader_const_mem);
   destroy_shader(make_device(), shader_const2_mem);

   case_table_entries();
   case_pipeline_queries();
   case_state_gates();
   case_compute_gate();
   case_rejections_and_dims(h_empty, h_mismatch);
   case_upload_and_rebind(h_const, h_const2);
   case_upload_failure(h_const);

   destroy_pipeline(make_device(), pso_empty_mem);
   destroy_pipeline(make_device(), pso_const_mem);
   destroy_pipeline(make_device(), pso_const2_mem);
   destroy_root_signature(make_device(), rsig_empty_mem);
   destroy_root_signature(make_device(), rsig_const_mem);
   destroy_root_signature(make_device(), rsig_const2_mem);
   destroy_root_signature(make_device(), rsig_mismatch_mem);
   destroy_device();

   /* 建拆配平：设备上的着色器与管线状态计数、进程内的根签名计数都归零。 */
   CHECK(dev_mem.live[D3D12_DEVICE_LIVE_SHADER] == 0);
   CHECK(dev_mem.live[D3D12_DEVICE_LIVE_PIPELINE_STATE] == 0);
   CHECK(d3d12_root_signature_live_count() == 0);

   case_real_backend_dispatch();

   if (fails != 0) {
      fprintf(stderr, "d3d12_cmd_dispatch_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_cmd_dispatch_test: ok\n");
   return 0;
}
