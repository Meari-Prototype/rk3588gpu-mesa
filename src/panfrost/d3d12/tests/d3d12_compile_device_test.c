/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 不连适配器的编译设备的单测（meson test，只 x64 host）：前端设备建在离线传输上
 * （pan_wddm_offline.h），与假 kmod 设备（tests/d3d12_fake_kmod.c，props=true）建
 * 出的用户态一侧逐字节对照。用例只建 PanVK 设备与编译对象，不开窗口，不碰开发板。
 *
 * 覆盖：
 *   1. 建拆：编译设备能建（离线传输、kmod 设备、内部实例、物理设备、逻辑设备、
 *      四套内部绑定布局与前端设备对象），拆掉之后离线传输的未归还分配数为 0、
 *      前端主机分配表为空；重复 20 次都成立。后端表副本不继承 memory_import_ex
 *      与 address_stats（内嵌堆只在主机内存里）。
 *   2. 计算管线状态：d3d12_shader_compile_test 的计算语料各配它的根签名，分别在
 *      编译设备与假 kmod 设备上经 pfnCreatePipelineState 建成，两边
 *      panvk_d3d12_shader_serialize 的字节逐字节相同。
 *   3. 图形各阶段：d3d12_gfx_shader_compile_test 的每组图形管线状态（只有顶点、
 *      顶点加常量颜色、点拓扑变体、静态采样器、两段写内存、几何三段、细分四段、
 *      实心与线框两种填充模式）在两台设备的内部逻辑设备上各编一次，逐阶段序列化
 *      的字节相同。
 *   4. 能力回答：SHADER（0084 的 64 字节）、D3D12_OPTIONS（0089）、全部 OPTIONS_*、
 *      SHADER_MODEL_6_8_OPTIONS_0110、0011_SHADER_MODELS 与 0081_3DPIPELINESUPPORT1
 *      两种输入的应答字节与 d3d12_caps_get 用开发板参数回答的相同。
 *   5. 报错路径：编译设备上没有 pfnSetErrorCb。建管线状态的非法输入返回 E_INVALIDARG
 *      并写一行原因；建着色器的非法码流写"没有 pfnSetErrorCb"的原因行，进程不中断。
 *
 * 对照基准取假 kmod 的 device props（GPU 号 0xa8670005、核心掩码 0x50005 等），与
 * 离线传输逐字段相同（d3d12_offline_kmod_test.c 已核对）。两台设备的内部设备启用
 * 同一份特性（panvk_d3d12_internal_enabled_features 的交集），因此编译输入一致的
 * 情况下二进制应逐字节相同。日志走输出钩子，不写真实日志文件。
 *
 * 末行 d3d12_compile_device_test: PASS (0 checks failed)，退出码 0 表示通过。
 */
// 文档：D12-CACH-PLUG

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_caps.h"
#include "d3d12_compile_device.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_log.h"
#include "d3d12_panvk_backend.h"
#include "d3d12_panvk_layouts.h"
#include "d3d12_pipeline.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_dxil.h"
#include "d3d12_tess_spirv.h"

#include "util/blob.h"

#include "d3d12_fake_kmod.h"

#include "panvk_d3d12.h"
#include "panvk_device.h"

static int failures;

#define TEST_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
      fflush(stdout);                                                          \
   } while (0)

/* 状态里有 1 MiB 的假映射区，放静态区不放栈上。 */
static struct d3d12_fake_kmod fk;

/* 日志收集：报错路径的行在这里断言。 */
static char log_buf[128 * 1024];
static size_t log_len;

static void
log_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (log_len + n + 1 <= sizeof(log_buf)) {
      memcpy(log_buf + log_len, line, n + 1);
      log_len += n;
   }
}

static void
log_begin(void)
{
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(log_collect, NULL);
   log_buf[0] = '\0';
   log_len = 0;
}

static bool
log_contains(const char *sub)
{
   return strstr(log_buf, sub) != NULL;
}

/* 图形语料没有实测的代码哈希（运行时总会交来 16 字节），传全 0。 */
static const unsigned char zero_hash[D3D12_DXIL_SHADER_HASH_BYTES] = { 0 };

/* ---- 对照基准：假 kmod 设备上的用户态一侧 -------------------------------- */

struct reference_device {
   struct d3d12_device dev;
   struct d3d12_device_backend backend;
   struct panvk_instance *instance;
   struct panvk_physical_device *physical_device;
   struct panvk_device *logical_device;
   uint32_t gpu_id;
   uint64_t shader_present;
};

static D3D12DDI_HDEVICE
device_handle(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = dev;
   return h;
}

/* 与建设备的建设备判定同一份：后端表取一次着色器能力，换成判定的输入判一次。 */
static void
resolve_shader_model(struct d3d12_device *dev)
{
   struct d3d12_shader_caps caps;
   struct d3d12_sm_inputs in;
   const char *unmet = NULL;

   memset(&caps, 0, sizeof(caps));
   if (dev->backend->shader_caps == NULL ||
       !dev->backend->shader_caps(dev, &caps)) {
      dev->shader_model = D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011;
      dev->shader_model_capped_by = NULL;
      return;
   }
   dev->shader_caps = caps;
   d3d12_shader_caps_sm_inputs(&caps, &in);
   dev->shader_model = d3d12_sm_rules_highest(&in, &unmet);
   dev->shader_model_capped_by = unmet;
}

static bool
reference_build(struct reference_device *ref, struct d3d12_device *compile_dev)
{
   struct pan_kmod_dev *preset;
   VkResult result;

   memset(ref, 0, sizeof(*ref));
   preset = d3d12_fake_kmod_build_dev(&fk, &fk.full_xport);
   if (preset == NULL)
      return false;
   ref->gpu_id = preset->props.gpu_id;
   ref->shader_present = preset->props.shader_present;

   result = panvk_d3d12_internal_instance_create(&ref->instance);
   if (result != VK_SUCCESS || ref->instance == NULL)
      return false;
   result = panvk_d3d12_internal_physical_device_create(
      ref->instance, preset, &ref->physical_device);
   if (result != VK_SUCCESS || ref->physical_device == NULL)
      return false;
   result = panvk_d3d12_internal_logical_device_create(ref->physical_device,
                                                       &ref->logical_device);
   if (result != VK_SUCCESS || ref->logical_device == NULL)
      return false;

   memset(&ref->dev, 0, sizeof(ref->dev));
   /* 前端与编译设备用同一份后端表与分配器（只有前端建根签名时内嵌堆的分配在内
    * 嵌堆自己的主机内存里，两边的差别只在 kmod 设备与 PanVK 设备，这正是本用例
    * 要对照的输入）。 */
   ref->backend = *compile_dev->backend;
   ref->dev.backend = &ref->backend;
   ref->dev.um_callbacks = compile_dev->um_callbacks;
   ref->dev.instance = ref->instance;
   ref->dev.physical_device = ref->physical_device;
   ref->dev.logical_device = ref->logical_device;
   if (ref->dev.backend->binding_layouts_create(&ref->dev) != S_OK)
      return false;
   ref->dev.arch_funcs =
      d3d12_arch_get(d3d12_arch_from_gpu_id(ref->gpu_id));
   if (ref->dev.arch_funcs == NULL)
      return false;
   resolve_shader_model(&ref->dev);
   return true;
}

