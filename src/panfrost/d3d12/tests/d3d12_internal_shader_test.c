/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 内部计算着色器的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测接口是 d3d12_internal_shader.h 的派发助手与按设备的编译销毁（模块文档
 * rk3588gpu-win/docs/d3d12/commands/dispatch/design.md 的微模块
 * "D12-CMD-DISP-ISH 内部计算着色器"）。用例与"电脑上的检查"逐条对应：
 *   1. 推常量布局：d3d12_internal_shader.h 各推常量结构体的成员偏移与生成的码流
 *      里的偏移（d3d12_internal_spirv.h 的对应数组，取自 GLSL 的 push_constant
 *      块）逐个一致，结构体大小够放整块（编译期断言在头里）；汇集表的每项按
 *      16 字节、字段偏移与结构体一致。query_gather 与 query_binary 用 64 位
 *      整数读写：码流带 Int64 能力，PanVK 报 shaderInt64 为真（第 7 条的真后端
 *      用例核对报告，本条第 3 组的检查核对码流）；b10_convert 也按 64 位窗口
 *      拆包，带同一个能力；dec_histogram 同样按 64 位窗口读 2 字节样本（见第 9
 *      条）。枚举的下标与 d3d12_internal_shader.c 的描述表一致：解码直方图接在
 *      表尾，表项数比改动前多一项。
 *   2. 组数换算：d3d12_internal_shader_groups 的边界（0、1、一组满、跨组、
 *      线程总数恰为 32 位 uint 的上界与超出、输出指针为空）。
 *   3. 编译失败（假后端注入 E_OUTOFMEMORY）：不绑、不推、不派发，报列表错误
 *      一次，列表进入出错态；本用例先于下面的成功用例运行，恢复成功路径之后的
 *      再试由下一个用例的第一次编译覆盖。
 *   4. 按设备编译与缓存（假后端）：第一次派发助手编译一份（码流、入口名、推
 *      常量字节数照原样交给编译入口），第二次用不再编译；绑内部着色器、推
 *      常量（阶段、双字数）、派发（组数）按次序到达后端；之后清重绑记账并
 *      作废根参数状态；随后应用的派发重新绑定应用的着色器并重传根参数；
 *      indirect_count、query_gather、query_binary 是同一设备上的另外三份，
 *      第一次用到时各编译一次；query_gather 的表项数跨组（entry_count=65 时
 *      2 组）。predicate_resolve 在单独一台设备上编一次，推常量的字节当场
 *      核对；query_gather 的推常量也在另一台设备上按捕获的字节核对（三个地址、
 *      项数与字段数，字段数 2 与 1 各一次）。
 *   5. 两台设备的缓存互不影响：第二台设备第一次用到也自己编一次、第二次用
 *      不再编译，第一台设备的缓存不受影响；拆第二台设备的内部着色器之后
 *      第一台设备仍用自己那份。
 *   6. 参数不合法：push 为空或组数为 0 返回 E_INVALIDARG，不写命令、不报列表
 *      错误。五份着色器的助手各核一次。
 *   7. 真后端编译：内部逻辑设备建在假 kmod 设备上，各份生成的码流经真的
 *      后端表编出（生成的 SPIR-V 编不出时本微模块按模块文档停下），派发助手
 *      的绑定、推常量与派发都录进真的命令缓冲，关闭结束命令缓冲；显式销毁
 *      内部着色器（拆设备时由 d3d12_device_destroy 在拆 PanVK 一侧之前调）
 *      之后假传输的分配数与销毁数相等。
 *   8. 命令缓冲级的派发助手（10 位紧凑面转 P010 的着色器）：假后端上一个
 *      专门的设备对象，绑、推常量（字节数 = 结构大小）、派发按次序到达后端，
 *      不碰任何命令列表的记账、根参数状态与出错态；参数不合法返回 E_INVALIDARG
 *      且没有后端调用。
 *   9. 解码直方图的取样与分箱算式：一份与 dec_histogram.comp 同式的 C 参照对
 *      16×8 合成帧算出 NV12 与 P010 的 Y、U、V 六个直方图，非 0
 *      分箱与计数逐项取同一参照的结果；清零只写 256 个字，
 *      bins 不是 256 或样本宽度不是 1、2 字节时不写（该着色器的防御路径）。
 *
 * 输入说明：派发助手的推常量（地址与图案）不经 DDI、由运行时构造，取本用例
 * 自设的取值。直方图的样值
 * 与分箱取 16×8 合成帧（按 dec_histogram.comp 的取样与分箱式在 C 里逐值算），
 * 不是本用例自设的数。
 */
// 文档：D12-CMD-DISP

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_root.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_kmod.h"
#include "d3d12_fake_rt.h"
#include "d3d12_internal_shader.h"
#include "d3d12_internal_spirv.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_policy.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_backend.h"
#include "d3d12_video_vp_rules.h"

#include "panvk_d3d12.h"
#include "panvk_physical_device.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_adapter_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12internalshadertest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 日志收集 --------------------------------------------------------------- */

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

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* ---- 假后端的设备、适配器与表 ------------------------------------------------ */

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

/* 运行时给的私有内存：根签名（根常量加根 UAV）一块、着色器与管线状态各一块、
 * 池、录制器与列表各一块（列表对象内嵌根参数的两份状态，给足）。 */
static _Alignas(8) unsigned char rsig_const_mem[4096];
static _Alignas(8) unsigned char shader_const_mem[4096];
static _Alignas(8) unsigned char pso_const_mem[256];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

/* 开发板实测的哈希（与翻译单测同一份）。 */
static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

/* 根常量加根 UAV 的两个参数（语料 cs_root_constants 读 b0 的四个字、写 u0）。 */
static void
const_uav_params(D3D12DDI_ROOT_PARAMETER_0013 *params)
{
   memset(params, 0, sizeof(*params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].Constants.ShaderRegister = 0;
   params[0].Constants.RegisterSpace = 0;
   params[0].Constants.Num32BitValues = 4;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Descriptor.ShaderRegister = 0;
   params[1].Descriptor.RegisterSpace = 0;
   params[1].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
}

/* 建根签名、着色器与管线状态（假后端：编译交回哨兵着色器）。 */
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
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   if (d3d12_root_signature_create(hDevice, &args, h) != S_OK) {
      CHECK(false);
      memset(&h, 0, sizeof(h));
   }
   return h;
}

