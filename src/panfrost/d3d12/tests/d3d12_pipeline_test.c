/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 计算管线状态的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_pipeline.c 与 d3d12_pipeline_area.c（静态库 d3d12umd_fe）。
 * 用例：
 *   1. 对照 DDI：_0099 的三个原型（计算私有内存、建立、销毁）、
 *      D3D12DDIARG_CREATE_PIPELINE_STATE_0099 的字段次序与大小、
 *      D3D12DDI_PIPELINE_STATE_FLAGS 的取值；按区填表换六项，五个图形阶段的建
 *      着色器入口保持不动。
 *   2. 开发板实测的建管线状态参数与 cs_empty：建成行与原格式逐字段相同、后端收到的
 *      SPIR-V 与入口名、推常量 0 双字、摘要（程序版本、哈希、工作组、共享内存、
 *      二进制、根签名布局）。
 *   3. NodeMask 取 0、1、2：前两个建成，2 拒绝。
 *   4. Flags 取 0、0x4、0x8、0x10：图形两位各建一次、只写一行；0x10 拒绝。
 *      着色器的 Flags 取 0x3：建着色器与建管线状态各写一行，旗标忽略、仍建成。
 *   5. 库引用为空与非空：非空时用建成的空库（没有该下标），写一行原因后照普通
 *      建管线编译一次并建成。
 *   6. 着色器句柄与分路：两个句柄都没有、两个都有、只有顶点句柄（图形路径）时
 *      各回 E_INVALIDARG 并写原因；计算句柄之外带网格与放大着色器时回 E_NOTIMPL；
 *      只有网格或放大着色器（网格管线）时回 E_NOTIMPL。
 *   7. 根签名句柄为空、设备句柄为空、管线状态句柄为空：分别回 E_INVALIDARG、
 *      E_FAIL、E_INVALIDARG，日志写对象、字段与取值。
 *   8. 映射失败（带资源的着色器，空根签名不覆盖 u0，翻译时映射函数写原因拒绝）：
 *      回 E_INVALIDARG，不调翻译与编译。
 *   9. 编译失败（假后端注入）：内存不足回 E_OUTOFMEMORY，其余回 E_FAIL。
 *      cs_entry_cs（DXIL 入口函数名 cs）编译失败时原因行写 entry point "cs"
 *      (DXIL), SPIR-V entry "main"；编译入口收到的入口名在失败与建成时都是
 *      SPIR-V 一侧的 main。
 *  10. 销毁次序：先拆着色器对象、后拆管线状态；存活着色器与管线状态计数归零；
 *      销毁设备之后的未释放行五项都是 0。
 *  11. 并入第 2 条：管线状态不引用着色器对象的内存，拆掉着色器对象并改写它的
 *      私有内存之后，摘要不变，拆管线状态时后端收到的仍是编译时交出的句柄。
 *  12. 资源个数：cs_table_structured 配一张结构化 SRV 与原始 UAV 的表，建成行的
 *      resources 一项为 srv=1 uav=1 cbv=0 sampler=0（翻译时由四个回调累计）。带
 *      资源的程序配空根签名时翻译拒绝，日志写 translate failed 与类别、空间、
 *      寄存器，回 E_INVALIDARG。
 *  13. 上限：语料 cs_limits（1024×1×1、32768 字节共享内存）建成，工作组在边界
 *      上不被拒绝。共享内存在假后端回答 1024 字节。超限的逐值判定见
 *      d3d12_dxil_program_test 的上限用例。
 *  14. 映射拒绝的另外两项：cs_table_structured 配空根签名，第一项结构化 SRV 没有
 *      覆盖；cs_root_cbv 配只覆盖 u0 的根签名，UAV 通过之后 CBV 没有覆盖。两者
 *      都回 E_INVALIDARG，原因写出类别、种类、空间与寄存器。
 *  15. 管线状态层的上限拒绝：假后端把编译交回的工作组换成 (1025,1,1)、(1,1,65)、
 *      (32,32,2)，共享内存换成 32772，四次都回 E_INVALIDARG，原因写出越限项、
 *      取值与上限；恢复编译结果之后同一个对象建成。cs_entry_cs 的拒绝行同样
 *      分写 DXIL 一侧的 cs 与 SPIR-V 一侧的 main。
 *  16. DXBC 令牌流的计算管线状态（tests/dxbc 语料的 DDI 形式）：七份计算语料
 *      各建一个着色器对象与一个计算管线状态，建成行的资源计数与工作组与同形
 *      DXIL 语料的相同（翻译收 DXBC）。
 *
 * 输入说明：第 2、3 条的参数取开发板实测值（开发板实测：hComputeShader 非空、其余五个着色器与混合、
 * 光栅化、深度模板、元素布局、网格与放大着色器的句柄都为 NULL、SampleMask=
 * 0xffffffff、IBStripCutValue=0、PrimitiveTopologyType=0、NumRenderTargets=0、
 * RTVFormats 全 0、DSVFormat=0、SampleDesc=1/0、NodeMask=0x1、
 * LibraryReference.hLibrary=NULL、PipelineIndex=0、ViewInstanceCount=0、
 * Flags=0x0）。代码取语料里自编的 cs_empty（工作组 1×1×1、没有资源），根签名
 * 取开发板实测的空签名（1.2 版、0 个参数、0 个静态采样器、
 * Flags=0、NodeMask=1）。
 *
 * 设备经假后端建出（PC 上没有本驱动的适配器），编译入口交回固定取值：二进制
 * 4096 字节、工作组 8×8×1、共享内存 1024 字节、着色器对象是一个哨兵指针。第 15
 * 条经 d3d12_fake_backend_set_shader_compile_result 换掉工作组与共享内存。翻译
 * 走真的翻译库，因此建成行的 translate 一项是真实耗时。日志走输出钩子
 * （d3d12_log_set_sink），不写日志文件。
 * 文档：D12-DXIL-CPSO
 */

#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_dxbc_corpus.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_library.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

#define N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))

/* 开发板实测的着色器哈希（见文件头的输入说明）。 */
static const unsigned char board_hash[16] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

/* 编译失败与编译后上限拒绝的原因行里的两个入口名：前一个是 DXIL 一侧的名字，
 * 后一个是交给编译入口的 SPIR-V 入口名（翻译库恒写 main）。cs_empty 两侧都是
 * main；cs_entry_cs 的 DXIL 入口函数名是 cs，两侧不同。 */
#define ENTRY_LINE_MAIN "entry point \"main\" (DXIL), SPIR-V entry \"main\""
#define ENTRY_LINE_CS "entry point \"cs\" (DXIL), SPIR-V entry \"main\""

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
}

/* 清空日志缓冲与"只写一次"的计数：每次拒绝从第一次写起。输出钩子保留。 */
static void
reset_log(void)
{
   d3d12_log_reset_for_test();
   sink_reset();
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
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* ---- 设备、根签名与私有内存 ------------------------------------------------ */

/* 模拟的运行时与就地构造的设备对象：两张回调表都由模拟的运行时给出，后端表换成
 * 假后端。私有内存按最大对齐给出，建设备时就地构造设备对象。 */
static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;

/* 根签名与管线状态的私有内存：运行时按 calc 的返回值分配，用例自己给一块。 */
static union {
   unsigned char bytes[4096];
   void *p;
   long long ll;
   double d;
} rs_mem;
/* 用例自带的根签名（带参数的）另用一块：空根签名 h_rs 在 setup 里建在同一块上。 */
static union {
   unsigned char bytes[4096];
   void *p;
   long long ll;
   double d;
} rs_mem2;
static _Alignas(8) unsigned char pso_mem[256];

/* 着色器对象的私有内存：cs_empty 是 888 字节，对象头加取整后的代码不超过 1 KiB。 */
static _Alignas(8) unsigned char shader_mem[4096];
static _Alignas(8) unsigned char shader_mem2[4096];

/* 开发板实测的着色器签名两份都是 0 项。 */
static D3D12DDIARG_STAGE_IO_SIGNATURES board_sig;

static D3D12DDI_HDEVICE
device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev_mem;
   return h;
}