static void
reference_destroy(struct reference_device *ref)
{
   if (ref->dev.backend != NULL) {
      ref->dev.backend->binding_layouts_destroy(&ref->dev);
      ref->dev.backend->logical_device_destroy(&ref->dev);
      ref->dev.backend->physical_device_destroy(&ref->dev);
      ref->dev.backend->instance_destroy(&ref->dev);
   }
}

/* ---- 根签名与着色器的私有内存 -------------------------------------------- */

static _Alignas(8) unsigned char rsig_mem[8192];
static _Alignas(8) unsigned char shader_mem[4096];
static _Alignas(8) unsigned char pso_mem[512];

/* 根签名要覆盖的输入：语料用到的资源与静态采样器。 */
enum rsig_kind {
   RSIG_NONE = 0,
   RSIG_ROOT_UAV,
   RSIG_ROOT_CBV_UAV,
   RSIG_ROOT_CONSTANTS_UAV,
   RSIG_TABLE_SRV_UAV_2,
   RSIG_TABLE_UAV,
   RSIG_TABLE_SRV_UAV_1_STATIC,
   RSIG_TABLE_UAV_SRV_SPACE1,
   RSIG_SM6,
   RSIG_ROOT_SRV_UAV,
   RSIG_GFX_SAMPLER,
   RSIG_HEAP,
};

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
table_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
            D3D12DDI_DESCRIPTOR_RANGE_0013 *ranges, UINT count)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->DescriptorTable.NumDescriptorRanges = count;
   param->DescriptorTable.pDescriptorRanges = ranges;
}

static void
range_init(D3D12DDI_DESCRIPTOR_RANGE_0013 *range,
           D3D12DDI_DESCRIPTOR_RANGE_TYPE type, UINT reg, UINT space, UINT count)
{
   memset(range, 0, sizeof(*range));
   range->RangeType = type;
   range->NumDescriptors = count;
   range->BaseShaderRegister = reg;
   range->RegisterSpace = space;
   range->Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range->OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
}

/* 静态采样器：s0 线性、s1 点取，与 d3d12_shader_compile_test 的 6.x 语料同一组。
 * 静态采样器那一组（cs_static_sample）只用 s0；6.x 语料的两份采样器都用。 */
static const D3D12DDI_STATIC_SAMPLER_0100 static_samplers[2] = {
   {
      .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR,
      .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .MipLODBias = 0.0f,
      .MaxAnisotropy = 1,
      .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS_EQUAL,
      .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
      .MinLOD = 0.0f,
      .MaxLOD = 3.402823466e+38f,
      .ShaderRegister = 0,
      .RegisterSpace = 0,
      .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
   },
   {
      .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT,
      .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .MipLODBias = 0.0f,
      .MaxAnisotropy = 1,
      .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER,
      .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
      .MinLOD = 0.0f,
      .MaxLOD = 3.402823466e+38f,
      .ShaderRegister = 1,
      .RegisterSpace = 0,
      .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
   },
};

/* 在给定设备上建一个根签名，放进 rsig_mem。成功时交出句柄与只读对象指针。 */
static bool
create_root_signature(struct d3d12_device *dev, enum rsig_kind kind,
                      D3D12DDI_HROOTSIGNATURE *out_h,
                      const struct d3d12_root_signature **out_rs)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[3];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[3];
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HDEVICE hdev = device_handle(dev);
   UINT param_count = 0;
   UINT sampler_count = 0;
   SIZE_T size;

   memset(&desc, 0, sizeof(desc));
   memset(&args, 0, sizeof(args));
   memset(params, 0, sizeof(params));
   memset(ranges, 0, sizeof(ranges));

   switch (kind) {
   case RSIG_NONE:
      break;
   case RSIG_ROOT_UAV:
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      param_count = 1;
      break;
   case RSIG_ROOT_CBV_UAV:
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 0);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      param_count = 2;
      break;
   case RSIG_ROOT_CONSTANTS_UAV:
      root_constants_param(&params[0], 0, 0, 4);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      param_count = 2;
      break;
   case RSIG_TABLE_SRV_UAV_2:
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
      range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      table_param(&params[0], ranges, 2);
      param_count = 1;
      break;
   case RSIG_TABLE_UAV:
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      table_param(&params[0], ranges, 1);
      param_count = 1;
      break;
   case RSIG_TABLE_SRV_UAV_1_STATIC:
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
      range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
      table_param(&params[0], ranges, 2);
      param_count = 1;
      sampler_count = 1;
      break;
   case RSIG_TABLE_UAV_SRV_SPACE1:
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1,
                 D3D12_RSIG_APPEND);
      table_param(&params[0], ranges, 2);
      param_count = 1;
      break;
   case RSIG_SM6:
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 2);
      range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 2);
      range_init(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 1);
      table_param(&params[0], ranges, 3);
      param_count = 1;
      sampler_count = 2;
      break;
   case RSIG_ROOT_SRV_UAV:
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 0, 0);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      param_count = 2;
      break;
   case RSIG_GFX_SAMPLER:
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
      table_param(&params[0], ranges, 1);
      param_count = 1;
      sampler_count = 1;
      break;
   case RSIG_HEAP:
      break;
   }

   desc.NumParameters = param_count;
   desc.pRootParameters = params;
   desc.NumStaticSamplers = sampler_count;
   desc.pStaticSamplers = static_samplers;
   if (kind == RSIG_HEAP)
      desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                   D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;

   size = d3d12_root_signature_calc_private_size(hdev, &args);
   if (size == 0 || size > sizeof(rsig_mem))
      return false;
   memset(rsig_mem, 0x5a, sizeof(rsig_mem));
   memset(out_h, 0, sizeof(*out_h));
   out_h->pDrvPrivate = rsig_mem;
   if (d3d12_root_signature_create(hdev, &args, *out_h) != S_OK)
      return false;
   *out_rs = (const struct d3d12_root_signature *)rsig_mem;
   return true;
}

/* ---- 计算管线状态 -------------------------------------------------------- */

/* 在给定设备上建一个计算管线状态，取它的 PanVK 着色器序列化成字节。根签名、
 * 着色器与管线状态的对象都在本文件的静态缓冲里，函数返回前按建成的逆序拆掉。 */
static bool
compute_pso_bytes(struct d3d12_device *dev, const struct d3d12_dxil_corpus_entry *e,
                  enum rsig_kind kind, struct blob *out)
{
   D3D12DDI_HDEVICE hdev = device_handle(dev);
   D3D12DDI_HROOTSIGNATURE h_rs;
   const struct d3d12_root_signature *rs = NULL;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   D3D12DDI_HRTPIPELINESTATE h_rt;
   D3D12DDIARG_CREATE_SHADER_0026 sargs;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 pargs;
   void *panvk_shader;
   SIZE_T size;
   bool ok = false;

   memset(out, 0, sizeof(*out));
   blob_init(out);

   if (!create_root_signature(dev, kind, &h_rs, &rs))
      return false;