static D3D12DDI_HPIPELINESTATE
create_pipeline(D3D12DDI_HDEVICE hDevice,
                const struct d3d12_dxil_corpus_entry *entry,
                unsigned char *shader_mem, D3D12DDI_HROOTSIGNATURE hRootSignature,
                unsigned char *pso_mem)
{
   D3D12DDIARG_CREATE_SHADER_0026 shader_args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size;

   memset(&sig, 0, sizeof(sig));
   memset(&shader_args, 0, sizeof(shader_args));
   shader_args.pShaderCode = (const UINT *)entry->code;
   shader_args.IOSignatures.Standard = &sig;
   shader_args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(shader_args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   size = d3d12_shader_calc_private_size(hDevice, &shader_args);
   CHECK(size > 0 && size <= 4096);
   memset(shader_mem, 0, 4096);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = shader_mem;
   d3d12_shader_create_compute(hDevice, &shader_args, hShader);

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
destroy_pipeline(D3D12DDI_HDEVICE hDevice, unsigned char *shader_mem,
                 unsigned char *pso_mem)
{
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HPIPELINESTATE hPso;

   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = shader_mem;
   d3d12_shader_destroy(hDevice, hShader);
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = pso_mem;
   d3d12_pipeline_destroy(hDevice, hPso);
}

/* ---- 池、录制器与列表的辅助 -------------------------------------------------- */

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
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = list_mem;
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
   CHECK(core_table.pfnCreateCommandList(make_device(), &args, list_handle(),
                                         hRTList) == S_OK);
}

static void
destroy_list(void)
{
   core_table.pfnDestroyCommandList(make_device(), list_handle());
}

static void
reset_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   cl_table.pfnResetCommandList(list_handle(), &args);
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

/* 取派发助手的入参：派发一族共用的录制入口交出列表对象、设备与当前命令缓冲
 * （助手的调用方先经它核对录制态）。 */
static void *
dispatch_target(D3D12DDI_HCOMMANDLIST hList, struct d3d12_cmd_list *list,
                struct d3d12_device *dev, const char *entry)
{
   struct d3d12_device *out_dev = NULL;
   void *cmdbuf = NULL;

   CHECK(d3d12_cmd_list_dispatch_target(hList, entry, &out_dev, &cmdbuf) ==
         list);
   CHECK(out_dev == dev);
   CHECK(cmdbuf != NULL);
   return cmdbuf;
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

/* ---- 后端调用的计数辅助 ------------------------------------------------------ */

static int cmd_mark;
static int bind_mark;
static int shader_mark;

static void
mark_now(void)
{
   cmd_mark = d3d12_fake_backend_cmd_call_count();
   bind_mark = d3d12_fake_backend_bind_call_count();
   shader_mark = d3d12_fake_backend_shader_call_count();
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

static int
shader_count_since(const char *name)
{
   int n = d3d12_fake_backend_shader_call_count();
   int i;
   int count = 0;

   for (i = shader_mark; i < n; i++) {
      const struct d3d12_fake_backend_shader_call *rec =
         d3d12_fake_backend_shader_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_shader_call *
shader_last_since(const char *name)
{
   int n = d3d12_fake_backend_shader_call_count();
   int i;
   const struct d3d12_fake_backend_shader_call *found = NULL;

   for (i = shader_mark; i < n; i++) {
      const struct d3d12_fake_backend_shader_call *rec =
         d3d12_fake_backend_shader_call(i);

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

/* ---- 1. 推常量布局与生成的码流对照 ------------------------------------------ */

/* 码流里是否声明了某条能力：扫一遍 OpCapability（操作码 17，一个操作数，取
 * 低 16 位的操作码、高 16 位的字数为 2）。码流不合式（字数为 0 或越过末尾）
 * 时回假。 */
static int
spirv_has_capability(const uint32_t *spirv, size_t size_bytes,
                     uint32_t capability)
{
   uint32_t words = (uint32_t)(size_bytes / 4u);
   uint32_t i = 5u;   /* 跳过 5 个字的码流头 */

   while (i < words) {
      uint32_t op = spirv[i] & 0xffffu;
      uint32_t wc = spirv[i] >> 16;

      if (wc == 0u || i + wc > words)
         return 0;
      if (op == 17u && wc >= 2u && spirv[i + 1] == capability)
         return 1;
      i += wc;
   }
   return 0;
}

/* 码流里有没有某一步长的运行数组：OpDecorate（操作码 71）的 ArrayStride 装饰
 * （装饰号 6）取该步长。没有或码流不合式时回假。 */
static int
spirv_has_array_stride(const uint32_t *spirv, size_t size_bytes, uint32_t stride)
{
   uint32_t words = (uint32_t)(size_bytes / 4u);
   uint32_t i = 5u;

   while (i < words) {
      uint32_t op = spirv[i] & 0xffffu;
      uint32_t wc = spirv[i] >> 16;

      if (wc == 0u || i + wc > words)
         return 0;
      if (op == 71u && wc >= 4u && spirv[i + 2] == 6u && spirv[i + 3] == stride)
         return 1;
      i += wc;
   }
   return 0;
}

/* SPIR-V 的能力编号（SPIR-V 规范的能力表）：Int64 与
 * BufferReference（GL_EXT_buffer_reference）。 */
#define SPIRV_CAPABILITY_INT64 11u
#define SPIRV_CAPABILITY_BUFFER_REFERENCE 5347u

/* 采样器反馈转码的两项不写格式限定符的能力编号（SPIR-V 规范）；缓冲引用用
 * 上面的 SPIRV_CAPABILITY_BUFFER_REFERENCE。 */
#define SPIRV_CAPABILITY_STORAGE_IMAGE_READ_WITHOUT_FORMAT 55u
#define SPIRV_CAPABILITY_STORAGE_IMAGE_WRITE_WITHOUT_FORMAT 56u

/* 码流里恰有一个成员数为 member_count 的结构体时，把它的各成员 Offset 装饰
 * 抄进 offsets（按成员序号）并返回 member_count；没有或不止一个时返回 0。参数块
 * 是 buffer_reference 的块，它的成员偏移生成器不读（推常量才是生成器读的），
 * 因此由这里从码流抄一遍，与 C 结构的 offsetof 对照。 */
static uint32_t
spirv_struct_offsets(const uint32_t *spirv, size_t size_bytes,
                     uint32_t member_count, uint32_t *offsets)
{
   uint32_t words = (uint32_t)(size_bytes / 4u);
   uint32_t found = 0;
   uint32_t i;
   uint32_t m;

   /* 第一遍：找出成员数恰好的结构体（OpTypeStruct，操作码 30，结果 id 在
    * 第二个字）。 */
   i = 5u;
   while (i < words) {
      uint32_t op = spirv[i] & 0xffffu;
      uint32_t wc = spirv[i] >> 16;

      if (wc == 0u || i + wc > words)
         return 0;
      if (op == 30u && wc == 2u + member_count) {
         if (found != 0u)
            return 0;
         found = spirv[i + 1];
      }
      i += wc;
   }
   if (found == 0u)
      return 0;

   /* 第二遍：抄它的 OpMemberDecorate（操作码 72）的 Offset（装饰号 35）。 */
   for (m = 0; m < member_count; m++)
      offsets[m] = 0xffffffffu;
   i = 5u;
   while (i < words) {
      uint32_t op = spirv[i] & 0xffffu;
      uint32_t wc = spirv[i] >> 16;

      if (op == 72u && wc >= 5u && spirv[i + 1] == found &&
          spirv[i + 3] == 35u && spirv[i + 2] < member_count)
         offsets[spirv[i + 2]] = spirv[i + 4];
      i += wc;
   }
   for (m = 0; m < member_count; m++)
      if (offsets[m] == 0xffffffffu)
         return 0;
   return member_count;
}

static void
case_push_layout(void)
{
   /* 码流里的偏移（GLSL 的 push_constant 块）逐个与 C 结构体的 offsetof
    * 对照；clear 的 pad 成员只按 GLSL 的对齐垫位，不进码流。结构体大小够放
    * 整块由头里的编译期断言核对。 */
   CHECK(d3d12_internal_spirv_clear_buffer_push_offsets[0] ==
         offsetof(struct d3d12_internal_clear_push, word_unit));
   CHECK(d3d12_internal_spirv_clear_buffer_push_offsets[1] ==
         offsetof(struct d3d12_internal_clear_push, pattern_words));
   CHECK(d3d12_internal_spirv_clear_buffer_push_offsets[2] ==
         offsetof(struct d3d12_internal_clear_push, phase0));
   CHECK(d3d12_internal_spirv_clear_buffer_push_offsets[3] ==
         offsetof(struct d3d12_internal_clear_push, word_count));
   CHECK(d3d12_internal_spirv_clear_buffer_push_offsets[4] ==
         offsetof(struct d3d12_internal_clear_push, head_bytes));
   CHECK(d3d12_internal_spirv_clear_buffer_push_offsets[5] ==
         offsetof(struct d3d12_internal_clear_push, tail_bytes));
   CHECK(d3d12_internal_spirv_clear_buffer_push_offsets[6] ==
         offsetof(struct d3d12_internal_clear_push, dst));
   CHECK(d3d12_internal_spirv_indirect_count_push_offsets[0] ==
         offsetof(struct d3d12_internal_indirect_push, params));
   CHECK(d3d12_internal_spirv_indirect_count_push_offsets[1] ==
         offsetof(struct d3d12_internal_indirect_push, dst));
   CHECK(d3d12_internal_spirv_indirect_count_push_offsets[2] ==
         offsetof(struct d3d12_internal_indirect_push, count));
   CHECK(d3d12_internal_spirv_indirect_count_push_offsets[3] ==
         offsetof(struct d3d12_internal_indirect_push, stride_words));
   CHECK(d3d12_internal_spirv_indirect_count_push_offsets[4] ==
         offsetof(struct d3d12_internal_indirect_push, max_commands));
   /* 间接光追派发的改写沿用同一份推常量结构（参数、目的、计数、步长与条数）。 */
   CHECK(d3d12_internal_spirv_indirect_rays_count_push_offsets[0] ==
         offsetof(struct d3d12_internal_indirect_push, params));
   CHECK(d3d12_internal_spirv_indirect_rays_count_push_offsets[1] ==
         offsetof(struct d3d12_internal_indirect_push, dst));
   CHECK(d3d12_internal_spirv_indirect_rays_count_push_offsets[2] ==
         offsetof(struct d3d12_internal_indirect_push, count));
   CHECK(d3d12_internal_spirv_indirect_rays_count_push_offsets[3] ==
         offsetof(struct d3d12_internal_indirect_push, stride_words));
   CHECK(d3d12_internal_spirv_indirect_rays_count_push_offsets[4] ==
         offsetof(struct d3d12_internal_indirect_push, max_commands));
   CHECK(d3d12_internal_spirv_query_gather_push_offsets[0] ==
         offsetof(struct d3d12_internal_query_gather_push, results));
   CHECK(d3d12_internal_spirv_query_gather_push_offsets[1] ==
         offsetof(struct d3d12_internal_query_gather_push, entries));
   CHECK(d3d12_internal_spirv_query_gather_push_offsets[2] ==
         offsetof(struct d3d12_internal_query_gather_push, heap));
   CHECK(d3d12_internal_spirv_query_gather_push_offsets[3] ==
         offsetof(struct d3d12_internal_query_gather_push, entry_count));
   /* 汇集着色器按字段数求和：流输出统计一项两个字段，遮挡一项一个。 */
   CHECK(d3d12_internal_spirv_query_gather_push_offsets[4] ==
         offsetof(struct d3d12_internal_query_gather_push, field_count));
   CHECK(d3d12_internal_spirv_query_binary_push_offsets[0] ==
         offsetof(struct d3d12_internal_query_binary_push, src));
   CHECK(d3d12_internal_spirv_query_binary_push_offsets[1] ==
         offsetof(struct d3d12_internal_query_binary_push, dst));
   CHECK(d3d12_internal_spirv_query_binary_push_offsets[2] ==
         offsetof(struct d3d12_internal_query_binary_push, count));
   /* 谓词解析的推常量：源与目的两个地址在前，操作与补字随后。 */
   CHECK(d3d12_internal_spirv_predicate_resolve_push_offsets[0] ==
         offsetof(struct d3d12_internal_predicate_push, src));
   CHECK(d3d12_internal_spirv_predicate_resolve_push_offsets[1] ==
         offsetof(struct d3d12_internal_predicate_push, dst));
   CHECK(d3d12_internal_spirv_predicate_resolve_push_offsets[2] ==
         offsetof(struct d3d12_internal_predicate_push, invert));
   /* 10 位紧凑面转 P010 的推常量：两个地址在前，五个 32 位量随后。 */
   CHECK(d3d12_internal_spirv_b10_convert_push_offsets[0] ==
         offsetof(struct d3d12_internal_b10_push, src));
   CHECK(d3d12_internal_spirv_b10_convert_push_offsets[1] ==
         offsetof(struct d3d12_internal_b10_push, dst));
   CHECK(d3d12_internal_spirv_b10_convert_push_offsets[2] ==
         offsetof(struct d3d12_internal_b10_push, src_stride));
   CHECK(d3d12_internal_spirv_b10_convert_push_offsets[3] ==
         offsetof(struct d3d12_internal_b10_push, dst_stride));
   CHECK(d3d12_internal_spirv_b10_convert_push_offsets[4] ==
         offsetof(struct d3d12_internal_b10_push, samples));
   CHECK(d3d12_internal_spirv_b10_convert_push_offsets[5] ==
         offsetof(struct d3d12_internal_b10_push, rows));
   CHECK(d3d12_internal_spirv_b10_convert_push_offsets[6] ==
         offsetof(struct d3d12_internal_b10_push, src_bits));
   /* 解码直方图的推常量：两个地址在前，八个 32 位量随后，共 48 字节。 */
   CHECK(D3D12_INTERNAL_SHADER_DEC_HISTOGRAM ==
         D3D12_INTERNAL_SHADER_VIDEO_COPY_WORDS + 1);
   CHECK(D3D12_INTERNAL_SHADER_VIDEO_COPY_ROWS ==
         D3D12_INTERNAL_SHADER_DEC_HISTOGRAM + 1);
   CHECK(D3D12_INTERNAL_SHADER_VIDEO_COPY_ROWS + 1 ==
         D3D12_INTERNAL_SHADER_SFB_FIRST);
   CHECK(D3D12_INTERNAL_SHADER_SFB_FIRST ==
         D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP);
   CHECK(D3D12_INTERNAL_SHADER_SFB_LAST ==
         D3D12_INTERNAL_SHADER_SFB_DECODE_MIP_USED);
   /* 六份采样器反馈转码是连续的一段；间接光追派发的计数改写排在它后面，是枚举
    * 的最后一项（枚举号与 .c 里登记表的编译位一一对应，新的一份追加在末尾）。 */
   CHECK(D3D12_INTERNAL_SHADER_SFB_LAST == D3D12_INTERNAL_SHADER_SFB_FIRST + 5);
   CHECK(D3D12_INTERNAL_SHADER_INDIRECT_RAYS_COUNT ==
         D3D12_INTERNAL_SHADER_SFB_LAST + 1);
   CHECK(D3D12_INTERNAL_SHADER_INDIRECT_RAYS_COUNT + 1 ==
         D3D12_INTERNAL_SHADER_COUNT);
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[0] ==
         offsetof(struct d3d12_internal_dec_hist_push, src));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[1] ==
         offsetof(struct d3d12_internal_dec_hist_push, dst));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[2] ==
         offsetof(struct d3d12_internal_dec_hist_push, pitch));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[3] ==
         offsetof(struct d3d12_internal_dec_hist_push, width));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[4] ==
         offsetof(struct d3d12_internal_dec_hist_push, height));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[5] ==
         offsetof(struct d3d12_internal_dec_hist_push, mode));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[6] ==
         offsetof(struct d3d12_internal_dec_hist_push, sample_bytes));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[7] ==
         offsetof(struct d3d12_internal_dec_hist_push, sample_stride));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[8] ==
         offsetof(struct d3d12_internal_dec_hist_push, shift));
   CHECK(d3d12_internal_spirv_dec_histogram_push_offsets[9] ==
         offsetof(struct d3d12_internal_dec_hist_push, bins));
   CHECK(sizeof(struct d3d12_internal_dec_hist_push) == 48);
   /* 视频解码的原生缓冲按行整字拷贝：两个地址在前，两个行距与每行的字数、行数
    * 随后；结构体 32 字节（码流的偏移列表与头里的 static_assert 两边核）。 */
   CHECK(d3d12_internal_spirv_video_copy_rows_push_offsets[0] ==
         offsetof(struct d3d12_internal_video_copy_rows_push, src));
   CHECK(d3d12_internal_spirv_video_copy_rows_push_offsets[1] ==
         offsetof(struct d3d12_internal_video_copy_rows_push, dst));
   CHECK(d3d12_internal_spirv_video_copy_rows_push_offsets[2] ==
         offsetof(struct d3d12_internal_video_copy_rows_push, src_pitch));
   CHECK(d3d12_internal_spirv_video_copy_rows_push_offsets[3] ==
         offsetof(struct d3d12_internal_video_copy_rows_push, dst_pitch));
   CHECK(d3d12_internal_spirv_video_copy_rows_push_offsets[4] ==
         offsetof(struct d3d12_internal_video_copy_rows_push, row_words));
   CHECK(d3d12_internal_spirv_video_copy_rows_push_offsets[5] ==
         offsetof(struct d3d12_internal_video_copy_rows_push, rows));
   CHECK(d3d12_internal_spirv_video_copy_rows_push_offsets[0] == 0 &&
         d3d12_internal_spirv_video_copy_rows_push_offsets[1] == 8 &&
         d3d12_internal_spirv_video_copy_rows_push_offsets[2] == 16 &&
         d3d12_internal_spirv_video_copy_rows_push_offsets[3] == 20 &&
         d3d12_internal_spirv_video_copy_rows_push_offsets[4] == 24 &&
         d3d12_internal_spirv_video_copy_rows_push_offsets[5] == 28);
   CHECK(sizeof(struct d3d12_internal_video_copy_rows_push) == 32);
   /* 采样器反馈转码的两套推常量：编码块六个成员、解码块十个成员的偏移与码流里
    * 的 OpMemberDecorate 逐个对照（GLSL 的一个 ivec2 成员在 C 结构里是两个
    * int32，相邻字段的偏移因此相差 4）；三份编码码流同一块、三份解码同一块。 */
   CHECK(d3d12_internal_spirv_sfb_encode_min_mip_push_offsets[0] ==
         offsetof(struct d3d12_internal_sfb_encode_push, src_x));
   CHECK(d3d12_internal_spirv_sfb_encode_min_mip_push_offsets[1] ==
         offsetof(struct d3d12_internal_sfb_encode_push, dst_x));
   CHECK(d3d12_internal_spirv_sfb_encode_min_mip_push_offsets[2] ==
         offsetof(struct d3d12_internal_sfb_encode_push, width));
   CHECK(d3d12_internal_spirv_sfb_encode_min_mip_push_offsets[3] ==
         offsetof(struct d3d12_internal_sfb_encode_push, src_mip));
   CHECK(d3d12_internal_spirv_sfb_encode_min_mip_push_offsets[4] ==
         offsetof(struct d3d12_internal_sfb_encode_push, dst_mip));
   CHECK(d3d12_internal_spirv_sfb_encode_min_mip_push_offsets[5] ==
         offsetof(struct d3d12_internal_sfb_encode_push, src_buffer));
   CHECK(memcmp(d3d12_internal_spirv_sfb_encode_min_mip_buffer_push_offsets,
                d3d12_internal_spirv_sfb_encode_min_mip_push_offsets,
                6 * sizeof(uint16_t)) == 0);
   CHECK(memcmp(d3d12_internal_spirv_sfb_encode_mip_used_push_offsets,
                d3d12_internal_spirv_sfb_encode_min_mip_push_offsets,
                6 * sizeof(uint16_t)) == 0);
   CHECK(sizeof(struct d3d12_internal_sfb_encode_push) == 40);
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[0] ==
         offsetof(struct d3d12_internal_sfb_decode_push, src_x));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[1] ==
         offsetof(struct d3d12_internal_sfb_decode_push, dst_x));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[2] ==
         offsetof(struct d3d12_internal_sfb_decode_push, width));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[3] ==
         offsetof(struct d3d12_internal_sfb_decode_push, paired_width));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[4] ==
         offsetof(struct d3d12_internal_sfb_decode_push, inv_paired_width));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[5] ==
         offsetof(struct d3d12_internal_sfb_decode_push, inv_feedback_width));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[6] ==
         offsetof(struct d3d12_internal_sfb_decode_push, feedback_width));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[7] ==
         offsetof(struct d3d12_internal_sfb_decode_push, mip_levels));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[8] ==
         offsetof(struct d3d12_internal_sfb_decode_push, mip_level));
   CHECK(d3d12_internal_spirv_sfb_decode_min_mip_push_offsets[9] ==
         offsetof(struct d3d12_internal_sfb_decode_push, dst_buffer));
   CHECK(memcmp(d3d12_internal_spirv_sfb_decode_min_mip_buffer_push_offsets,
                d3d12_internal_spirv_sfb_decode_min_mip_push_offsets,
                10 * sizeof(uint16_t)) == 0);
   CHECK(memcmp(d3d12_internal_spirv_sfb_decode_mip_used_push_offsets,
                d3d12_internal_spirv_sfb_decode_min_mip_push_offsets,
                10 * sizeof(uint16_t)) == 0);
   CHECK(sizeof(struct d3d12_internal_sfb_decode_push) == 72);
   /* 六份码流是 SPIR-V 模块：长度是 4 的倍数；不写格式限定符的读写两项能力与
    * 缓冲引用（PhysicalStorageBufferAddresses）在各份里。 */
   CHECK(D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_SIZE >= 20 &&
         D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE >= 20 &&
         D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIP_USED_SIZE >= 20 &&
         D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_SIZE >= 20 &&
         D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE >= 20 &&
         D3D12_INTERNAL_SPIRV_SFB_DECODE_MIP_USED_SIZE >= 20);
   CHECK(spirv_has_capability(d3d12_internal_spirv_sfb_encode_min_mip,
                              D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_SIZE,
                              SPIRV_CAPABILITY_STORAGE_IMAGE_READ_WITHOUT_FORMAT) &&
         spirv_has_capability(d3d12_internal_spirv_sfb_decode_min_mip,
                              D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_SIZE,
                              SPIRV_CAPABILITY_STORAGE_IMAGE_WRITE_WITHOUT_FORMAT) &&
         spirv_has_capability(d3d12_internal_spirv_sfb_encode_mip_used,
                              D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIP_USED_SIZE,
                              SPIRV_CAPABILITY_BUFFER_REFERENCE));
   /* 缓冲转码的一个纹素一个字节：两端的缓冲块是 1 字节步长的运行数组（D3D12
    * 的缓冲转码资源按字节计，vkd3d-proton 用 R8_UINT 的纹素缓冲视图），不是
    * 32 位字。整趟覆盖 width × height 字节，范围由 d3d12_feedback_rules.h 的
    * Width >= dw * dh 与解析路径按解码尺寸的派发覆盖。 */
   CHECK(spirv_has_array_stride(d3d12_internal_spirv_sfb_encode_min_mip_buffer,
                                D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE,
                                1u));
   CHECK(spirv_has_array_stride(d3d12_internal_spirv_sfb_decode_min_mip_buffer,
                                D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE,
                                1u));
   CHECK(!spirv_has_array_stride(d3d12_internal_spirv_sfb_encode_min_mip_buffer,
                                 D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE,
                                 4u));
   CHECK(!spirv_has_array_stride(d3d12_internal_spirv_sfb_decode_min_mip_buffer,
                                 D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE,
                                 4u));
   /* 汇集表的每项 16 字节：GLSL 的 GatherEntry 末字补足对齐，结构体按同一次序
    * 排字段。 */
   CHECK(sizeof(struct d3d12_internal_query_gather_entry) == 16);
   CHECK(offsetof(struct d3d12_internal_query_gather_entry, dst_index) == 0 &&
         offsetof(struct d3d12_internal_query_gather_entry, first) == 4 &&
         offsetof(struct d3d12_internal_query_gather_entry, count) == 8 &&
         offsetof(struct d3d12_internal_query_gather_entry, pad) == 12);
   /* 四份码流本身是 SPIR-V 模块：首字是魔数 0x07230203，长度至少 5 个字的
    * 头、按 4 字节对齐。 */
   {
      uint32_t magic = 0;

      CHECK(D3D12_INTERNAL_SPIRV_CLEAR_BUFFER_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_CLEAR_BUFFER_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_clear_buffer, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_INDIRECT_COUNT_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_INDIRECT_COUNT_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_indirect_count, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_INDIRECT_RAYS_COUNT_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_INDIRECT_RAYS_COUNT_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_indirect_rays_count, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_query_gather, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_query_binary, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_b10_convert, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_dec_histogram, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_video_copy_rows, sizeof(magic));
      CHECK(magic == 0x07230203u);
   }
   /* 遮挡查询的两份码流按 uint64_t 读写堆缓冲：都要声明 Int64 能力（PanVK 报
    * shaderInt64 为真，第 7 条的真后端用例核对报告）与 buffer_reference 能力
    * （5347）。 */
   CHECK(spirv_has_capability(d3d12_internal_spirv_query_gather,
                              D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE,
                              SPIRV_CAPABILITY_INT64));
   CHECK(spirv_has_capability(d3d12_internal_spirv_query_binary,
                              D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE,
                              SPIRV_CAPABILITY_INT64));
   CHECK(spirv_has_capability(d3d12_internal_spirv_query_gather,
                              D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE,
                              SPIRV_CAPABILITY_BUFFER_REFERENCE));
   CHECK(spirv_has_capability(d3d12_internal_spirv_query_binary,
                              D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE,
                              SPIRV_CAPABILITY_BUFFER_REFERENCE));
   /* 10 位转换按 64 位窗口拆包：也声明 Int64 与 buffer_reference。 */
   CHECK(spirv_has_capability(d3d12_internal_spirv_b10_convert,
                              D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE,
                              SPIRV_CAPABILITY_INT64));
   CHECK(spirv_has_capability(d3d12_internal_spirv_b10_convert,
                              D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE,
                              SPIRV_CAPABILITY_BUFFER_REFERENCE));
   /* 解码直方图的 2 字节样本也按 64 位窗口读：同样声明 Int64 与
    * buffer_reference。 */
   CHECK(spirv_has_capability(d3d12_internal_spirv_dec_histogram,
                              D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE,
                              SPIRV_CAPABILITY_INT64));
   CHECK(spirv_has_capability(d3d12_internal_spirv_dec_histogram,
                              D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE,
                              SPIRV_CAPABILITY_BUFFER_REFERENCE));
   /* 原生缓冲的按行整字拷贝按两个 buffer_reference 块读写 32 位字，不声明 Int64。 */
   CHECK(spirv_has_capability(d3d12_internal_spirv_video_copy_rows,
                              D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE,
                              SPIRV_CAPABILITY_BUFFER_REFERENCE));
   CHECK(!spirv_has_capability(d3d12_internal_spirv_video_copy_rows,
                               D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE,
                               SPIRV_CAPABILITY_INT64));
   /* 谓词解析按两个 32 位字比较，不声明 Int64；两个 buffer_reference 成员要
    * buffer_reference 能力。 */
   CHECK(spirv_has_capability(d3d12_internal_spirv_predicate_resolve,
                              D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE,
                              SPIRV_CAPABILITY_BUFFER_REFERENCE));
   CHECK(!spirv_has_capability(d3d12_internal_spirv_predicate_resolve,
                               D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE,
                               SPIRV_CAPABILITY_INT64));
   {
      uint32_t magic = 0;

      CHECK(D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_predicate_resolve, sizeof(magic));
      CHECK(magic == 0x07230203u);
   }

   /* 视频处理三份着色器的推常量：参数块的地址在前，趟别与补字随后，三份同一
    * 结构。 */
   CHECK(d3d12_internal_spirv_vp_background_push_offsets[0] ==
         offsetof(struct d3d12_internal_vp_push, params));
   CHECK(d3d12_internal_spirv_vp_background_push_offsets[1] ==
         offsetof(struct d3d12_internal_vp_push, pass));
   CHECK(d3d12_internal_spirv_vp_background_push_offsets[2] ==
         offsetof(struct d3d12_internal_vp_push, pad));
   CHECK(d3d12_internal_spirv_vp_layer_push_offsets[0] ==
         offsetof(struct d3d12_internal_vp_push, params));
   CHECK(d3d12_internal_spirv_vp_layer_push_offsets[1] ==
         offsetof(struct d3d12_internal_vp_push, pass));
   CHECK(d3d12_internal_spirv_vp_layer_push_offsets[2] ==
         offsetof(struct d3d12_internal_vp_push, pad));
   CHECK(d3d12_internal_spirv_vp_output_push_offsets[0] ==
         offsetof(struct d3d12_internal_vp_push, params));
   CHECK(d3d12_internal_spirv_vp_output_push_offsets[1] ==
         offsetof(struct d3d12_internal_vp_push, pass));
   CHECK(d3d12_internal_spirv_vp_output_push_offsets[2] ==
         offsetof(struct d3d12_internal_vp_push, pad));

   /* 视频处理三份码流本身是 SPIR-V 模块。 */
   {
      uint32_t magic = 0;

      CHECK(D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_vp_background, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_vp_layer, sizeof(magic));
      CHECK(magic == 0x07230203u);
      CHECK(D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE % 4 == 0 &&
            D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE >= 20);
      memcpy(&magic, d3d12_internal_spirv_vp_output, sizeof(magic));
      CHECK(magic == 0x07230203u);
   }

   /* 两份参数块的成员偏移：C 结构由 d3d12_video_vp_rules.h 的静态断言锁住，
    * 这里再从码流的 buffer_reference 块抄一遍逐个对照。层参数块 41 个成员（原来
    * 的 pad0 与 pad1 合成一个 64 位的 lut_params），输出参数块 23 个；
    * 背景一趟与输出一趟共用输出参数块，两份码流都要对上。 */
   {
      uint32_t offsets[41];
      const uint32_t count = 41u;

      CHECK(spirv_struct_offsets(d3d12_internal_spirv_vp_layer,
                                 D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE, count,
                                 offsets) == count);
      CHECK(offsets[0] == offsetof(struct d3d12_video_vp_layer_params, format));
      CHECK(offsets[1] == offsetof(struct d3d12_video_vp_layer_params, mode));
      CHECK(offsets[2] == offsetof(struct d3d12_video_vp_layer_params, field));
      CHECK(offsets[3] == offsetof(struct d3d12_video_vp_layer_params, flags));
      CHECK(offsets[4] ==
            offsetof(struct d3d12_video_vp_layer_params, plane_alpha));
      CHECK(offsets[5] == offsetof(struct d3d12_video_vp_layer_params, du));
      CHECK(offsets[6] == offsetof(struct d3d12_video_vp_layer_params, dv));
      CHECK(offsets[7] == offsetof(struct d3d12_video_vp_layer_params, tone));
      CHECK(offsets[8] ==
            offsetof(struct d3d12_video_vp_layer_params, in_transfer));
      CHECK(offsets[9] ==
            offsetof(struct d3d12_video_vp_layer_params, out_transfer));
      CHECK(offsets[10] ==
            offsetof(struct d3d12_video_vp_layer_params, lut_params));
      CHECK(offsets[11] ==
            offsetof(struct d3d12_video_vp_layer_params, affine_u));
      CHECK(offsets[12] ==
            offsetof(struct d3d12_video_vp_layer_params, affine_v));
      CHECK(offsets[13] == offsetof(struct d3d12_video_vp_layer_params, clip));
      CHECK(offsets[14] == offsetof(struct d3d12_video_vp_layer_params, decode));
      CHECK(offsets[15] ==
            offsetof(struct d3d12_video_vp_layer_params, primaries));
      CHECK(offsets[16] == offsetof(struct d3d12_video_vp_layer_params, encode));
      CHECK(offsets[17] ==
            offsetof(struct d3d12_video_vp_layer_params, plane0_addr));
      CHECK(offsets[18] ==
            offsetof(struct d3d12_video_vp_layer_params, plane0_pitch));
      CHECK(offsets[19] ==
            offsetof(struct d3d12_video_vp_layer_params, plane0_width));
      CHECK(offsets[20] ==
            offsetof(struct d3d12_video_vp_layer_params, plane0_height));
      CHECK(offsets[21] ==
            offsetof(struct d3d12_video_vp_layer_params, plane0_rows));
      CHECK(offsets[22] == offsetof(struct d3d12_video_vp_layer_params, pad2));
      CHECK(offsets[23] == offsetof(struct d3d12_video_vp_layer_params, pad3));
      CHECK(offsets[24] ==
            offsetof(struct d3d12_video_vp_layer_params, plane1_addr));
      CHECK(offsets[25] ==
            offsetof(struct d3d12_video_vp_layer_params, plane1_pitch));
      CHECK(offsets[26] ==
            offsetof(struct d3d12_video_vp_layer_params, plane1_width));
      CHECK(offsets[27] ==
            offsetof(struct d3d12_video_vp_layer_params, plane1_height));
      CHECK(offsets[28] ==
            offsetof(struct d3d12_video_vp_layer_params, plane1_rows));
      CHECK(offsets[29] == offsetof(struct d3d12_video_vp_layer_params, pad4));
      CHECK(offsets[30] == offsetof(struct d3d12_video_vp_layer_params, pad5));
      CHECK(offsets[31] ==
            offsetof(struct d3d12_video_vp_layer_params, plane2_addr));
      CHECK(offsets[32] ==
            offsetof(struct d3d12_video_vp_layer_params, plane2_pitch));
      CHECK(offsets[33] ==
            offsetof(struct d3d12_video_vp_layer_params, plane2_width));
      CHECK(offsets[34] ==
            offsetof(struct d3d12_video_vp_layer_params, plane2_height));
      CHECK(offsets[35] ==
            offsetof(struct d3d12_video_vp_layer_params, plane2_rows));
      CHECK(offsets[36] == offsetof(struct d3d12_video_vp_layer_params, pad6));
      CHECK(offsets[37] == offsetof(struct d3d12_video_vp_layer_params, pad7));
      CHECK(offsets[38] ==
            offsetof(struct d3d12_video_vp_layer_params, inter_addr));
      CHECK(offsets[39] ==
            offsetof(struct d3d12_video_vp_layer_params, inter_pitch));
      CHECK(offsets[40] == offsetof(struct d3d12_video_vp_layer_params, pad8));
   }
   {
      uint32_t offsets[23];
      const uint32_t count = 23u;

      CHECK(spirv_struct_offsets(d3d12_internal_spirv_vp_output,
                                 D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE, count,
                                 offsets) == count);
      CHECK(spirv_struct_offsets(d3d12_internal_spirv_vp_background,
                                 D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE, count,
                                 offsets) == count);
      CHECK(offsets[0] == offsetof(struct d3d12_video_vp_output_params, format));
      CHECK(offsets[1] ==
            offsetof(struct d3d12_video_vp_output_params, alpha_write));
      CHECK(offsets[2] ==
            offsetof(struct d3d12_video_vp_output_params, origin0_x));
      CHECK(offsets[3] ==
            offsetof(struct d3d12_video_vp_output_params, origin0_y));
      CHECK(offsets[4] == offsetof(struct d3d12_video_vp_output_params, width));
      CHECK(offsets[5] == offsetof(struct d3d12_video_vp_output_params, height));
      CHECK(offsets[6] == offsetof(struct d3d12_video_vp_output_params, out_du));
      CHECK(offsets[7] == offsetof(struct d3d12_video_vp_output_params, out_dv));
      CHECK(offsets[8] ==
            offsetof(struct d3d12_video_vp_output_params, inter_addr));
      CHECK(offsets[9] ==
            offsetof(struct d3d12_video_vp_output_params, inter_pitch));
      CHECK(offsets[10] == offsetof(struct d3d12_video_vp_output_params, pad0));
      CHECK(offsets[11] ==
            offsetof(struct d3d12_video_vp_output_params, plane0_addr));
      CHECK(offsets[12] ==
            offsetof(struct d3d12_video_vp_output_params, plane0_pitch));
      CHECK(offsets[13] == offsetof(struct d3d12_video_vp_output_params, pad1));
      CHECK(offsets[14] ==
            offsetof(struct d3d12_video_vp_output_params, plane1_addr));
      CHECK(offsets[15] ==
            offsetof(struct d3d12_video_vp_output_params, plane1_pitch));
      CHECK(offsets[16] == offsetof(struct d3d12_video_vp_output_params, pad2));
      CHECK(offsets[17] ==
            offsetof(struct d3d12_video_vp_output_params, origin1_x));
      CHECK(offsets[18] ==
            offsetof(struct d3d12_video_vp_output_params, origin1_y));
      CHECK(offsets[19] == offsetof(struct d3d12_video_vp_output_params, pad3));
      CHECK(offsets[20] == offsetof(struct d3d12_video_vp_output_params, pad4));
      CHECK(offsets[21] ==
            offsetof(struct d3d12_video_vp_output_params, background));
      CHECK(offsets[22] == offsetof(struct d3d12_video_vp_output_params, encode));
   }
}