static unsigned
live_shaders(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts.shaders;
}

static unsigned
live_pipeline_states(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts.pipeline_states;
}

/* 假后端建出设备：五步各交一个哨兵指针，着色器四项与内存一节都记调用。 */
static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;

   memset(&dev_mem, 0, sizeof(dev_mem));
   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = (void *)0x11223344;
   args.Interface = 0xC0050; /* 开发板实测 */
   args.Version = 0x6E0000;  /* 开发板实测 */
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK);
}

/* 开发板实测的空根签名：1.2 版、0 个参数、0 个静态采样器、Flags=0、
 * NodeMask=1。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature(void)
{
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   SIZE_T size;

   memset(&desc, 0, sizeof(desc));
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(device_handle(), &args);
   CHECK(size > 0 && size <= sizeof(rs_mem.bytes));
   memset(rs_mem.bytes, 0, sizeof(rs_mem.bytes));
   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = rs_mem.bytes;
   reset_log();
   CHECK(d3d12_root_signature_create(device_handle(), &args, hRootSignature) ==
         S_OK);
   CHECK(!sink_contains("rejected"));
   return hRootSignature;
}

static void
destroy_root_signature(D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   d3d12_root_signature_destroy(device_handle(), hRootSignature);
}

/* 一个描述符范围，表内起点取 APPEND（紧随前一个范围）。 */
static void
range_init(D3D12DDI_DESCRIPTOR_RANGE_0013 *range,
           D3D12DDI_DESCRIPTOR_RANGE_TYPE type, UINT reg, UINT space,
           UINT count)
{
   memset(range, 0, sizeof(*range));
   range->RangeType = type;
   range->NumDescriptors = count;
   range->BaseShaderRegister = reg;
   range->RegisterSpace = space;
   range->Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range->OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
}

/* 一张描述符表参数，范围由调用方给。 */
static void
table_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
            D3D12DDI_DESCRIPTOR_RANGE_0013 *ranges, UINT count)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->DescriptorTable.NumDescriptorRanges = count;
   param->DescriptorTable.pDescriptorRanges = ranges;
}

/* 一个根描述符参数（CBV、SRV 或 UAV）。 */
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

/* 建一个带参数的 1.2 版根签名：参数由调用方给，私有内存在 rs_mem2。 */
static D3D12DDI_HROOTSIGNATURE
create_root_signature_params(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   SIZE_T size;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = count;
   desc.pRootParameters = params;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(device_handle(), &args);
   CHECK(size > 0 && size <= sizeof(rs_mem2.bytes));
   memset(rs_mem2.bytes, 0, sizeof(rs_mem2.bytes));
   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = rs_mem2.bytes;
   CHECK(d3d12_root_signature_create(device_handle(), &args, hRootSignature) ==
         S_OK);
   return hRootSignature;
}

/* 每个用例的开头：重置日志、清私有内存、建出设备与开发板实测的空根签名。 */
static D3D12DDI_HROOTSIGNATURE h_rs;

static void
setup(void)
{
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_reset();
   memset(shader_mem, 0xcd, sizeof(shader_mem));
   memset(shader_mem2, 0xcd, sizeof(shader_mem2));
   memset(pso_mem, 0xcd, sizeof(pso_mem));
   memset(rs_mem2.bytes, 0, sizeof(rs_mem2.bytes));
   memset(&board_sig, 0, sizeof(board_sig));
   create_device();
   h_rs = create_root_signature();
   sink_reset();
}

/* 每个用例的结尾：管线状态与着色器都由用例自己拆完，设备末行五项都是 0。 */
static void
teardown(void)
{
   char want[256];

   CHECK(live_pipeline_states() == 0);
   CHECK(live_shaders() == 0);
   destroy_root_signature(h_rs);
   sink_reset();
   d3d12_device_destroy(device_handle());
   CHECK(d3d12_device_live_count() == 0);
   snprintf(want, sizeof(want),
            "unreleased after teardown: allocations=0, contexts=0, sync "
            "objects=0, shaders=0, pipeline states=0");
   CHECK(sink_contains(want));
}

/* 建着色器对象的参数：语料的代码、开发板实测的签名与哈希。着色器的 Flags 由
 * 调用方给。 */
static D3D12DDIARG_CREATE_SHADER_0026
shader_args(const struct d3d12_dxil_corpus_entry *entry,
            D3D12DDI_HROOTSIGNATURE hRootSignature,
            D3D12DDI_CREATE_SHADER_FLAGS flags)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;

   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &board_sig;
   args.Flags = flags;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   return args;
}

/* 用一份语料建出开发板实测那一类的着色器对象。成功返回 1（核心层回调没有收到
 * 错误），失败返回 0。 */
static int
create_shader_flags(const struct d3d12_dxil_corpus_entry *entry,
                    unsigned char *mem, D3D12DDI_HROOTSIGNATURE hRootSignature,
                    D3D12DDI_CREATE_SHADER_FLAGS flags, D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_SHADER_0026 args =
      shader_args(entry, hRootSignature, flags);
   D3D12DDI_HSHADER hShader;
   SIZE_T size;
   int errors_before = d3d12_fake_rt_error_count(&rt);

   size = d3d12_shader_calc_private_size(device_handle(), &args);
   if (size == 0 || size > 4096)
      return 0;
   memset(mem, 0, 4096);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = mem;
   d3d12_shader_create_compute(device_handle(), &args, hShader);
   if (out != NULL)
      *out = hShader;
   return d3d12_fake_rt_error_count(&rt) == errors_before;
}

static int
create_shader(const struct d3d12_dxil_corpus_entry *entry, unsigned char *mem,
              D3D12DDI_HROOTSIGNATURE hRootSignature, D3D12DDI_HSHADER *out)
{
   return create_shader_flags(entry, mem, hRootSignature,
                              D3D12DDI_CREATE_SHADER_FLAG_NONE, out);
}

/* 开发板实测的建管线状态参数，按原样填（见文件头的输入说明）。计算着色器与根
 * 签名的句柄由调用方给出。 */
static D3D12DDIARG_CREATE_PIPELINE_STATE_0099
board_args(D3D12DDI_HSHADER hShader, D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;

   memset(&args, 0, sizeof(args));
   args.hComputeShader = hShader;
   args.hVertexShader.pDrvPrivate = NULL;
   args.hPixelShader.pDrvPrivate = NULL;
   args.hDomainShader.pDrvPrivate = NULL;
   args.hHullShader.pDrvPrivate = NULL;
   args.hGeometryShader.pDrvPrivate = NULL;
   args.hRootSignature = hRootSignature;
   args.hBlendState.pDrvPrivate = NULL;
   args.SampleMask = 0xffffffff; /* 开发板实测 */
   args.hRasterizerState.pDrvPrivate = NULL;
   args.hDepthStencilState.pDrvPrivate = NULL;
   args.hElementLayout.pDrvPrivate = NULL;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1; /* 开发板实测 */
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1; /* 开发板实测 */
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.hMeshShader.pDrvPrivate = NULL;
   args.hAmplificationShader.pDrvPrivate = NULL;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   return args;
}

static D3D12DDI_HPIPELINESTATE
pipeline_handle(void)
{
   D3D12DDI_HPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pso_mem;
   return h;
}

static D3D12DDI_HRTPIPELINESTATE
rt_pipeline_handle(void)
{
   D3D12DDI_HRTPIPELINESTATE h;

   memset(&h, 0, sizeof(h));
   h.handle = (void *)0x1234;
   return h;
}

/* ---- 1. 对照 DDI ----------------------------------------------------------- */