   memset(&sig, 0, sizeof(sig));
   memset(&sargs, 0, sizeof(sargs));
   sargs.hRootSignature = h_rs;
   sargs.pShaderCode = (const UINT *)e->code;
   sargs.IOSignatures.Standard = &sig;
   sargs.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(sargs.ShaderCodeHash.Hash, zero_hash, sizeof(zero_hash));
   size = d3d12_shader_calc_private_size(hdev, &sargs);
   if (size == 0 || size > sizeof(shader_mem))
      goto out_rs;
   memset(&h_shader, 0, sizeof(h_shader));
   h_shader.pDrvPrivate = shader_mem;
   d3d12_shader_create_compute(hdev, &sargs, h_shader);

   memset(&pargs, 0, sizeof(pargs));
   pargs.hComputeShader = h_shader;
   pargs.hRootSignature = h_rs;
   pargs.SampleMask = 0xffffffff;
   pargs.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   pargs.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   pargs.DSVFormat = DXGI_FORMAT_UNKNOWN;
   pargs.SampleDesc.Count = 1;
   pargs.NodeMask = 1;
   pargs.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   if (d3d12_pipeline_calc_private_size(hdev, &pargs) > sizeof(pso_mem))
      goto out_shader;
   memset(&h_pso, 0, sizeof(h_pso));
   h_pso.pDrvPrivate = pso_mem;
   memset(&h_rt, 0, sizeof(h_rt));
   h_rt.handle = (void *)0x2020;
   if (d3d12_pipeline_create(hdev, &pargs, h_pso, h_rt) != S_OK)
      goto out_shader;

   panvk_shader = d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)pso_mem);
   ok = panvk_shader != NULL &&
        panvk_d3d12_shader_serialize(dev->logical_device, panvk_shader, out) ==
           VK_SUCCESS;

   d3d12_pipeline_destroy(hdev, h_pso);
out_shader:
   d3d12_shader_destroy(hdev, h_shader);
out_rs:
   d3d12_root_signature_destroy(hdev, h_rs);
   return ok;
}

/* 计算语料与它需要的根签名。语料与 d3d12_shader_compile_test 的用例一一对应：
 * 空程序不带根签名，其余各配覆盖它资源的根签名。 */
struct compute_case {
   const char *name;
   enum d3d12_dxil_corpus_id id;
   enum rsig_kind rsig;
};

static const struct compute_case compute_cases[] = {
   { "cs_empty", D3D12_DXIL_CORPUS_CS_EMPTY, RSIG_NONE },
   /* DXIL 入口名是 cs：管线状态交给编译入口的是 SPIR-V 的 main。 */
   { "cs_entry_cs", D3D12_DXIL_CORPUS_CS_ENTRY_CS, RSIG_NONE },
   { "cs_root_uav_raw", D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW, RSIG_ROOT_UAV },
   { "cs_root_cbv", D3D12_DXIL_CORPUS_CS_ROOT_CBV, RSIG_ROOT_CBV_UAV },
   { "cs_root_constants", D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS,
     RSIG_ROOT_CONSTANTS_UAV },
   { "cs_table_structured", D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED,
     RSIG_TABLE_SRV_UAV_2 },
   { "cs_table_raw", D3D12_DXIL_CORPUS_CS_TABLE_RAW, RSIG_TABLE_UAV },
   { "cs_table_typed", D3D12_DXIL_CORPUS_CS_TABLE_TYPED, RSIG_TABLE_UAV },
   { "cs_counter", D3D12_DXIL_CORPUS_CS_COUNTER, RSIG_TABLE_UAV },
   { "cs_table_unbounded", D3D12_DXIL_CORPUS_CS_TABLE_UNBOUNDED,
     RSIG_TABLE_UAV_SRV_SPACE1 },
   { "cs_wave", D3D12_DXIL_CORPUS_CS_WAVE, RSIG_ROOT_UAV },
   { "cs_int64", D3D12_DXIL_CORPUS_CS_INT64, RSIG_ROOT_UAV },
   { "cs_static_sample", D3D12_DXIL_CORPUS_CS_STATIC_SAMPLE,
     RSIG_TABLE_SRV_UAV_1_STATIC },
   { "sm6_wave_match", D3D12_DXIL_CORPUS_SM6_WAVE_MATCH, RSIG_SM6 },
   { "sm6_wave_multiprefix", D3D12_DXIL_CORPUS_SM6_WAVE_MULTIPREFIX, RSIG_SM6 },
   { "sm6_fp16", D3D12_DXIL_CORPUS_SM6_FP16, RSIG_SM6 },
   { "sm6_dot4add", D3D12_DXIL_CORPUS_SM6_DOT4ADD, RSIG_SM6 },
   { "sm6_int64_atomic", D3D12_DXIL_CORPUS_SM6_INT64_ATOMIC, RSIG_SM6 },
   { "sm6_wavesize16", D3D12_DXIL_CORPUS_SM6_WAVESIZE16, RSIG_SM6 },
   { "sm66_deriv_1d", D3D12_DXIL_CORPUS_SM66_DERIV_1D, RSIG_SM6 },
   { "sm66_deriv_2d", D3D12_DXIL_CORPUS_SM66_DERIV_2D, RSIG_SM6 },
   { "sm66_pack", D3D12_DXIL_CORPUS_SM66_PACK, RSIG_SM6 },
   { "sm66_helper_cs", D3D12_DXIL_CORPUS_SM66_HELPER_CS, RSIG_SM6 },
   { "sm67_quad_vote", D3D12_DXIL_CORPUS_SM67_QUAD_VOTE, RSIG_SM6 },
   { "sm67_texops", D3D12_DXIL_CORPUS_SM67_TEXOPS, RSIG_SM6 },
   { "sm67_msaa_uav", D3D12_DXIL_CORPUS_SM67_MSAA_UAV, RSIG_SM6 },
   { "sm68_cmp", D3D12_DXIL_CORPUS_SM68_CMP, RSIG_SM6 },
   { "sm66_heap_srv_uav", D3D12_DXIL_CORPUS_SM66_HEAP_SRV_UAV, RSIG_HEAP },
   { "sm66_heap_cbv_typed", D3D12_DXIL_CORPUS_SM66_HEAP_CBV_TYPED, RSIG_HEAP },
   { "sm66_heap_sampler", D3D12_DXIL_CORPUS_SM66_HEAP_SAMPLER, RSIG_HEAP },
   { "sm66_heap_counter", D3D12_DXIL_CORPUS_SM66_HEAP_COUNTER, RSIG_HEAP },
   { "sm69_isspecial_f16", D3D12_DXIL_CORPUS_SM69_ISSPECIAL_F16,
     RSIG_ROOT_SRV_UAV },
   { "sm69_vec4_native", D3D12_DXIL_CORPUS_SM69_VEC4_NATIVE,
     RSIG_ROOT_SRV_UAV },
   { "sm69_long_vector8", D3D12_DXIL_CORPUS_SM69_LONG_VECTOR8,
     RSIG_ROOT_SRV_UAV },
};