/* ---- 2. 组数换算 ------------------------------------------------------------ */

static void
case_groups(void)
{
   uint32_t gx;
   uint32_t gy;

   CHECK(!d3d12_internal_shader_groups(0, &gx, &gy));
   CHECK(d3d12_internal_shader_groups(1, &gx, &gy) && gx == 1 && gy == 1);
   CHECK(d3d12_internal_shader_groups(64, &gx, &gy) && gx == 1 && gy == 1);
   CHECK(d3d12_internal_shader_groups(65, &gx, &gy) && gx == 2 && gy == 1);
   CHECK(d3d12_internal_shader_groups(64u * 65535, &gx, &gy) && gx == 65535 &&
         gy == 1);
   CHECK(d3d12_internal_shader_groups(64u * 65535 + 1, &gx, &gy) &&
         gx == 65535 && gy == 2);
   /* 线程号是 32 位 uint：总数恰为 2^32-1 放行（x 维排满后 y 维 1025 组），
    * 2^32 拒绝。 */
   CHECK(d3d12_internal_shader_groups(0xffffffffull, &gx, &gy) && gx == 65535 &&
         gy == 1025);
   CHECK(!d3d12_internal_shader_groups(0x100000000ull, &gx, &gy));
   CHECK(!d3d12_internal_shader_groups(64ull * 65535 * 65535, &gx, &gy));
   CHECK(!d3d12_internal_shader_groups(1, NULL, &gy));
   CHECK(!d3d12_internal_shader_groups(1, &gx, NULL));
}

/* ---- 派发助手的推常量样例 ---------------------------------------------------- */

/* 一份小的 clear 推常量：word_count = 8 → 一组；地址是本用例自设的取值。 */
static const struct d3d12_internal_clear_push clear_push_sample = {
   { 0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u },
   4,   /* pattern_words */
   1,   /* phase0 */
   8,   /* word_count */
   2,   /* head_bytes */
   1,   /* tail_bytes */
   0,   /* pad */
   0x102000000ull, /* dst */
};

/* ---- 3. 编译失败（先于成功的编译运行） ----------------------------------------- */

static void
case_compile_failure(void)
{
   uint32_t gx;
   uint32_t gy;
   HRESULT hr;
   void *cmdbuf;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_fail_shader_compile(E_OUTOFMEMORY);

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestClear");
   CHECK(d3d12_internal_shader_groups(clear_push_sample.word_count, &gx, &gy));
   mark_now();
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             &dev_mem, cmdbuf, "pfnTestClear",
                                             &clear_push_sample, gx, gy);
   CHECK(hr == E_FAIL);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(list_error_count() == 1);
   CHECK(sink_contains("is not available, the command is not recorded"));
   end_recording();

   d3d12_fake_backend_fail_shader_compile(S_OK);
}

/* ---- 4. 假后端上的编译、缓存与派发助手 --------------------------------------- */