/* 按 WDK 头写一份镜像结构：字段次序与 D3D12DDIARG_CREATE_PIPELINE_STATE_0099
 * 相同，用来核对驱动按名字取用的偏移与整体大小。 */
struct create_pipeline_mirror {
   D3D12DDI_HSHADER hComputeShader;
   D3D12DDI_HSHADER hVertexShader;
   D3D12DDI_HSHADER hPixelShader;
   D3D12DDI_HSHADER hDomainShader;
   D3D12DDI_HSHADER hHullShader;
   D3D12DDI_HSHADER hGeometryShader;
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   D3D12DDI_HBLENDSTATE hBlendState;
   UINT SampleMask;
   D3D12DDI_HRASTERIZERSTATE hRasterizerState;
   D3D12DDI_HDEPTHSTENCILSTATE hDepthStencilState;
   D3D12DDI_HELEMENTLAYOUT hElementLayout;
   D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE IBStripCutValue;
   D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE PrimitiveTopologyType;
   UINT NumRenderTargets;
   DXGI_FORMAT RTVFormats[8];
   DXGI_FORMAT DSVFormat;
   DXGI_SAMPLE_DESC SampleDesc;
   UINT NodeMask;
   D3D12DDI_LIBRARY_REFERENCE_0010 LibraryReference;
   D3D12DDI_VIEW_INSTANCING_DESC ViewInstancingDesc;
   D3D12DDI_HSHADER hMeshShader;
   D3D12DDI_HSHADER hAmplificationShader;
   D3D12DDI_PIPELINE_STATE_FLAGS Flags;
};

/* 三个入口的类型与 DDI 原型一致，赋值在编译期核对。 */
static PFND3D12DDI_CALC_PRIVATE_PIPELINE_STATE_SIZE_0099 calc_entry =
   d3d12_pipeline_calc_private_size;
static PFND3D12DDI_CREATE_PIPELINE_STATE_0099 create_entry =
   d3d12_pipeline_create;
static PFND3D12DDI_DESTROY_PIPELINE_STATE destroy_entry =
   d3d12_pipeline_destroy;

static void
case_ddi_contract(void)
{
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   struct d3d12_ddi_tables tables;

   CHECK(calc_entry != NULL && create_entry != NULL && destroy_entry != NULL);

   /* 结构：整体大小与每个字段的偏移。 */
   CHECK(sizeof(struct create_pipeline_mirror) ==
         sizeof(D3D12DDIARG_CREATE_PIPELINE_STATE_0099));
#define SAME_OFFSET(field)                                                   \
   CHECK(offsetof(struct create_pipeline_mirror, field) ==                     \
         offsetof(D3D12DDIARG_CREATE_PIPELINE_STATE_0099, field))
   SAME_OFFSET(hComputeShader);
   SAME_OFFSET(hVertexShader);
   SAME_OFFSET(hPixelShader);
   SAME_OFFSET(hDomainShader);
   SAME_OFFSET(hHullShader);
   SAME_OFFSET(hGeometryShader);
   SAME_OFFSET(hRootSignature);
   SAME_OFFSET(hBlendState);
   SAME_OFFSET(SampleMask);
   SAME_OFFSET(hRasterizerState);
   SAME_OFFSET(hDepthStencilState);
   SAME_OFFSET(hElementLayout);
   SAME_OFFSET(IBStripCutValue);
   SAME_OFFSET(PrimitiveTopologyType);
   SAME_OFFSET(NumRenderTargets);
   SAME_OFFSET(RTVFormats);
   SAME_OFFSET(DSVFormat);
   SAME_OFFSET(SampleDesc);
   SAME_OFFSET(NodeMask);
   SAME_OFFSET(LibraryReference);
   SAME_OFFSET(ViewInstancingDesc);
   SAME_OFFSET(hMeshShader);
   SAME_OFFSET(hAmplificationShader);
   SAME_OFFSET(Flags);
#undef SAME_OFFSET
   CHECK(offsetof(D3D12DDIARG_CREATE_PIPELINE_STATE_0099, hComputeShader) == 0);
   CHECK(offsetof(D3D12DDIARG_CREATE_PIPELINE_STATE_0099, Flags) >
         offsetof(D3D12DDIARG_CREATE_PIPELINE_STATE_0099, NodeMask));

   /* 取值：管线状态的 Flags 三位。 */
   CHECK(D3D12DDI_PIPELINE_STATE_FLAG_NONE == 0x0);
   CHECK(D3D12DDI_PIPELINE_STATE_FLAG_DYNAMIC_DEPTH_BIAS == 0x4);
   CHECK(D3D12DDI_PIPELINE_STATE_FLAG_DYNAMIC_INDEX_BUFFER_STRIP_CUT == 0x8);

   /* 按区填表：着色器五项换成实现，几何、外壳、域三种入口不动。 */
   memset(&core, 0, sizeof(core));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core;
   d3d12_ddi_area_pipelines(&tables);
   CHECK(core.pfnCalcPrivateShaderSize == d3d12_shader_calc_private_size);
   CHECK(core.pfnCreateVertexShader == d3d12_shader_create_vertex);
   CHECK(core.pfnCreatePixelShader == d3d12_shader_create_pixel);
   CHECK(core.pfnCreateComputeShader == d3d12_shader_create_compute);
   CHECK(core.pfnDestroyShader == d3d12_shader_destroy);
   CHECK(core.pfnCalcPrivatePipelineStateSize ==
         d3d12_pipeline_calc_private_size);
   CHECK(core.pfnCreatePipelineState == d3d12_pipeline_create);
   CHECK(core.pfnDestroyPipelineState == d3d12_pipeline_destroy);
   CHECK(core.pfnCreateGeometryShader == d3d12_shader_create_geometry);
   CHECK(core.pfnCreateHullShader != NULL);
   CHECK(core.pfnCreateDomainShader != NULL);

   /* 没有表时什么也不做。 */
   tables.device_core = NULL;
   d3d12_ddi_area_pipelines(&tables);
}

/* ---- 2. 开发板实测的建管线状态参数与 cs_empty ----------------------------- */