/* 两边各建一次，序列化字节逐字节对照。 */
static void
case_compute_pso(struct d3d12_compile_device *cd, struct reference_device *ref)
{
   struct d3d12_device *dev = d3d12_compile_device_device(cd);
   unsigned i;

   printf("  -- compute pipeline states: %u corpus entries, both devices\n",
          (unsigned)TEST_ARRAY_SIZE(compute_cases));
   for (i = 0; i < TEST_ARRAY_SIZE(compute_cases); i++) {
      const struct compute_case *c = &compute_cases[i];
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[c->id];
      struct blob on_compile, on_fake;
      char what[128];
      bool ok_compile, ok_fake;

      log_begin();
      ok_compile = compute_pso_bytes(dev, e, c->rsig, &on_compile);
      snprintf(what, sizeof(what), "%s: built on the compile device", c->name);
      CHECK(ok_compile, what);
      if (!ok_compile)
         printf("  info %s: %s\n", c->name,
                log_contains("pfnCreatePipelineState") ? "the last reason line "
                                                         "is in the log"
                                                       : "no pipeline line");

      ok_fake = compute_pso_bytes(&ref->dev, e, c->rsig, &on_fake);
      snprintf(what, sizeof(what), "%s: built on the fake kmod device", c->name);
      CHECK(ok_fake, what);

      snprintf(what, sizeof(what),
               "%s: serialized bytes are equal (%llu bytes)", c->name,
               (unsigned long long)on_compile.size);
      CHECK(ok_compile && ok_fake && on_compile.size == on_fake.size &&
               on_compile.size > 0 &&
               memcmp(on_compile.data, on_fake.data, on_compile.size) == 0,
            what);

      blob_finish(&on_compile);
      blob_finish(&on_fake);
   }
}

/* ---- 图形各阶段 ---------------------------------------------------------- */

/* 几何段的直通 SPIR-V（与 d3d12_gfx_shader_compile_test 的同一份：三角形输入、
 * 三角形输出、一条带 PV 的流；图形语料里还没有几何着色器）。 */
static const uint32_t gs_passthrough_spirv[] = {
   0x07230203u, 0x00010300u, 0x0008000bu, 0x0000002au,
   0x00000000u, 0x00020011u, 0x00000002u, 0x0006000bu,
   0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu,
   0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
   0x0007000fu, 0x00000003u, 0x00000004u, 0x6e69616du,
   0x00000000u, 0x0000001au, 0x0000001fu, 0x00030010u,
   0x00000004u, 0x00000016u, 0x00040010u, 0x00000004u,
   0x00000000u, 0x00000001u, 0x00030010u, 0x00000004u,
   0x0000001du, 0x00040010u, 0x00000004u, 0x0000001au,
   0x00000003u, 0x00030047u, 0x00000018u, 0x00000002u,
   0x00050048u, 0x00000018u, 0x00000000u, 0x0000000bu,
   0x00000000u, 0x00050048u, 0x00000018u, 0x00000001u,
   0x0000000bu, 0x00000001u, 0x00050048u, 0x00000018u,
   0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u,
   0x00000018u, 0x00000003u, 0x0000000bu, 0x00000004u,
   0x00030047u, 0x0000001bu, 0x00000002u, 0x00050048u,
   0x0000001bu, 0x00000000u, 0x0000000bu, 0x00000000u,
   0x00050048u, 0x0000001bu, 0x00000001u, 0x0000000bu,
   0x00000001u, 0x00050048u, 0x0000001bu, 0x00000002u,
   0x0000000bu, 0x00000003u, 0x00050048u, 0x0000001bu,
   0x00000003u, 0x0000000bu, 0x00000004u, 0x00020013u,
   0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
   0x00040015u, 0x00000006u, 0x00000020u, 0x00000001u,
   0x0004002bu, 0x00000006u, 0x00000009u, 0x00000000u,
   0x0004002bu, 0x00000006u, 0x00000010u, 0x00000003u,
   0x00020014u, 0x00000011u, 0x00030016u, 0x00000013u,
   0x00000020u, 0x00040017u, 0x00000014u, 0x00000013u,
   0x00000004u, 0x00040015u, 0x00000015u, 0x00000020u,
   0x00000000u, 0x0004002bu, 0x00000015u, 0x00000016u,
   0x00000001u, 0x0004001cu, 0x00000017u, 0x00000013u,
   0x00000016u, 0x0006001eu, 0x00000018u, 0x00000014u,
   0x00000013u, 0x00000017u, 0x00000017u, 0x00040020u,
   0x00000019u, 0x00000003u, 0x00000018u, 0x0004003bu,
   0x00000019u, 0x0000001au, 0x00000003u, 0x0006001eu,
   0x0000001bu, 0x00000014u, 0x00000013u, 0x00000017u,
   0x00000017u, 0x0004002bu, 0x00000015u, 0x0000001cu,
   0x00000003u, 0x0004001cu, 0x0000001du, 0x0000001bu,
   0x0000001cu, 0x00040020u, 0x0000001eu, 0x00000001u,
   0x0000001du, 0x0004003bu, 0x0000001eu, 0x0000001fu,
   0x00000001u, 0x00040020u, 0x00000021u, 0x00000001u,
   0x00000014u, 0x00040020u, 0x00000024u, 0x00000003u,
   0x00000014u, 0x0004002bu, 0x00000006u, 0x00000027u,
   0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u,
   0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u,
   0x000200f9u, 0x0000000au, 0x000200f8u, 0x0000000au,
   0x000700f5u, 0x00000006u, 0x00000029u, 0x00000009u,
   0x00000005u, 0x00000028u, 0x0000000bu, 0x000500b1u,
   0x00000011u, 0x00000012u, 0x00000029u, 0x00000010u,
   0x000400f6u, 0x0000000cu, 0x0000000bu, 0x00000000u,
   0x000400fau, 0x00000012u, 0x0000000bu, 0x0000000cu,
   0x000200f8u, 0x0000000bu, 0x00060041u, 0x00000021u,
   0x00000022u, 0x0000001fu, 0x00000029u, 0x00000009u,
   0x0004003du, 0x00000014u, 0x00000023u, 0x00000022u,
   0x00050041u, 0x00000024u, 0x00000025u, 0x0000001au,
   0x00000009u, 0x0003003eu, 0x00000025u, 0x00000023u,
   0x000100dau, 0x00050080u, 0x00000006u, 0x00000028u,
   0x00000029u, 0x00000027u, 0x000200f9u, 0x0000000au,
   0x000200f8u, 0x0000000cu, 0x000100dbu, 0x000100fdu,
   0x00010038u,
};

/* 一组图形管线状态：语料、拓扑、渲染目标、填充模式与附带的几何或细分码流。 */
struct gfx_group {
   const char *name;
   enum d3d12_dxil_corpus_id vs;
   int ps; /* -1 表示没有片元段 */
   bool point_topology;
   VkPrimitiveTopology topology;
   uint32_t render_target_count;
   bool wireframe;
   enum rsig_kind rsig;
   const void *hull_spirv;
   size_t hull_size;
   const void *domain_spirv;
   size_t domain_size;
   const void *geometry_spirv;
   size_t geometry_size;
};

#define GFX_RT_R8G8B8A8 1