static void
case_dispatch_helper(void)
{
   const UINT constants[4] = { 11, 22, 33, 44 };
   void *app_shader;
   void *cmdbuf;
   uint32_t gx;
   uint32_t gy;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   /* 录一张列表：设根签名与根常量，先派发一次应用的管线状态（第一次派发
    * 绑定应用的着色器、上传 6 个双字、派发一次）。 */
   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestClear");
   {
      D3D12DDI_HPIPELINESTATE hPso;
      D3D12DDI_HROOTSIGNATURE hRsig;

      memset(&hPso, 0, sizeof(hPso));
      hPso.pDrvPrivate = pso_const_mem;
      memset(&hRsig, 0, sizeof(hRsig));
      hRsig.pDrvPrivate = rsig_const_mem;
      cl_table.pfnSetPipelineState(list_handle(), hPso);
      cl_table.pfnSetComputeRootSignature(list_handle(), hRsig);
      cl_table.pfnSetComputeRoot32BitConstants(list_handle(), 0, 4, constants,
                                               0);
   }
   app_shader = (void *)d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)pso_const_mem);
   CHECK(app_shader != NULL);

   mark_now();
   cl_table.pfnDispatch(list_handle(), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");
      const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;

      CHECK(push != NULL && push->dwords == 6);
      /* 上传之后根参数状态不在出错位（已上传的代数与当前代数相同）。 */
      CHECK(d3d12_cmd_list_root_state(list)->uploaded_generation ==
            d3d12_cmd_list_root_heaps(list)->generation);
      CHECK(d3d12_cmd_list_compute_bound(list) == (const void *)pso_const_mem);
   }

   /* 派发助手（clear）：第一次用到编译一份（码流、入口名与推常量字节数照原
    * 样交编译入口），绑内部着色器、推 12 个双字、派发一组，之后清记账并
    * 作废根参数状态。 */
   CHECK(d3d12_internal_shader_groups(clear_push_sample.word_count, &gx, &gy));
   mark_now();
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             &dev_mem, cmdbuf, "pfnTestClear",
                                             &clear_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 1);
   {
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      /* 码流的指针按字节比对内容：头里的数组是 static 的，本用例与
       * d3d12_internal_shader.c 各有一份，指针不同、内容相同。 */
      CHECK(compile != NULL &&
            compile->spirv_size == D3D12_INTERNAL_SPIRV_CLEAR_BUFFER_SIZE &&
            memcmp(compile->spirv, d3d12_internal_spirv_clear_buffer,
                   D3D12_INTERNAL_SPIRV_CLEAR_BUFFER_SIZE) == 0 &&
            strcmp(compile->entry_point, D3D12_INTERNAL_SPIRV_ENTRY_POINT) == 0 &&
            compile->push_constant_size ==
               sizeof(struct d3d12_internal_clear_push));
   }
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   {
      /* 绑的是编译交回的哨兵，不是应用的着色器。 */
      const struct d3d12_fake_backend_cmd_call *bind =
         cmd_last_since("cmd:bind_compute_shader");
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(bind != NULL && compile != NULL && bind->data == compile->handle);
   }
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");
      const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;

      CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
            push->dwords == 12);
      /* 记账清空、根参数状态作废：两处脏标记置上、已上传的堆代数作废。 */
      CHECK(d3d12_cmd_list_compute_bound(list) == NULL);
      CHECK((d3d12_cmd_list_root_state(list)->dirty &
             (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES)) ==
            (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
      CHECK(d3d12_cmd_list_root_state(list)->uploaded_generation ==
            D3D12_ROOT_GENERATION_INVALID);
   }
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *rec =
         cmd_last_since("cmd:dispatch");

      CHECK(rec != NULL && rec->group[0] == gx && rec->group[1] == gy &&
            rec->group[2] == 1);
   }
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(list_error_count() == 0);

   /* 第二次派发助手：不再编译（同一设备的缓存），绑、推、派各一次。 */
   mark_now();
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             &dev_mem, cmdbuf, "pfnTestClear",
                                             &clear_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);

   /* 之后应用的派发：重绑应用的着色器并重传根参数（作废生效）。 */
   mark_now();
   cl_table.pfnDispatch(list_handle(), 1, 1, 1);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *bind =
         cmd_last_since("cmd:bind_compute_shader");

      CHECK(bind != NULL && bind->data == app_shader);
   }
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");
      const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;

      CHECK(push != NULL && push->dwords == 6);
      CHECK(d3d12_cmd_list_root_state(list)->uploaded_generation ==
            d3d12_cmd_list_root_heaps(list)->generation);
      CHECK(d3d12_cmd_list_compute_bound(list) == (const void *)pso_const_mem);
   }
   CHECK(cmd_count_since("cmd:dispatch") == 1);

   /* indirect_count 的派发助手：同一设备上的另一份，第一次用到时编译，
    * 推 8 个双字。 */
   {
      struct d3d12_internal_indirect_push indirect_push = {
         0x102001000ull, /* params */
         0x102002000ull, /* dst */
         0x102003000ull, /* count */
         5,              /* stride_words */
         4,              /* max_commands */
      };

      mark_now();
      hr = d3d12_internal_shader_dispatch_indirect_count(
         list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, cmdbuf,
         "pfnTestIndirect", &indirect_push, 1, 1);
      CHECK(hr == S_OK);
      CHECK(shader_count_since("shader:compile") == 1);
      {
         const struct d3d12_fake_backend_shader_call *compile =
            shader_last_since("shader:compile");

         CHECK(compile != NULL &&
               compile->spirv_size == D3D12_INTERNAL_SPIRV_INDIRECT_COUNT_SIZE &&
               memcmp(compile->spirv, d3d12_internal_spirv_indirect_count,
                      D3D12_INTERNAL_SPIRV_INDIRECT_COUNT_SIZE) == 0 &&
               strcmp(compile->entry_point, D3D12_INTERNAL_SPIRV_ENTRY_POINT) ==
                  0 &&
               compile->push_constant_size ==
                  sizeof(struct d3d12_internal_indirect_push));
      }
      CHECK(bind_count_since("bind:cmd_push_root") == 1);
      {
         const struct d3d12_fake_backend_bind_call *push =
            bind_last_since("bind:cmd_push_root");
         const struct d3d12_cmd_list *list =
            (const struct d3d12_cmd_list *)list_mem;

         CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
               push->dwords == 8);
         CHECK(d3d12_cmd_list_compute_bound(list) == NULL);
      }
      CHECK(cmd_count_since("cmd:dispatch") == 1);
   }

   /* indirect_rays_count 的派发助手：同一份推常量结构，另一份码流；一条命令
    * 104 字节，步长按字节除以 4 交进推常量。 */
   {
      struct d3d12_internal_indirect_push rays_push = {
         0x102011000ull, /* params */
         0x102012000ull, /* dst */
         0x102013000ull, /* count */
         28,             /* stride_words：112 字节的命令步长 */
         3,              /* max_commands */
      };

      mark_now();
      hr = d3d12_internal_shader_dispatch_indirect_rays_count(
         list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, cmdbuf,
         "pfnTestIndirectRays", &rays_push, 1, 1);
      CHECK(hr == S_OK);
      CHECK(shader_count_since("shader:compile") == 1);
      {
         const struct d3d12_fake_backend_shader_call *compile =
            shader_last_since("shader:compile");

         CHECK(compile != NULL &&
               compile->spirv_size ==
                  D3D12_INTERNAL_SPIRV_INDIRECT_RAYS_COUNT_SIZE &&
               memcmp(compile->spirv, d3d12_internal_spirv_indirect_rays_count,
                      D3D12_INTERNAL_SPIRV_INDIRECT_RAYS_COUNT_SIZE) == 0 &&
               compile->push_constant_size ==
                  sizeof(struct d3d12_internal_indirect_push));
      }
      CHECK(bind_count_since("bind:cmd_push_root") == 1);
      {
         const struct d3d12_fake_backend_bind_call *push =
            bind_last_since("bind:cmd_push_root");
         const struct d3d12_cmd_list *list =
            (const struct d3d12_cmd_list *)list_mem;

         CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
               push->dwords == 8);
         CHECK(d3d12_cmd_list_compute_bound(list) == NULL);
      }
      CHECK(cmd_count_since("cmd:dispatch") == 1);
   }
   end_recording();
}

/* ---- 4b. 查询两份着色器的派发助手 ------------------------------------------- */

/* 两份推常量：表 65 项 → 两组；流输出统计两项字段；地址是本用例自设的取值
 * （派发助手的推常量不经 DDI、由运行时构造）。 */
static const struct d3d12_internal_query_gather_push gather_push_sample = {
   0x102004000ull, /* results */
   0x102005000ull, /* entries */
   0x102006000ull, /* heap */
   65,             /* entry_count */
   2,              /* field_count：流输出统计 */
};

static const struct d3d12_internal_query_binary_push binary_push_sample = {
   0x102007000ull, /* src */
   0x102008000ull, /* dst */
   65,             /* count */
};

static void
case_query_dispatch(void)
{
   void *cmdbuf;
   uint32_t gx;
   uint32_t gy;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestQuery");

   /* query_gather：第一次用到编译一份（码流、入口名与推常量字节数照原样交
    * 编译入口），绑内部着色器、推 8 个双字、派发两组。 */
   CHECK(d3d12_internal_shader_groups(gather_push_sample.entry_count, &gx, &gy));
   CHECK(gx == 2 && gy == 1);
   mark_now();
   hr = d3d12_internal_shader_dispatch_query_gather(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, cmdbuf,
      "pfnTestQuery", &gather_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 1);
   {
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(compile != NULL &&
            compile->spirv_size == D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE &&
            memcmp(compile->spirv, d3d12_internal_spirv_query_gather,
                   D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE) == 0 &&
            strcmp(compile->entry_point, D3D12_INTERNAL_SPIRV_ENTRY_POINT) == 0 &&
            compile->push_constant_size ==
               sizeof(struct d3d12_internal_query_gather_push));
   }
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *bind =
         cmd_last_since("cmd:bind_compute_shader");
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(bind != NULL && compile != NULL && bind->data == compile->handle);
   }
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");
      const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;

      CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
            push->dwords == 8);
      CHECK(d3d12_cmd_list_compute_bound(list) == NULL);
      CHECK((d3d12_cmd_list_root_state(list)->dirty &
             (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES)) ==
            (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   }
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *rec =
         cmd_last_since("cmd:dispatch");

      CHECK(rec != NULL && rec->group[0] == gx && rec->group[1] == gy &&
            rec->group[2] == 1);
   }
   CHECK(list_error_count() == 0);

   /* 第二次派发 query_gather：不再编译，绑、推、派各一次。 */
   mark_now();
   hr = d3d12_internal_shader_dispatch_query_gather(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, cmdbuf,
      "pfnTestQuery", &gather_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);

   /* query_binary：同一设备上的另一份，第一次用到时编译，推 6 个双字。 */
   CHECK(d3d12_internal_shader_groups(binary_push_sample.count, &gx, &gy));
   CHECK(gx == 2 && gy == 1);
   mark_now();
   hr = d3d12_internal_shader_dispatch_query_binary(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, cmdbuf,
      "pfnTestQuery", &binary_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 1);
   {
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(compile != NULL &&
            compile->spirv_size == D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE &&
            memcmp(compile->spirv, d3d12_internal_spirv_query_binary,
                   D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE) == 0 &&
            strcmp(compile->entry_point, D3D12_INTERNAL_SPIRV_ENTRY_POINT) == 0 &&
            compile->push_constant_size ==
               sizeof(struct d3d12_internal_query_binary_push));
   }
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");
      const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;

      CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
            push->dwords == 6);
      CHECK(d3d12_cmd_list_compute_bound(list) == NULL);
   }
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(list_error_count() == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   end_recording();
}

/* ---- 4c. 谓词解析的派发助手 ------------------------------------------------- */

/* 一份谓词解析的推常量：源地址取应用谓词缓冲的基址 0x0000001000010000 加偏移
 * 8（本用例的 C 参照），目的取命令池临时缓冲里的一格，操作取 NOT_EQUAL_ZERO。 */
static const struct d3d12_internal_predicate_push predicate_push_sample = {
   0x0000001000010008ull, /* src：谓词缓冲基址加偏移 8 */
   0x10200b000ull,        /* dst：临时缓冲里写 4 字节谓词的位置 */
   1u,                    /* invert：NOT_EQUAL_ZERO */
   0u,                    /* pad */
};

/* 捕获推常量字节的后端表：其余各项照假后端，只把 cmd_push_root 换成本函数。
 * 假后端的绑定记录只存阶段与双字数，不存推常量的字节；本用例要核对助手交出
 * 去的 src、dst 与 invert 三个字段，因此在自建的设备对象上装这张表。 */
static struct d3d12_device_backend capture_backend;
static struct d3d12_cmd_backend capture_cmd;
static HRESULT (*capture_push_orig)(struct d3d12_device *, void *, uint32_t,
                                    const uint32_t *, uint32_t);
static uint32_t capture_push_dwords[16];
static uint32_t capture_push_count;

static HRESULT
capture_cmd_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                      const uint32_t *push, uint32_t dwords)
{
   capture_push_count = dwords <= 16u ? dwords : 16u;
   if (push != NULL && capture_push_count != 0u)
      memcpy(capture_push_dwords, push,
             capture_push_count * sizeof(uint32_t));
   return capture_push_orig(dev, cmdbuf, stages, push, dwords);
}

/* 派发一次：组数 1×1×1（着色器每组 1 个线程）、推 6 个双字（结构体大小，块本身
 * 20 字节）、推常量里的源地址与操作照原样到达后端、绑定的是本份着色器；之后的
 * 记账与作废与其他几份一致。第二次派发不再编译。设备对象自建，不影响第 4、5 条
 * 用例的编译计数。 */
static void
case_predicate_dispatch(void)
{
   static struct d3d12_device dev4_mem;
   struct d3d12_device *dev4 = &dev4_mem;
   void *cmdbuf;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   capture_backend = *d3d12_fake_backend_table();
   capture_push_orig = capture_backend.cmd->cmd_push_root;
   capture_cmd = *capture_backend.cmd;
   capture_cmd.cmd_push_root = capture_cmd_push_root;
   capture_backend.cmd = &capture_cmd;
   capture_push_count = 0u;

   memset(dev4, 0, sizeof(*dev4));
   dev4->backend = &capture_backend;

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestPredicate");

   mark_now();
   hr = d3d12_internal_shader_dispatch_predicate_resolve(
      list_handle(), (struct d3d12_cmd_list *)list_mem, dev4, cmdbuf,
      "pfnTestPredicate", &predicate_push_sample);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 1);
   {
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(compile != NULL &&
            compile->spirv_size == D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE &&
            memcmp(compile->spirv, d3d12_internal_spirv_predicate_resolve,
                   D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE) == 0 &&
            strcmp(compile->entry_point, D3D12_INTERNAL_SPIRV_ENTRY_POINT) == 0 &&
            compile->push_constant_size ==
               sizeof(struct d3d12_internal_predicate_push));
   }
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *bind =
         cmd_last_since("cmd:bind_compute_shader");
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(bind != NULL && compile != NULL && bind->data == compile->handle);
   }
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");
      const struct d3d12_cmd_list *list =
         (const struct d3d12_cmd_list *)list_mem;

      CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
            push->dwords == 6);
      /* 推常量的字节：src 的两个字、dst 的两个字、invert 与补字。 */
      CHECK(capture_push_count == 6u);
      CHECK(capture_push_dwords[0] == 0x00010008u &&
            capture_push_dwords[1] == 0x00000010u);
      CHECK(capture_push_dwords[2] == (uint32_t)predicate_push_sample.dst &&
            capture_push_dwords[3] ==
               (uint32_t)(predicate_push_sample.dst >> 32));
      CHECK(capture_push_dwords[4] == predicate_push_sample.invert &&
            capture_push_dwords[5] == predicate_push_sample.pad);
      CHECK(d3d12_cmd_list_compute_bound(list) == NULL);
      CHECK((d3d12_cmd_list_root_state(list)->dirty &
             (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES)) ==
            (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   }
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *rec =
         cmd_last_since("cmd:dispatch");

      CHECK(rec != NULL && rec->group[0] == 1 && rec->group[1] == 1 &&
            rec->group[2] == 1);
   }
   CHECK(list_error_count() == 0);

   /* 第二次派发：不再编译，绑、推、派各一次。 */
   mark_now();
   hr = d3d12_internal_shader_dispatch_predicate_resolve(
      list_handle(), (struct d3d12_cmd_list *)list_mem, dev4, cmdbuf,
      "pfnTestPredicate", &predicate_push_sample);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(capture_push_count == 6u && capture_push_dwords[4] == 1u);

   /* 拆自建设备的内部着色器：它自己编出的那一份。 */
   mark_now();
   d3d12_internal_shaders_destroy(dev4);
   CHECK(shader_count_since("shader:destroy") == 1);
   end_recording();
}

/* 汇集着色器的推常量按字段数交给后端：用捕获推常量字节的后端表派发 query_gather，
 * 核 8 个双字的内容（结果、表与堆三个地址在前，项数与字段数随后）。字段数 2
 * （流输出统计）与 1（遮挡）各派发一次，同一份着色器按它决定求和的字段数。 */