static void
case_board_pipeline(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;
   struct d3d12_pipeline_info info;
   struct d3d12_pipeline_info again;
   const struct d3d12_fake_backend_shader_call *compile;
   const struct d3d12_fake_backend_shader_call *destroy;
   char want[320];

   setup();
   CHECK(cs->size == 888);
   CHECK(create_shader(cs, shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);

   /* 私有内存只取决于对象头：与参数无关，且放得下。 */
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) ==
         d3d12_pipeline_private_size());
   CHECK(d3d12_pipeline_private_size() >= 4 * sizeof(void *));
   CHECK(d3d12_pipeline_private_size() <= sizeof(pso_mem));

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_pipeline_states() == 1);
   /* 两笔：本模块的着色器对象一笔，假后端替编译成功的 PanVK 着色器记的一笔。 */
   CHECK(live_shaders() == 2);

   /* 建成行：地址、类型与模型、哈希、工作组、共享内存、二进制、推常量、资源的
    * 各类个数与两段耗时。编译取值来自假后端；cs_empty 没有资源，四项都为 0。 */
   snprintf(want, sizeof(want),
            "pfnCreatePipelineState: pipeline state %p created: CS sm 6.0, hash "
            "29a4312707fb6d52260225ae95006af0, workgroup 8x8x1, shared 1024 "
            "bytes, binary 4096 bytes, push 0 dwords, resources srv=0 uav=0 "
            "cbv=0 sampler=0, translate ",
            (void *)pso_mem);
   CHECK(sink_contains(want));
   CHECK(strstr(sink_buf, " us, compile ") != NULL);
   CHECK(!sink_contains("ddi stub"));
   CHECK(!sink_contains("ddi trace:")); /* 详细开关没开 */

   /* 后端收到的编译参数：真的 SPIR-V、码流里的入口名 main（DXIL 一侧的名字
    * 仅写入日志）、推常量 0 字节。 */
   CHECK(d3d12_fake_backend_shader_call_count() == 1);
   compile = d3d12_fake_backend_shader_call(0);
   CHECK(compile != NULL && strcmp(compile->name, "shader:compile") == 0);
   CHECK(compile->spirv != NULL && compile->spirv_size > 0 &&
         compile->spirv_size % 4 == 0);
   CHECK(compile->entry_point != NULL &&
         strcmp(compile->entry_point, "main") == 0);
   CHECK(compile->push_constant_size == 0);

   /* 摘要：程序版本、哈希、工作组、共享内存、二进制与根签名布局。 */
   CHECK(d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso_mem, &info));
   CHECK(info.program_version == 0x00050060u);
   CHECK(memcmp(info.hash.Hash, board_hash, sizeof(board_hash)) == 0);
   CHECK(info.workgroup[0] == 8 && info.workgroup[1] == 8 &&
         info.workgroup[2] == 1);
   CHECK(info.shared_size == 1024);
   CHECK(info.binary_size == 4096);
   CHECK(info.push_constant_dwords == 0);
   CHECK(info.root_signature.version == D3D12_RSIG_VERSION_1_2);
   CHECK(info.root_signature.num_parameters == 0);
   CHECK(info.root_signature.num_static_samplers == 0);
   CHECK(info.root_signature.push_constant_dwords == 0);

   /* 开发板实测的次序：管线状态建成之后立即拆着色器对象；随后改写它的整块私有
    * 内存（模拟运行时复用这块内存）。管线状态的摘要不变，说明对象里没有指向着色器
    * 对象或运行时代码的指针。 */
   d3d12_shader_destroy(device_handle(), hShader);
   /* 只剩假后端替编译结果记的那一笔。 */
   CHECK(live_shaders() == 1);
   memset(shader_mem, 0x5a, sizeof(shader_mem));
   CHECK(d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso_mem,
                                 &again));
   CHECK(memcmp(&again, &info, sizeof(info)) == 0);

   /* 拆管线状态：后端收到的是编译时交出的那个着色器对象。 */
   reset_log();
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_shader_call_count() == 2);
   destroy = d3d12_fake_backend_shader_call(1);
   CHECK(destroy != NULL && strcmp(destroy->name, "shader:destroy") == 0);
   CHECK(compile->handle != NULL);
   CHECK(destroy->handle == compile->handle);
   CHECK(!d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso_mem,
                                 &again));

   teardown();
}

/* ---- 3. NodeMask ----------------------------------------------------------- */

static void
case_node_mask(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;

   setup();
   CHECK(create_shader(cs, shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);

   /* 0 与 1 都建成（0 是 D3D12 API 的缺省值，1 是开发板实测值）。 */
   args.NodeMask = 0;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   args.NodeMask = 1;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 2：拒绝，私有内存回 0，原因写出取值。 */
   args.NodeMask = 2;
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) == 0);
   CHECK(sink_contains("pfnCalcPrivatePipelineStateSize: the arguments are "
                       "rejected (NodeMask=0x2 is not 0 or 1"));
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("pipeline state "));
   CHECK(sink_contains("rejected: NodeMask=0x2 is not 0 or 1, only node 0 and "
                       "node 1 are accepted"));
   CHECK(sink_contains("return 0x80070057"));
   CHECK(live_pipeline_states() == 0);
   /* 两次建成、两次销毁；NodeMask=2 的拒绝不调编译。 */
   CHECK(d3d12_fake_backend_shader_call_count() == 4);

   d3d12_shader_destroy(device_handle(), hShader);
   teardown();
}

/* ---- 4. Flags -------------------------------------------------------------- */

static void
case_flags(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HSHADER hShader2;
   char want[320];

   setup();
   CHECK(create_shader(cs, shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);

   /* 0：什么都不写。 */
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(!sink_contains("Flags=0x"));
   d3d12_pipeline_destroy(device_handle(), hPso);

   /* 0x4 与 0x8：图形专用的两位，各建一次，只在第一次写一行。 */
   reset_log();
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_DYNAMIC_DEPTH_BIAS;
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   d3d12_pipeline_destroy(device_handle(), hPso);
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_DYNAMIC_INDEX_BUFFER_STRIP_CUT;
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(sink_count("graphics-only bits: 0x4 dynamic depth bias, 0x8 dynamic "
                    "index buffer strip cut") == 1);
   CHECK(sink_contains("the bits are recorded and ignored on a compute "
                       "pipeline state"));
   args.Flags = (D3D12DDI_PIPELINE_STATE_FLAGS)0xc;
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(sink_count("graphics-only bits") == 1);

   /* 0x10：超出已知位的取值，拒绝。 */
   args.Flags = (D3D12DDI_PIPELINE_STATE_FLAGS)0x10;
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) == 0);
   CHECK(sink_contains("Flags=0x10 has bits outside the known 0xc"));
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("rejected: Flags=0x10 has bits outside the known 0xc "
                       "(dynamic depth bias 0x4, dynamic index buffer strip cut "
                       "0x8)"));
   CHECK(live_pipeline_states() == 0);

   /* 着色器的 Flags 非 0：建着色器与建管线状态各写一行，旗标只记录、不改行为，
    * 管线状态仍建成；第二次建管线状态不再写。 */
   reset_log();
   CHECK(create_shader_flags(cs, shader_mem2, h_rs,
                             (D3D12DDI_CREATE_SHADER_FLAGS)0x3, &hShader2));
   snprintf(want, sizeof(want),
            "pfnCreateComputeShader: shader %p created: cs_6_0, 888 bytes",
            (void *)shader_mem2);
   CHECK(sink_contains(want));
   /* 旗标一行与建成行各一行，没有重复。 */
   CHECK(sink_count("pfnCreateComputeShader: shader ") == 2);
   args = board_args(hShader2, h_rs);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(sink_count(": shader Flags=0x3 (known flags are 0x1 shader tracing "
                    "and 0x2 disable optimization), the flags are recorded and "
                    "ignored") == 1);
   d3d12_shader_destroy(device_handle(), hShader2);

   d3d12_shader_destroy(device_handle(), hShader);
   teardown();
}

/* ---- 5. 库引用 ------------------------------------------------------------- */

/* 库引用不再拒绝。运行时的 LibraryReference 指向一个建成的库（模块入口建出的空库），下标在库里没有条目：写一行原因（库句柄、下标、哪一
 * 段、键前 8 字节），照普通建管线编译一次并建成。 */
static void
case_library_reference(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   static _Alignas(16) unsigned char library_mem[1024];
   D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 library_args;
   D3D12DDI_HPIPELINELIBRARY hLibrary;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;
   SIZE_T library_size;
   unsigned compiles_before;

   setup();
   CHECK(create_shader(cs, shader_mem, h_rs, &hShader));

   /* 建一个空的管线库：库头与设备标识都不碰 PANVK，假的运行时也够。 */
   memset(&library_args, 0, sizeof(library_args));
   library_size = d3d12_pipeline_library_calc_private_size(device_handle(),
                                                           &library_args);
   CHECK(library_size > 0 && library_size <= sizeof(library_mem));
   memset(library_mem, 0, sizeof(library_mem));
   memset(&hLibrary, 0, sizeof(hLibrary));
   hLibrary.pDrvPrivate = library_mem;
   CHECK(d3d12_pipeline_library_create(device_handle(), &library_args, hLibrary) ==
         S_OK);

   args = board_args(hShader, h_rs);
   args.LibraryReference.hLibrary = hLibrary;
   args.LibraryReference.PipelineIndex = 7;

   /* 私有内存大小照普通路径回答（库引用不在 pfnCalcPrivatePipelineStateSize
    * 里拒绝）。 */
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) ==
         d3d12_pipeline_private_size());

   reset_log();
   compiles_before = d3d12_fake_backend_shader_call_count();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(d3d12_fake_backend_shader_call_count() == compiles_before + 1);
   CHECK(sink_contains("LibraryReference.hLibrary="));
   CHECK(sink_contains("PipelineIndex=7 has no entry"));
   CHECK(sink_contains("stage compute key "));
   CHECK(!sink_contains("pipeline library hit"));
   CHECK(live_pipeline_states() == 1);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_pipeline_library_destroy(device_handle(), hLibrary);

   d3d12_shader_destroy(device_handle(), hShader);
   teardown();
}