static const struct gfx_group gfx_groups[] = {
   { "vertex only (point topology)", D3D12_DXIL_CORPUS_GFX_VS_POSITION, -1,
     true, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, 0, false, RSIG_NONE, NULL, 0, NULL,
     0, NULL, 0 },
   { "vertex and constant-color fragment", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, false,
     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, GFX_RT_R8G8B8A8, false, RSIG_NONE,
     NULL, 0, NULL, 0, NULL, 0 },
   { "point variant of the same pair", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, true,
     VK_PRIMITIVE_TOPOLOGY_POINT_LIST, GFX_RT_R8G8B8A8, false, RSIG_NONE, NULL,
     0, NULL, 0, NULL, 0 },
   { "fragment with a static sampler", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_SAMPLER, false,
     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, GFX_RT_R8G8B8A8, false,
     RSIG_GFX_SAMPLER, NULL, 0, NULL, 0, NULL, 0 },
   { "two stages writing memory", D3D12_DXIL_CORPUS_GFX_VS_UAV,
     D3D12_DXIL_CORPUS_GFX_PS_UAV, false, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
     GFX_RT_R8G8B8A8, false, RSIG_TABLE_UAV, NULL, 0, NULL, 0, NULL, 0 },
   { "vertex, geometry and fragment", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, false,
     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, GFX_RT_R8G8B8A8, false, RSIG_NONE,
     NULL, 0, NULL, 0, gs_passthrough_spirv, sizeof(gs_passthrough_spirv) },
   { "vertex, hull, domain and fragment", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, false,
     VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, GFX_RT_R8G8B8A8, false, RSIG_NONE,
     hs_quad_spv, sizeof(hs_quad_spv), tes_quad_spv, sizeof(tes_quad_spv), NULL,
     0 },
   { "constant-color pair, solid fill", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, false,
     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, GFX_RT_R8G8B8A8, false, RSIG_NONE,
     NULL, 0, NULL, 0, NULL, 0 },
   { "the same pair, wireframe fill", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, false,
     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, GFX_RT_R8G8B8A8, true, RSIG_NONE,
     NULL, 0, NULL, 0, NULL, 0 },
};

/* 一次图形翻译：读程序头、装变体键、经图形翻译入口译成 SPIR-V。 */
static bool
gfx_translate(const struct gfx_group *g, enum d3d12_dxil_corpus_id id,
              unsigned stage, const struct d3d12_root_signature *rs,
              struct d3d12_shader_dxil_output *out)
{
   const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[id];
   struct d3d12_dxil_program prog;
   struct d3d12_gfx_shader_key key;
   const char *reason;

   memset(out, 0, sizeof(*out));
   d3d12_gfx_shader_key_init(&key, stage, g->point_topology);
   reason = d3d12_dxil_program_read(e->code, e->size, e->kind, zero_hash, &prog);
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate_gfx(&prog, rs,
                                               key.dual_source_blending,
                                               key.sample_count, out);
   if (reason != NULL || out->spirv == NULL) {
      printf("  FAIL translate %s: %s\n", e->name,
             reason != NULL ? reason : "(no SPIR-V)");
      failures++;
      d3d12_shader_dxil_output_free(out);
      return false;
   }
   return true;
}

/* 在给定设备上把一组图形管线状态编一遍，交出五段对象。 */
static VkResult
gfx_compile_on(struct d3d12_device *dev, const struct gfx_group *g,
               const void *vs_spirv, size_t vs_size, const void *ps_spirv,
               size_t ps_size, struct panvk_shader **vs, struct panvk_shader **hs,
               struct panvk_shader **ds, struct panvk_shader **gs,
               struct panvk_shader **ps)
{
   struct panvk_d3d12_binding_layouts layouts;
   struct panvk_d3d12_gfx_state state;
   struct panvk_d3d12_gfx_shader_info info;
   const char *entry = D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT;

   if (!d3d12_panvk_layouts_get(dev, &layouts))
      return VK_ERROR_INITIALIZATION_FAILED;

   memset(&info, 0, sizeof(info));

   memset(&state, 0, sizeof(state));
   state.topology = g->topology;
   state.render_target_count = g->render_target_count;
   if (g->render_target_count != 0)
      state.render_target_formats[0] = VK_FORMAT_R8G8B8A8_UNORM;
   state.rasterization_samples = VK_SAMPLE_COUNT_1_BIT;
   state.wireframe = g->wireframe;
   state.alpha_to_coverage_enable = false;
   state.layer = 0;
   state.geometry_input_patch_vertices = 0;

   return panvk_d3d12_internal_gfx_shader_compile(dev->logical_device,
      vs_spirv, vs_size, entry, NULL, 0, NULL, NULL, 0, NULL, g->hull_spirv,
      g->hull_size, g->hull_spirv != NULL ? entry : NULL, g->domain_spirv,
      g->domain_size, g->domain_spirv != NULL ? entry : NULL,
      g->geometry_spirv, g->geometry_size,
      g->geometry_spirv != NULL ? entry : NULL, ps_spirv, ps_size,
      g->ps >= 0 ? entry : NULL, &layouts, 0, &state, NULL, 0, NULL, 0, NULL, false,
      vs, NULL, NULL, hs, ds, gs, ps, &info);
}

/* 把一段序列化成字节，没有这一段时交回空 blob。 */
static bool
serialize_stage(struct panvk_device *ldev, struct panvk_shader *shader,
                struct blob *out)
{
   memset(out, 0, sizeof(*out));
   blob_init(out);
   if (shader == NULL)
      return true;
   return panvk_d3d12_shader_serialize(ldev, shader, out) == VK_SUCCESS;
}