static void
case_query_gather_fields(void)
{
   static struct d3d12_device dev5_mem;
   struct d3d12_device *dev5 = &dev5_mem;
   struct d3d12_internal_query_gather_push push = gather_push_sample;
   void *cmdbuf;
   uint32_t gx;
   uint32_t gy;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   capture_backend = *d3d12_fake_backend_table();
   capture_push_orig = capture_backend.cmd->cmd_push_root;
   capture_cmd = *capture_backend.cmd;
   capture_cmd.cmd_push_root = capture_cmd_push_root;
   capture_backend.cmd = &capture_cmd;
   capture_push_count = 0u;

   memset(dev5, 0, sizeof(*dev5));
   dev5->backend = &capture_backend;

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestQuery");
   CHECK(d3d12_internal_shader_groups(push.entry_count, &gx, &gy));
   CHECK(gx == 2 && gy == 1);

   mark_now();
   hr = d3d12_internal_shader_dispatch_query_gather(
      list_handle(), (struct d3d12_cmd_list *)list_mem, dev5, cmdbuf,
      "pfnTestQuery", &push, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 1);
   {
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");
      const struct d3d12_fake_backend_bind_call *bind =
         bind_last_since("bind:cmd_push_root");

      CHECK(compile != NULL &&
            compile->push_constant_size ==
               sizeof(struct d3d12_internal_query_gather_push));
      CHECK(bind != NULL && bind->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
            bind->dwords == 8);
      /* 推常量的 8 个字：三个地址各两个字，项数与字段数各一个字。字段数 2 表示
       * 一项结果两个 64 位字段（流输出统计）。 */
      CHECK(capture_push_count == 8u);
      CHECK(capture_push_dwords[0] == (uint32_t)push.results &&
            capture_push_dwords[1] == (uint32_t)(push.results >> 32));
      CHECK(capture_push_dwords[2] == (uint32_t)push.entries &&
            capture_push_dwords[3] == (uint32_t)(push.entries >> 32));
      CHECK(capture_push_dwords[4] == (uint32_t)push.heap &&
            capture_push_dwords[5] == (uint32_t)(push.heap >> 32));
      CHECK(capture_push_dwords[6] == push.entry_count);
      CHECK(capture_push_dwords[7] == 2u);
   }
   CHECK(cmd_count_since("cmd:dispatch") == 1);

   /* 字段数 1（遮挡与二值遮挡）：同一份着色器再派发一次，第 8 个字是 1。 */
   push.field_count = 1;
   mark_now();
   hr = d3d12_internal_shader_dispatch_query_gather(
      list_handle(), (struct d3d12_cmd_list *)list_mem, dev5, cmdbuf,
      "pfnTestQuery", &push, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(capture_push_count == 8u && capture_push_dwords[6] == push.entry_count &&
         capture_push_dwords[7] == 1u);
   CHECK(list_error_count() == 0);

   /* 拆自建设备的内部着色器：它自己编出的那一份。 */
   mark_now();
   d3d12_internal_shaders_destroy(dev5);
   CHECK(shader_count_since("shader:destroy") == 1);
   end_recording();
}

/* ---- 5. 两台设备的编译缓存互不影响 -------------------------------------------- */

/* 第二台设备的对象就地构造，只取第一台设备的后端表：第一台设备在上一用例里
 * 已编出两份内部着色器，第二台设备第一次用到时自己再编一份，两台设备的缓存
 * 按键控（设备指针）各管各的；拆第二台设备的内部着色器不影响第一台设备。 */
static void
case_second_device_cache(void)
{
   static struct d3d12_device dev2_mem;
   struct d3d12_device *dev2 = &dev2_mem;
   void *cmdbuf;
   uint32_t gx;
   uint32_t gy;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   memset(dev2, 0, sizeof(*dev2));
   dev2->backend = dev_mem.backend;

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestClear");
   CHECK(d3d12_internal_shader_groups(clear_push_sample.word_count, &gx, &gy));

   /* 第二台设备第一次用到：它自己编一次。 */
   mark_now();
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             dev2, cmdbuf, "pfnTestClear",
                                             &clear_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 1);

   /* 第二次用到：用自己那份，不再编译。 */
   mark_now();
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             dev2, cmdbuf, "pfnTestClear",
                                             &clear_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 0);

   /* 第一台设备：它的缓存早已备好，第二台设备的编译没有动它。 */
   mark_now();
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             &dev_mem, cmdbuf, "pfnTestClear",
                                             &clear_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 0);

   /* 拆第二台设备的内部着色器：只销毁它自己编出的那一份。 */
   mark_now();
   d3d12_internal_shaders_destroy(dev2);
   CHECK(shader_count_since("shader:destroy") == 1);
   CHECK(dev2->live[D3D12_DEVICE_LIVE_SHADER] == 0);

   /* 第一台设备仍用自己那份，不重新编译。 */
   mark_now();
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             &dev_mem, cmdbuf, "pfnTestClear",
                                             &clear_push_sample, gx, gy);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 0);

   end_recording();
}

/* ---- 6. 参数不合法 ----------------------------------------------------------- */

static void
case_bad_args(void)
{
   struct d3d12_internal_indirect_push indirect_push = {
      0x102001000ull, /* params */
      0x102002000ull, /* dst */
      0x102003000ull, /* count */
      5,              /* stride_words */
      4,              /* max_commands */
   };
   uint32_t gx;
   uint32_t gy;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   begin_recording();
   CHECK(d3d12_internal_shader_groups(4, &gx, &gy));
   mark_now();
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             &dev_mem, NULL, "pfnTestClear",
                                             NULL, gx, gy);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_internal_shader_dispatch_clear(list_handle(),
                                             (struct d3d12_cmd_list *)list_mem,
                                             &dev_mem, NULL, "pfnTestClear",
                                             &clear_push_sample, 0, 1);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_internal_shader_dispatch_indirect_count(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, NULL,
      "pfnTestIndirect", &indirect_push, 1, 0);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_internal_shader_dispatch_indirect_rays_count(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, NULL,
      "pfnTestIndirectRays", &indirect_push, 0, 1);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_internal_shader_dispatch_query_gather(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, NULL,
      "pfnTestQuery", NULL, gx, gy);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_internal_shader_dispatch_query_gather(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, NULL,
      "pfnTestQuery", &gather_push_sample, gx, 0);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_internal_shader_dispatch_query_binary(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, NULL,
      "pfnTestQuery", NULL, gx, gy);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_internal_shader_dispatch_query_binary(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, NULL,
      "pfnTestQuery", &binary_push_sample, 0, gy);
   CHECK(hr == E_INVALIDARG);
   hr = d3d12_internal_shader_dispatch_predicate_resolve(
      list_handle(), (struct d3d12_cmd_list *)list_mem, &dev_mem, NULL,
      "pfnTestPredicate", NULL);
   CHECK(hr == E_INVALIDARG);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(list_error_count() == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(sink_contains("return E_INVALIDARG"));
   end_recording();
}

/* ---- 6b. 命令缓冲级的派发助手（10 位紧凑面转 P010） ------------------------- */

/* 一份 b10_convert 的推常量：地址与行距取本用例自设的 1920×1080 一帧（紧凑行距
 * 2560、输出行距 3840，与紧凑布局同一形状）。 */
static const struct d3d12_internal_b10_push b10_push_sample = {
   0x102009000ull, /* src：紧凑平面第一个样本组 */
   0x10200a000ull, /* dst：P010 平面第一个样本组 */
   2560u,          /* src_stride */
   3840u,          /* dst_stride */
   1920u,          /* samples：每行 1920 个样本 */
   1080u,          /* rows */
   10u,            /* src_bits */
};

/* 派发助手在 W 专用队列那样的命令缓冲上工作：不持命令列表，绑、推、派发各一次，
 * 不碰列表的记账、根参数状态与出错态。参数不合法只返回 E_INVALIDARG、没有后端
 * 调用。 */
static void
case_cmdbuf_dispatch(void)
{
   static struct d3d12_device dev3_mem;
   struct d3d12_device *dev3 = &dev3_mem;
   const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;
   const void *bound_before;
   int errors_before;
   void *cmdbuf;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   /* 另一台设备对象（只取第一台设备的后端表）：它的内部着色器登记项单独一份，
    * 不影响第 4、5 条用例的编译计数。 */
   memset(dev3, 0, sizeof(*dev3));
   dev3->backend = dev_mem.backend;

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestB10");
   bound_before = d3d12_cmd_list_compute_bound(
      (const struct d3d12_cmd_list *)list_mem);
   errors_before = list_error_count();

   mark_now();
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev3, cmdbuf, D3D12_INTERNAL_SHADER_B10_CONVERT, &b10_push_sample,
      (uint32_t)sizeof b10_push_sample, 8, 1080);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 1);
   {
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(compile != NULL &&
            compile->spirv_size == D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE &&
            memcmp(compile->spirv, d3d12_internal_spirv_b10_convert,
                   D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE) == 0 &&
            compile->push_constant_size ==
               sizeof(struct d3d12_internal_b10_push));
   }
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *bind =
         cmd_last_since("cmd:bind_compute_shader");
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(bind != NULL && compile != NULL && bind->data == compile->handle);
   }
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");

      CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
            push->dwords == 10);
   }
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *rec =
         cmd_last_since("cmd:dispatch");

      CHECK(rec != NULL && rec->group[0] == 8 && rec->group[1] == 1080 &&
            rec->group[2] == 1);
   }
   /* 没有命令列表参与：记账、根参数状态与出错态都不动。 */
   CHECK(d3d12_cmd_list_compute_bound(list) == bound_before);
   CHECK(list_error_count() == errors_before);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 参数不合法：push 为空、组数为 0、下标越界，各返回 E_INVALIDARG，不调后端。 */
   mark_now();
   CHECK(d3d12_internal_shader_dispatch_cmdbuf(
            dev3, cmdbuf, D3D12_INTERNAL_SHADER_B10_CONVERT, NULL,
            (uint32_t)sizeof b10_push_sample, 1, 1) == E_INVALIDARG);
   CHECK(d3d12_internal_shader_dispatch_cmdbuf(
            dev3, cmdbuf, D3D12_INTERNAL_SHADER_B10_CONVERT, &b10_push_sample,
            (uint32_t)sizeof b10_push_sample, 1, 0) == E_INVALIDARG);
   CHECK(d3d12_internal_shader_dispatch_cmdbuf(
            dev3, cmdbuf, D3D12_INTERNAL_SHADER_COUNT, &b10_push_sample,
            (uint32_t)sizeof b10_push_sample, 1, 1) == E_INVALIDARG);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(list_error_count() == errors_before);
   end_recording();

   /* 拆这台设备的内部着色器：它自己编出的那一份。 */
   mark_now();
   d3d12_internal_shaders_destroy(dev3);
   CHECK(shader_count_since("shader:destroy") == 1);
   CHECK(dev3->live[D3D12_DEVICE_LIVE_SHADER] == 0);
}

/* ---- 6c. 视频处理三份着色器在命令缓冲上的派发 -------------------------------- */

/* 三份推常量：参数块的地址取本用例自设的取值，趟别取规则头的枚举，组数取
 * 1920×1080 的 (240, 135)（按缩放与偏移参数算出）。 */
static const struct d3d12_internal_vp_push vp_push_samples[3] = {
   { 0x102020000ull, D3D12_VIDEO_VP_PASS_BACKGROUND, 0 },
   { 0x102020100ull, D3D12_VIDEO_VP_PASS_LAYER_RGB, 0 },
   { 0x102020300ull, D3D12_VIDEO_VP_PASS_OUTPUT_RGB, 0 },
};

/* 三份着色器经命令缓冲级的派发助手编出、绑定、推常量（16 字节）与派发各一次，
 * 不碰任何命令列表的记账与出错态。设备对象另起一台，编出的这三份不影响第 4、
 * 5 条用例的编译计数。 */
static void
case_vp_dispatch(void)
{
   static struct d3d12_device dev5_mem;
   struct d3d12_device *dev5 = &dev5_mem;
   static const unsigned kinds[3] = {
      D3D12_INTERNAL_SHADER_VP_BACKGROUND,
      D3D12_INTERNAL_SHADER_VP_LAYER,
      D3D12_INTERNAL_SHADER_VP_OUTPUT,
   };
   static const struct {
      const uint32_t *spirv;
      size_t size;
   } expect[3] = {
      { d3d12_internal_spirv_vp_background,
        D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE },
      { d3d12_internal_spirv_vp_layer, D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE },
      { d3d12_internal_spirv_vp_output, D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE },
   };
   const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;
   const void *bound_before;
   int errors_before;
   void *cmdbuf;
   unsigned i;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   /* 另一台设备对象（只取第一台设备的后端表）：内部着色器登记项单独一份。 */
   memset(dev5, 0, sizeof(*dev5));
   dev5->backend = dev_mem.backend;

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestVp");
   bound_before = d3d12_cmd_list_compute_bound(
      (const struct d3d12_cmd_list *)list_mem);
   errors_before = list_error_count();

   for (i = 0; i < 3; i++) {
      const struct d3d12_fake_backend_shader_call *compile;
      const struct d3d12_fake_backend_cmd_call *rec;
      const struct d3d12_fake_backend_bind_call *push;

      mark_now();
      CHECK(d3d12_internal_shader_dispatch_cmdbuf(
               dev5, cmdbuf, kinds[i], &vp_push_samples[i],
               (uint32_t)sizeof vp_push_samples[i], 240u, 135u) == S_OK);
      CHECK(shader_count_since("shader:compile") == 1);
      compile = shader_last_since("shader:compile");
      CHECK(compile != NULL && compile->spirv_size == expect[i].size &&
            memcmp(compile->spirv, expect[i].spirv, expect[i].size) == 0 &&
            compile->push_constant_size ==
               sizeof(struct d3d12_internal_vp_push));
      CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
      {
         const struct d3d12_fake_backend_cmd_call *bind =
            cmd_last_since("cmd:bind_compute_shader");

         CHECK(bind != NULL && compile != NULL && bind->data == compile->handle);
      }
      CHECK(bind_count_since("bind:cmd_push_root") == 1);
      push = bind_last_since("bind:cmd_push_root");
      CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
            push->dwords == 4);
      CHECK(cmd_count_since("cmd:dispatch") == 1);
      rec = cmd_last_since("cmd:dispatch");
      CHECK(rec != NULL && rec->group[0] == 240 && rec->group[1] == 135 &&
            rec->group[2] == 1);
   }

   /* 没有命令列表参与：记账、根参数状态与出错态都不动。 */
   CHECK(d3d12_cmd_list_compute_bound(list) == bound_before);
   CHECK(list_error_count() == errors_before);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   end_recording();

   /* 拆这台设备的内部着色器：它自己编出的三份。 */
   mark_now();
   d3d12_internal_shaders_destroy(dev5);
   CHECK(shader_count_since("shader:destroy") == 3);
   CHECK(dev5->live[D3D12_DEVICE_LIVE_SHADER] == 0);
}

/* ---- 6d. 解码直方图的算式参照（dec_histogram.comp 同式） -------------------- */

/* 六个直方图的非 0 分箱与计数：原文取自 16×8 合成帧（dec_histogram.comp 同式参照）。分箱 = 存储值
 * 右移 shift：NV12 的 shift 为 0，P010 存的是 v10 << 6 的 16 位值、shift 为 8
 * （即 v10 >> 2）。 */
static const char *const hist_expect_nv12_y =
   "0:1 2:1 3:1 5:1 6:1 9:1 12:1 15:1 "
   "16:1 18:1 19:1 21:1 22:1 25:1 28:1 31:1 "
   "32:1 34:1 35:1 37:1 38:1 41:1 44:1 47:1 "
   "48:1 50:1 51:1 53:1 54:1 57:1 60:1 63:1 "
   "64:1 66:1 67:1 69:1 70:1 73:1 76:1 79:1 "
   "80:1 82:1 83:1 85:1 86:1 89:1 92:1 95:1 "
   "96:1 98:1 99:1 101:1 102:1 105:1 108:1 111:1 "
   "112:1 114:1 115:1 117:1 118:1 121:1 124:1 127:1 "
   "128:1 130:1 131:1 133:1 134:1 137:1 140:1 143:1 "
   "144:1 146:1 147:1 149:1 150:1 153:1 156:1 159:1 "
   "160:1 162:1 163:1 165:1 166:1 169:1 172:1 175:1 "
   "176:1 178:1 179:1 181:1 182:1 185:1 188:1 191:1 "
   "192:1 194:1 195:1 197:1 198:1 201:1 204:1 207:1 "
   "208:1 210:1 211:1 213:1 214:1 217:1 220:1 223:1 "
   "224:1 226:1 227:1 229:1 230:1 233:1 236:1 239:1 "
   "240:1 242:1 243:1 245:1 246:1 249:1 252:1 255:1";

static const char *const hist_expect_nv12_u =
   "0:1 7:1 14:1 16:1 21:1 23:1 30:1 37:1 "
   "40:1 47:1 54:1 56:1 61:1 63:1 70:1 77:1 "
   "96:1 103:1 110:1 117:1 136:1 143:1 150:1 157:1 "
   "176:1 183:1 190:1 197:1 216:1 223:1 230:1 237:1";

static const char *const hist_expect_nv12_v =
   "12:1 23:1 34:1 42:1 45:1 53:1 64:1 72:1 "
   "75:1 83:1 94:1 102:1 105:1 113:1 124:1 132:1 "
   "135:1 143:1 154:1 162:1 165:1 173:1 184:1 192:1 "
   "195:1 203:1 214:1 222:1 225:1 233:1 244:1 255:1";