/* ---- 6. 着色器句柄 --------------------------------------------------------- */

static void
case_shader_handles(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;
   void *vertex = (void *)(UINT_PTR)0x0000028087195000ull;
   void *mesh = (void *)(UINT_PTR)0x0000028087196000ull;

   setup();
   CHECK(create_shader(cs, shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);

   /* 计算句柄为空、顶点句柄也为空：两个入口按句柄分路，没有着色器时回
    * E_INVALIDARG（图形管线状态见 D12-PSO-GPSO 的单测）。 */
   args.hComputeShader.pDrvPrivate = NULL;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("neither hComputeShader nor hVertexShader is set"));
   CHECK(live_pipeline_states() == 0);

   /* 计算句柄与顶点句柄都有：分路拒绝，回 E_INVALIDARG。 */
   args = board_args(hShader, h_rs);
   args.hVertexShader.pDrvPrivate = vertex;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("are both set, a pipeline state takes a compute shader "
                       "or a graphics set, not both"));
   CHECK(live_pipeline_states() == 0);

   /* 只有顶点句柄时走图形路径：三类状态对象与输入布局都没有，回 E_INVALIDARG，
    * 原因写出第一个不是建成对象的句柄（图形管线状态见 D12-PSO-GPSO 的单测）。
    * 顶点句柄是一块清零的内存，不是建成的对象。 */
   args = board_args(hShader, h_rs);
   memset(shader_mem2, 0, sizeof(shader_mem2));
   args.hComputeShader.pDrvPrivate = NULL;
   args.hVertexShader.pDrvPrivate = shader_mem2;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("hVertexShader="));
   CHECK(sink_contains("is not a created shader object"));
   CHECK(live_pipeline_states() == 0);

   /* 计算句柄之外再带网格与放大着色器：仍走计算路径，回 E_NOTIMPL。 */
   args = board_args(hShader, h_rs);
   args.hMeshShader.pDrvPrivate = mesh;
   args.hAmplificationShader.pDrvPrivate = mesh;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_NOTIMPL);
   CHECK(sink_contains("hMeshShader="));
   CHECK(sink_contains("hAmplificationShader="));

   /* 私有内存的大小同样回答 0。 */
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) == 0);
   CHECK(sink_contains("pfnCalcPrivatePipelineStateSize: the arguments are "
                       "rejected (compute pipeline state only:"));

   /* 只有网格着色器（没有计算与顶点着色器）：是网格管线，走图形路径；这里的
    * 句柄是一块清零的内存，不是建成的对象，图形路径按对象校验回 E_INVALIDARG
    * （网格管线的其余检查见 d3d12_pipeline_gfx_test 的网格用例）。 */
   args = board_args(hShader, h_rs);
   args.hComputeShader.pDrvPrivate = NULL;
   /* 图形路径按对象校验要读对象头，句柄指向一块清零的内存（与上面顶点句柄
    * 同一做法），不是裸指针。 */
   memset(shader_mem2, 0, sizeof(shader_mem2));
   args.hMeshShader.pDrvPrivate = shader_mem2;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("hMeshShader="));
   CHECK(sink_contains("is not a created shader object"));
   /* 只有放大着色器：回 E_INVALIDARG，放大段只与网格段一起编译。 */
   args.hMeshShader.pDrvPrivate = NULL;
   args.hAmplificationShader.pDrvPrivate = shader_mem2;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("hAmplificationShader="));
   CHECK(sink_contains("only compiled together with a mesh stage"));
   reset_log();
   CHECK(d3d12_pipeline_calc_private_size(device_handle(), &args) == 0);
   CHECK(sink_contains("hAmplificationShader="));
   CHECK(live_pipeline_states() == 0);

   /* 这些拒绝都没有调编译。 */
   CHECK(d3d12_fake_backend_shader_call_count() == 0);
   CHECK(d3d12_fake_backend_gfx_shader_call_count() == 0);
   CHECK(live_pipeline_states() == 0);

   d3d12_shader_destroy(device_handle(), hShader);
   teardown();
}

/* ---- 7. 空句柄 ------------------------------------------------------------- */

static void
case_null_handles(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;
   char want[320];

   setup();
   CHECK(create_shader(cs, shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);
   args.hRootSignature.pDrvPrivate = NULL;

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("hRootSignature is NULL, a compute pipeline state needs "
                       "the root signature the shader was created with"));
   CHECK(sink_contains("return 0x80070057"));
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_shader_call_count() == 0);

   /* 计算着色器句柄不是建成的对象：也回 E_INVALIDARG。 */
   args = board_args(hShader, h_rs);
   memset(shader_mem2, 0, sizeof(shader_mem2));
   args.hComputeShader.pDrvPrivate = shader_mem2;
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("is not a created shader object"));

   /* 设备句柄为空：回 E_FAIL，日志写对象、字段与取值。 */
   args = board_args(hShader, h_rs);
   {
      D3D12DDI_HDEVICE none;

      memset(&none, 0, sizeof(none));
      reset_log();
      CHECK(d3d12_pipeline_create(none, &args, hPso, hRTPso) == E_FAIL);
      snprintf(want, sizeof(want),
               "pfnCreatePipelineState: invalid argument: hDevice is NULL, "
               "pipeline state %p, return E_FAIL (0x80004005); no object is "
               "built and no count changes",
               (void *)pso_mem);
      CHECK(sink_contains(want));
      CHECK(live_pipeline_states() == 0);
   }

   /* 管线状态句柄为空：回 E_INVALIDARG，日志写设备地址与字段。 */
   {
      D3D12DDI_HPIPELINESTATE none;

      memset(&none, 0, sizeof(none));
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, none, hRTPso) ==
            E_INVALIDARG);
      snprintf(want, sizeof(want),
               "pfnCreatePipelineState: invalid argument: "
               "hPipelineState.pDrvPrivate is NULL, device %p, E_INVALIDARG "
               "(0x80070057) returned to the runtime",
               (void *)&dev_mem);
      CHECK(sink_contains(want));
      CHECK(live_pipeline_states() == 0);
   }

   d3d12_shader_destroy(device_handle(), hShader);
   teardown();
}

/* ---- 8. 映射失败 ----------------------------------------------------------- */

static void
case_remap_failed(void)
{
   /* 带资源的着色器：空根签名不覆盖 u0，翻译时的 UAV 回调按映射函数拒绝。 */
   const struct d3d12_dxil_corpus_entry *uav =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;

   setup();
   /* 着色器对象只校验程序头，带资源的程序也建得出。 */
   CHECK(create_shader(uav, shader_mem, h_rs, &hShader));
   CHECK(live_shaders() == 1);
   args = board_args(hShader, h_rs);

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreatePipelineState: translate failed: "));
   CHECK(sink_contains("class=UAV"));
   CHECK(sink_contains("kind=11 (RAW_BUFFER)"));
   CHECK(sink_contains("space=0, register=0"));
   CHECK(sink_contains("no root parameter covers it"));
   CHECK(sink_contains("E_INVALIDARG (0x80070057) returned to the runtime"));
   CHECK(sink_contains("hash 29a4312707fb6d52260225ae95006af0"));
   /* 翻译失败不调编译，也不留下半个对象。 */
   CHECK(d3d12_fake_backend_shader_call_count() == 0);
   CHECK(live_pipeline_states() == 0);
   CHECK(!d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso_mem,
                                 NULL));

   d3d12_shader_destroy(device_handle(), hShader);
   teardown();
}