/* 逐阶段对照两台设备编出的字节。 */
static void
case_gfx_groups(struct d3d12_compile_device *cd, struct reference_device *ref)
{
   struct d3d12_device *dev = d3d12_compile_device_device(cd);
   unsigned i;

   printf("  -- graphics groups: %u pipeline states, stage by stage\n",
          (unsigned)TEST_ARRAY_SIZE(gfx_groups));
   for (i = 0; i < TEST_ARRAY_SIZE(gfx_groups); i++) {
      const struct gfx_group *g = &gfx_groups[i];
      D3D12DDI_HROOTSIGNATURE h_rs;
      const struct d3d12_root_signature *rs = NULL;
      struct d3d12_shader_dxil_output vs_out, ps_out;
      struct panvk_shader *vs_c = NULL, *hs_c = NULL, *ds_c = NULL,
                          *gs_c = NULL, *ps_c = NULL;
      struct panvk_shader *vs_f = NULL, *hs_f = NULL, *ds_f = NULL,
                          *gs_f = NULL, *ps_f = NULL;
      struct blob stage_c[5], stage_f[5];
      VkResult rc_c, rc_f;
      bool built_rs = false;
      char what[192];
      unsigned s;
      bool equal = true;

      log_begin();
      memset(&vs_out, 0, sizeof(vs_out));
      memset(&ps_out, 0, sizeof(ps_out));

      /* 只有带资源的组才建根签名；空根签名与不传根签名在翻译入口里不是同一条
       * 路径，语料没有资源时与图形编译单测一样传空。 */
      if (g->rsig != RSIG_NONE) {
         built_rs = create_root_signature(dev, g->rsig, &h_rs, &rs);
         snprintf(what, sizeof(what),
                  "%s: root signature on the compile device", g->name);
         CHECK(built_rs, what);
         if (!built_rs)
            continue;
      }

      if (!gfx_translate(g, g->vs, D3D12_GFX_SHADER_VERTEX, rs, &vs_out)) {
         if (built_rs)
            d3d12_root_signature_destroy(device_handle(dev), h_rs);
         continue;
      }
      memset(&ps_out, 0, sizeof(ps_out));
      if (g->ps >= 0 &&
          !gfx_translate(g, (enum d3d12_dxil_corpus_id)g->ps,
                         D3D12_GFX_SHADER_PIXEL, rs, &ps_out)) {
         d3d12_shader_dxil_output_free(&vs_out);
         if (built_rs)
            d3d12_root_signature_destroy(device_handle(dev), h_rs);
         continue;
      }

      rc_c = gfx_compile_on(dev, g, vs_out.spirv, vs_out.spirv_size,
                            ps_out.spirv, ps_out.spirv_size, &vs_c, &hs_c,
                            &ds_c, &gs_c, &ps_c);
      rc_f = gfx_compile_on(&ref->dev, g, vs_out.spirv, vs_out.spirv_size,
                            ps_out.spirv, ps_out.spirv_size, &vs_f, &hs_f,
                            &ds_f, &gs_f, &ps_f);
      snprintf(what, sizeof(what), "%s: compiled on both devices (%d, %d)",
               g->name, (int)rc_c, (int)rc_f);
      CHECK(rc_c == VK_SUCCESS && rc_f == VK_SUCCESS, what);

      if (rc_c == VK_SUCCESS && rc_f == VK_SUCCESS) {
         struct panvk_shader *c_stages[5] = { vs_c, hs_c, ds_c, gs_c, ps_c };
         struct panvk_shader *f_stages[5] = { vs_f, hs_f, ds_f, gs_f, ps_f };
         const char *stage_names[5] = { "vertex", "hull", "domain",
                                        "geometry", "fragment" };

         for (s = 0; s < 5; s++) {
            bool ok_c = serialize_stage(dev->logical_device, c_stages[s],
                                        &stage_c[s]);
            bool ok_f = serialize_stage(ref->dev.logical_device, f_stages[s],
                                        &stage_f[s]);

            if (!ok_c || !ok_f || stage_c[s].size != stage_f[s].size ||
                (stage_c[s].size != 0 &&
                 memcmp(stage_c[s].data, stage_f[s].data, stage_c[s].size) != 0))
               equal = false;
         }
         snprintf(what, sizeof(what), "%s: all five stages serialize the same",
                  g->name);
         CHECK(equal, what);
         for (s = 0; s < 5; s++) {
            printf("  info %s %s: compile %llu bytes, fake kmod %llu bytes\n",
                   g->name, stage_names[s],
                   (unsigned long long)stage_c[s].size,
                   (unsigned long long)stage_f[s].size);
         }
      }

      for (s = 0; s < 5; s++) {
         blob_finish(&stage_c[s]);
         blob_finish(&stage_f[s]);
      }
      panvk_d3d12_internal_gfx_shader_destroy(ref->dev.logical_device, vs_f,
         NULL, NULL, hs_f, ds_f, gs_f, ps_f);
      panvk_d3d12_internal_gfx_shader_destroy(dev->logical_device, vs_c, NULL,
         NULL, hs_c, ds_c, gs_c, ps_c);
      d3d12_shader_dxil_output_free(&vs_out);
      d3d12_shader_dxil_output_free(&ps_out);
      if (built_rs)
         d3d12_root_signature_destroy(device_handle(dev), h_rs);
   }
}

/* ---- 网格管线 ------------------------------------------------------------ */

/* 一条签名条目：系统值、寄存器号与掩码，分量类型与最小精度取缺省。 */
static void
signature_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned system_value,
                unsigned reg, unsigned mask)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)system_value;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   entry->MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
}

/* 网格段与像素段的编译器描述、网格 IO 签名与一条空根签名，经
 * d3d12_compile_device_compile 建一条网格管线状态。网格与放大两段建成，网格管线不进缓存，阶段数为 0。 */
static void
case_mesh_pso(struct d3d12_compile_device *cd, struct reference_device *ref)
{
   const struct d3d12_dxil_corpus_entry *ms =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_COLOR];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vertex_out[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[1];
   D3D12DDIARG_MESH_IO_SIGNATURES mesh_sig;
   D3D12DDIARG_STAGE_IO_SIGNATURES ps_sig;
   D3D12DDI_COMPILER_SHADER_DESC mesh_desc, ps_desc;
   D3D12DDI_COMPILER_BLEND_DESC blend;
   D3D12DDI_COMPILER_RASTERIZER_DESC raster;
   D3D12DDI_COMPILER_DEPTH_STENCIL_DESC depth;
   D3D12DDI_ROOT_SIGNATURE_0100 rsig_desc;
   D3D12DDIARG_COMPILER_COMPILE_PIPELINE_STATE args;
   struct d3d12_compile_device_stages stages;
   HRESULT hr;
   unsigned i;

   CHECK(ref->dev.logical_device->vk.enabled_features.meshShader,
         "the internal device enables meshShader (RK_VK_MESH on)");
   CHECK(ref->dev.logical_device->vk.enabled_features.taskShader,
         "the internal device enables taskShader");

   memset(vertex_out, 0, sizeof(vertex_out));
   signature_entry(&vertex_out[0], 1, 0, 0xf);
   signature_entry(&vertex_out[1], 0, 1, 0xf);
   memset(ps_in, 0, sizeof(ps_in));
   signature_entry(&ps_in[0], 0, 1, 0xf);
   memset(&mesh_sig, 0, sizeof(mesh_sig));
   mesh_sig.pVertexOutputSignature = vertex_out;
   mesh_sig.NumVertexOutputSignatureEntries = 2;
   memset(&ps_sig, 0, sizeof(ps_sig));
   ps_sig.pInputSignature = ps_in;
   ps_sig.NumInputSignatureEntries = 1;

   memset(&mesh_desc, 0, sizeof(mesh_desc));
   mesh_desc.pShaderCode = (const UINT *)ms->code;
   mesh_desc.IOSignatures.Mesh = &mesh_sig;
   memcpy(mesh_desc.ShaderCodeHash.Hash, zero_hash, sizeof(zero_hash));
   memset(&ps_desc, 0, sizeof(ps_desc));
   ps_desc.pShaderCode = (const UINT *)ps->code;
   ps_desc.IOSignatures.Standard = &ps_sig;
   memcpy(ps_desc.ShaderCodeHash.Hash, zero_hash, sizeof(zero_hash));

   memset(&blend, 0, sizeof(blend));
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      blend.RenderTarget[i].SrcBlend = 2;
      blend.RenderTarget[i].DestBlend = 1;
      blend.RenderTarget[i].BlendOp = 1;
      blend.RenderTarget[i].SrcBlendAlpha = 2;
      blend.RenderTarget[i].DestBlendAlpha = 1;
      blend.RenderTarget[i].BlendOpAlpha = 1;
      blend.RenderTarget[i].LogicOp = 4;
      blend.RenderTarget[i].RenderTargetWriteMask = 0xf;
   }
   memset(&raster, 0, sizeof(raster));
   raster.FillMode = (D3D12DDI_FILL_MODE)3;
   raster.CullMode = (D3D12DDI_CULL_MODE)3;
   raster.DepthClipEnable = TRUE;
   memset(&depth, 0, sizeof(depth));
   depth.DepthEnable = TRUE;
   depth.DepthWriteMask = (D3D12DDI_DEPTH_WRITE_MASK)1;
   depth.DepthFunc = (D3D12DDI_COMPARISON_FUNC)2;

   memset(&rsig_desc, 0, sizeof(rsig_desc));
   memset(&args, 0, sizeof(args));
   args.pMeshShader = &mesh_desc;
   args.pPixelShader = &ps_desc;
   args.pBlendState = &blend;
   args.pRasterizerState = &raster;
   args.pDepthStencilState = &depth;
   args.SampleMask = 0xffffffffu;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;

   {
      /* 编译器的根签名参数是 D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 的值（不是
       * 指针）：字段与用户态的建立参数相同。 */
      D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 rsig_args;

      memset(&rsig_args, 0, sizeof(rsig_args));
      rsig_args.Version = D3D12_RSIG_VERSION_1_2;
      rsig_args.pRootSignature_1_2 = &rsig_desc;
      rsig_args.NodeMask = 1;
      args.pRootSignature = &rsig_args;

      memset(&stages, 0, sizeof(stages));
      log_begin();
      hr = d3d12_compile_device_compile(cd, &args, &stages);
   }

   CHECK(hr != E_NOTIMPL, "a mesh pipeline is no longer rejected with E_NOTIMPL");
   CHECK(hr == S_OK, "the mesh pipeline state builds on the compile device");
   if (hr == S_OK) {
      CHECK(stages.count == 0, "a mesh pipeline yields no per-stage cache values");
      CHECK(!stages.stages_cacheable, "a mesh pipeline is not stage cacheable");
   }
   d3d12_compile_device_stages_finish(&stages);
}