static const char *const hist_expect_p010_y =
   "0:1 1:2 3:1 5:1 6:1 8:1 9:1 11:1 "
   "13:1 14:1 16:2 18:1 19:1 20:1 22:1 23:1 "
   "26:1 29:1 33:2 36:2 39:1 40:1 43:1 46:1 "
   "49:1 50:1 53:2 56:2 60:1 63:1 66:1 67:1 "
   "69:1 70:1 73:2 76:1 80:1 83:2 86:1 87:1 "
   "89:1 90:1 93:1 96:1 100:2 103:2 106:1 107:1 "
   "110:1 113:1 116:1 117:1 120:2 123:2 127:1 130:1 "
   "133:1 134:1 136:1 137:1 140:2 143:1 147:1 150:2 "
   "153:1 154:1 156:1 157:1 160:1 163:1 167:2 170:2 "
   "173:1 174:1 177:1 180:1 183:1 184:1 187:2 190:2 "
   "194:1 197:1 200:1 201:1 203:1 204:1 207:2 210:1 "
   "214:1 217:2 220:1 221:1 223:1 224:1 227:1 230:1 "
   "234:2 237:2 240:1 241:1 244:1 247:1 250:1 251:1 "
   "254:2";

static const char *const hist_expect_p010_u =
   "3:1 11:1 16:1 23:1 30:1 37:1 48:1 56:1 "
   "63:1 70:1 81:1 88:1 96:1 103:1 114:1 121:1 "
   "128:1 136:1 147:1 154:1 161:1 168:1 179:1 187:1 "
   "194:1 201:1 212:1 219:1 227:1 234:1 245:1 252:1";

static const char *const hist_expect_p010_v =
   "55:1 65:1 75:1 79:1 86:1 89:1 100:1 103:1 "
   "110:1 114:1 124:1 128:1 134:1 138:1 148:1 152:1 "
   "158:1 162:1 172:1 176:1 183:1 186:1 197:1 200:1 "
   "207:1 211:1 221:1 225:1 231:1 235:1 245:1 255:1";

/* 合成帧的样值公式（dec_histogram.comp 同式参照）。 */
static uint32_t
hist_frame_y8(uint32_t x, uint32_t y)
{
   return (x * 16u + y * 3u) & 0xffu;
}

static uint32_t
hist_frame_u8(uint32_t cx, uint32_t cy)
{
   return (cx * 40u + cy * 7u + 16u) & 0xffu;
}

static uint32_t
hist_frame_v8(uint32_t cx, uint32_t cy)
{
   return (255u - cx * 30u - cy * 11u) & 0xffu;
}

static uint32_t
hist_frame_y10(uint32_t x, uint32_t y)
{
   return (x * 67u + y * 13u) & 0x3ffu;
}

static uint32_t
hist_frame_u10(uint32_t cx, uint32_t cy)
{
   return (cx * 131u + cy * 29u + 64u) & 0x3ffu;
}

static uint32_t
hist_frame_v10(uint32_t cx, uint32_t cy)
{
   return (1023u - cx * 97u - cy * 41u) & 0x3ffu;
}

/* 16×8 的合成帧，两幅：NV12 与 P010，亮度平面在前、色度平面在后，行距 256 字节
 * （视频布局的行距按 256 对齐）。可见区之外填 0xff：着色器与参照都按 width、
 * height 截止，多读一行或一列会改变样本总数与分箱，从而被下面的比对查出。 */
#define HIST_FRAME_W 16u
#define HIST_FRAME_H 8u
#define HIST_FRAME_CW (HIST_FRAME_W / 2u)
#define HIST_FRAME_CH (HIST_FRAME_H / 2u)
#define HIST_FRAME_PITCH 256u
#define HIST_FRAME_BYTES (HIST_FRAME_PITCH * (HIST_FRAME_H + HIST_FRAME_CH))

static unsigned char hist_frame_nv12[HIST_FRAME_BYTES];
static unsigned char hist_frame_p010[HIST_FRAME_BYTES];

static void
hist_frame_fill(void)
{
   uint32_t x;
   uint32_t y;

   memset(hist_frame_nv12, 0xff, sizeof(hist_frame_nv12));
   memset(hist_frame_p010, 0xff, sizeof(hist_frame_p010));
   for (y = 0; y < HIST_FRAME_H; y++) {
      for (x = 0; x < HIST_FRAME_W; x++) {
         uint32_t base = y * HIST_FRAME_PITCH;

         hist_frame_nv12[base + x] = (unsigned char)hist_frame_y8(x, y);
         /* P010 的亮度样本是 16 位，按小端写成两个字节：低字节是 6 个 0，
          * 高字节是 v10 >> 2。 */
         hist_frame_p010[base + 2u * x] =
            (unsigned char)((hist_frame_y10(x, y) << 6) & 0xffu);
         hist_frame_p010[base + 2u * x + 1u] =
            (unsigned char)(hist_frame_y10(x, y) >> 2);
      }
   }
   for (y = 0; y < HIST_FRAME_CH; y++) {
      for (x = 0; x < HIST_FRAME_CW; x++) {
         uint32_t base = HIST_FRAME_PITCH * HIST_FRAME_H + y * HIST_FRAME_PITCH;

         /* NV12 的色度平面：Cb、Cr 各一个字节，交错。 */
         hist_frame_nv12[base + 2u * x] = (unsigned char)hist_frame_u8(x, y);
         hist_frame_nv12[base + 2u * x + 1u] =
            (unsigned char)hist_frame_v8(x, y);
         /* P010 的色度平面：Cb、Cr 各一个 16 位样本，交错。 */
         hist_frame_p010[base + 4u * x] =
            (unsigned char)((hist_frame_u10(x, y) << 6) & 0xffu);
         hist_frame_p010[base + 4u * x + 1u] =
            (unsigned char)(hist_frame_u10(x, y) >> 2);
         hist_frame_p010[base + 4u * x + 2u] =
            (unsigned char)((hist_frame_v10(x, y) << 6) & 0xffu);
         hist_frame_p010[base + 4u * x + 3u] =
            (unsigned char)(hist_frame_v10(x, y) >> 2);
      }
   }
}

/* mode 0 的清零：写满 256 个 32 位字；推常量的 bins 不是 256 时不写（着色器同一
 * 组防御）。 */
static void
hist_ref_clear(uint32_t *dst, uint32_t bins)
{
   unsigned i;

   if (bins != 256u)
      return;
   for (i = 0; i < 256u; i++)
      dst[i] = 0u;
}

/* 读一个样本：offset 是从分量起点起的字节偏移，按小端读 sample_bytes 个字节。
 * 着色器只收 1、2 字节；2 字节的起点可以落在 32 位字的第 2～3 个字节，会跨两个
 * 字，着色器读 8 字节对齐窗口再移位，按字节取结果相同。 */
static uint32_t
hist_ref_read(const unsigned char *src, uint32_t offset, uint32_t sample_bytes)
{
   if (sample_bytes == 1u)
      return src[offset];
   return (uint32_t)src[offset] | ((uint32_t)src[offset + 1u] << 8u);
}

/* mode 1 的累计：样本 (x, y) 的字节偏移是 y * pitch + x * sample_stride，右移
 * shift 落进分箱；越界、样本宽度不认识或 bins 不是 256 时不计数。着色器在共享
 * 内存里累计、组末再加进目的缓冲，结果与逐样本累计相同。 */
static void
hist_ref_accumulate(const unsigned char *src, uint32_t pitch, uint32_t width,
                    uint32_t height, uint32_t sample_bytes,
                    uint32_t sample_stride, uint32_t shift, uint32_t bins,
                    uint32_t *dst)
{
   uint32_t x;
   uint32_t y;

   if (bins != 256u || (sample_bytes != 1u && sample_bytes != 2u))
      return;
   for (y = 0; y < height; y++) {
      for (x = 0; x < width; x++) {
         uint32_t value =
            hist_ref_read(src, y * pitch + x * sample_stride, sample_bytes);
         uint32_t bin = value >> shift;

         /* 推常量与格式不符时分箱会越界，不计数（着色器同）。 */
         if (bin < 256u)
            dst[bin]++;
      }
   }
}

/* 把 "bin:count bin:count …" 解析成 256 项，返回样本总数。 */
static uint32_t
hist_ref_expect(const char *text, uint32_t *expected)
{
   const char *p = text;
   uint32_t total = 0u;
   unsigned bin;
   unsigned count;

   memset(expected, 0, 256u * sizeof(*expected));
   while (sscanf(p, "%u:%u", &bin, &count) == 2) {
      expected[bin] = count;
      total += count;
      p = strchr(p, ' ');
      if (p == NULL)
         break;
      while (*p == ' ')
         p++;
   }
   return total;
}

/* 逐箱比对，另核样本总数；差异只报第一处与条数。 */
static void
hist_ref_check(const char *name, const uint32_t *got, uint32_t got_total,
               const char *text)
{
   uint32_t expected[256];
   uint32_t expected_total;
   unsigned first = 0u;
   unsigned diffs = 0u;
   unsigned bin;

   expected_total = hist_ref_expect(text, expected);
   for (bin = 0; bin < 256u; bin++) {
      if (got[bin] != expected[bin]) {
         if (diffs == 0u)
            first = bin;
         diffs++;
      }
   }
   if (diffs != 0u)
      fprintf(stderr,
              "FAIL %s: %u bin(s) differ, first at %u (got %u, expected %u)\n",
              name, diffs, first, got[first], expected[first]);
   CHECK(diffs == 0u);
   CHECK(got_total == expected_total);
}

/* 六个直方图逐项对照 dec_histogram.comp 同式参照；另核清零与两条防御路径。 */
static void
case_hist_reference(void)
{
   uint32_t hist[256];
   unsigned i;

   hist_frame_fill();

   /* NV12：一个样本 1 字节、shift 0；色度的 Cb、Cr 交错，V 的起点后移 1 字节。 */
   hist_ref_clear(hist, 256u);
   hist_ref_accumulate(hist_frame_nv12, HIST_FRAME_PITCH, HIST_FRAME_W,
                       HIST_FRAME_H, 1u, 1u, 0u, 256u, hist);
   hist_ref_check("NV12 Y", hist, HIST_FRAME_W * HIST_FRAME_H,
                  hist_expect_nv12_y);
   hist_ref_clear(hist, 256u);
   hist_ref_accumulate(hist_frame_nv12 + HIST_FRAME_PITCH * HIST_FRAME_H,
                       HIST_FRAME_PITCH, HIST_FRAME_CW, HIST_FRAME_CH, 1u, 2u,
                       0u, 256u, hist);
   hist_ref_check("NV12 U", hist, HIST_FRAME_CW * HIST_FRAME_CH,
                  hist_expect_nv12_u);
   hist_ref_clear(hist, 256u);
   hist_ref_accumulate(hist_frame_nv12 + HIST_FRAME_PITCH * HIST_FRAME_H + 1u,
                       HIST_FRAME_PITCH, HIST_FRAME_CW, HIST_FRAME_CH, 1u, 2u,
                       0u, 256u, hist);
   hist_ref_check("NV12 V", hist, HIST_FRAME_CW * HIST_FRAME_CH,
                  hist_expect_nv12_v);

   /* P010：一个样本 16 位（值左移 6）、shift 8，即 v10 >> 2。 */
   hist_ref_clear(hist, 256u);
   hist_ref_accumulate(hist_frame_p010, HIST_FRAME_PITCH, HIST_FRAME_W,
                       HIST_FRAME_H, 2u, 2u, 8u, 256u, hist);
   hist_ref_check("P010 Y", hist, HIST_FRAME_W * HIST_FRAME_H,
                  hist_expect_p010_y);
   hist_ref_clear(hist, 256u);
   hist_ref_accumulate(hist_frame_p010 + HIST_FRAME_PITCH * HIST_FRAME_H,
                       HIST_FRAME_PITCH, HIST_FRAME_CW, HIST_FRAME_CH, 2u, 4u,
                       8u, 256u, hist);
   hist_ref_check("P010 U", hist, HIST_FRAME_CW * HIST_FRAME_CH,
                  hist_expect_p010_u);
   hist_ref_clear(hist, 256u);
   hist_ref_accumulate(hist_frame_p010 + HIST_FRAME_PITCH * HIST_FRAME_H + 2u,
                       HIST_FRAME_PITCH, HIST_FRAME_CW, HIST_FRAME_CH, 2u, 4u,
                       8u, 256u, hist);
   hist_ref_check("P010 V", hist, HIST_FRAME_CW * HIST_FRAME_CH,
                  hist_expect_p010_v);

   /* mode 0 的清零写满 256 个字；bins 不是 256 时不写。 */
   for (i = 0; i < 256u; i++)
      hist[i] = 0xdeadbeefu;
   hist_ref_clear(hist, 256u);
   for (i = 0; i < 256u; i++)
      CHECK(hist[i] == 0u);
   for (i = 0; i < 256u; i++)
      hist[i] = 0xdeadbeefu;
   hist_ref_clear(hist, 512u);
   for (i = 0; i < 256u; i++)
      CHECK(hist[i] == 0xdeadbeefu);
   /* 不认识的样本宽度不计数：着色器只收 1、2 字节。 */
   hist_ref_clear(hist, 256u);
   hist_ref_accumulate(hist_frame_nv12, HIST_FRAME_PITCH, HIST_FRAME_W,
                       HIST_FRAME_H, 3u, 3u, 0u, 256u, hist);
   for (i = 0; i < 256u; i++)
      CHECK(hist[i] == 0u);
}

/* ---- 6e. 解码直方图着色器在命令缓冲上的派发 -------------------------------- */

/* 一份推常量：16×8 NV12 亮度合成帧的形状（每行 16 个样本、8 行、行距 256
 * 字节，累计一趟的组数 (2, 1)）；地址取本用例自设的取值。 */
static const struct d3d12_internal_dec_hist_push hist_push_sample = {
   0x102030000ull,   /* src：可见区第一个样本 */
   0x102031000ull,   /* dst：本分量的 256 个计数 */
   HIST_FRAME_PITCH, /* pitch */
   HIST_FRAME_W,     /* width */
   HIST_FRAME_H,     /* height */
   1u,               /* mode：累计 */
   1u,               /* sample_bytes：NV12 */
   1u,               /* sample_stride */
   0u,               /* shift */
   256u,             /* bins */
};

/* 命令缓冲级的派发助手对解码直方图：假后端上绑、推 12 个双字、派发 (2, 1) 各一
 * 次，编出的是描述表表尾那一项；不碰命令列表的记账与出错态。 */
static void
case_hist_dispatch(void)
{
   static struct d3d12_device dev6_mem;
   struct d3d12_device *dev6 = &dev6_mem;
   const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;
   const void *bound_before;
   int errors_before;
   void *cmdbuf;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   /* 另一台设备对象（只取第一台设备的后端表）：它的内部着色器登记项单独一份。 */
   memset(dev6, 0, sizeof(*dev6));
   dev6->backend = dev_mem.backend;

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestHistogram");
   bound_before = d3d12_cmd_list_compute_bound(list);
   errors_before = list_error_count();

   mark_now();
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev6, cmdbuf, D3D12_INTERNAL_SHADER_DEC_HISTOGRAM, &hist_push_sample,
      (uint32_t)sizeof hist_push_sample, 2u, 1u);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 1);
   {
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(compile != NULL &&
            compile->spirv_size == D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE &&
            memcmp(compile->spirv, d3d12_internal_spirv_dec_histogram,
                   D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE) == 0 &&
            compile->push_constant_size ==
               sizeof(struct d3d12_internal_dec_hist_push));
   }
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *bind =
         cmd_last_since("cmd:bind_compute_shader");
      const struct d3d12_fake_backend_shader_call *compile =
         shader_last_since("shader:compile");

      CHECK(bind != NULL && compile != NULL && bind->data == compile->handle);
   }
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   {
      const struct d3d12_fake_backend_bind_call *push =
         bind_last_since("bind:cmd_push_root");

      CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
            push->dwords == 12);
   }
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *rec =
         cmd_last_since("cmd:dispatch");

      CHECK(rec != NULL && rec->group[0] == 2 && rec->group[1] == 1 &&
            rec->group[2] == 1);
   }
   /* 没有命令列表参与：记账、根参数状态与出错态都不动。 */
   CHECK(d3d12_cmd_list_compute_bound(list) == bound_before);
   CHECK(list_error_count() == errors_before);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   end_recording();

   /* 拆这台设备的内部着色器：它自己编出的那一份。 */
   mark_now();
   d3d12_internal_shaders_destroy(dev6);
   CHECK(shader_count_since("shader:destroy") == 1);
}