/* ---- 12. 资源个数进建成行 -------------------------------------------------- */

static void
case_resource_counts(void)
{
   /* 表里的结构化 SRV t0 与原始 UAV u0：翻译累计的个数 srv=1、uav=1、cbv=0。 */
   const struct d3d12_dxil_corpus_entry *structured =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HROOTSIGNATURE hTableRs;
   D3D12DDI_HSHADER hShader;
   char want[320];

   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   table_param(&params[0], ranges, 2);
   setup();
   hTableRs = create_root_signature_params(params, 1);
   CHECK(create_shader(structured, shader_mem, hTableRs, &hShader));
   args = board_args(hShader, hTableRs);

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   snprintf(want, sizeof(want),
            "pipeline state %p created: CS sm 6.0, hash "
            "29a4312707fb6d52260225ae95006af0, workgroup 8x8x1, shared 1024 "
            "bytes, binary 4096 bytes, push 1 dwords, resources srv=1 uav=1 "
            "cbv=0 sampler=0, translate ",
            (void *)pso_mem);
   CHECK(sink_contains(want));

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hShader);
   destroy_root_signature(hTableRs);
   teardown();
}

/* ---- 13. 工作组的上限 ------------------------------------------------------ */

static void
case_workgroup_limits(void)
{
   /* cs_limits：1024×1×1 加 8192 个 uint 的 groupshared（32768 字节）。工作组的
    * 三个维度与乘积都在边界上，管线状态建成；共享内存由假后端回 1024 字节，
    * 也在上限以内。超限的逐值判定在 d3d12_dxil_program_test。 */
   const struct d3d12_dxil_corpus_entry *limits_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_LIMITS];
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HROOTSIGNATURE hUavRs;
   D3D12DDI_HSHADER hShader;

   root_descriptor_param(&param, D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   setup();
   hUavRs = create_root_signature_params(&param, 1);
   CHECK(create_shader(limits_entry, shader_mem, hUavRs, &hShader));
   args = board_args(hShader, hUavRs);

   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   CHECK(!sink_contains("compute shader limits:"));
   CHECK(sink_contains("resources srv=0 uav=1 cbv=0 sampler=0"));

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hShader);
   destroy_root_signature(hUavRs);
   teardown();
}

/* ---- 14. 映射拒绝的另外两项：SRV 与 CBV 不覆盖 ---------------------------- */

static void
case_remap_failed_srv_cbv(void)
{
   /* 第 8 条用 UAV。这里补 SRV 与 CBV 两项，各用带对应资源的语料配一张不覆盖
    * 它的根签名：回码与原因串的写法与 UAV 相同，原因写出类别、种类、空间与
    * 寄存器。 */
   const struct d3d12_dxil_corpus_entry *structured =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED];
   const struct d3d12_dxil_corpus_entry *cbv =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CBV];
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HROOTSIGNATURE hUavRs;
   D3D12DDI_HSHADER hShader;

   setup();

   /* 结构化 SRV t0 是扫描的第一项：空根签名不覆盖它，CBV、采样器不再扫描。 */
   CHECK(create_shader(structured, shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreatePipelineState: translate failed: "));
   CHECK(sink_contains("class=SRV"));
   CHECK(sink_contains("kind=12 (STRUCTURED_BUFFER)"));
   CHECK(sink_contains("space=0, register=0"));
   CHECK(sink_contains("no root parameter covers it"));
   CHECK(sink_contains("hash 29a4312707fb6d52260225ae95006af0"));
   CHECK(sink_contains("E_INVALIDARG (0x80070057) returned to the runtime"));
   /* 拒绝发生在翻译之中，失败行写出翻译用去的时间。 */
   CHECK(sink_contains(" us, E_INVALIDARG (0x80070057) returned to the runtime"));
   CHECK(d3d12_fake_backend_shader_call_count() == 0);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hShader);

   /* 只覆盖 u0 的根签名：cs_root_cbv 的 UAV u0 通过，CBV b0 没有覆盖。 */
   root_descriptor_param(&param, D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   hUavRs = create_root_signature_params(&param, 1);
   CHECK(create_shader(cbv, shader_mem, hUavRs, &hShader));
   args = board_args(hShader, hUavRs);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreatePipelineState: translate failed: "));
   CHECK(sink_contains("class=CBV"));
   CHECK(sink_contains("kind=13 (CONSTANT_BUFFER)"));
   CHECK(sink_contains("space=0, register=0"));
   CHECK(sink_contains("no root parameter covers it"));
   CHECK(sink_contains("hash 29a4312707fb6d52260225ae95006af0"));
   CHECK(sink_contains("E_INVALIDARG (0x80070057) returned to the runtime"));
   CHECK(d3d12_fake_backend_shader_call_count() == 0);
   CHECK(live_pipeline_states() == 0);

   d3d12_shader_destroy(device_handle(), hShader);
   destroy_root_signature(hUavRs);
   teardown();
}

/* ---- 15. 管线状态层的上限拒绝 ---------------------------------------------- */

/* 换掉编译结果的一项，建一次管线状态：每次拒绝各断言原因串的越限项、取值与
 * 上限、两个入口名（entry 是期望的整段，DXIL 一侧与 SPIR-V 一侧），另断言回码、
 * 收尾的日志与计数。 */
static void
expect_compiled_limits(D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                       D3D12DDI_HPIPELINESTATE hPso,
                       D3D12DDI_HRTPIPELINESTATE hRTPso, unsigned x,
                       unsigned y, unsigned z, unsigned shared,
                       const char *want, const char *entry)
{
   d3d12_fake_backend_set_shader_compile_result(x, y, z, shared);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), args, hPso, hRTPso) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnCreatePipelineState: pipeline state "));
   CHECK(sink_contains("rejected after compile: compute shader limits: "));
   CHECK(sink_contains(want));
   CHECK(sink_contains("hash 29a4312707fb6d52260225ae95006af0"));
   CHECK(sink_contains(entry));
   CHECK(sink_contains("binary 4096 bytes"));
   CHECK(sink_contains("the compiled shader is released and no count changes"));
   CHECK(sink_contains("E_INVALIDARG (0x80070057) returned to the runtime"));
   CHECK(live_pipeline_states() == 0);
}