/* ---- 能力回答 ------------------------------------------------------------ */

struct caps_case {
   const char *name;
   D3D12DDICAPS_TYPE type;
   size_t size;
};

static const struct caps_case caps_cases[] = {
   { "SHADER (0084)", D3D12DDICAPS_TYPE_SHADER,
     sizeof(D3D12DDI_SHADER_CAPS_0084) },
   { "D3D12_OPTIONS (0089)", D3D12DDICAPS_TYPE_D3D12_OPTIONS,
     sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089) },
   { "OPTIONS_0090", D3D12DDICAPS_TYPE_OPTIONS_0090,
     sizeof(D3D12DDI_OPTIONS_DATA_0090) },
   { "OPTIONS_0091", D3D12DDICAPS_TYPE_OPTIONS_0091,
     sizeof(D3D12DDI_OPTIONS_DATA_0091) },
   { "OPTIONS_0093", D3D12DDICAPS_TYPE_OPTIONS_0093,
     sizeof(D3D12DDI_OPTIONS_DATA_0093) },
   { "OPTIONS_0098", D3D12DDICAPS_TYPE_OPTIONS_0098,
     sizeof(D3D12DDI_OPTIONS_DATA_0098) },
   { "OPTIONS_0101", D3D12DDICAPS_TYPE_OPTIONS_0101,
     sizeof(D3D12DDI_OPTIONS_DATA_0101) },
   { "OPTIONS_0102", D3D12DDICAPS_TYPE_OPTIONS_0102,
     sizeof(D3D12DDI_OPTIONS_DATA_0102) },
   { "OPTIONS_0109", D3D12DDICAPS_TYPE_OPTIONS_0109,
     sizeof(D3D12DDI_OPTIONS_DATA_0109) },
   { "OPTIONS_0110", D3D12DDICAPS_TYPE_OPTIONS_0110,
     sizeof(D3D12DDI_OPTIONS_DATA_0110) },
   { "OPTIONS_0118", D3D12DDICAPS_TYPE_OPTIONS_0118,
     sizeof(D3D12DDI_OPTIONS_DATA_0118) },
   { "SHADER_MODEL_6_8_OPTIONS_0110",
     D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110,
     sizeof(D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110) },
   { "0011_SHADER_MODELS", D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
     sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011) },
   { "0081_3DPIPELINESUPPORT1", D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1,
     sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081) },
};

static void
case_caps(struct d3d12_compile_device *cd, struct reference_device *ref)
{
   struct d3d12_caps_switch_state sw;
   unsigned char buf_compile[256];
   unsigned char buf_reference[256];
   unsigned i;

   /* 参考的一侧与 OpenAdapter12 同一读法：开关取同一份快照（本用例把开关原文
    * 固定成空，不读这台电脑的环境变量），硬件事实取假 kmod 设备的 DEV_QUERY
    * 应答（GPU 号与着色核掩码）。 */
   memset(&sw, 0, sizeof(sw));
   d3d12_caps_read_switches(&sw);
   sw.hw.valid = 1;
   sw.hw.gpu_id = ref->gpu_id;
   sw.hw.shader_present = ref->shader_present;

   printf("  -- capability answers: %u types, both sides\n",
          (unsigned)TEST_ARRAY_SIZE(caps_cases));
   for (i = 0; i < TEST_ARRAY_SIZE(caps_cases); i++) {
      const struct caps_case *c = &caps_cases[i];
      D3D12DDIARG_GETCAPS args;
      HRESULT hr_compile, hr_reference;
      char what[160];

      if (c->size > sizeof(buf_compile)) {
         CHECK(false, "a capability payload fits the test buffer");
         continue;
      }
      memset(buf_compile, 0x5a, sizeof(buf_compile));
      memset(buf_reference, 0x5a, sizeof(buf_reference));
      memset(&args, 0, sizeof(args));
      args.Type = c->type;
      args.pData = buf_compile;
      args.DataSize = (UINT)c->size;

      /* 1012 的结构带两个指针：先填调用方的计数与数组（两次调用各有自己的
       * 缓冲），再按指针字段比较，不按整份结构的字节比较。 */
      if (c->type == D3D12DDICAPS_TYPE_0011_SHADER_MODELS) {
         D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *d;
         UINT count_c = 16, count_r = 16;
         D3D12DDI_SHADER_MODEL models_c[16], models_r[16];

         memset(models_c, 0, sizeof(models_c));
         memset(models_r, 0, sizeof(models_r));
         d = (D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)buf_compile;
         d->pNumShaderModelsSupported = &count_c;
         d->pShaderModelsSupported = models_c;
         d = (D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)buf_reference;
         d->pNumShaderModelsSupported = &count_r;
         d->pShaderModelsSupported = models_r;
         hr_compile = d3d12_compile_device_get_caps(cd, &args);
         args.pData = buf_reference;
         hr_reference = d3d12_caps_get(&sw, &args);
         snprintf(what, sizeof(what),
                  "%s: same return code, count and models", c->name);
         CHECK(hr_compile == hr_reference && hr_compile == S_OK &&
                  count_c == count_r && count_c != 0 &&
                  memcmp(models_c, models_r,
                         count_c * sizeof(models_c[0])) == 0,
               what);
         continue;
      }

      hr_compile = d3d12_compile_device_get_caps(cd, &args);
      args.pData = buf_reference;
      hr_reference = d3d12_caps_get(&sw, &args);
      snprintf(what, sizeof(what), "%s: same return code and bytes", c->name);
      CHECK(hr_compile == hr_reference && hr_compile == S_OK &&
               memcmp(buf_compile, buf_reference, c->size) == 0,
            what);
   }
}