/* ---- 7. 真后端：各份码流在假 kmod 设备上编出 -------------------------------- */
/* 真的后端表（d3d12_device_panvk.c 定义，d3d12_device.c 以同一写法引用）。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

static struct d3d12_fake_kmod real_fk;
static struct d3d12_device real_dev;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 real_core;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 real_cl;
static uint64_t real_pool_mem[64];
static uint64_t real_recorder_mem[64];
static uint64_t real_list_mem[320];

static int real_errors;

static VOID APIENTRY CALLBACK
real_set_error_cb(D3D10DDI_HRTDEVICE hRTDevice, HRESULT hr)
{
   (void)hRTDevice;
   (void)hr;
   real_errors++;
}

static void
case_real_backend_compile(void)
{
   struct panvk_instance *instance = NULL;
   struct panvk_physical_device *phys = NULL;
   struct panvk_device *ldev = NULL;
   struct pan_kmod_dev *preset;
   struct d3d12_ddi_tables table_list;
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 rec_args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDI_HRTCOMMANDLIST hRTList;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HDEVICE hDev;
   struct d3d12_cmd_list *list;
   struct d3d12_internal_clear_push clear_push = clear_push_sample;
   struct d3d12_internal_indirect_push indirect_push = {
      0x102001000ull, /* params */
      0x102002000ull, /* dst */
      0x102003000ull, /* count */
      5,              /* stride_words */
      4,              /* max_commands */
   };
   uint32_t gx;
   uint32_t gy;
   void *cmdbuf;
   VkResult result;
   unsigned i;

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
   /* 遮挡查询的两份码流按 uint64_t 读写堆缓冲：PanVK 要报 shaderInt64 为真，
    * 应用侧的 64 位整数能力才够用（码流里的 Int64 能力由第 1 条核对）。 */
   CHECK(phys->vk.supported_features.shaderInt64);
   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL);
   if (ldev == NULL)
      goto out;

   /* 设备对象就地构造：后端表指真的 PanVK 一侧，四套绑定布局经真的入口建出
    * （编译入口要它们）。 */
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

   memset(&hDev, 0, sizeof(hDev));
   hDev.pDrvPrivate = &real_dev;
   memset(real_pool_mem, 0, sizeof(real_pool_mem));
   memset(&pool_args, 0, sizeof(pool_args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = real_pool_mem;
   CHECK(real_core.pfnCreateCommandPool(hDev, &pool_args, hPool) == S_OK);
   memset(real_recorder_mem, 0, sizeof(real_recorder_mem));
   memset(&rec_args, 0, sizeof(rec_args));
   rec_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = real_recorder_mem;
   CHECK(real_core.pfnCreateCommandRecorder(hDev, &rec_args, hRecorder) ==
         S_OK);
   {
      D3D12DDI_HCOMMANDPOOL_0040 hPoolTarget;

      memset(&hPoolTarget, 0, sizeof(hPoolTarget));
      hPoolTarget.pDrvPrivate = real_pool_mem;
      real_core.pfnCommandRecorderSetCommandPoolAsTarget(hDev, hRecorder,
                                                         hPoolTarget);
   }
   memset(real_list_mem, 0, sizeof(real_list_mem));
   memset(&list_args, 0, sizeof(list_args));
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   list_args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = (void *)0x7788;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = real_list_mem;
   CHECK(real_core.pfnCreateCommandList(hDev, &list_args, hList, hRTList) ==
         S_OK);
   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder.pDrvPrivate = real_recorder_mem;
   real_cl.pfnResetCommandList(hList, &reset_args);
   list = (struct d3d12_cmd_list *)real_list_mem;
   CHECK(d3d12_cmd_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);

   /* 四份派发助手：四份生成的码流都经真的后端表编出（PanVK 的真编译），绑定
    * 、推常量与派发都录进真的命令缓冲；之后的记账与作废和假后端一致。10 位
    * 转换与视频处理的三份经命令缓冲级的助手编出，不碰列表记账。 */
   cmdbuf = dispatch_target(hList, list, &real_dev, "pfnTestClear");
   CHECK(d3d12_internal_shader_groups(clear_push.word_count, &gx, &gy));
   CHECK(d3d12_internal_shader_dispatch_clear(hList, list, &real_dev, cmdbuf,
                                              "pfnTestClear", &clear_push, gx,
                                              gy) == S_OK);
   CHECK(d3d12_internal_shader_groups(indirect_push.max_commands, &gx, &gy));
   CHECK(d3d12_internal_shader_dispatch_indirect_count(
            hList, list, &real_dev, cmdbuf, "pfnTestIndirect", &indirect_push, gx,
            gy) == S_OK);
   CHECK(d3d12_internal_shader_groups(gather_push_sample.entry_count, &gx, &gy));
   CHECK(d3d12_internal_shader_dispatch_query_gather(
            hList, list, &real_dev, cmdbuf, "pfnTestQuery", &gather_push_sample,
            gx, gy) == S_OK);
   CHECK(d3d12_internal_shader_groups(binary_push_sample.count, &gx, &gy));
   CHECK(d3d12_internal_shader_dispatch_query_binary(
            hList, list, &real_dev, cmdbuf, "pfnTestQuery", &binary_push_sample,
            gx, gy) == S_OK);
   /* 谓词解析的码流也在真后端上编出并录进真的命令缓冲：它的两个
    * buffer_reference 成员与"不声明 Int64"要经真的编译入口。 */
   CHECK(d3d12_internal_shader_dispatch_predicate_resolve(
            hList, list, &real_dev, cmdbuf, "pfnTestPredicate",
            &predicate_push_sample) == S_OK);
   /* 10 位转换的码流也在真后端上编出：它的 64 位窗口拆包与两个 buffer_reference
    * 成员要经真的编译入口。走命令缓冲级的助手（不看列表记账）。 */
   CHECK(d3d12_internal_shader_dispatch_cmdbuf(
            &real_dev, cmdbuf, D3D12_INTERNAL_SHADER_B10_CONVERT,
            &b10_push_sample, (uint32_t)sizeof b10_push_sample, 8, 1080) ==
         S_OK);
   /* 视频处理的三份码流同样经真的编译入口：它们按物理存储缓冲的地址读写（
    * 原子与、或写不满一个字的样本，半精度、64 位 push 成员），PanVK 的编译
    * 与绑定都要接受。 */
   for (i = 0; i < 3; i++) {
      CHECK(d3d12_internal_shader_dispatch_cmdbuf(
               &real_dev, cmdbuf,
               (unsigned)(D3D12_INTERNAL_SHADER_VP_BACKGROUND + i),
               &vp_push_samples[i], (uint32_t)sizeof vp_push_samples[i], 240u,
               135u) == S_OK);
   }
   /* 解码直方图的码流也在真后端上编出：它按共享内存的原子加累计、按 64 位
    * 窗口读源面，PanVK 的编译与绑定都要接受。 */
   CHECK(d3d12_internal_shader_dispatch_cmdbuf(
            &real_dev, cmdbuf, D3D12_INTERNAL_SHADER_DEC_HISTOGRAM,
            &hist_push_sample, (uint32_t)sizeof hist_push_sample, 2u, 1u) ==
         S_OK);
   /* 采样器反馈转码的六份码流也在真后端上编出：第 0 套 0 号绑定的图像数组不写
    * 格式限定符（两项 without-format 能力）、缓冲引用与填充尺寸的钳位都要经真的
    * 编译入口；描述符集一途在假后端的用例里核对。 */
   {
      static const struct {
         const uint32_t *spirv;
         size_t size;
         uint32_t push_bytes;
      } sfb_spirv[] = {
         { d3d12_internal_spirv_sfb_encode_min_mip,
           D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_SIZE,
           (uint32_t)sizeof(struct d3d12_internal_sfb_encode_push) },
         { d3d12_internal_spirv_sfb_encode_min_mip_buffer,
           D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE,
           (uint32_t)sizeof(struct d3d12_internal_sfb_encode_push) },
         { d3d12_internal_spirv_sfb_encode_mip_used,
           D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIP_USED_SIZE,
           (uint32_t)sizeof(struct d3d12_internal_sfb_encode_push) },
         { d3d12_internal_spirv_sfb_decode_min_mip,
           D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_SIZE,
           (uint32_t)sizeof(struct d3d12_internal_sfb_decode_push) },
         { d3d12_internal_spirv_sfb_decode_min_mip_buffer,
           D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE,
           (uint32_t)sizeof(struct d3d12_internal_sfb_decode_push) },
         { d3d12_internal_spirv_sfb_decode_mip_used,
           D3D12_INTERNAL_SPIRV_SFB_DECODE_MIP_USED_SIZE,
           (uint32_t)sizeof(struct d3d12_internal_sfb_decode_push) },
      };

      for (i = 0; i < sizeof(sfb_spirv) / sizeof(sfb_spirv[0]); i++) {
         void *compiled = NULL;
         struct d3d12_device_shader_info compiled_info;

         memset(&compiled_info, 0, sizeof(compiled_info));
         CHECK(real_dev.backend->shader->shader_compile(
                  &real_dev, sfb_spirv[i].spirv, sfb_spirv[i].size,
                  D3D12_INTERNAL_SPIRV_ENTRY_POINT, sfb_spirv[i].push_bytes,
                  &compiled, &compiled_info) == S_OK);
         CHECK(compiled != NULL);
         if (compiled != NULL)
            real_dev.backend->shader->shader_destroy(&real_dev, compiled);
      }
   }
   CHECK(real_errors == 0);
   CHECK(d3d12_cmd_list_state(list) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_cmd_list_compute_bound(list) == NULL);
   CHECK((d3d12_cmd_list_root_state(list)->dirty &
          (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES)) ==
         (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));

   /* 关闭：全局屏障与结束命令缓冲都经真的后端表。 */
   real_cl.pfnCloseCommandList(hList);
   CHECK(d3d12_cmd_list_state(list) == D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(real_errors == 0);

   real_core.pfnDestroyCommandList(hDev, hList);
   real_core.pfnDestroyCommandRecorder(hDev, hRecorder);
   real_core.pfnDestroyCommandPool(hDev, hPool);

   /* 显式销毁内部着色器（拆设备时 d3d12_device_destroy 在拆 PanVK 一侧之前
    * 调同一入口）：之后内部逻辑设备才能拆。 */
   d3d12_internal_shaders_destroy(&real_dev);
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

/* ---- 8. 采样器反馈转码的派发助手 ---------------------------------------------- */

/* 两段自设的 32 字节存储视图描述：本用例只核助手把两份描述原样写进临时缓冲的
 * 两个 32 字节槽，描述的内容由纹理视图缓存给出，这里自设。 */
static const uint8_t sfb_desc_src[D3D12_INTERNAL_SFB_DESC_BYTES] = {
   [0] = 0x11, [8] = 0x12, [31] = 0x13,
};
static const uint8_t sfb_desc_dst[D3D12_INTERNAL_SFB_DESC_BYTES] = {
   [0] = 0x21, [8] = 0x22, [31] = 0x23,
};

/* 捕获 cmd_update_buffer 的数据与 cmd_push_root 的推常量：假后端的记录只存
 * data 指针，不复制内容。 */
static uint8_t sfb_update_capture[2 * D3D12_INTERNAL_SFB_DESC_BYTES];
static uint32_t sfb_update_capture_bytes;
static HRESULT (*sfb_update_orig)(struct d3d12_device *, void *, void *,
                                  uint64_t, uint64_t, const void *);
static uint32_t sfb_push_capture[20];
static uint32_t sfb_push_capture_count;
static HRESULT (*sfb_push_orig)(struct d3d12_device *, void *, uint32_t,
                                const uint32_t *, uint32_t);

static HRESULT
sfb_capture_update_buffer(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                          uint64_t offset, uint64_t size, const void *data)
{
   sfb_update_capture_bytes = (uint32_t)size;
   if (data != NULL && size <= sizeof(sfb_update_capture))
      memcpy(sfb_update_capture, data, (size_t)size);
   return sfb_update_orig(dev, cmdbuf, buffer, offset, size, data);
}

static HRESULT
sfb_capture_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                      const uint32_t *push, uint32_t dwords)
{
   sfb_push_capture_count = dwords < 20u ? dwords : 20u;
   if (push != NULL && sfb_push_capture_count != 0u)
      memcpy(sfb_push_capture, push, sfb_push_capture_count * sizeof(uint32_t));
   return sfb_push_orig(dev, cmdbuf, stages, push, dwords);
}

/* 一组派发的尺寸与期望值：解码宽高与层数按配对尺寸除以 mip 区域向上取整得到的
 * 填充尺寸，组数是宽高各除以 8 向上取整、层数作为 z。 */
struct sfb_case {
   enum d3d12_internal_shader_kind which;
   const uint32_t *spirv;
   size_t spirv_size;
   bool src_image;
   bool dst_image;
   uint32_t width;
   uint32_t height;
   uint32_t layers;
   uint32_t groups_x;
   uint32_t groups_y;
   uint32_t groups_z;
};

static const struct sfb_case sfb_cases[] = {
   /* 256x256、区域 8x8：解码 32x32、2 层 → 4x4 组，z 为 2。 */
   { D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP,
     d3d12_internal_spirv_sfb_encode_min_mip,
     D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_SIZE, true, true, 32u, 32u, 2u,
     4u, 4u, 2u },
   /* 100x100、区域 8x8：解码 13x13 → 2x2 组。 */
   { D3D12_INTERNAL_SHADER_SFB_DECODE_MIN_MIP,
     d3d12_internal_spirv_sfb_decode_min_mip,
     D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_SIZE, true, true, 13u, 13u, 1u,
     2u, 2u, 1u },
   /* 64x16、区域 8x4：解码 8x4 → 1x1 组；源是缓冲。 */
   { D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP_BUFFER,
     d3d12_internal_spirv_sfb_encode_min_mip_buffer,
     D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE, false, true, 8u, 4u,
     1u, 1u, 1u, 1u },
   /* 256x256、区域 4x4：解码 64x64 → 8x8 组；目的是缓冲。 */
   { D3D12_INTERNAL_SHADER_SFB_DECODE_MIN_MIP_BUFFER,
     d3d12_internal_spirv_sfb_decode_min_mip_buffer,
     D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE, true, false, 64u, 64u,
     1u, 8u, 8u, 1u },
   /* MipRegionUsed 编一级：32x32 → 4x4 组。 */
   { D3D12_INTERNAL_SHADER_SFB_ENCODE_MIP_USED,
     d3d12_internal_spirv_sfb_encode_mip_used,
     D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIP_USED_SIZE, true, true, 32u, 32u, 1u,
     4u, 4u, 1u },
   /* MipRegionUsed 解一级：13x13、4 层 → 2x2 组，z 为 4。 */
   { D3D12_INTERNAL_SHADER_SFB_DECODE_MIP_USED,
     d3d12_internal_spirv_sfb_decode_mip_used,
     D3D12_INTERNAL_SPIRV_SFB_DECODE_MIP_USED_SIZE, true, true, 13u, 13u, 4u,
     2u, 2u, 4u },
};

/* 缓冲一端的地址（本用例自设的取值）。 */
#define D3D12_SFB_TEST_BUFFER_ADDRESS 0x1020c0000ull

/* 六份转码在假后端上各派发一次：组数、推常量（双字数与缓冲一端的地址）、两份
 * 描述进临时缓冲（cmd_update_buffer 的 64 字节，源在槽 0、目的在槽 1）、传输
 * 写→计算读的屏障、第 0 套外部描述符集（两个描述、32 字节对齐的 GPU 与 CPU
 * 地址）、绑集合与推常量、派发、拆集合的次序都到达后端；整串成功之后清重绑记
 * 账并作废根参数状态。之后参数不合法一组各返回 E_INVALIDARG，不写命令。 */
static void
case_sfb_dispatch(void)
{
   static struct d3d12_device sfb_dev_mem;
   struct d3d12_device *sfb_dev = &sfb_dev_mem;
   struct d3d12_internal_sfb_target src;
   struct d3d12_internal_sfb_target dst;
   struct d3d12_internal_sfb_encode_push encode;
   struct d3d12_internal_sfb_decode_push decode;
   const struct d3d12_cmd_list *list = (const struct d3d12_cmd_list *)list_mem;
   void *cmdbuf;
   void *last_set = NULL;
   unsigned c;
   HRESULT hr;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);

   capture_backend = *d3d12_fake_backend_table();
   sfb_push_orig = capture_backend.cmd->cmd_push_root;
   capture_cmd = *capture_backend.cmd;
   capture_cmd.cmd_push_root = sfb_capture_push_root;
   sfb_update_orig = capture_backend.cmd->cmd_update_buffer;
   capture_cmd.cmd_update_buffer = sfb_capture_update_buffer;
   capture_backend.cmd = &capture_cmd;

   memset(sfb_dev, 0, sizeof(*sfb_dev));
   sfb_dev->backend = &capture_backend;

   begin_recording();
   cmdbuf = dispatch_target(list_handle(), (struct d3d12_cmd_list *)list_mem,
                            &dev_mem, "pfnTestSfb");

   for (c = 0; c < sizeof(sfb_cases) / sizeof(sfb_cases[0]); c++) {
      const struct sfb_case *tc = &sfb_cases[c];
      bool encodes = tc->which <= D3D12_INTERNAL_SHADER_SFB_ENCODE_MIP_USED;
      const void *push;
      uint32_t push_bytes;
      uint32_t buffer_word;

      /* 编码一趟的源矩形与目的起点取 0；解码一趟的配对宽高与 mip 数取自设值
       * （着色器的取四邻算式本用例不执行为，只核推常量照原样到达后端）。 */
      memset(&encode, 0, sizeof(encode));
      encode.width = (int32_t)tc->width;
      encode.height = (int32_t)tc->height;
      encode.dst_mip = (int32_t)c;
      memset(&decode, 0, sizeof(decode));
      decode.width = (int32_t)tc->width;
      decode.height = (int32_t)tc->height;
      decode.paired_width = 64;
      decode.paired_height = 64;
      decode.inv_paired_width = 1.0f / 64.0f;
      decode.inv_paired_height = 1.0f / 64.0f;
      decode.feedback_width = 5;
      decode.feedback_height = 5;
      decode.mip_levels = 3;
      decode.mip_level = (int32_t)(c % 3u);
      if (encodes) {
         push = &encode;
         push_bytes = (uint32_t)sizeof(encode);
         buffer_word = offsetof(struct d3d12_internal_sfb_encode_push,
                                src_buffer) / 4u;
      } else {
         push = &decode;
         push_bytes = (uint32_t)sizeof(decode);
         buffer_word = offsetof(struct d3d12_internal_sfb_decode_push,
                                dst_buffer) / 4u;
      }

      src.image_desc = tc->src_image ? sfb_desc_src : NULL;
      src.buffer_address = tc->src_image ? 0u : D3D12_SFB_TEST_BUFFER_ADDRESS;
      dst.image_desc = tc->dst_image ? sfb_desc_dst : NULL;
      dst.buffer_address = tc->dst_image ? 0u : D3D12_SFB_TEST_BUFFER_ADDRESS;

      mark_now();
      hr = d3d12_internal_shader_dispatch_sfb(
         list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev, cmdbuf,
         "pfnTestSfb", tc->which, push, push_bytes, tc->width, tc->height,
         tc->layers, &src, &dst);
      CHECK(hr == S_OK);
      CHECK(shader_count_since("shader:compile") == 1);
      {
         const struct d3d12_fake_backend_shader_call *compile =
            shader_last_since("shader:compile");

         CHECK(compile != NULL && compile->spirv_size == tc->spirv_size &&
               memcmp(compile->spirv, tc->spirv, tc->spirv_size) == 0 &&
               strcmp(compile->entry_point,
                      D3D12_INTERNAL_SPIRV_ENTRY_POINT) == 0 &&
               compile->push_constant_size == push_bytes);
      }
      CHECK(cmd_count_since("cmd:update_buffer") == 1);
      {
         const struct d3d12_fake_backend_cmd_call *update =
            cmd_last_since("cmd:update_buffer");

         CHECK(update != NULL && update->cmdbuf == cmdbuf &&
               update->size == 2u * D3D12_INTERNAL_SFB_DESC_BYTES);
         CHECK(sfb_update_capture_bytes == 2u * D3D12_INTERNAL_SFB_DESC_BYTES);
         /* 槽 0 是源、槽 1 是目的；某一端是缓冲时那一槽放另一端的描述。 */
         CHECK(memcmp(sfb_update_capture,
                      tc->src_image ? sfb_desc_src : sfb_desc_dst,
                      D3D12_INTERNAL_SFB_DESC_BYTES) == 0);
         CHECK(memcmp(sfb_update_capture + D3D12_INTERNAL_SFB_DESC_BYTES,
                      tc->dst_image ? sfb_desc_dst : sfb_desc_src,
                      D3D12_INTERNAL_SFB_DESC_BYTES) == 0);
      }
      CHECK(cmd_count_since("cmd:barrier") == 1);
      {
         const struct d3d12_fake_backend_cmd_call *barrier =
            cmd_last_since("cmd:barrier");

         CHECK(barrier != NULL &&
               barrier->src_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
               barrier->src_access == D3D12_CMD_ACCESS_TRANSFER_WRITE &&
               barrier->dst_stages == D3D12_CMD_STAGE_COMPUTE_SHADER &&
               barrier->dst_access == D3D12_CMD_ACCESS_SHADER_READ);
      }
      CHECK(bind_count_since("bind:heap_set_create") == 1);
      {
         const struct d3d12_fake_backend_bind_call *create =
            bind_last_since("bind:heap_set_create");

         CHECK(create != NULL && create->set_index == 0u &&
               create->desc_count == 2u && create->handle != NULL);
         CHECK(create->gpu_address != 0u && create->gpu_address % 32u == 0u);
         CHECK(create->cpu_address != NULL &&
               ((uintptr_t)create->cpu_address % 32u) == 0u);
         last_set = create->handle;
      }
      CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
      {
         const struct d3d12_fake_backend_bind_call *sets =
            bind_last_since("bind:cmd_bind_heap_sets");

         CHECK(sets != NULL && sets->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
               sets->sets[0] == last_set && sets->sets[1] == NULL &&
               sets->sets[2] == NULL && sets->sets[3] == NULL);
      }
      CHECK(bind_count_since("bind:cmd_push_root") == 1);
      {
         const struct d3d12_fake_backend_bind_call *push_rec =
            bind_last_since("bind:cmd_push_root");

         CHECK(push_rec != NULL &&
               push_rec->stages == D3D12_INTERNAL_STAGE_COMPUTE &&
               push_rec->dwords == push_bytes / 4u);
         CHECK(sfb_push_capture_count == push_bytes / 4u);
      }
      if (encodes) {
         CHECK(sfb_push_capture[4] == tc->width &&
               sfb_push_capture[5] == tc->height);
      } else {
         CHECK(sfb_push_capture[4] == tc->width &&
               sfb_push_capture[5] == tc->height &&
               sfb_push_capture[6] == 64u && sfb_push_capture[7] == 64u &&
               sfb_push_capture[12] == 5u && sfb_push_capture[13] == 5u &&
               sfb_push_capture[14] == 3u &&
               sfb_push_capture[15] == (uint32_t)decode.mip_level);
      }
      /* 缓冲一端的地址由助手写进推常量的对应字段（没有缓冲一端时是 0）。 */
      CHECK(sfb_push_capture[buffer_word] ==
            (uint32_t)(tc->src_image && tc->dst_image
                          ? 0ull
                          : D3D12_SFB_TEST_BUFFER_ADDRESS) &&
            sfb_push_capture[buffer_word + 1] ==
            (uint32_t)((tc->src_image && tc->dst_image
                           ? 0ull
                           : D3D12_SFB_TEST_BUFFER_ADDRESS) >> 32));
      CHECK(cmd_count_since("cmd:bind_compute_shader") == 1);
      CHECK(cmd_count_since("cmd:dispatch") == 1);
      {
         const struct d3d12_fake_backend_cmd_call *rec =
            cmd_last_since("cmd:dispatch");

         CHECK(rec != NULL && rec->group[0] == tc->groups_x &&
               rec->group[1] == tc->groups_y &&
               rec->group[2] == tc->groups_z);
      }
      CHECK(bind_count_since("bind:heap_set_destroy") == 1);
      {
         const struct d3d12_fake_backend_bind_call *destroy =
            bind_last_since("bind:heap_set_destroy");

         CHECK(destroy != NULL && destroy->handle != NULL);
      }
      CHECK(d3d12_cmd_list_compute_bound(list) == NULL);
      CHECK((d3d12_cmd_list_root_state(list)->dirty &
             (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES)) ==
            (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
      CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      CHECK(list_error_count() == 0);
   }

   /* 同一份着色器再派发一次：不再编译，其余各步正常。 */
   src.image_desc = sfb_desc_src;
   src.buffer_address = 0u;
   dst.image_desc = sfb_desc_dst;
   dst.buffer_address = 0u;
   mark_now();
   hr = d3d12_internal_shader_dispatch_sfb(
      list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev, cmdbuf,
      "pfnTestSfb", D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP, &encode,
      (uint32_t)sizeof(encode), sfb_cases[0].width, sfb_cases[0].height,
      sfb_cases[0].layers, &src, &dst);
   CHECK(hr == S_OK);
   CHECK(shader_count_since("shader:compile") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 1);

   /* 参数不合法：六项以外的下标、推常量字节数不符、某一端既非图像也非缓冲、
    * 两端都是缓冲、宽为 0、组数超过 65535 各拒一次；不写命令、不报列表错误。 */
   mark_now();
   CHECK(d3d12_internal_shader_dispatch_sfb(
            list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev, cmdbuf,
            "pfnTestSfb", D3D12_INTERNAL_SHADER_CLEAR, &encode,
            (uint32_t)sizeof(encode), 8u, 8u, 1u, &src, &dst) == E_INVALIDARG);
   CHECK(d3d12_internal_shader_dispatch_sfb(
            list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev, cmdbuf,
            "pfnTestSfb", D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP, &encode,
            (uint32_t)sizeof(encode) + 4u, 8u, 8u, 1u, &src, &dst) ==
         E_INVALIDARG);
   CHECK(d3d12_internal_shader_dispatch_sfb(
            list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev, cmdbuf,
            "pfnTestSfb", D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP, &encode,
            (uint32_t)sizeof(decode), 8u, 8u, 1u, &src, &dst) == E_INVALIDARG);
   {
      struct d3d12_internal_sfb_target empty = { NULL, 0u };

      CHECK(d3d12_internal_shader_dispatch_sfb(
               list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev,
               cmdbuf, "pfnTestSfb",
               D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP, &encode,
               (uint32_t)sizeof(encode), 8u, 8u, 1u, &src, &empty) ==
            E_INVALIDARG);
      CHECK(d3d12_internal_shader_dispatch_sfb(
               list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev,
               cmdbuf, "pfnTestSfb",
               D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP_BUFFER, &encode,
               (uint32_t)sizeof(encode), 8u, 8u, 1u, &empty, &empty) ==
            E_INVALIDARG);
      CHECK(d3d12_internal_shader_dispatch_sfb(
               list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev,
               cmdbuf, "pfnTestSfb",
               D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP, &encode,
               (uint32_t)sizeof(encode), 0u, 8u, 1u, &src, &dst) ==
            E_INVALIDARG);
      CHECK(d3d12_internal_shader_dispatch_sfb(
               list_handle(), (struct d3d12_cmd_list *)list_mem, sfb_dev,
               cmdbuf, "pfnTestSfb",
               D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP, &encode,
               (uint32_t)sizeof(encode), 8u * 65536u, 8u, 1u, &src, &dst) ==
            E_INVALIDARG);
   }
   CHECK(sink_contains("return E_INVALIDARG"));
   CHECK(shader_count_since("shader:compile") == 0);
   CHECK(cmd_count_since("cmd:bind_compute_shader") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(list_error_count() == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   end_recording();

   /* 拆这台设备的内部着色器：它自己编出的六份。 */
   /* 假后端的着色器记录只留前 8 条（编译 6 条之后放不下第 7～12 步的拆除）；
    * 清一次记录再拆，6 条拆除才落得下。 */
   d3d12_fake_backend_reset();
   mark_now();
   d3d12_internal_shaders_destroy(sfb_dev);
   CHECK(shader_count_since("shader:destroy") == sizeof(sfb_cases) / sizeof(sfb_cases[0]));
}


/* ---- 用例表 ----------------------------------------------------------------- */

/* 编译不持锁：在第一次编译某份着色器的过程中（钩子在假后端的编译里运行），
 * 同一设备上另一次取用能进入、编好并登记同一份（旧写法编译期间持独占锁，这里
 * 会死锁）。外层编完发现已有登记，交出已登记的一份并销毁自己多编的一份；之后
 * 再取不再编译。 */
static struct d3d12_device race_dev_mem;
static bool race_inner_ok;

static void
race_compile_hook(void *arg)
{
   (void)arg;
   race_inner_ok =
      d3d12_internal_shader_prepare(&race_dev_mem,
                                    D3D12_INTERNAL_SHADER_VIDEO_COPY_ROWS);
}

static void
case_compile_outside_lock(void)
{
   struct d3d12_device *dev3 = &race_dev_mem;

   d3d12_fake_backend_reset();
   memset(dev3, 0, sizeof(*dev3));
   dev3->backend = dev_mem.backend;
   race_inner_ok = false;

   mark_now();
   d3d12_fake_backend_set_shader_compile_hook(race_compile_hook, NULL);
   CHECK(d3d12_internal_shader_prepare(dev3,
                                       D3D12_INTERNAL_SHADER_VIDEO_COPY_ROWS));
   CHECK(race_inner_ok);
   CHECK(shader_count_since("shader:compile") == 2);
   CHECK(shader_count_since("shader:destroy") == 1);
   CHECK(dev3->live[D3D12_DEVICE_LIVE_SHADER] == 1);

   /* 已登记：只取共享锁查到，不再编译。 */
   mark_now();
   CHECK(d3d12_internal_shader_prepare(dev3,
                                       D3D12_INTERNAL_SHADER_VIDEO_COPY_ROWS));
   CHECK(shader_count_since("shader:compile") == 0);

   mark_now();
   d3d12_internal_shaders_destroy(dev3);
   CHECK(shader_count_since("shader:destroy") == 1);
   CHECK(dev3->live[D3D12_DEVICE_LIVE_SHADER] == 0);
}

int
main(void)
{
   D3D12DDI_HROOTSIGNATURE h_const;

   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);

   case_push_layout();
   case_groups();

   create_device();
   setup_table();

   /* 根签名（根常量加根 UAV）与管线状态（语料 cs_root_constants）：假后端
    * 编出哨兵着色器，供派发助手前后对照绑定的是谁。 */
   {
      D3D12DDI_ROOT_PARAMETER_0013 params[2];

      const_uav_params(params);
      h_const = create_root_signature(make_device(), rsig_const_mem, params, 2);
   }
   create_pipeline(make_device(),
                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS],
                   shader_const_mem, h_const, pso_const_mem);
   CHECK(d3d12_pipeline_get_shader(
            (const struct d3d12_pipeline *)pso_const_mem) != NULL);

   case_compile_failure();
   case_dispatch_helper();
   case_query_dispatch();
   case_predicate_dispatch();
   case_query_gather_fields();
   case_second_device_cache();
   case_compile_outside_lock();
   case_bad_args();
   case_cmdbuf_dispatch();
   case_vp_dispatch();
   case_hist_reference();
   case_hist_dispatch();
   case_sfb_dispatch();

   destroy_pipeline(make_device(), shader_const_mem, pso_const_mem);
   {
      D3D12DDI_HROOTSIGNATURE h;

      memset(&h, 0, sizeof(h));
      h.pDrvPrivate = rsig_const_mem;
      d3d12_root_signature_destroy(make_device(), h);
   }
   /* 假后端把编译成功的着色器记进着色器计数：应用的管线状态已拆，剩下的五笔
    * 是本模块编出的五份内部着色器（clear、indirect_count、query_gather、
    * query_binary 与 indirect_rays_count）；谓词解析、10 位转换、视频处理三份
    * 与解码直方图都编在自建的设备对象上，不在这五笔里。 */
   CHECK(dev_mem.live[D3D12_DEVICE_LIVE_SHADER] == 5);
   /* 拆设备：d3d12_device_destroy 里的拆除调用销毁内部着色器（拆 PanVK 一侧
    * 之前），计数归零。 */
   destroy_device();
   CHECK(dev_mem.live[D3D12_DEVICE_LIVE_SHADER] == 0);

   case_real_backend_compile();

   if (fails != 0) {
      fprintf(stderr, "d3d12_internal_shader_test: %d check(s) failed\n",
              fails);
      return 1;
   }
   printf("d3d12_internal_shader_test: ok\n");
   return 0;
}