static void
case_compiled_limits(void)
{
   /* 工作组在编译前按 DXIL 的 numthreads 判一次，编译之后按 PanVK 的编译结果再
    * 判一次；共享内存只有编译结果才有。这里经假后端换掉编译交回的工作组与共享
    * 内存，逐项越过上限。cs_empty 没有资源，空根签名就能走到编译之后。 */
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;

   setup();
   CHECK(create_shader(cs, shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);

   /* 工作组的 X：1025 超过 1024。 */
   expect_compiled_limits(&args, hPso, hRTPso, 1025, 1, 1, 1024,
                          "workgroup x=1025 exceeds 1024, workgroup 1025x1x1, "
                          "threads=1025, shared=1024 bytes",
                          ENTRY_LINE_MAIN);
   /* 工作组的 Z：65 超过 64。 */
   expect_compiled_limits(&args, hPso, hRTPso, 1, 1, 65, 1024,
                          "workgroup z=65 exceeds 64, workgroup 1x1x65, "
                          "threads=65, shared=1024 bytes", ENTRY_LINE_MAIN);
   /* 三个维度的乘积：32×32×2 是 2048 个线程，超过 1024。 */
   expect_compiled_limits(&args, hPso, hRTPso, 32, 32, 2, 1024,
                          "workgroup 32x32x2 is 2048 threads, which exceeds "
                          "1024 threads per group, shared=1024 bytes",
                          ENTRY_LINE_MAIN);
   /* 共享内存：32772 字节超过 32768。 */
   expect_compiled_limits(&args, hPso, hRTPso, 8, 8, 1, 32772,
                          "shared memory 32772 bytes exceeds 32768 bytes, "
                          "workgroup 8x8x1, threads=64", ENTRY_LINE_MAIN);
   /* 四次拒绝各调了一次编译与一次销毁；被拒绝的编译结果没有留下着色器。 */
   CHECK(d3d12_fake_backend_shader_call_count() == 8);
   CHECK(live_shaders() == 1);

   /* 恢复编译交回的缺省取值：同一个着色器对象建成。 */
   d3d12_fake_backend_set_shader_compile_result(8, 8, 1, 1024);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);

   d3d12_pipeline_destroy(device_handle(), hPso);
   d3d12_shader_destroy(device_handle(), hShader);
   teardown();

   /* DXIL 入口函数名是 cs 的一份（cs_entry_cs）：编译之后的拒绝行写 DXIL 一侧的
    * cs 与交给编译入口的 SPIR-V 入口名 main，两个名字不混。重新建设备，假后端
    * 的调用记录从头记。 */
   setup();
   CHECK(create_shader(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ENTRY_CS],
                       shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);
   expect_compiled_limits(&args, hPso, hRTPso, 1025, 1, 1, 1024,
                          "workgroup x=1025 exceeds 1024, workgroup 1025x1x1, "
                          "threads=1025, shared=1024 bytes", ENTRY_LINE_CS);
   CHECK(!sink_contains("entry point \"main\""));
   /* 一次编译、一次销毁；被拒绝的编译结果没有留下着色器。 */
   CHECK(d3d12_fake_backend_shader_call_count() == 2);
   CHECK(live_shaders() == 1);
   d3d12_shader_destroy(device_handle(), hShader);
   teardown();
}

/* ---- 9. 编译失败 ----------------------------------------------------------- */

static void
case_compile_failed(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER hShader;
   const struct d3d12_fake_backend_shader_call *compile;
   int calls;

   setup();
   CHECK(create_shader(cs, shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);

   /* 内存不足：回 E_OUTOFMEMORY。 */
   d3d12_fake_backend_fail_shader_compile(E_OUTOFMEMORY);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("pfnCreatePipelineState: compile failed: the shader "
                       "compiler returned 0x8007000e"));
   CHECK(sink_contains(ENTRY_LINE_MAIN));
   CHECK(sink_contains("return E_OUTOFMEMORY (0x8007000e)"));
   CHECK(live_pipeline_states() == 0);

   /* 内部设备缺这段着色器要的能力：编译回 E_NOTIMPL，原样交回运行时。 */
   d3d12_fake_backend_fail_shader_compile(E_NOTIMPL);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_NOTIMPL);
   CHECK(sink_contains("pfnCreatePipelineState: compile failed: the shader "
                       "compiler returned 0x80004001"));
   CHECK(sink_contains("return E_NOTIMPL (0x80004001)"));
   CHECK(live_pipeline_states() == 0);

   /* 其余失败：回 E_FAIL（源是 DXGI 的错误码也一样）。 */
   d3d12_fake_backend_fail_shader_compile(E_FAIL);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == E_FAIL);
   CHECK(sink_contains("return E_FAIL (0x80004005)"));
   d3d12_fake_backend_fail_shader_compile(0x887A0005); /* DXGI_ERROR_DEVICE_REMOVED */
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == E_FAIL);
   CHECK(sink_contains("the shader compiler returned 0x887a0005"));
   CHECK(sink_contains("return E_FAIL (0x80004005)"));
   CHECK(live_pipeline_states() == 0);

   /* 恢复成功路径：同一个对象建成，失败的几次没有留下东西。 */
   d3d12_fake_backend_fail_shader_compile(S_OK);
   calls = d3d12_fake_backend_shader_call_count();
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_fake_backend_shader_call_count() == calls + 1);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hShader);
   teardown();

   /* DXIL 入口函数名是 cs 的一份（cs_entry_cs）：编译入口收到的是 SPIR-V 的入口名
    * main，不是 DXIL 一侧的 cs；失败行把两个名字分开写。重新建设备，假后端的
    * 调用记录从头记。 */
   setup();
   CHECK(create_shader(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ENTRY_CS],
                       shader_mem, h_rs, &hShader));
   args = board_args(hShader, h_rs);
   d3d12_fake_backend_fail_shader_compile(E_OUTOFMEMORY);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) ==
         E_OUTOFMEMORY);
   CHECK(sink_contains("pfnCreatePipelineState: compile failed: the shader "
                       "compiler returned 0x8007000e"));
   CHECK(sink_contains(ENTRY_LINE_CS));
   CHECK(!sink_contains("entry point \"main\""));
   CHECK(live_pipeline_states() == 0);
   CHECK(d3d12_fake_backend_shader_call_count() == 1);
   compile = d3d12_fake_backend_shader_call(0);
   CHECK(compile != NULL && strcmp(compile->name, "shader:compile") == 0);
   CHECK(compile != NULL && compile->entry_point != NULL &&
         strcmp(compile->entry_point, "main") == 0);

   /* 恢复成功路径：编译入口收到的仍是 main，管线状态建成。 */
   d3d12_fake_backend_fail_shader_compile(S_OK);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);
   CHECK(d3d12_fake_backend_shader_call_count() == 2);
   compile = d3d12_fake_backend_shader_call(1);
   CHECK(compile != NULL && strcmp(compile->name, "shader:compile") == 0);
   CHECK(compile != NULL && compile->entry_point != NULL &&
         strcmp(compile->entry_point, "main") == 0);

   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   d3d12_shader_destroy(device_handle(), hShader);
   teardown();
}

/* ---- 10. 销毁次序与计数 ---------------------------------------------------- */

static void
case_destroy_order(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   D3D12DDI_HSHADER first;
   D3D12DDI_HSHADER second;

   setup();
   CHECK(create_shader(cs, shader_mem, h_rs, &first));
   CHECK(create_shader(cs, shader_mem2, h_rs, &second));
   CHECK(live_shaders() == 2);

   args = board_args(first, h_rs);
   reset_log();
   CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
   CHECK(live_pipeline_states() == 1);

   /* 两个着色器按任意次序拆：管线状态持的是自己的编译结果。 */
   d3d12_shader_destroy(device_handle(), first);
   d3d12_shader_destroy(device_handle(), second);
   /* 只剩假后端替编译结果记的那一笔。 */
   CHECK(live_shaders() == 1);
   CHECK(live_pipeline_states() == 1);

   reset_log();
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);

   /* 再拆一次：对象头没有建成标记，只写原因，计数不变。 */
   reset_log();
   d3d12_pipeline_destroy(device_handle(), hPso);
   CHECK(live_pipeline_states() == 0);
   CHECK(sink_contains("has no created marker"));

   /* 空句柄。 */
   {
      D3D12DDI_HPIPELINESTATE none;

      memset(&none, 0, sizeof(none));
      reset_log();
      d3d12_pipeline_destroy(device_handle(), none);
      CHECK(sink_contains("hPipelineState is NULL, nothing is released"));
   }

   teardown();
}

/* ---- 16. DXBC 令牌流的计算管线状态 ------------------------------------------ */

/* 用 DXBC 语料的 DDI 形式建一个计算着色器对象。pShaderCode 交完整的 DXBC 容器：
 * 识别函数取其中的 SHEX 部件，对象内部只存令牌流（与运行时交容器的情形相同）。
 * 签名条目取开发板实测的空签名。成功返回 1，失败返回 0。 */