/* ---- 报错路径与建拆 ------------------------------------------------------ */

static void
case_error_path(struct d3d12_compile_device *cd)
{
   D3D12DDI_HDEVICE hdev = device_handle(d3d12_compile_device_device(cd));
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   D3D12DDI_HRTPIPELINESTATE h_rt;
   D3D12DDIARG_CREATE_SHADER_0026 sargs;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   static const UINT bad_code[5] = { 0xdeadbeefu, 0, 0, 0, 0 };
   HRESULT hr;

   printf("  -- error paths without runtime callbacks\n");

   memset(&h_pso, 0, sizeof(h_pso));
   h_pso.pDrvPrivate = pso_mem;
   memset(&h_rt, 0, sizeof(h_rt));
   h_rt.handle = (void *)0x3030;
   log_begin();
   hr = d3d12_pipeline_create(hdev, NULL, h_pso, h_rt);
   CHECK(hr == E_INVALIDARG,
         "a null pipeline state description returns E_INVALIDARG");
   CHECK(log_contains("pfnCreatePipelineState") &&
            log_contains("pArgs is NULL"),
         "the rejection writes a reason line");

   memset(&sig, 0, sizeof(sig));
   memset(&sargs, 0, sizeof(sargs));
   sargs.IOSignatures.Standard = &sig;
   sargs.pShaderCode = bad_code;
   sargs.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(sargs.ShaderCodeHash.Hash, zero_hash, sizeof(zero_hash));
   log_begin();
   CHECK(d3d12_shader_calc_private_size(hdev, &sargs) == 0,
         "a bad shader header returns private size 0");
   memset(&h_shader, 0, sizeof(h_shader));
   h_shader.pDrvPrivate = shader_mem;
   d3d12_shader_create_compute(hdev, &sargs, h_shader);
   CHECK(log_contains("has no pfnSetErrorCb"),
         "the shader rejection writes the no-pfnSetErrorCb reason line");
   CHECK(log_contains("0x80070057"),
         "the reason line carries the HRESULT");
}

static void
case_create_destroy_cycles(void)
{
   unsigned i;

   printf("  -- create and destroy 20 times\n");
   for (i = 0; i < 20; i++) {
      struct d3d12_compile_device *cd = NULL;
      HRESULT hr = d3d12_compile_device_create(pan_wddm_offline_props_g610(),
                                               &cd);

      if (FAILED(hr) || cd == NULL) {
         CHECK(false, "the compile device builds");
         break;
      }
      d3d12_compile_device_destroy(cd);
      CHECK(d3d12_compile_device_last_outstanding_for_test() == 0,
            "no offline allocation stays outstanding after the destroy");
      {
         uint32_t entries = 1;
         uint64_t bytes = 1;

         d3d12_compile_device_host_allocations_for_test(&entries, &bytes);
         CHECK(entries == 0 && bytes == 0,
               "no host allocation stays registered after the destroy");
      }
   }
}

/* ---- 主函数 -------------------------------------------------------------- */

int
main(void)
{
   struct d3d12_compile_device *cd = NULL;
   struct reference_device ref;
   struct d3d12_caps_switches empty_switches;
   bool reference_ok;

   memset(&empty_switches, 0, sizeof(empty_switches));
   memset(&ref, 0, sizeof(ref));
   d3d12_fake_kmod_init(&fk);
   fk.props = true;
   /* 开关原文固定成空：能力回答不读这台电脑的环境变量，两台机器上的回答一致。 */
   d3d12_caps_set_test_switches(&empty_switches);

   printf("D12-CACH: compile device on the offline transport\n");

   log_begin();
   CHECK(d3d12_compile_device_create(pan_wddm_offline_props_g610(), &cd) ==
            S_OK &&
            cd != NULL,
         "the compile device builds on the offline transport");
   if (cd == NULL)
      goto out;

   reference_ok = reference_build(&ref, d3d12_compile_device_device(cd));
   CHECK(reference_ok, "the reference device builds on the fake kmod device");
   if (!reference_ok)
      goto out;

   {
      struct d3d12_device *dev = d3d12_compile_device_device(cd);
      struct panvk_d3d12_binding_layouts layouts;

      CHECK(dev != NULL && dev->logical_device != NULL &&
               dev->physical_device != NULL && dev->instance != NULL,
            "the internal PanVK instance, physical device and logical device "
            "are built");
      CHECK(dev != NULL && dev->kmod_device == NULL,
            "the kmod device was handed to the internal physical device");
      CHECK(d3d12_panvk_layouts_get(dev, &layouts),
            "the four internal binding layouts are registered for the device");
      CHECK(dev != NULL && dev->arch_funcs != NULL &&
               dev->arch_funcs->arch == 10,
            "the arch 10 function table is selected from GPU id 0xa8670005");
      CHECK(dev != NULL && dev->shader_caps.shader_float16 &&
               dev->shader_caps.shader_int16,
            "the shader capabilities match the internal device");
      CHECK(ref.gpu_id == 0xa8670005u && ref.shader_present == 0x50005u,
            "the reference device reports the board GPU id and core mask");
      /* 编译设备整表复制 d3d12_device_backend_panvk，再换掉内嵌堆用的几项。
       * memory_import_ex 若被继承，d3d12_heap_allocate 会把内嵌堆交给真的 PanVK
       * 导入，绕过编译设备的主机内存分配器（静态采样器的根签名随后建不出）。 */
      CHECK(dev != NULL && dev->backend != NULL &&
               dev->backend->memory_import_ex == NULL &&
               dev->backend->address_stats == NULL,
            "the compile device table leaves memory_import_ex and "
            "address_stats empty, so embedded heaps stay in host memory");
      CHECK(dev != NULL && dev->backend != NULL &&
               dev->backend->memory_import != NULL &&
               dev->backend->memory_map != NULL,
            "the compile device keeps its own embedded heap import and map");
   }

   case_compute_pso(cd, &ref);
   case_gfx_groups(cd, &ref);
   case_mesh_pso(cd, &ref);
   {
      uint32_t entries = 1;
      uint64_t bytes = 1;

      d3d12_compile_device_host_allocations_for_test(&entries, &bytes);
      CHECK(entries == 0 && bytes == 0,
            "the compute and graphics corpus leaves no host allocation "
            "registered");
   }
   case_caps(cd, &ref);
   case_error_path(cd);
   case_create_destroy_cycles();

out:
   if (cd != NULL) {
      d3d12_compile_device_destroy(cd);
      CHECK(d3d12_compile_device_last_outstanding_for_test() == 0,
            "the compile device leaves no offline allocation outstanding");
   }
   if (ref.dev.backend != NULL)
      reference_destroy(&ref);
   d3d12_caps_set_test_switches(NULL);

   printf("d3d12_compile_device_test: %s (%d checks failed)\n",
          failures == 0 ? "PASS" : "FAIL", failures);
   return failures == 0 ? 0 : 1;
}