static int
create_shader_dxbc(const struct d3d12_dxbc_corpus_entry *entry,
                   unsigned char *mem, D3D12DDI_HROOTSIGNATURE hRootSignature,
                   D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDI_HSHADER hShader;
   SIZE_T size;
   int errors_before = d3d12_fake_rt_error_count(&rt);

   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->container;
   args.IOSignatures.Standard = &board_sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));

   size = d3d12_shader_calc_private_size(device_handle(), &args);
   if (size == 0 || size > 4096)
      return 0;
   memset(mem, 0, 4096);
   memset(&hShader, 0, sizeof(hShader));
   hShader.pDrvPrivate = mem;
   d3d12_shader_create_compute(device_handle(), &args, hShader);
   if (out != NULL)
      *out = hShader;
   return d3d12_fake_rt_error_count(&rt) == errors_before;
}

/* 一个根常量参数，占 dwords 个 32 位值。 */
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

/* 一份计算语料配对的根签名：资源按语料的寄存器与空间覆盖。空语料用开发板实测
 * 的空签名（返回 h_rs，由 teardown 销毁）；其余建在 rs_mem2，调用方用完销毁。 */
static D3D12DDI_HROOTSIGNATURE
root_signature_for_dxbc(enum d3d12_dxbc_corpus_id id)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;

   switch (id) {
   case D3D12_DXBC_CORPUS_CS_5_0:
      return h_rs;
   case D3D12_DXBC_CORPUS_CS_5_0_UAV_RAW:
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      return create_root_signature_params(params, 1);
   case D3D12_DXBC_CORPUS_CS_5_0_STRUCTURED:
      range_init(&range, D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
      table_param(&params[0], &range, 1);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      return create_root_signature_params(params, 2);
   case D3D12_DXBC_CORPUS_CS_5_0_TYPED:
      range_init(&range, D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
      table_param(&params[0], &range, 1);
      return create_root_signature_params(params, 1);
   case D3D12_DXBC_CORPUS_CS_5_0_ROOT_CONSTANTS:
      root_constants_param(&params[0], 0, 0, 4);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      return create_root_signature_params(params, 2);
   case D3D12_DXBC_CORPUS_CS_5_0_ROOT_CBV:
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 0);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      return create_root_signature_params(params, 2);
   case D3D12_DXBC_CORPUS_CS_5_1_SPACE1:
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 1);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 1);
      return create_root_signature_params(params, 2);
   default:
      return h_rs;
   }
}

/* 从日志缓冲里取建成行的一个字段：从 key 之后起、到下一个逗号为止，去掉首尾
 * 空格。找不到或放不下时返回 0。 */
static int
sink_field(const char *key, char *out, size_t out_size)
{
   const char *p = strstr(sink_buf, key);
   const char *end;
   size_t n;

   if (p == NULL)
      return 0;
   p += strlen(key);
   end = strchr(p, ',');
   if (end == NULL)
      end = p + strlen(p);
   n = (size_t)(end - p);
   while (n > 0 && *p == ' ') {
      p++;
      n--;
   }
   while (n > 0 && p[n - 1] == ' ')
      n--;
   if (n + 1 > out_size)
      return 0;
   memcpy(out, p, n);
   out[n] = '\0';
   return 1;
}

/* 七份计算语料各建一个着色器对象与一个计算管线状态，建成行的资源计数与工作组
 * 与同形 DXIL 语料的相同。六份有同形的 DXIL 条目，根签名也相同；空间 1 的
 * 语料在 DXIL 一侧没有空间 1 的条目，它的资源计数按语料自身的形状核（一个根
 * UAV 加一个根 CBV，与 cs_root_cbv 同形），工作组与空语料 cs_empty 比。 */
static void
case_dxbc_pipeline(void)
{
   static const struct {
      enum d3d12_dxbc_corpus_id dxbc;
      enum d3d12_dxil_corpus_id dxil;
      int same_resources;
   } pairs[] = {
      { D3D12_DXBC_CORPUS_CS_5_0, D3D12_DXIL_CORPUS_CS_EMPTY, 1 },
      { D3D12_DXBC_CORPUS_CS_5_0_UAV_RAW, D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW,
        1 },
      { D3D12_DXBC_CORPUS_CS_5_0_STRUCTURED,
        D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED, 1 },
      { D3D12_DXBC_CORPUS_CS_5_0_TYPED, D3D12_DXIL_CORPUS_CS_TABLE_TYPED, 1 },
      { D3D12_DXBC_CORPUS_CS_5_0_ROOT_CONSTANTS,
        D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS, 1 },
      { D3D12_DXBC_CORPUS_CS_5_0_ROOT_CBV, D3D12_DXIL_CORPUS_CS_ROOT_CBV, 1 },
      { D3D12_DXBC_CORPUS_CS_5_1_SPACE1, D3D12_DXIL_CORPUS_CS_EMPTY, 0 },
   };
   D3D12DDI_HPIPELINESTATE hPso = pipeline_handle();
   D3D12DDI_HRTPIPELINESTATE hRTPso = rt_pipeline_handle();
   unsigned i;

   setup();
   for (i = 0; i < N_ELEMENTS(pairs); i++) {
      const struct d3d12_dxbc_corpus_entry *dxbc =
         &d3d12_dxbc_corpus[pairs[i].dxbc];
      const struct d3d12_dxil_corpus_entry *dxil =
         &d3d12_dxil_corpus[pairs[i].dxil];
      D3D12DDI_HROOTSIGNATURE hRoot = root_signature_for_dxbc(pairs[i].dxbc);
      D3D12DDI_HROOTSIGNATURE hDxilRoot =
         pairs[i].same_resources ? hRoot : h_rs;
      char dxbc_resources[96], dxbc_workgroup[32];
      char dxil_resources[96], dxil_workgroup[32];
      D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
      D3D12DDI_HSHADER hShader;

      /* DXBC 一侧：着色器对象收令牌流，翻译时合成临时容器再解析。 */
      CHECK(create_shader_dxbc(dxbc, shader_mem, hRoot, &hShader));
      args = board_args(hShader, hRoot);
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
      CHECK(live_pipeline_states() == 1);
      CHECK(!sink_contains("translate failed"));
      CHECK(sink_field("resources ", dxbc_resources, sizeof(dxbc_resources)));
      CHECK(sink_field("workgroup ", dxbc_workgroup, sizeof(dxbc_workgroup)));
      d3d12_pipeline_destroy(device_handle(), hPso);
      CHECK(live_pipeline_states() == 0);
      d3d12_shader_destroy(device_handle(), hShader);

      /* DXIL 一侧。 */
      CHECK(create_shader(dxil, shader_mem, hDxilRoot, &hShader));
      args = board_args(hShader, hDxilRoot);
      reset_log();
      CHECK(d3d12_pipeline_create(device_handle(), &args, hPso, hRTPso) == S_OK);
      CHECK(live_pipeline_states() == 1);
      CHECK(sink_field("resources ", dxil_resources, sizeof(dxil_resources)));
      CHECK(sink_field("workgroup ", dxil_workgroup, sizeof(dxil_workgroup)));
      d3d12_pipeline_destroy(device_handle(), hPso);
      CHECK(live_pipeline_states() == 0);
      d3d12_shader_destroy(device_handle(), hShader);

      CHECK(strcmp(dxbc_workgroup, dxil_workgroup) == 0);
      if (pairs[i].same_resources) {
         CHECK(strcmp(dxbc_resources, dxil_resources) == 0);
      } else {
         CHECK(strcmp(dxbc_resources, "srv=0 uav=1 cbv=1 sampler=0") == 0);
      }

      if (hRoot.pDrvPrivate != h_rs.pDrvPrivate)
         destroy_root_signature(hRoot);
   }
   teardown();
}

int
main(void)
{
   case_ddi_contract();
   case_board_pipeline();
   case_node_mask();
   case_flags();
   case_library_reference();
   case_shader_handles();
   case_null_handles();
   case_remap_failed();
   case_compile_failed();
   case_destroy_order();
   case_resource_counts();
   case_workgroup_limits();
   case_remap_failed_srv_cbv();
   case_compiled_limits();
   case_dxbc_pipeline();

   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
   printf("d3d12_pipeline_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
